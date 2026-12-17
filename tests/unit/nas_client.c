/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "nas_client.h"

#include <stdio.h>
#include <string.h>

#include "core/json.h"
#include "net/loop.h"
#include "nas/signalr.h"

static void send_all(nc *c, sock_t s, const void *p, size_t n)
{
    const char *q = p;
    int spins = 0;
    while (n > 0 && spins < 4000) {
        long w = sock_send(s, q, n);
        if (w > 0) {
            q += w;
            n -= (size_t)w;
        } else {
            c->pump(c->pump_ud, 2);
            spins++;
        }
    }
}

int nc_http(nc *c, const char *method, const char *path, const char *headers, const char *body, buf *out)
{
    sock_t s = sock_connect_loopback(c->port);
    buf req;
    char tmp[16384];
    long long end;
    size_t blen = body ? strlen(body) : 0;
    if (s == SOCK_INVALID)
        return -1;
    sock_set_nonblocking(s);
    buf_init(&req, 1 << 20);
    buf_puts(&req, method);
    buf_putc(&req, ' ');
    buf_puts(&req, path);
    buf_puts(&req, " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n");
    if (headers)
        buf_puts(&req, headers);
    buf_puts(&req, "Content-Length: ");
    buf_put_u64(&req, blen);
    buf_puts(&req, "\r\n\r\n");
    if (body)
        buf_puts(&req, body);
    send_all(c, s, req.p, req.len);
    buf_free(&req);
    end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        long r = sock_recv(s, tmp, sizeof tmp);
        if (r > 0) {
            buf_put(out, tmp, (size_t)r);
            continue;
        }
        if (r == 0 || r == -2)
            break;
        c->pump(c->pump_ud, 5);
    }
    sock_close(s);
    return out->len > 0 ? 0 : -1;
}

/* Masked client frame. */
static void ws_send(nc *c, int op, const void *p, size_t n)
{
    static const unsigned char m[4] = {0x11, 0x22, 0x33, 0x44};
    buf f;
    unsigned char h[14];
    size_t hl = 2, i;
    h[0] = (unsigned char)(0x80 | op);
    if (n < 126) {
        h[1] = (unsigned char)(0x80 | n);
    } else if (n <= 0xffff) {
        h[1] = 0x80 | 126;
        h[2] = (unsigned char)(n >> 8);
        h[3] = (unsigned char)n;
        hl = 4;
    } else {
        h[1] = 0x80 | 127;
        for (i = 0; i < 8; i++)
            h[2 + i] = (unsigned char)((uint64_t)n >> (8 * (7 - i)));
        hl = 10;
    }
    memcpy(h + hl, m, 4);
    buf_init(&f, n + 32);
    buf_put(&f, h, hl + 4);
    for (i = 0; i < n; i++) {
        char ch = (char)(((const unsigned char *)p)[i] ^ m[i & 3]);
        buf_putc(&f, ch);
    }
    send_all(c, c->s, f.p, f.len);
    buf_free(&f);
}

/* Room for one more call: when full, the calls already taken go, then
 * the oldest. (Pointers nc_wait returned before stay valid until then.) */
static void make_room(nc *c)
{
    size_t i, k = 0;
    if (c->ncalls < NC_MAX_CALLS)
        return;
    for (i = 0; i < c->ncalls; i++) {
        if (c->calls[i].taken) {
            buf_free(&c->calls[i].args);
            continue;
        }
        c->calls[k++] = c->calls[i];
    }
    if (k == NC_MAX_CALLS) {
        buf_free(&c->calls[0].args);
        memmove(&c->calls[0], &c->calls[1], (NC_MAX_CALLS - 1u) * sizeof c->calls[0]);
        k--;
    }
    c->ncalls = k;
}

static void on_sr(nc *c, slice pl)
{
    sr_msg m;
    if (sr_parse(pl, &m) != 0)
        return;
    if (m.type == SR_INVOCATION)
        make_room(c);
    if (m.type == SR_INVOCATION && c->ncalls < NC_MAX_CALLS) {
        nc_call *k = &c->calls[c->ncalls++];
        size_t tn = m.target.n < sizeof k->target - 1 ? m.target.n : sizeof k->target - 1;
        memcpy(k->target, m.target.p, tn);
        k->target[tn] = '\0';
        buf_init(&k->args, 64u << 20);
        buf_put(&k->args, m.args.p, m.args.n);
        k->taken = 0;
    } else if (m.type == SR_COMPLETION) {
        mp_reader r;
        uint32_t n;
        int64_t kind;
        slice id, err;
        uint64_t idv = 0;
        mp_reader_init(&r, pl.p, pl.n);
        mp_read_array(&r, &n);
        mp_skip(&r);
        mp_skip(&r);
        mp_read_str(&r, &id);
        mp_read_int(&r, 1, 3, &kind);
        if (slice_to_u64(id, 10, &idv) != 0)
            idv = 0;
        c->done_id = (unsigned)idv;
        c->done_kind = (int)kind;
        buf_reset(&c->done_value);
        c->done_error[0] = '\0';
        if (kind == 3) {
            size_t a = r.off;
            mp_skip(&r);
            buf_put(&c->done_value, pl.p + a, r.off - a);
        } else if (kind == 1 && mp_read_str(&r, &err) == 0) {
            size_t k = err.n < sizeof c->done_error - 1 ? err.n : sizeof c->done_error - 1;
            memcpy(c->done_error, err.p, k);
            c->done_error[k] = '\0';
        }
    } else if (m.type == SR_CLOSE) {
        c->closed = 1;
    }
}

/* Parse server frames (unmasked) out of c->in. */
static void parse_in(nc *c)
{
    size_t off = 0;
    if (c->in.p == NULL)
        return;
    for (;;) {
        const unsigned char *h = (const unsigned char *)c->in.p + off;
        size_t avail = c->in.len - off, hl = 2;
        uint64_t len;
        int op;
        if (avail < 2)
            break;
        op = h[0] & 0x0f;
        len = h[1] & 0x7f;
        if (len == 126) {
            if (avail < 4)
                break;
            len = (uint64_t)h[2] << 8 | h[3];
            hl = 4;
        } else if (len == 127) {
            unsigned i;
            if (avail < 10)
                break;
            len = 0;
            for (i = 0; i < 8; i++)
                len = len << 8 | h[2 + i];
            hl = 10;
        }
        if (avail < hl + len)
            break;
        if (op == 8) {
            c->closed = 1;
        } else if (op == 1 || op == 2) {
            const char *p = c->in.p + off + hl;
            size_t n = (size_t)len, k = 0;
            if (!c->handshaken) {
                const char *rs = memchr(p, 0x1e, n);
                if (rs) {
                    c->handshaken = (rs - p == 2 && p[0] == '{' && p[1] == '}') ? 1 : -1;
                    k = (size_t)(rs - p) + 1;
                }
            }
            buf_put(&c->msg, p + k, n - k);
            for (;;) {
                slice pl;
                long t = sr_frame_next((const uint8_t *)c->msg.p, c->msg.len, 64u << 20, &pl);
                if (t <= 0)
                    break;
                on_sr(c, pl);
                buf_consume(&c->msg, (size_t)t);
            }
        }
        off += hl + (size_t)len;
    }
    buf_consume(&c->in, off);
}

static void read_some(nc *c)
{
    char tmp[65536];
    for (;;) {
        long r = sock_recv(c->s, tmp, sizeof tmp);
        if (r > 0) {
            buf_put(&c->in, tmp, (size_t)r);
            continue;
        }
        if (r == 0 || r == -2)
            c->closed = 1;
        break;
    }
    parse_in(c);
}

void nc_read(nc *c)
{
    if (c->s != SOCK_INVALID && !c->closed)
        read_some(c);
}

void nc_spin(nc *c, int ms)
{
    long long end = loop_now_ms() + ms;
    do {
        c->pump(c->pump_ud, 2);
        if (c->s != SOCK_INVALID)
            read_some(c);
    } while (loop_now_ms() < end);
}

int nc_connect(nc *c, const char *path, const char *token)
{
    buf resp, req;
    char hdr[512], tmp[8192];
    const char *body;
    json_tok t[64];
    int k, ci;
    long long end;
    size_t got = 0;
    c->s = SOCK_INVALID;
    buf_init(&c->in, 64u << 20);
    buf_init(&c->msg, 64u << 20);
    buf_init(&c->done_value, 64u << 20);
    c->handshaken = 0;
    c->closed = 0;
    c->ncalls = 0;
    c->next_id = 1;
    hdr[0] = '\0';
    if (token)
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\n", token);
    buf_init(&resp, 1 << 20);
    snprintf(tmp, sizeof tmp, "%s/negotiate?negotiateVersion=1", path);
    if (nc_http(c, "POST", tmp, hdr, "", &resp) != 0 || strncmp(resp.p, "HTTP/1.1 200", 12) != 0) {
        buf_free(&resp);
        return -1;
    }
    buf_putc(&resp, '\0');
    body = strstr(resp.p, "\r\n\r\n");
    k = body ? json_parse(slice_cstr(body + 4), t, 64) : -1;
    ci = k > 0 ? json_get(t, 0, "connectionId") : -1;
    if (ci < 0 || json_string(&t[ci], c->conn_id, sizeof c->conn_id) != 0) {
        buf_free(&resp);
        return -1;
    }
    buf_free(&resp);
    c->s = sock_connect_loopback(c->port);
    if (c->s == SOCK_INVALID)
        return -1;
    sock_set_nonblocking(c->s);
    buf_init(&req, 8192);
    buf_puts(&req, "GET ");
    buf_puts(&req, path);
    buf_puts(&req, "?id=");
    buf_puts(&req, c->conn_id);
    buf_puts(&req, " HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n");
    buf_puts(&req, hdr);
    buf_puts(&req, "\r\n");
    send_all(c, c->s, req.p, req.len);
    buf_free(&req);
    /* the 101 head */
    end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        long r = sock_recv(c->s, tmp + got, 1); /* byte by byte: stop at the head's end */
        if (r == 1) {
            got++;
            if (got >= 4 && memcmp(tmp + got - 4, "\r\n\r\n", 4) == 0)
                break;
            if (got >= sizeof tmp - 1)
                return -1;
            continue;
        }
        if (r == 0 || r == -2)
            return -1;
        c->pump(c->pump_ud, 2);
    }
    if (got < 12 || memcmp(tmp, "HTTP/1.1 101", 12) != 0)
        return -1;
    {
        static const char hs[] = "{\"protocol\":\"messagepack\",\"version\":2}\x1e";
        ws_send(c, 2, hs, sizeof hs - 1);
    }
    end = loop_now_ms() + 5000;
    while (c->handshaken == 0 && !c->closed && loop_now_ms() < end)
        nc_spin(c, 5);
    return c->handshaken == 1 ? 0 : -1;
}

void nc_close(nc *c)
{
    size_t i;
    if (c->s != SOCK_INVALID) {
        sock_close(c->s);
        c->s = SOCK_INVALID;
    }
    for (i = 0; i < c->ncalls; i++)
        buf_free(&c->calls[i].args);
    c->ncalls = 0;
    buf_free(&c->in);
    buf_free(&c->msg);
    buf_free(&c->done_value);
}

int nc_invoke(nc *c, const char *target, const buf *args, uint32_t nargs, int ms)
{
    buf s, f;
    char id[16];
    unsigned my = c->next_id++;
    long long end;
    snprintf(id, sizeof id, "%u", my);
    buf_init(&s, 64u << 20);
    buf_init(&f, 64u << 20);
    mp_array(&s, 6);
    mp_int(&s, SR_INVOCATION);
    mp_map(&s, 0);
    mp_str(&s, id);
    mp_str(&s, target);
    mp_array(&s, nargs);
    if (args)
        buf_put(&s, args->p, args->len);
    mp_array(&s, 0);
    sr_end(&f, &s);
    c->done_id = 0;
    if (c->split && f.len > 1) {
        ws_send(c, 2, f.p, f.len / 2);
        c->pump(c->pump_ud, 2);
        ws_send(c, 2, f.p + f.len / 2, f.len - f.len / 2);
    } else {
        ws_send(c, 2, f.p, f.len);
    }
    buf_free(&s);
    buf_free(&f);
    end = loop_now_ms() + ms;
    while (c->done_id != my && !c->closed && loop_now_ms() < end)
        nc_spin(c, 2);
    return c->done_id == my ? c->done_kind : -1;
}

nc_call *nc_wait(nc *c, const char *target, int ms)
{
    long long end = loop_now_ms() + ms;
    for (;;) {
        size_t i;
        for (i = 0; i < c->ncalls; i++)
            if (!c->calls[i].taken && strcmp(c->calls[i].target, target) == 0) {
                c->calls[i].taken = 1;
                return &c->calls[i];
            }
        if (c->closed || loop_now_ms() >= end)
            return NULL;
        nc_spin(c, 2);
    }
}

size_t nc_count(const nc *c, const char *target)
{
    size_t i, n = 0;
    for (i = 0; i < c->ncalls; i++)
        if (strcmp(c->calls[i].target, target) == 0)
            n++;
    return n;
}

void nc_clear(nc *c)
{
    size_t i;
    for (i = 0; i < c->ncalls; i++)
        buf_free(&c->calls[i].args);
    c->ncalls = 0;
}
