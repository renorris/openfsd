/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "http/ws.h"

#include <string.h>

#include "crypto/crypto.h"

static const char WS_GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

/* Does a comma-separated header value contain tok (case-insensitive)? */
static int has_tok(slice v, const char *tok)
{
    size_t tn = strlen(tok), i = 0;
    while (i < v.n) {
        size_t s, e;
        while (i < v.n && (v.p[i] == ' ' || v.p[i] == '\t' || v.p[i] == ','))
            i++;
        s = i;
        while (i < v.n && v.p[i] != ',')
            i++;
        e = i;
        while (e > s && (v.p[e - 1] == ' ' || v.p[e - 1] == '\t'))
            e--;
        if (e - s == tn) {
            size_t k;
            for (k = 0; k < tn; k++) {
                char a = v.p[s + k], b = tok[k];
                if (a >= 'A' && a <= 'Z')
                    a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z')
                    b = (char)(b - 'A' + 'a');
                if (a != b)
                    break;
            }
            if (k == tn)
                return 1;
        }
    }
    return 0;
}

int ws_accept(slice key, char out[29])
{
    unsigned char raw[64], dig[20];
    char cat[128];
    if (key.n == 0 || key.n > 40 || base64_decode(key, raw, sizeof raw) != 16)
        return -1;
    memcpy(cat, key.p, key.n);
    memcpy(cat + key.n, WS_GUID, sizeof WS_GUID - 1);
    sha1(cat, key.n + sizeof WS_GUID - 1, dig);
    out[base64_encode(dig, sizeof dig, out, 0)] = '\0';
    return 0;
}

int ws_handshake(const http_req *r, char *hdr, size_t cap)
{
    char acc[29];
    buf b;
    if (!slice_eq_cstr(http_method(r), "GET") || !has_tok(http_header(r, "Upgrade"), "websocket") ||
        !has_tok(http_header(r, "Connection"), "upgrade") ||
        !slice_eq_cstr(http_header(r, "Sec-WebSocket-Version"), "13"))
        return -1;
    if (ws_accept(http_header(r, "Sec-WebSocket-Key"), acc) != 0)
        return -1;
    buf_init(&b, cap);
    buf_puts(&b, "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ");
    buf_puts(&b, acc);
    buf_puts(&b, "\r\n");
    if (b.err || b.len + 1 > cap) {
        buf_free(&b);
        return -1;
    }
    memcpy(hdr, b.p, b.len);
    hdr[b.len] = '\0';
    buf_free(&b);
    return 0;
}

void ws_reader_init(ws_reader *r, size_t max_message)
{
    memset(r, 0, sizeof *r);
    r->max_message = max_message;
    buf_init(&r->in, max_message + 16);
    buf_init(&r->msg, max_message);
}

void ws_reader_free(ws_reader *r)
{
    buf_free(&r->in);
    buf_free(&r->msg);
}

static int bad(ws_reader *r, unsigned code)
{
    r->err = (int)code;
    return -1;
}

int ws_read(ws_reader *r, const void *p, size_t n, ws_on_frame fn, void *ud)
{
    size_t off = 0;
    int rc = 0;
    if (r->err)
        return -1;
    buf_put(&r->in, p, n);
    if (r->in.err)
        return bad(r, 1009);
    for (;;) {
        const uint8_t *h = (const uint8_t *)r->in.p + off;
        size_t avail = r->in.len - off, hl = 2, i;
        uint64_t len;
        int fin, op;
        uint8_t mask[4];
        uint8_t *pl;
        if (avail < 2)
            break;
        fin = h[0] & 0x80;
        op = h[0] & 0x0f;
        if (h[0] & 0x70)
            return bad(r, 1002);
        if (!(h[1] & 0x80))
            return bad(r, 1002); /* client frames are masked */
        len = h[1] & 0x7fu;
        if (len == 126) {
            if (avail < 4)
                break;
            len = (uint64_t)h[2] << 8 | h[3];
            hl = 4;
        } else if (len == 127) {
            if (avail < 10)
                break;
            len = 0;
            for (i = 0; i < 8; i++)
                len = len << 8 | h[2 + i];
            hl = 10;
        }
        if (op >= 8 && (len > 125 || !fin))
            return bad(r, 1002);
        if (op != WS_CONT && op != WS_TEXT && op != WS_BINARY && op != WS_CLOSE && op != WS_PING && op != WS_PONG)
            return bad(r, 1002);
        if (len > r->max_message)
            return bad(r, 1009);
        if (avail < hl + 4 + len)
            break;
        memcpy(mask, h + hl, 4);
        pl = (uint8_t *)r->in.p + off + hl + 4;
        for (i = 0; i < len; i++)
            pl[i] ^= mask[i & 3];
        off += hl + 4 + (size_t)len;
        if (op >= 8) {
            if (fn(ud, op, pl, (size_t)len)) {
                rc = 1;
                break;
            }
            continue;
        }
        if (op == WS_CONT) {
            if (r->msg_op == 0)
                return bad(r, 1002);
        } else {
            if (r->msg_op != 0)
                return bad(r, 1002);
            r->msg_op = op;
            buf_reset(&r->msg);
        }
        if (fin && r->msg.len == 0) {
            /* the common case: one frame, no copy */
            int mop = r->msg_op;
            r->msg_op = 0;
            if (fn(ud, mop, pl, (size_t)len)) {
                rc = 1;
                break;
            }
            continue;
        }
        buf_put(&r->msg, pl, (size_t)len);
        if (r->msg.err)
            return bad(r, 1009);
        if (fin) {
            int mop = r->msg_op;
            r->msg_op = 0;
            if (fn(ud, mop, (const uint8_t *)r->msg.p, r->msg.len)) {
                rc = 1;
                break;
            }
            buf_reset(&r->msg);
        }
    }
    if (rc == 0)
        buf_consume(&r->in, off);
    return rc;
}

void ws_put(buf *b, int op, const void *p, size_t n)
{
    unsigned char h[10];
    size_t hl = 2, i;
    h[0] = (unsigned char)(0x80 | (op & 0x0f));
    if (n < 126) {
        h[1] = (unsigned char)n;
    } else if (n <= 0xffffu) {
        h[1] = 126;
        h[2] = (unsigned char)(n >> 8);
        h[3] = (unsigned char)n;
        hl = 4;
    } else {
        h[1] = 127;
        for (i = 0; i < 8; i++)
            h[2 + i] = (unsigned char)((uint64_t)n >> (8 * (7 - i)));
        hl = 10;
    }
    buf_put(b, h, hl);
    buf_put(b, p, n);
}

void ws_put_close(buf *b, unsigned code, const char *reason)
{
    unsigned char t[125];
    size_t rn = reason ? strlen(reason) : 0;
    if (rn > sizeof t - 2)
        rn = sizeof t - 2;
    t[0] = (unsigned char)(code >> 8);
    t[1] = (unsigned char)code;
    if (rn)
        memcpy(t + 2, reason, rn);
    ws_put(b, WS_CLOSE, t, 2 + rn);
}
