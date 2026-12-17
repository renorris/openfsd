/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* MessagePack (core/msgpack), WebSocket framing (http/ws) and SHA-1. */
#include <stdlib.h>
#include <string.h>

#include "core/msgpack.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "http/ws.h"
#include "nas/signalr.h"
#include "suites.h"

static void hex(const unsigned char *p, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i] = d[p[i] >> 4];
        out[2 * i + 1] = d[p[i] & 15];
    }
    out[2 * n] = '\0';
}

static void test_sha1(void)
{
    unsigned char d[20];
    char h[41];
    char *big;
    T_CASE("sha1");
    sha1("", 0, d);
    hex(d, 20, h);
    T_EQ_STR(h, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    sha1("abc", 3, d);
    hex(d, 20, h);
    T_EQ_STR(h, "a9993e364706816aba3e25717850c26c9cd0d89d");
    sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    hex(d, 20, h);
    T_EQ_STR(h, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    big = malloc(1000000);
    memset(big, 'a', 1000000);
    sha1(big, 1000000, d);
    free(big);
    hex(d, 20, h);
    T_EQ_STR(h, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

static void test_ws_accept(void)
{
    char acc[29];
    T_CASE("ws accept");
    /* RFC 6455 section 1.3 */
    T_EQ_INT(ws_accept(slice_cstr("dGhlIHNhbXBsZSBub25jZQ=="), acc), 0);
    T_EQ_STR(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    T_EQ_INT(ws_accept(slice_cstr("c2hvcnQ="), acc), -1);
}

typedef struct {
    int ops[8];
    char data[8][64];
    size_t lens[8];
    int n;
    int stop_at;
} frames;

static int on_frame(void *ud, int op, const uint8_t *p, size_t n)
{
    frames *f = ud;
    if (f->n < 8) {
        f->ops[f->n] = op;
        f->lens[f->n] = n;
        memcpy(f->data[f->n], p, n < 64 ? n : 64);
        f->n++;
    }
    return f->stop_at && f->n == f->stop_at;
}

/* A masked client frame. */
static size_t client_frame(unsigned char *out, int fin, int op, const char *p, size_t n)
{
    static const unsigned char m[4] = {0x37, 0xfa, 0x21, 0x3d};
    size_t hl = 2, i;
    out[0] = (unsigned char)((fin ? 0x80 : 0) | op);
    if (n < 126) {
        out[1] = (unsigned char)(0x80 | n);
    } else {
        out[1] = 0x80 | 126;
        out[2] = (unsigned char)(n >> 8);
        out[3] = (unsigned char)n;
        hl = 4;
    }
    memcpy(out + hl, m, 4);
    for (i = 0; i < n; i++)
        out[hl + 4 + i] = (unsigned char)(p[i] ^ m[i & 3]);
    return hl + 4 + n;
}

static void test_ws_frames(void)
{
    ws_reader r;
    frames f;
    unsigned char w[512];
    size_t n = 0, i;
    char big[300];
    buf b;
    T_CASE("ws frames");
    memset(&f, 0, sizeof f);
    ws_reader_init(&r, 1024);
    n += client_frame(w + n, 1, WS_TEXT, "Hello", 5);
    n += client_frame(w + n, 0, WS_BINARY, "ab", 2);
    n += client_frame(w + n, 1, WS_PING, "p", 1);    /* control frame between fragments */
    n += client_frame(w + n, 1, WS_CONT, "cd", 2);
    memset(big, 'x', sizeof big);
    n += client_frame(w + n, 1, WS_BINARY, big, sizeof big);
    /* byte by byte */
    for (i = 0; i < n; i++)
        T_EQ_INT(ws_read(&r, w + i, 1, on_frame, &f), 0);
    T_EQ_INT(f.n, 4);
    T_EQ_INT(f.ops[0], WS_TEXT);
    T_EQ_MEM(f.data[0], f.lens[0], "Hello");
    T_EQ_INT(f.ops[1], WS_PING);
    T_EQ_INT(f.ops[2], WS_BINARY);
    T_EQ_MEM(f.data[2], f.lens[2], "abcd");
    T_EQ_INT(f.lens[3], 300);
    ws_reader_free(&r);

    /* unmasked frames and too-big messages are errors */
    ws_reader_init(&r, 16);
    w[0] = 0x81;
    w[1] = 0x01;
    w[2] = 'a';
    T_EQ_INT(ws_read(&r, w, 3, on_frame, &f), -1);
    T_EQ_INT(r.err, 1002);
    ws_reader_free(&r);
    ws_reader_init(&r, 16);
    n = client_frame(w, 1, WS_BINARY, big, 40);
    T_EQ_INT(ws_read(&r, w, n, on_frame, &f), -1);
    T_EQ_INT(r.err, 1009);
    ws_reader_free(&r);

    /* server frames */
    buf_init(&b, 4096);
    ws_put(&b, WS_BINARY, "hi", 2);
    T_EQ_INT(b.len, 4);
    T_EQ_INT((unsigned char)b.p[0], 0x82);
    T_EQ_INT((unsigned char)b.p[1], 2);
    buf_reset(&b);
    ws_put(&b, WS_BINARY, big, 300);
    T_EQ_INT(b.len, 304);
    T_EQ_INT((unsigned char)b.p[1], 126);
    buf_reset(&b);
    ws_put_close(&b, 1000, "bye");
    T_EQ_INT(b.len, 7);
    T_EQ_INT((unsigned char)b.p[2], 0x03);
    T_EQ_INT((unsigned char)b.p[3], 0xe8);
    buf_free(&b);
}

static void test_msgpack_write(void)
{
    buf b;
    char h[256];
    T_CASE("msgpack write");
    buf_init(&b, 4096);
    mp_int(&b, 0);
    mp_int(&b, 127);
    mp_int(&b, 128);
    mp_int(&b, -1);
    mp_int(&b, -32);
    mp_int(&b, -33);
    mp_int(&b, 65536);
    mp_int(&b, -40000);
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "007fcc80ffe0d0dfce00010000d2ffff63c0");
    buf_reset(&b);
    mp_array(&b, 3);
    mp_str(&b, "Hi");
    mp_nil(&b);
    mp_bool(&b, 1);
    mp_map(&b, 1);
    mp_str(&b, "a");
    mp_f64(&b, 1.5);
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "93a24869c0c381a161cb3ff8000000000000");
    buf_reset(&b);
    mp_timestamp(&b, 1700000000, 0);
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "d6ff6553f100");
    buf_reset(&b);
    {
        char s[40];
        memset(s, 'q', sizeof s);
        mp_str_n(&b, s, sizeof s);
        T_EQ_INT((unsigned char)b.p[0], 0xd9);
        T_EQ_INT((unsigned char)b.p[1], 40);
    }
    buf_free(&b);
}

static void test_msgpack_read(void)
{
    buf b;
    mp_reader r;
    uint32_t n;
    int64_t v;
    uint64_t u;
    double d;
    slice s;
    int bo;
    char cs[8];
    T_CASE("msgpack read");
    buf_init(&b, 4096);
    mp_array(&b, 7);
    mp_int(&b, -40000);
    mp_uint(&b, 18446744073709551615ull);
    mp_str(&b, "hey");
    mp_bool(&b, 0);
    mp_f32(&b, 2.5f);
    mp_map(&b, 1);
    mp_str(&b, "k");
    mp_array(&b, 2);
    mp_int(&b, 1);
    mp_nil(&b);
    mp_int(&b, 5);
    mp_reader_init(&r, b.p, b.len);
    T_EQ_INT(mp_read_array(&r, &n), 0);
    T_EQ_INT(n, 7);
    T_EQ_INT(mp_read_i64(&r, &v), 0);
    T_EQ_INT(v, -40000);
    T_EQ_INT(mp_read_u64(&r, &u), 0);
    T_ASSERT(u == 18446744073709551615ull);
    T_EQ_INT(mp_read_str(&r, &s), 0);
    T_EQ_SLICE(s, "hey");
    T_EQ_INT(mp_read_bool(&r, &bo), 0);
    T_EQ_INT(bo, 0);
    T_EQ_INT(mp_read_f64(&r, &d), 0);
    T_ASSERT(d == 2.5);
    T_EQ_INT(mp_skip(&r), 0);
    T_EQ_INT(mp_read_f64(&r, &d), 0); /* integers read as doubles */
    T_ASSERT(d == 5.0);
    T_ASSERT(mp_at_end(&r));
    T_EQ_INT(r.err, 0);

    /* errors are sticky; truncation is caught */
    mp_reader_init(&r, b.p, 3);
    T_EQ_INT(mp_read_array(&r, &n), 0);
    T_EQ_INT(mp_read_i64(&r, &v), -1);
    T_EQ_INT(mp_read_array(&r, &n), -1);
    T_ASSERT(r.err);

    /* an array count beyond the input is refused */
    {
        const unsigned char evil[] = {0xdd, 0xff, 0xff, 0xff, 0xff, 0x00};
        mp_reader_init(&r, evil, sizeof evil);
        T_EQ_INT(mp_read_array(&r, &n), -1);
    }
    /* deep nesting is refused by skip */
    {
        unsigned char deep[100];
        memset(deep, 0x91, sizeof deep);
        mp_reader_init(&r, deep, sizeof deep);
        T_EQ_INT(mp_skip(&r), -1);
    }
    /* cstr: nil is "", too long is an error */
    buf_reset(&b);
    mp_nil(&b);
    mp_str(&b, "toolongstring");
    mp_reader_init(&r, b.p, b.len);
    T_EQ_INT(mp_read_cstr(&r, cs, sizeof cs), 0);
    T_EQ_STR(cs, "");
    T_EQ_INT(mp_read_cstr(&r, cs, sizeof cs), -1);
    buf_free(&b);
}

static void test_signalr(void)
{
    static const char hs[] = "{\"protocol\":\"messagepack\",\"version\":1}\x1e";
    buf b, s;
    sr_msg m;
    slice pl;
    long k;
    char h[256];
    T_CASE("signalr handshake");
    T_EQ_INT(sr_handshake_parse((const uint8_t *)hs, sizeof hs - 1), (long)(sizeof hs - 1));
    T_EQ_INT(sr_handshake_parse((const uint8_t *)hs, 10), 0);
    T_EQ_INT(sr_handshake_parse((const uint8_t *)"{\"protocol\":\"json\",\"version\":1}\x1e", 32), -1);

    T_CASE("signalr invocation from the client");
    buf_init(&b, 4096);
    buf_init(&s, 4096);
    /* [1, {}, "7", "Subscribe", [[22, "DUB", nil, nil]], []] */
    mp_array(&s, 6);
    mp_int(&s, SR_INVOCATION);
    mp_map(&s, 0);
    mp_str(&s, "7");
    mp_str(&s, "Subscribe");
    mp_array(&s, 1);
    mp_array(&s, 4);
    mp_int(&s, 22);
    mp_str(&s, "DUB");
    mp_nil(&s);
    mp_nil(&s);
    mp_array(&s, 0);
    sr_end(&b, &s);
    sr_put_ping(&b); /* two messages in one buffer */
    k = sr_frame_next((const uint8_t *)b.p, b.len, 1 << 20, &pl);
    T_ASSERT(k > 0);
    T_EQ_INT(sr_parse(pl, &m), 0);
    T_EQ_INT(m.type, SR_INVOCATION);
    T_EQ_INT(m.has_id, 1);
    T_EQ_SLICE(m.invocation_id, "7");
    T_EQ_SLICE(m.target, "Subscribe");
    T_EQ_INT(m.nargs, 1);
    T_EQ_INT((unsigned char)m.args.p[0], 0x91);
    T_EQ_INT(sr_frame_next((const uint8_t *)b.p + k, b.len - (size_t)k, 1 << 20, &pl), 3);
    T_EQ_INT(sr_parse(pl, &m), 0);
    T_EQ_INT(m.type, SR_PING);
    /* incomplete and oversized frames */
    T_EQ_INT(sr_frame_next((const uint8_t *)b.p, 3, 1 << 20, &pl), 0);
    T_EQ_INT(sr_frame_next((const uint8_t *)b.p, b.len, 4, &pl), -1);

    T_CASE("signalr messages from the server");
    buf_reset(&b);
    sr_put_completion_void(&b, slice_cstr("7"));
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "06940380a13702");
    buf_reset(&b);
    sr_begin_completion(&s, slice_cstr("8"));
    mp_bool(&s, 1);
    sr_end(&b, &s);
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "07950380a13803c3");
    buf_reset(&b);
    sr_begin_invocation(&s, "Hi", 1);
    mp_int(&s, 5);
    sr_end(&b, &s);
    hex((const unsigned char *)b.p, b.len, h);
    T_EQ_STR(h, "09950180c0a2486991" "05");
    buf_free(&b);
    buf_free(&s);
}

void suite_codec(void)
{
    test_signalr();
    test_sha1();
    test_ws_accept();
    test_ws_frames();
    test_msgpack_write();
    test_msgpack_read();
}
