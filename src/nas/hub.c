/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "nas/hub.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "http/ws.h"
#include "net/loop.h"

struct nas_hub {
    nas_hub_config cfg;
    http_req *r;          /* NULL once the connection is gone */
    ws_reader rd;
    buf scratch, out;
    buf acc;              /* hub bytes not yet a whole message: a message may
                             span WebSocket messages (the stream is bytes) */
    int handshaken;
    int dead;
    int closed_cb;        /* on_close has run */
    int in_cb;            /* inside on_data */
    int discard;          /* the message being built answers a call that wants no result */
    long long last_in_ms, last_ping_ms;
    void *user;
    nas_hub_stats st;
};

static void hub_gone(nas_hub *h)
{
    if (h->dead)
        return;
    h->dead = 1;
    if (!h->closed_cb) {
        h->closed_cb = 1;
        if (h->cfg.on_close)
            h->cfg.on_close(h->cfg.ud, h);
    }
}

/* Write h->out as one WebSocket binary message. */
static void flush_ws(nas_hub *h, int op)
{
    buf f;
    if (h->dead || h->r == NULL || h->out.len == 0) {
        buf_reset(&h->out);
        return;
    }
    buf_init(&f, h->out.len + 16);
    ws_put(&f, op, h->out.p, h->out.len);
    buf_reset(&h->out);
    if (f.err) {
        buf_free(&f);
        return;
    }
    h->st.bytes_out += f.len;
    if (http_stream_write(h->r, f.p, f.len) != 0) {
        /* the connection closed (on_conn_close ran, or will) */
        h->r = NULL;
        hub_gone(h);
    }
    buf_free(&f);
}

static void end_conn(nas_hub *h)
{
    http_req *r = h->r;
    h->r = NULL;
    if (r)
        http_stream_end(r);
    hub_gone(h);
}

static int on_sr(nas_hub *h, slice payload)
{
    sr_msg m;
    if (sr_parse(payload, &m) != 0) {
        log_warn("nas: malformed hub message; closing");
        nas_hub_close(h, "Malformed message");
        return 1;
    }
    h->st.msgs_in++;
    switch (m.type) {
    case SR_INVOCATION:
        if (h->cfg.on_invoke)
            h->cfg.on_invoke(h->cfg.ud, h, &m);
        break;
    case SR_STREAM_INVOCATION:
        if (m.has_id)
            nas_hub_complete_error(h, m.invocation_id, "Streaming is not supported");
        break;
    case SR_CLOSE:
        end_conn(h);
        return 1;
    default: /* ping, completions, cancels: nothing to do */
        break;
    }
    return h->dead;
}

static int on_frame(void *ud, int op, const uint8_t *p, size_t n)
{
    nas_hub *h = ud;
    size_t off = 0;
    if (op == WS_PING) {
        buf f;
        buf_init(&f, 256);
        ws_put(&f, WS_PONG, p, n);
        if (h->r && http_stream_write(h->r, f.p, f.len) != 0) {
            h->r = NULL;
            hub_gone(h);
        }
        buf_free(&f);
        return h->dead;
    }
    if (op == WS_PONG)
        return 0;
    if (op == WS_CLOSE) {
        buf f;
        buf_init(&f, 256);
        ws_put_close(&f, 1000, NULL);
        if (h->r)
            (void)http_stream_write(h->r, f.p, f.len);
        buf_free(&f);
        end_conn(h);
        return 1;
    }
    if (!h->handshaken) {
        long k = sr_handshake_parse(p, n);
        if (k <= 0) {
            sr_put_handshake_error(&h->out, "Expected the MessagePack protocol, version 1");
            flush_ws(h, WS_TEXT);
            end_conn(h);
            return 1;
        }
        h->handshaken = 1;
        sr_put_handshake_ok(&h->out);
        flush_ws(h, op == WS_TEXT ? WS_TEXT : WS_BINARY);
        if (h->dead)
            return 1;
        if (h->cfg.on_open)
            h->cfg.on_open(h->cfg.ud, h);
        if (h->dead)
            return 1;
        off = (size_t)k;
    }
    /* Whole messages straight from the frame; a partial tail waits in acc. */
    if (h->acc.len == 0) {
        while (off < n) {
            slice pl;
            long k = sr_frame_next(p + off, n - off, h->cfg.max_message, &pl);
            if (k < 0)
                goto bad;
            if (k == 0)
                break;
            off += (size_t)k;
            if (on_sr(h, pl))
                return 1;
        }
        if (off == n)
            return 0;
    }
    buf_put(&h->acc, p + off, n - off);
    if (h->acc.err)
        goto bad;
    for (;;) {
        slice pl;
        long k = sr_frame_next((const uint8_t *)h->acc.p, h->acc.len, h->cfg.max_message, &pl);
        int stop;
        if (k < 0)
            goto bad;
        if (k == 0)
            return 0;
        stop = on_sr(h, pl);
        if (h->dead || stop)
            return 1;
        buf_consume(&h->acc, (size_t)k);
    }
bad:
    log_warn("nas: bad hub framing; closing");
    nas_hub_close(h, "Bad framing");
    return 1;
}

static void on_data(void *ud, const char *p, size_t n)
{
    nas_hub *h = ud;
    int rc;
    if (h->dead)
        return;
    h->last_in_ms = loop_now_ms();
    h->in_cb++;
    rc = ws_read(&h->rd, p, n, on_frame, h);
    h->in_cb--;
    if (rc < 0 && !h->dead) {
        buf f;
        buf_init(&f, 256);
        ws_put_close(&f, (unsigned)h->rd.err, h->rd.err == 1009 ? "Message too big" : "Protocol error");
        if (h->r)
            (void)http_stream_write(h->r, f.p, f.len);
        buf_free(&f);
        end_conn(h);
    }
}

static void on_conn_close(void *ud)
{
    nas_hub *h = ud;
    h->r = NULL; /* http frees the request */
    hub_gone(h);
}

nas_hub *nas_hub_accept(http_req *r, const nas_hub_config *cfg)
{
    char hdr[256];
    nas_hub *h;
    if (ws_handshake(r, hdr, sizeof hdr) != 0)
        return NULL;
    h = calloc(1, sizeof *h);
    if (h == NULL)
        return NULL;
    h->cfg = *cfg;
    if (h->cfg.max_message == 0)
        h->cfg.max_message = 1u << 20;
    if (h->cfg.ping_ms <= 0)
        h->cfg.ping_ms = 10000;
    if (h->cfg.timeout_ms <= 0)
        h->cfg.timeout_ms = 60000;
    ws_reader_init(&h->rd, h->cfg.max_message);
    buf_init(&h->scratch, 64u << 20);
    buf_init(&h->out, 64u << 20);
    buf_init(&h->acc, h->cfg.max_message + 8);
    h->last_in_ms = h->last_ping_ms = loop_now_ms();
    h->r = r;
    if (http_upgrade_begin(r, hdr, on_data, on_conn_close, h) != 0) {
        h->r = NULL;
        nas_hub_free(h);
        return NULL;
    }
    return h;
}

void nas_hub_free(nas_hub *h)
{
    if (h == NULL)
        return;
    if (h->r) {
        http_req *r = h->r;
        h->r = NULL;
        h->closed_cb = 1; /* the owner is freeing it: no callback */
        http_stream_end(r);
    }
    ws_reader_free(&h->rd);
    buf_free(&h->scratch);
    buf_free(&h->out);
    buf_free(&h->acc);
    free(h);
}

int nas_hub_dead(const nas_hub *h) { return h->dead; }
int nas_hub_open(const nas_hub *h) { return h->handshaken && !h->dead; }
void nas_hub_set_user(nas_hub *h, void *user) { h->user = user; }
void *nas_hub_user(const nas_hub *h) { return h->user; }

void nas_hub_get_stats(const nas_hub *h, nas_hub_stats *out) { *out = h->st; }

void nas_hub_tick(nas_hub *h, long long now_ms)
{
    if (h->dead)
        return;
    if (now_ms - h->last_in_ms > h->cfg.timeout_ms) {
        log_info("nas: hub client silent for %d ms; closing", h->cfg.timeout_ms);
        nas_hub_close(h, "Server timeout elapsed without receiving a message from the client.");
        return;
    }
    if (h->handshaken && now_ms - h->last_ping_ms >= h->cfg.ping_ms) {
        h->last_ping_ms = now_ms;
        sr_put_ping(&h->out);
        flush_ws(h, WS_BINARY);
    }
}

void nas_hub_close(nas_hub *h, const char *error)
{
    if (h->dead)
        return;
    if (h->handshaken) {
        sr_put_close(&h->out, error, 0);
        flush_ws(h, WS_BINARY);
    }
    if (!h->dead) {
        buf f;
        buf_init(&f, 256);
        ws_put_close(&f, 1000, NULL);
        if (h->r)
            (void)http_stream_write(h->r, f.p, f.len);
        buf_free(&f);
    }
    end_conn(h);
}

void nas_hub_complete_void(nas_hub *h, slice invocation_id)
{
    if (h->dead || invocation_id.n == 0)
        return;
    sr_put_completion_void(&h->out, invocation_id);
    h->st.msgs_out++;
    flush_ws(h, WS_BINARY);
}

void nas_hub_complete_error(nas_hub *h, slice invocation_id, const char *error)
{
    if (h->dead || invocation_id.n == 0)
        return;
    sr_put_completion_error(&h->out, invocation_id, error);
    h->st.msgs_out++;
    flush_ws(h, WS_BINARY);
}

buf *nas_hub_begin_result(nas_hub *h, slice invocation_id)
{
    sr_begin_completion(&h->scratch, invocation_id);
    h->discard = invocation_id.n == 0;
    return &h->scratch;
}

buf *nas_hub_begin_call(nas_hub *h, const char *target, uint32_t nargs)
{
    sr_begin_invocation(&h->scratch, target, nargs);
    h->discard = 0;
    return &h->scratch;
}

void nas_hub_send(nas_hub *h)
{
    if (h->dead || h->discard) {
        h->discard = 0;
        buf_reset(&h->scratch);
        return;
    }
    if (h->scratch.err) {
        log_error("nas: hub message too large; dropped");
        buf_reset(&h->scratch);
        return;
    }
    sr_end(&h->out, &h->scratch);
    buf_reset(&h->scratch);
    h->st.msgs_out++;
    flush_ws(h, WS_BINARY);
}
