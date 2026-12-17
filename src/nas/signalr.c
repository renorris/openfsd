/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "nas/signalr.h"

#include <string.h>

#include "core/json.h"

long sr_handshake_parse(const uint8_t *p, size_t n)
{
    const uint8_t *rs = memchr(p, SR_RS, n);
    json_tok t[16];
    int k, pi, vi;
    char proto[32];
    int64_t ver;
    if (rs == NULL)
        return n > 4096 ? -1 : 0;
    k = json_parse(slice_make((const char *)p, (size_t)(rs - p)), t, 16);
    if (k < 1 || t[0].kind != JSON_OBJECT)
        return -1;
    pi = json_get(t, 0, "protocol");
    vi = json_get(t, 0, "version");
    if (pi < 0 || vi < 0 || json_string(&t[pi], proto, sizeof proto) != 0 || strcmp(proto, "messagepack") != 0 ||
        json_int(&t[vi], 0, 1000, &ver) != 0 || ver < 1 || ver > 2)
        return -1;
    return (long)(rs - p) + 1;
}

void sr_put_handshake_ok(buf *b)
{
    buf_puts(b, "{}");
    buf_putc(b, (char)SR_RS);
}

void sr_put_handshake_error(buf *b, const char *msg)
{
    buf_puts(b, "{\"error\":");
    json_put_string(b, msg);
    buf_putc(b, '}');
    buf_putc(b, (char)SR_RS);
}

long sr_frame_next(const uint8_t *p, size_t n, size_t max, slice *payload)
{
    uint64_t len = 0;
    size_t i;
    for (i = 0; i < 5; i++) {
        if (i >= n)
            return 0;
        len |= (uint64_t)(p[i] & 0x7fu) << (7 * i);
        if (!(p[i] & 0x80u))
            break;
    }
    if (i == 5 || len > max)
        return -1;
    i++;
    if (n - i < len)
        return 0;
    *payload = slice_make((const char *)p + i, (size_t)len);
    return (long)(i + len);
}

static void put_varint(buf *b, size_t v)
{
    char t[5];
    size_t k = 0;
    do {
        t[k] = (char)(v & 0x7fu);
        v >>= 7;
        if (v)
            t[k] = (char)(t[k] | 0x80);
        k++;
    } while (v && k < 5);
    buf_put(b, t, k);
}

int sr_parse(slice payload, sr_msg *m)
{
    mp_reader r;
    uint32_t n, nh, i;
    int64_t type;
    memset(m, 0, sizeof *m);
    mp_reader_init(&r, payload.p, payload.n);
    if (mp_read_array(&r, &n) != 0 || n < 1 || mp_read_int(&r, 0, 127, &type) != 0)
        return -1;
    m->type = (int)type;
    switch (m->type) {
    case SR_INVOCATION:
    case SR_STREAM_INVOCATION: {
        size_t a0;
        if (n < 5 || mp_read_map(&r, &nh) != 0)
            return -1;
        for (i = 0; i < nh; i++)
            if (mp_skip(&r) || mp_skip(&r))
                return -1;
        if (mp_read_nil_opt(&r) == 0) {
            if (mp_read_str(&r, &m->invocation_id) != 0)
                return -1;
            m->has_id = 1;
        }
        if (mp_read_str(&r, &m->target) != 0)
            return -1;
        a0 = r.off;
        if (mp_read_array(&r, &m->nargs) != 0)
            return -1;
        for (i = 0; i < m->nargs; i++)
            if (mp_skip(&r) != 0)
                return -1;
        m->args = slice_make(payload.p + a0, r.off - a0);
        return r.err ? -1 : 0;
    }
    case SR_COMPLETION:
    case SR_STREAM_ITEM:
    case SR_CANCEL_INVOCATION:
        if (n < 3 || mp_read_map(&r, &nh) != 0)
            return -1;
        for (i = 0; i < nh; i++)
            if (mp_skip(&r) || mp_skip(&r))
                return -1;
        if (mp_read_nil_opt(&r) == 0) {
            if (mp_read_str(&r, &m->invocation_id) != 0)
                return -1;
            m->has_id = 1;
        }
        return r.err ? -1 : 0;
    case SR_CLOSE:
        if (n >= 2 && mp_read_nil_opt(&r) == 0 && mp_read_str(&r, &m->error) != 0)
            return -1;
        return r.err ? -1 : 0;
    default:
        return 0;
    }
}

void sr_end(buf *out, const buf *scratch)
{
    if (scratch->err) {
        out->err = 1;
        return;
    }
    put_varint(out, scratch->len);
    buf_put(out, scratch->p, scratch->len);
}

static void frame_small(buf *out, const unsigned char *p, size_t n)
{
    put_varint(out, n);
    buf_put(out, p, n);
}

void sr_put_ping(buf *out)
{
    static const unsigned char ping[] = {0x91, SR_PING};
    frame_small(out, ping, sizeof ping);
}

void sr_put_close(buf *out, const char *error, int allow_reconnect)
{
    buf s;
    buf_init(&s, 1024);
    mp_array(&s, 3);
    mp_int(&s, SR_CLOSE);
    mp_str(&s, error);
    mp_bool(&s, allow_reconnect);
    sr_end(out, &s);
    buf_free(&s);
}

static void completion_head(buf *s, slice id, int kind)
{
    mp_array(s, kind == 2 ? 4u : 5u);
    mp_int(s, SR_COMPLETION);
    mp_map(s, 0);
    mp_str_n(s, id.p, id.n);
    mp_int(s, kind);
}

void sr_put_completion_void(buf *out, slice invocation_id)
{
    buf s;
    buf_init(&s, 1024);
    completion_head(&s, invocation_id, 2);
    sr_end(out, &s);
    buf_free(&s);
}

void sr_put_completion_error(buf *out, slice invocation_id, const char *error)
{
    buf s;
    buf_init(&s, 4096);
    completion_head(&s, invocation_id, 1);
    mp_str(&s, error ? error : "");
    sr_end(out, &s);
    buf_free(&s);
}

void sr_begin_completion(buf *scratch, slice invocation_id)
{
    buf_reset(scratch);
    completion_head(scratch, invocation_id, 3);
}

void sr_begin_invocation(buf *scratch, const char *target, uint32_t nargs)
{
    /* Five elements: without the stream ids, which readers take as none. */
    buf_reset(scratch);
    mp_array(scratch, 5);
    mp_int(scratch, SR_INVOCATION);
    mp_map(scratch, 0);
    mp_nil(scratch);
    mp_str(scratch, target);
    mp_array(scratch, nargs);
}
