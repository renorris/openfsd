/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 transport codec: golden fixtures (tests/fixtures/v2/transport.tsv),
 * round trips, packet numbers and malformed input. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "transport/internal.h"
#include "v2/packet.h"

#define FIXTURES "tests/fixtures/v2/transport.tsv"

typedef struct {
    char name[64];
    uint8_t b[1300];
    size_t n;
} fixture;

static fixture g_fx[64];
static size_t g_nfx;

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static void load_fixtures(void)
{
    FILE *fp = fopen(FIXTURES, "rb");
    char line[4096];
    g_nfx = 0;
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    while (fgets(line, sizeof line, fp) != NULL && g_nfx < 64) {
        char *tab = strchr(line, '\t'), *hex;
        fixture *f = &g_fx[g_nfx];
        size_t i;
        if (line[0] == '#' || tab == NULL)
            continue;
        *tab = '\0';
        {
            size_t nl = strlen(line);
            if (nl >= sizeof f->name)
                nl = sizeof f->name - 1;
            memcpy(f->name, line, nl);
            f->name[nl] = '\0';
        }
        hex = tab + 1;
        f->n = 0;
        for (i = 0; hexval(hex[i]) >= 0 && hexval(hex[i + 1]) >= 0 && f->n < sizeof f->b; i += 2)
            f->b[f->n++] = (uint8_t)(hexval(hex[i]) * 16 + hexval(hex[i + 1]));
        g_nfx++;
    }
    fclose(fp);
}

static const fixture *fx(const char *name)
{
    size_t i;
    for (i = 0; i < g_nfx; i++)
        if (strcmp(g_fx[i].name, name) == 0)
            return &g_fx[i];
    t_fail(__FILE__, __LINE__, "fixture %s missing", name);
    return NULL;
}

static void expect(const char *name, const uint8_t *got, size_t n)
{
    const fixture *f = fx(name);
    t_checks++;
    if (f == NULL)
        return;
    if (f->n != n || memcmp(f->b, got, n) != 0)
        t_fail(__FILE__, __LINE__, "%s: encoder output differs from fixture (%lu vs %lu bytes)", name, (unsigned long)n, (unsigned long)f->n);
}

static void test_varints(void)
{
    static const uint64_t vals[] = {0, 37, 63, 64, 15293, 16383, 16384, 494878333, 1073741823, 1073741824,
                                    151288809941952652ull, 4611686018427387903ull};
    size_t i;
    T_CASE("v2 varints match fixtures and round-trip");
    for (i = 0; i < sizeof vals / sizeof vals[0]; i++) {
        uint8_t b[8];
        v2_writer w;
        v2_reader r;
        uint64_t back;
        char name[64];
        v2_writer_init(&w, b, sizeof b);
        v2_put_varint(&w, vals[i]);
        snprintf(name, sizeof name, "varint-%llu", (unsigned long long)vals[i]);
        T_EQ_INT(w.err, 0);
        expect(name, b, w.len);
        T_EQ_INT(v2_varint_len(vals[i]), w.len);
        v2_reader_init(&r, b, w.len);
        T_EQ_INT(v2_get_varint(&r, &back), 0);
        T_ASSERT(back == vals[i]);
        v2_reader_init(&r, b, w.len - 1); /* truncated */
        T_EQ_INT(v2_get_varint(&r, &back), -1);
    }
    {
        uint8_t b[8];
        v2_writer w;
        v2_writer_init(&w, b, sizeof b);
        v2_put_varint(&w, V2_VARINT_MAX + 1u);
        T_EQ_INT(w.err, 1);
        v2_writer_init(&w, b, 1);
        v2_put_varint(&w, 64);
        T_EQ_INT(w.err, 1);
    }
}

static void test_headers(void)
{
    uint8_t out[1300], tok[21], msg[105], m2[56];
    uint32_t vers[2] = {1, 0x0a0a0a0a};
    size_t n, i;
    v2_header h;
    T_CASE("v2 long and short headers match fixtures and parse back");
    for (i = 0; i < 21; i++)
        tok[i] = (uint8_t)(0xa0 + i);
    memset(msg, 0xcc, sizeof msg);
    memset(m2, 0xbb, sizeof m2);

    n = v2_write_retry(out, sizeof out, V2_VERSION, 0x0102030405060708ull, 0, tok, sizeof tok);
    expect("retry", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_RETRY);
    T_ASSERT(h.dcid == 0x0102030405060708ull);
    T_EQ_INT(h.token_len, 21);
    T_ASSERT(memcmp(h.token, tok, 21) == 0);

    n = v2_write_version(out, sizeof out, 0x1111111111111111ull, 0x2222222222222222ull, vers, 2);
    expect("version", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_VERSION);
    T_EQ_INT(h.nversions, 2);
    T_EQ_INT(h.versions[1], 0x0a0a0a0a);

    n = v2_write_handshake(out, sizeof out, V2_VERSION, 0x0102030405060708ull, 0x5555555555555555ull, m2, 56);
    expect("handshake", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_HANDSHAKE);
    T_ASSERT(h.scid == 0x5555555555555555ull);
    T_EQ_INT(h.body_len, 56);

    n = v2_write_initial(out, sizeof out, V2_VERSION, 0, 0x0102030405060708ull, NULL, 0, NULL, 0);
    T_EQ_INT(n, 1200);
    expect("initial-no-token", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_INITIAL);
    T_EQ_INT(h.token_len, 0);
    T_EQ_INT(h.body_len, 0);
    n = v2_write_initial(out, sizeof out, V2_VERSION, 0, 0x0102030405060708ull, tok, sizeof tok, msg, sizeof msg);
    expect("initial-token", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.token_len, 21);
    T_EQ_INT(h.body_len, 105);
    T_ASSERT(h.scid == 0x0102030405060708ull);
    {
        uint8_t knock[TP_KNOCK_LEN], pub[32], key[32];
        const fixture *later;
        for (i = 0; i < 32; i++)
            pub[i] = (uint8_t)(0x20 + i);
        T_EQ_INT(knock_make(knock, pub, V2_VERSION, 0x0102030405060708ull), 0);
        n = v2_write_initial(out, sizeof out, V2_VERSION, 0, 0x0102030405060708ull, knock, sizeof knock, NULL, 0);
        expect("initial-knock", out, n);
        knock_key(key, pub);
        T_ASSERT(knock_ok(key, out, n));
        later = fx("initial-knock-later");
        T_EQ_INT(later != NULL ? later->n : 0, V2_INITIAL_SIZE);
        if (later != NULL)
            memcpy(out, later->b, V2_INITIAL_SIZE);
        T_ASSERT(knock_ok(key, out, n));
        out[V2_LONG_HEADER_LEN + 1u + TP_KNOCK_LEN] ^= 1u; /* what follows the MAC is covered too */
        T_ASSERT(!knock_ok(key, out, n));
        n = v2_write_initial(out, sizeof out, V2_VERSION, 0, 0x0102030405060708ull, tok, sizeof tok, msg, sizeof msg);
    }
    out[1199] = 1; /* padding must be zero */
    T_EQ_INT(v2_parse_header(out, n, &h), -1);
    out[1199] = 0;
    T_EQ_INT(v2_parse_header(out, 1199, &h), -1); /* INITIAL must be exactly 1200 */

    n = v2_write_short_header(out, sizeof out, 0x0a0b0c0d0e0f1011ull, 0x1234, 2);
    expect("short-header", out, n);
    n = v2_write_short_header(out, sizeof out, 0x0a0b0c0d0e0f1011ull, 7, 1);
    expect("short-header-pn1", out, n);
    memset(out + n, 0, 17);
    T_EQ_INT(v2_parse_header(out, n + 17, &h), 0);
    T_EQ_INT(h.type, V2_PKT_SHORT);
    T_EQ_INT(h.pn_len, 1);
    T_EQ_INT(h.pn_truncated, 7);
    T_EQ_INT(h.header_len, 10);
    T_EQ_INT(v2_parse_header(out, n + 16, &h), -1); /* no room for tag + 1 */
    out[0] |= 0x04;                                  /* reserved bit */
    T_EQ_INT(v2_parse_header(out, n + 17, &h), -1);
    {
        uint64_t d;
        out[0] = 0x40;
        T_EQ_INT(v2_peek_dcid(out, n, &d), 0);
        T_ASSERT(d == 0x0a0b0c0d0e0f1011ull);
        T_EQ_INT(v2_peek_dcid(out, 5, &d), -1);
        out[0] = 0x00;
        T_EQ_INT(v2_peek_dcid(out, n, &d), -1);
    }
    n = v2_write_unknown(out, sizeof out, 0x0a0b0c0d0e0f1011ull);
    expect("unknown", out, n);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_UNKNOWN);
    T_ASSERT(h.dcid == 0x0a0b0c0d0e0f1011ull);
    T_EQ_INT(v2_parse_header(out, n - 1, &h), -1);
    T_EQ_INT(v2_parse_header(out, n + 1, &h), -1);
    out[0] = 0xc1;
    T_EQ_INT(v2_parse_header(out, n, &h), -1);
    T_EQ_INT(v2_write_unknown(out, 8, 1), 0);
    /* unknown version: type and CIDs only */
    n = v2_write_initial(out, sizeof out, 0x7a7a7a7a, 0, 9, NULL, 0, NULL, 0);
    T_EQ_INT(v2_parse_header(out, 40, &h), 0);
    T_ASSERT(h.version == 0x7a7a7a7a);
    T_ASSERT(h.scid == 9);
    /* writers refuse what they cannot represent */
    T_EQ_INT(v2_write_retry(out, sizeof out, 1, 1, 1, tok, 0), 0);
    T_EQ_INT(v2_write_version(out, sizeof out, 1, 1, vers, 0), 0);
    T_EQ_INT(v2_write_initial(out, 100, 1, 0, 1, NULL, 0, NULL, 0), 0);
    T_EQ_INT(v2_write_initial(out, sizeof out, 1, 0, 1, NULL, 0, msg, 1200), 0);
}

static void test_pn(void)
{
    uint64_t largest, pn;
    unsigned len;
    T_CASE("v2 packet number truncation and recovery");
    T_EQ_INT(v2_pn_len(0, UINT64_MAX), 1);
    T_EQ_INT(v2_pn_len(127, UINT64_MAX), 2);
    T_EQ_INT(v2_pn_len(1000, 990), 1);
    T_EQ_INT(v2_pn_len(100000, 0), 3);
    T_EQ_INT(v2_pn_len(1u << 30, 0), 4);
    /* RFC 9000 A.3 example */
    T_ASSERT(v2_pn_decode(0xa82f30ea, 0x9b32, 2) == 0xa82f9b32);
    for (largest = 0; largest < 300000; largest += 997) {
        for (pn = largest + 1; pn < largest + 3000; pn += 211) {
            uint64_t acked = largest > 50 ? largest - 50 : UINT64_MAX;
            len = v2_pn_len(pn, acked);
            T_ASSERT(v2_pn_decode(largest, pn & (((uint64_t)1 << (8 * len)) - 1u), len) == pn);
        }
    }
    T_ASSERT(v2_pn_decode(UINT64_MAX, 5, 1) == 5);
}

static void frame_fixture(const char *name, void (*build)(v2_writer *))
{
    uint8_t b[256], again[256];
    v2_writer w;
    v2_reader r;
    v2_frame f;
    v2_writer_init(&w, b, sizeof b);
    build(&w);
    T_EQ_INT(w.err, 0);
    expect(name, b, w.len);
    /* decode, re-encode, compare */
    v2_reader_init(&r, b, w.len);
    T_EQ_INT(v2_frame_next(&r, &f), 1);
    T_EQ_INT(r.off, w.len);
    T_EQ_INT(v2_frame_next(&r, &f) == 0, 1);
    v2_reader_init(&r, b, w.len);
    v2_frame_next(&r, &f);
    {
        v2_writer w2;
        v2_writer_init(&w2, again, sizeof again);
        switch (f.type) {
        case V2_FRAME_PADDING: v2_put_padding(&w2, f.padding_len); break;
        case V2_FRAME_PING: v2_put_ping(&w2); break;
        case V2_FRAME_ACK: v2_put_ack(&w2, f.ranges, f.nranges, f.ack_delay_us); break;
        case V2_FRAME_STREAM: v2_put_stream(&w2, f.offset, f.data, f.len); break;
        case V2_FRAME_DATAGRAM: v2_put_datagram(&w2, f.dgram_type, f.data, f.len); break;
        case V2_FRAME_VOICE: v2_put_voice(&w2, f.dgram_type, f.data, f.len); break;
        case V2_FRAME_TIME_REQUEST: v2_put_time_request(&w2, f.t1); break;
        case V2_FRAME_TIME_RESPONSE: v2_put_time_response(&w2, f.t1, f.t2, f.t3); break;
        case V2_FRAME_CLOSE: v2_put_close(&w2, f.code, f.data, f.len); break;
        case V2_FRAME_RESUME_TOKEN: v2_put_resume_token(&w2, f.data, f.len); break;
        case V2_FRAME_ACK_FREQUENCY: v2_put_ack_frequency(&w2, f.ack_seq, f.ack_threshold); break;
        default: v2_put_path(&w2, f.type, f.data); break;
        }
        T_EQ_INT(w2.len, w.len);
        T_ASSERT(memcmp(again, b, w.len) == 0);
    }
    /* every truncation is rejected (or, for padding, shorter) */
    {
        size_t cut;
        for (cut = 1; cut < w.len; cut++) {
            int rc;
            v2_reader_init(&r, b, cut);
            rc = v2_frame_next(&r, &f);
            if (f.type != V2_FRAME_PADDING)
                T_EQ_INT(rc, -1);
        }
    }
}

static void b_padding(v2_writer *w) { v2_put_padding(w, 3); }
static void b_ping(v2_writer *w) { v2_put_ping(w); }
static void b_ack(v2_writer *w)
{
    v2_range r = {100, 95};
    v2_put_ack(w, &r, 1, 800);
}
static void b_ack_ranges(v2_writer *w)
{
    v2_range r[3] = {{1010, 1000}, {995, 990}, {500, 500}};
    v2_put_ack(w, r, 3, 25000);
}
static void b_stream(v2_writer *w) { v2_put_stream(w, 0, "\x05hell", 5); }
static void b_stream_off(v2_writer *w) { v2_put_stream(w, 70000, "abc", 3); }
static void b_dgram(v2_writer *w) { v2_put_datagram(w, 7, "pos", 3); }
static void b_treq(v2_writer *w) { v2_put_time_request(w, 1000000123); }
static void b_tresp(v2_writer *w) { v2_put_time_response(w, 1000000123, 5000000000ull, 5000000150ull); }
static void b_close(v2_writer *w) { v2_put_close(w, 0x100, "bye", 3); }
static void b_token(v2_writer *w) { v2_put_resume_token(w, "tok", 3); }
static void b_chal(v2_writer *w) { v2_put_path(w, V2_FRAME_PATH_CHALLENGE, (const uint8_t *)"\1\2\3\4\5\6\7\x08"); }
static void b_resp(v2_writer *w) { v2_put_path(w, V2_FRAME_PATH_RESPONSE, (const uint8_t *)"\1\2\3\4\5\6\7\x08"); }
static void b_ackfreq(v2_writer *w) { v2_put_ack_frequency(w, 300, 16); }
static void b_voice(v2_writer *w) { v2_put_voice(w, 3, "opus", 4); }
static void b_voice_long(v2_writer *w)
{
    uint8_t body[80];
    size_t i;
    for (i = 0; i < sizeof body; i++)
        body[i] = (uint8_t)i;
    v2_put_voice(w, 3, body, sizeof body);
}

static void test_frames(void)
{
    T_CASE("v2 frames match fixtures, round-trip, reject truncation");
    frame_fixture("frame-padding", b_padding);
    frame_fixture("frame-ping", b_ping);
    frame_fixture("frame-ack", b_ack);
    frame_fixture("frame-ack-ranges", b_ack_ranges);
    frame_fixture("frame-stream", b_stream);
    frame_fixture("frame-stream-offset", b_stream_off);
    frame_fixture("frame-datagram", b_dgram);
    frame_fixture("frame-time-request", b_treq);
    frame_fixture("frame-time-response", b_tresp);
    frame_fixture("frame-close", b_close);
    frame_fixture("frame-resume-token", b_token);
    frame_fixture("frame-path-challenge", b_chal);
    frame_fixture("frame-path-response", b_resp);
    frame_fixture("frame-ack-frequency", b_ackfreq);
    frame_fixture("frame-voice", b_voice);
    frame_fixture("frame-voice-long", b_voice_long);
    {
        /* DATAGRAM's layout behind another type byte; the start alone, for a body put behind it in parts */
        v2_reader r;
        v2_frame f;
        v2_writer w;
        uint8_t b[16];
        const fixture *a = fx("frame-voice");
        if (a != NULL) {
            v2_reader_init(&r, a->b, a->n);
            T_EQ_INT(v2_frame_next(&r, &f), 1);
            T_ASSERT(f.type == V2_FRAME_VOICE && f.dgram_type == 3 && f.len == 4 && memcmp(f.data, "opus", 4) == 0);
            T_EQ_INT(a->n, v2_datagram_overhead(4) + 4);
            v2_writer_init(&w, b, sizeof b);
            v2_put_datagram(&w, 3, "opus", 4);
            T_ASSERT(w.len == a->n && b[0] == V2_FRAME_DATAGRAM && memcmp(b + 1, a->b + 1, a->n - 1) == 0);
            v2_writer_init(&w, b, sizeof b);
            v2_put_voice_start(&w, 3, 4);
            v2_put_bytes(&w, "op", 2);
            v2_put_bytes(&w, "us", 2);
            T_ASSERT(!w.err && w.len == a->n && memcmp(b, a->b, a->n) == 0);
        }
    }
    {
        v2_reader r;
        v2_frame f;
        const fixture *a = fx("frame-ack-frequency");
        if (a != NULL) {
            v2_reader_init(&r, a->b, a->n);
            T_EQ_INT(v2_frame_next(&r, &f), 1);
            T_ASSERT(f.ack_seq == 300 && f.ack_threshold == 16);
            T_EQ_INT(v2_frame_ack_eliciting(f.type), 1);
        }
    }
    {
        v2_reader r;
        v2_frame f;
        const fixture *a = fx("frame-ack-ranges");
        if (a != NULL) {
            v2_reader_init(&r, a->b, a->n);
            T_EQ_INT(v2_frame_next(&r, &f), 1);
            T_EQ_INT(f.nranges, 3);
            T_ASSERT(f.ranges[1].largest == 995 && f.ranges[1].smallest == 990);
            T_ASSERT(f.ranges[2].largest == 500 && f.ranges[2].smallest == 500);
            T_ASSERT(f.ack_delay_us == 25000);
        }
    }
}

static void test_malformed(void)
{
    v2_reader r;
    v2_frame f;
    uint8_t b[64];
    v2_writer w;
    T_CASE("v2 malformed frames");
    /* unknown type */
    b[0] = 0x0d;
    v2_reader_init(&r, b, 1);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* ACK whose first range goes below zero */
    v2_writer_init(&w, b, sizeof b);
    v2_put_u8(&w, V2_FRAME_ACK);
    v2_put_varint(&w, 5);
    v2_put_varint(&w, 0);
    v2_put_varint(&w, 0);
    v2_put_varint(&w, 6);
    v2_reader_init(&r, b, w.len);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* ACK gap underflow */
    v2_writer_init(&w, b, sizeof b);
    v2_put_u8(&w, V2_FRAME_ACK);
    v2_put_varint(&w, 10);
    v2_put_varint(&w, 0);
    v2_put_varint(&w, 1);
    v2_put_varint(&w, 2);
    v2_put_varint(&w, 7);
    v2_put_varint(&w, 0);
    v2_reader_init(&r, b, w.len);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* too many ACK ranges */
    v2_writer_init(&w, b, sizeof b);
    v2_put_u8(&w, V2_FRAME_ACK);
    v2_put_varint(&w, 1000);
    v2_put_varint(&w, 0);
    v2_put_varint(&w, V2_MAX_ACK_RANGES);
    v2_put_varint(&w, 0);
    v2_reader_init(&r, b, w.len);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* length beyond the input */
    v2_writer_init(&w, b, sizeof b);
    v2_put_u8(&w, V2_FRAME_DATAGRAM);
    v2_put_u8(&w, 1);
    v2_put_varint(&w, 40);
    v2_reader_init(&r, b, w.len + 5);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    b[0] = V2_FRAME_VOICE;
    v2_reader_init(&r, b, w.len + 5);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* ACK_FREQUENCY threshold 0 or above the limit */
    {
        static const uint8_t z[] = {0x0b, 0x01, 0x00}, big[] = {0x0b, 0x01, 0x40, 0x41};
        v2_reader_init(&r, z, sizeof z);
        T_EQ_INT(v2_frame_next(&r, &f), -1);
        v2_reader_init(&r, big, sizeof big);
        T_EQ_INT(v2_frame_next(&r, &f), -1);
        v2_writer_init(&w, b, sizeof b);
        v2_put_ack_frequency(&w, 1, 0);
        T_EQ_INT(w.err, 1);
        v2_writer_init(&w, b, sizeof b);
        v2_put_ack_frequency(&w, 1, V2_MAX_ACK_THRESHOLD + 1u);
        T_EQ_INT(w.err, 1);
    }
    /* empty resume token, oversize close reason */
    b[0] = V2_FRAME_RESUME_TOKEN;
    b[1] = 0;
    v2_reader_init(&r, b, 2);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    v2_writer_init(&w, b, sizeof b);
    v2_put_u8(&w, V2_FRAME_CLOSE);
    v2_put_varint(&w, 0);
    v2_put_varint(&w, V2_MAX_CLOSE_REASON + 1u);
    v2_reader_init(&r, b, w.len);
    T_EQ_INT(v2_frame_next(&r, &f), -1);
    /* ACK writer refuses overlapping ranges */
    {
        v2_range bad[2] = {{10, 5}, {5, 1}};
        v2_writer_init(&w, b, sizeof b);
        v2_put_ack(&w, bad, 2, 0);
        T_EQ_INT(w.err, 1);
    }
    T_EQ_INT(v2_frame_ack_eliciting(V2_FRAME_ACK), 0);
    T_EQ_INT(v2_frame_ack_eliciting(V2_FRAME_TIME_RESPONSE), 0);
    T_EQ_INT(v2_frame_ack_eliciting(V2_FRAME_DATAGRAM), 1);
    T_EQ_INT(v2_frame_ack_eliciting(V2_FRAME_VOICE), 0);
    T_EQ_INT(v2_frame_ack_eliciting(V2_FRAME_TIME_REQUEST), 1);
}

static void test_random_bytes(void)
{
    uint64_t x = 0x1234567;
    int i;
    T_CASE("v2 parsers survive random input");
    for (i = 0; i < 20000; i++) {
        uint8_t b[256];
        size_t n, k;
        v2_header h;
        v2_reader r;
        v2_frame f;
        int guard = 0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        n = (size_t)(x % sizeof b);
        for (k = 0; k < n; k++) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            b[k] = (uint8_t)x;
        }
        (void)v2_parse_header(b, n, &h);
        v2_reader_init(&r, b, n);
        while (v2_frame_next(&r, &f) == 1 && guard++ < 300)
            T_ASSERT(r.off <= n);
    }
}

void suite_v2(void)
{
    load_fixtures();
    T_ASSERT(g_nfx >= 30);
    test_varints();
    test_headers();
    test_pn();
    test_frames();
    test_malformed();
    test_random_bytes();
}
