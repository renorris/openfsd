/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 application messages: primitives, every catalog message against the
 * golden fixtures (tests/fixtures/v2/messages/), limits and malformed input. */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2_fixture.h"

#include "core/buf.h"
#include "proto/fsd.h"
#include "v2/msg.h"

/* ---- helpers ----------------------------------------------------------------- */

static slice bytes_of(const unsigned char *p, size_t n)
{
    return slice_make((const char *)p, n);
}

/* Encode m and return the status; the bytes are left in b. */
static int enc(buf *b, const v2_msg *m)
{
    buf_reset(b);
    return v2_msg_encode(b, m);
}

/* Decode the hex-free byte string given as a C literal of known length. */
#define DEC(lit, msg) v2_msg_decode(slice_make((lit), sizeof(lit) - 1u), (msg))

static uint64_t sess(const char *cs)
{
    uint64_t v = v2fx_session(cs);
    if (v == 0)
        t_fail(__FILE__, __LINE__, "no session for %s", cs);
    return v;
}

/* ---- varints ----------------------------------------------------------------- */

static void test_varint(void)
{
    static const uint64_t vals[] = {0, 1, 127, 128, 255, 300, 16383, 16384, 2097151, 2097152,
                                    0xFFFFFFFFu, 0x100000000ull, 0x7FFFFFFFFFFFFFFFull,
                                    0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull};
    static const size_t lens[] = {1, 1, 1, 2, 2, 2, 2, 3, 3, 4, 5, 5, 9, 10, 10};
    buf b;
    size_t k;
    T_CASE("v2 varint");
    buf_init(&b, 64);
    for (k = 0; k < sizeof vals / sizeof vals[0]; k++) {
        size_t i = 0;
        uint64_t got = 0;
        buf_reset(&b);
        v2_msg_put_varint(&b, vals[k]);
        T_EQ_INT(b.len, lens[k]);
        T_EQ_INT(v2_msg_varint_len(vals[k]), lens[k]);
        T_EQ_INT(v2_msg_get_varint((const unsigned char *)b.p, b.len, &i, &got), V2_MSG_OK);
        T_EQ_INT(i, b.len);
        T_ASSERT(got == vals[k]);
        /* every prefix is truncated */
        while (b.len > 0) {
            i = 0;
            b.len--;
            T_EQ_INT(v2_msg_get_varint((const unsigned char *)b.p, b.len, &i, &got), V2_MSG_TRUNCATED);
            T_EQ_INT(i, 0);
        }
    }
    {
        static const unsigned char exact[] = {0xAC, 0x02};
        static const unsigned char overlong0[] = {0x80, 0x00};
        static const unsigned char overlong1[] = {0x81, 0x80, 0x00};
        static const unsigned char eleven[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x81, 0x00};
        static const unsigned char over64[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02};
        static const unsigned char max64[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
        size_t i = 0;
        uint64_t v = 0;
        T_EQ_INT(v2_msg_get_varint(exact, 2, &i, &v), 0);
        T_EQ_INT(v, 300);
        i = 0;
        T_EQ_INT(v2_msg_get_varint(overlong0, 2, &i, &v), V2_MSG_VARINT);
        i = 0;
        T_EQ_INT(v2_msg_get_varint(overlong1, 3, &i, &v), V2_MSG_VARINT);
        i = 0;
        T_EQ_INT(v2_msg_get_varint(eleven, sizeof eleven, &i, &v), V2_MSG_VARINT);
        i = 0;
        T_EQ_INT(v2_msg_get_varint(over64, sizeof over64, &i, &v), V2_MSG_VARINT);
        i = 0;
        T_EQ_INT(v2_msg_get_varint(max64, sizeof max64, &i, &v), 0);
        T_ASSERT(v == 0xFFFFFFFFFFFFFFFFull);
        /* reads from the middle of a buffer */
        i = 1;
        T_EQ_INT(v2_msg_get_varint(exact, 2, &i, &v), 0);
        T_EQ_INT(v, 2);
        T_EQ_INT(i, 2);
    }
    buf_free(&b);
}

/* ---- catalog ------------------------------------------------------------------- */

static void test_catalog(void)
{
    size_t i, j;
    uint32_t t;
    T_CASE("v2 catalog");
    for (i = 0; (t = v2_msg_type_at(i)) != 0; i++) {
        T_ASSERT(v2_msg_known(t));
        T_ASSERT(v2_msg_name(t) != NULL);
        T_ASSERT(v2_msg_direction(t) >= V2_DIR_C2S && v2_msg_direction(t) <= V2_DIR_BOTH);
        T_ASSERT(t < 0x80); /* single-byte varint */
        for (j = 0; j < i; j++) {
            T_ASSERT(v2_msg_type_at(j) < t); /* sorted, unique */
            T_ASSERT(strcmp(v2_msg_name(v2_msg_type_at(j)), v2_msg_name(t)) != 0);
        }
    }
    T_EQ_INT(i, 60);
    T_ASSERT(!v2_msg_known(0));
    T_ASSERT(!v2_msg_known(0x67));
    T_ASSERT(!v2_msg_known(0x80));
    T_ASSERT(v2_msg_name(0x67) == NULL);
    T_EQ_INT(v2_msg_direction(0x67), 0);
    T_EQ_STR(v2_msg_name(V2_MSG_TEXT), "TEXT");
    T_EQ_STR(v2_msg_name(V2_MSG_TUNNEL), "TUNNEL");
    T_EQ_INT(v2_msg_direction(V2_MSG_LOGIN), V2_DIR_C2S);
    T_EQ_INT(v2_msg_direction(V2_MSG_HANDLE_BIND), V2_DIR_S2C);
    T_EQ_INT(v2_msg_direction(V2_MSG_TEXT), V2_DIR_BOTH);
    for (i = 1; i <= 17; i++)
        T_ASSERT(v2_error_name((int)i) != NULL);
    for (i = 18; i < 32; i++)
        T_ASSERT(v2_error_name((int)i) == NULL);
    for (i = 32; i <= V2_EC_MAX; i++)
        T_ASSERT(v2_error_name((int)i) != NULL);
    T_ASSERT(v2_error_name(0) != NULL);
    T_ASSERT(v2_error_name(V2_EC_MAX + 1) == NULL);
    T_ASSERT(v2_error_name(-1) == NULL);
    for (i = 0; i <= 8; i++)
        T_ASSERT(v2_status_name(-(int)i) != NULL);
    T_EQ_STR(v2_status_name(V2_MSG_TRUNCATED), "TRUNCATED");
    T_EQ_INT(V2_SESSION_EDGE(0x0002A1B2C3D4E5F6ull), 2);
    T_EQ_INT(V2_SESSION_EDGE(0xFFFF000000000001ull), 0xFFFF);
}

/* ---- golden fixtures ---------------------------------------------------------- */

typedef struct {
    int records;
    unsigned seen[256];
    buf b;
} fx_state;

static void check_fixture(const v2_fixture *fx, void *user)
{
    fx_state *st = user;
    v2_msg m, m2;
    size_t len = 0, k;
    int r;
    unsigned char ext[V2FX_MAX + 4];
    t_current = fx->name;
    st->records++;
    r = v2_msg_decode(bytes_of(fx->hex, fx->hex_n), &m);
    if (r != V2_MSG_OK) {
        t_fail(__FILE__, __LINE__, "%s/%s: decode %s", fx->file, fx->name, v2_status_name(r));
        return;
    }
    T_EQ_INT(m.type, fx->file_type);
    if (m.type < 256)
        st->seen[m.type]++;
    T_EQ_INT(m.ext.n, 0);
    T_EQ_INT(v2_msg_check(&m, &len), V2_MSG_OK);
    T_EQ_INT(len, fx->hex_n);
    T_EQ_INT(enc(&st->b, &m), V2_MSG_OK);
    if (st->b.len != fx->hex_n || memcmp(st->b.p, fx->hex, fx->hex_n) != 0)
        t_fail(__FILE__, __LINE__, "%s/%s: re-encoding differs", fx->file, fx->name);
    /* every truncation fails, and never reads past the end */
    for (k = 0; k < fx->hex_n; k++) {
        r = v2_msg_decode(bytes_of(fx->hex, k), &m2);
        if (r == V2_MSG_OK)
            t_fail(__FILE__, __LINE__, "%s/%s: prefix of %lu bytes decoded", fx->file, fx->name, (unsigned long)k);
    }
    /* extension bytes are kept and re-encoded */
    memcpy(ext, fx->hex, fx->hex_n);
    ext[fx->hex_n] = 0x01;
    ext[fx->hex_n + 1] = 0xFF;
    ext[fx->hex_n + 2] = 0x00;
    r = v2_msg_decode(bytes_of(ext, fx->hex_n + 3), &m2);
    T_EQ_INT(r, V2_MSG_OK);
    if (r == 0) {
        T_EQ_INT(m2.ext.n, 3);
        T_ASSERT(m2.ext.p == (const char *)ext + fx->hex_n);
        T_EQ_INT(enc(&st->b, &m2), 0);
        T_ASSERT(st->b.len == fx->hex_n + 3 && memcmp(st->b.p, ext, fx->hex_n + 3) == 0);
    }
    /* a full 8192-byte buffer is not exceeded; one byte over is TOO_BIG */
    if (fx->hex_n < V2_MSG_MAX) {
        static unsigned char big[V2_MSG_MAX + 1];
        memset(big, 0x20, sizeof big);
        memcpy(big, fx->hex, fx->hex_n);
        T_EQ_INT(v2_msg_decode(bytes_of(big, V2_MSG_MAX), &m2), V2_MSG_OK);
        T_EQ_INT(m2.ext.n, V2_MSG_MAX - fx->hex_n);
        T_EQ_INT(v2_msg_decode(bytes_of(big, V2_MSG_MAX + 1), &m2), V2_MSG_TOO_BIG);
    }
}

static void test_fixtures(void)
{
    fx_state st;
    size_t i;
    uint32_t t;
    int n;
    T_CASE("v2 fixtures");
    memset(&st, 0, sizeof st);
    buf_init(&st.b, 2 * V2_MSG_MAX);
    n = v2fx_each(check_fixture, &st);
    t_current = "v2 fixtures";
    T_ASSERT(n > 100);
    T_EQ_INT(n, st.records);
    for (i = 0; (t = v2_msg_type_at(i)) != 0; i++)
        if (st.seen[t] == 0)
            t_fail(__FILE__, __LINE__, "no decoded fixture for %s", v2_msg_name(t));
    buf_free(&st.b);
}

/* Fields of a few fixtures, checked against the struct (the fixture bytes
 * come from an independent encoder, so this pins the field order). */
static void test_fixture_fields(void)
{
    v2_msg m;
    buf b;
    T_CASE("v2 decoded fields");
    buf_init(&b, V2_MSG_MAX);

    /* text-radio-multi */
    {
        static const unsigned char in[] = {0x18, 0x00, 0x02, 0x7a, 0xa5, 0x53, 0x8f, 0xc6, 0x50, 0x06, 0x02,
                                           0xde, 0xb8, 0x07, 0xb0, 0xa6, 0x07, 0x07, 'T', 'r', 'a', 'f',
                                           'f', 'i', 'c'};
        T_EQ_INT(v2_msg_decode(bytes_of(in, sizeof in), &m), 0);
        T_EQ_INT(m.type, V2_MSG_TEXT);
        T_ASSERT(m.u.text.from == sess("N7938C"));
        T_EQ_INT(V2_SESSION_EDGE(m.u.text.from), 2);
        T_EQ_INT(m.u.text.to.kind, V2_DEST_FREQUENCY);
        T_EQ_INT(m.u.text.to.nfreq, 2);
        T_EQ_INT(m.u.text.to.freq_khz[0], 121950);
        T_EQ_INT(m.u.text.to.freq_khz[1], 119600);
        T_EQ_SLICE(m.u.text.text, "Traffic");
    }
    /* build a LOGIN from the struct and compare with the fixture */
    {
        static const char secret[] = "hunter2";
        v2_msg_init(&m, V2_MSG_LOGIN);
        m.u.login.role = V2_ROLE_PILOT;
        m.u.login.cid = 1000001;
        m.u.login.auth = V2_AUTH_PASSWORD;
        m.u.login.secret = slice_cstr(secret);
        m.u.login.label = slice_cstr("N172SP");
        m.u.login.real_name = slice_cstr("Jane Roe EIDW");
        m.u.login.rating = 1;
        m.u.login.sim_type = 6;
        m.u.login.fsd_rev = 101;
        T_EQ_INT(enc(&b, &m), 0);
        T_EQ_INT(b.len, 1 + 1 + 3 + 1 + 8 + 7 + 14 + 1 + 1 + 1);
        T_EQ_MEM(b.p, 5, "\x03\x01\xc1\x84\x3d");
    }
    /* a QUERY: kind, empty name, target, args */
    {
        /* type, from 0, dest SERVER, kind ATC, name "", target 0, 2 args */
        static const char in[] = "\x20" "\x00\x00\x00\x00\x00\x00\x00\x00" "\x00" "\x01" "\x00"
                                 "\x00\x00\x00\x00\x00\x00\x00\x00" "\x02" "\x01" "a" "\x00";
        T_EQ_INT(v2_msg_decode(slice_make(in, sizeof in - 1), &m), 0);
        T_EQ_INT(m.u.query.from, 0);
        T_EQ_INT(m.u.query.to.kind, V2_DEST_SERVER);
        T_EQ_INT(m.u.query.kind, V2_Q_ATC);
        T_EQ_INT(m.u.query.name.n, 0);
        T_EQ_INT(m.u.query.target, 0);
        T_EQ_INT(m.u.query.argc, 2);
        T_EQ_SLICE(m.u.query.argv[0], "a");
        T_EQ_SLICE(m.u.query.argv[1], "");
    }
    buf_free(&b);
}

/* ---- strings --------------------------------------------------------------------- */

static void test_labels(void)
{
    static const char *const cases[] = {
        "N7938C", "AB", "ABCDEFGHIJ", "ABCDEFGHIJK", "A", "", "EIDW_GND", "EIDW-ATIS", "eidw_gnd", "N7938C ",
        "SERVER", "CLIENT", "FP", "FPX", "SERVERX", "A:B", "A*", "@22800", "_A", "--", "N7938\xc3\xa9"};
    size_t i;
    T_CASE("v2 labels");
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        slice s = slice_cstr(cases[i]);
        if (v2_label_valid(s) != fsd_callsign_valid(s))
            t_fail(__FILE__, __LINE__, "label \"%s\": v2 %d, fsd %d", cases[i], v2_label_valid(s),
                   fsd_callsign_valid(s));
    }
    T_ASSERT(v2_label_valid(slice_cstr("N7938C")));
    T_ASSERT(!v2_label_valid(slice_cstr("SERVER")));
    T_ASSERT(!v2_label_valid(slice_cstr("n7938c")));
}

static void test_text(void)
{
    static const struct {
        const char *s;
        size_t n;
        int ok;
    } cases[] = {
        {"", 0, 1},
        {"hello: world", 12, 1},
        {"caf\xc3\xa9", 5, 1},
        {"\xe2\x82\xac", 3, 1},            /* U+20AC */
        {"\xf0\x9f\x98\x80", 4, 1},        /* U+1F600 */
        {"\xf4\x8f\xbf\xbf", 4, 1},        /* U+10FFFF */
        {"\xc2\x80", 2, 1},                /* U+0080 (C1 control allowed) */
        {"\xef\xbf\xbf", 3, 1},            /* U+FFFF */
        {"tab\there", 8, 0},
        {"nl\n", 3, 0},
        {"cr\r", 3, 0},
        {"nul\0x", 5, 0},
        {"del\x7f", 4, 0},
        {"\x1b[0m", 4, 0},
        {"caf\xe9", 4, 0},                 /* Latin-1, not UTF-8 */
        {"\xc0\x80", 2, 0},                /* overlong NUL */
        {"\xc1\xbf", 2, 0},                /* overlong */
        {"\xe0\x80\xaf", 3, 0},            /* overlong */
        {"\xf0\x80\x80\xaf", 4, 0},        /* overlong */
        {"\xed\xa0\x80", 3, 0},            /* surrogate */
        {"\xed\xbf\xbf", 3, 0},            /* surrogate */
        {"\xf4\x90\x80\x80", 4, 0},        /* > U+10FFFF */
        {"\xf5\x80\x80\x80", 4, 0},
        {"\xff", 1, 0},
        {"\x80", 1, 0},                    /* lone continuation */
        {"\xc3", 1, 0},                    /* truncated */
        {"\xe2\x82", 2, 0},                /* truncated */
        {"\xf0\x9f\x98", 3, 0},            /* truncated */
        {"\xe2\x28\xa1", 3, 0},            /* bad continuation */
    };
    size_t i;
    T_CASE("v2 text");
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
        if (v2_text_valid(slice_make(cases[i].s, cases[i].n)) != cases[i].ok)
            t_fail(__FILE__, __LINE__, "text case %lu: want %d", (unsigned long)i, cases[i].ok);
}

/* Charset rules applied by the codec, per string class. */
static void test_classes(void)
{
    v2_msg m;
    buf b;
    T_CASE("v2 string classes");
    buf_init(&b, V2_MSG_MAX);

    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = 1;
    m.u.text.to.kind = V2_DEST_ALL;
    m.u.text.text = slice_cstr("ok");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.text.text = slice_cstr("bad\x01");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    T_EQ_INT(b.len, 0); /* nothing appended on error */
    m.u.text.text = slice_make("a\0b", 3);
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);

    /* LABEL */
    v2_msg_init(&m, V2_MSG_LABEL_SET);
    m.u.label_set.label = slice_cstr("BAW123");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.label_set.label = slice_cstr("baw123");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.label_set.label = slice_cstr("SERVER");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.label_set.label = slice_cstr("B");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.label_set.label = slice_cstr("BAW1234567X");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x0b\x06" "baw123", &m), V2_MSG_CHARSET);
    T_EQ_INT(DEC("\x0b\x02" "FP", &m), V2_MSG_CHARSET);
    T_EQ_INT(DEC("\x0b\x01" "F", &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x0b\x02" "FX", &m), 0);

    /* TOKEN: no ':' and no spaces */
    v2_msg_init(&m, V2_MSG_METAR_REQUEST);
    m.u.metar_request.station = slice_cstr("EIDW");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.metar_request.station = slice_cstr("KS:N");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.metar_request.station = slice_cstr("KS N");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.metar_request.station = slice_cstr("");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.metar_request.station = slice_cstr("EIDWEIDWE");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* KEY: A-Z 0-9 _ */
    v2_msg_init(&m, V2_MSG_PLANE_INFO);
    m.u.plane_info.from = 1;
    m.u.plane_info.to = 2;
    m.u.plane_info.count = 1;
    m.u.plane_info.p[0].key = slice_cstr("EQUIPMENT");
    m.u.plane_info.p[0].value = slice_cstr("B738");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.plane_info.p[0].key = slice_cstr("equipment");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.plane_info.p[0].key = slice_cstr("A=B");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.plane_info.p[0].key = slice_cstr("");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* LINE (tunnel body): anything but CR, LF, NUL; Latin-1 bytes pass */
    v2_msg_init(&m, V2_MSG_TUNNEL);
    m.u.tunnel.flags = V2_TUNNEL_HEADER | V2_TUNNEL_HAS_BODY;
    m.u.tunnel.from = 1;
    m.u.tunnel.to.kind = V2_DEST_SERVER;
    m.u.tunnel.tag = slice_cstr("#WX");
    m.u.tunnel.body = slice_cstr("caf\xe9:\x01");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.tunnel.body = slice_cstr("a\rb");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.tunnel.body = slice_cstr("a\nb");
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    m.u.tunnel.body = slice_make("a\0b", 3);
    T_EQ_INT(enc(&b, &m), V2_MSG_CHARSET);
    buf_free(&b);
}

/* ---- ranges and field rules ------------------------------------------------- */

static void test_ranges(void)
{
    v2_msg m;
    buf b;
    static char secret[96];
    T_CASE("v2 ranges");
    buf_init(&b, V2_MSG_MAX);

    v2_msg_init(&m, V2_MSG_LOGIN);
    m.u.login.role = V2_ROLE_PILOT;
    m.u.login.auth = V2_AUTH_PASSWORD;
    m.u.login.label = slice_cstr("N172SP");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.login.role = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.role = 4;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.role = V2_ROLE_OBSERVER;
    m.u.login.auth = 5;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.auth = V2_AUTH_PASSWORD;
    m.u.login.cid = 0x80000000u;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.cid = 0x7FFFFFFFu;
    T_EQ_INT(enc(&b, &m), 0);
    /* device auth: exactly key || signature */
    m.u.login.auth = V2_AUTH_DEVICE;
    m.u.login.secret = slice_make(secret, 95);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.secret = slice_make(secret, 96);
    T_EQ_INT(enc(&b, &m), 0);
    /* resume auth: 16..128 */
    m.u.login.auth = V2_AUTH_RESUME;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.login.secret = slice_make(secret, 15);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.login.auth = V2_AUTH_PASSWORD;
    m.u.login.fsd_rev = 65536;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* ERROR codes 1..41 */
    v2_msg_init(&m, V2_MSG_ERROR);
    m.u.error.code = 1;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.error.code = V2_EC_MAX;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.error.code = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.error.code = V2_EC_MAX + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.error.code = 8;
    m.u.error.flags = 0x02; /* unknown flag bit */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* handles: 1..2^21-1, at most three varint bytes */
    v2_msg_init(&m, V2_MSG_HANDLE_BIND);
    m.u.bind.handle = V2_MAX_HANDLE;
    m.u.bind.session = 7;
    m.u.bind.kind = V2_ROLE_PILOT;
    m.u.bind.label = slice_cstr("N7938C");
    T_EQ_INT(enc(&b, &m), 0);
    T_EQ_MEM(b.p, 4, "\x10\xff\xff\x7f");
    m.u.bind.handle = V2_MAX_HANDLE + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.bind.handle = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.bind.handle = 1;
    m.u.bind.kind = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.bind.kind = V2_ROLE_ATC;
    m.u.bind.aircraft = slice_cstr("B738/L");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.bind.aircraft = slice_cstr("ABCDEFGHIJKLMNOPQ");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* squawk: octal 0..07777 */
    v2_msg_init(&m, V2_MSG_SQUAWK_ASSIGN);
    m.u.squawk.from = 1;
    m.u.squawk.to = 2;
    m.u.squawk.code = 07777;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.squawk.code = 010000;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* coordinates */
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.lat_e7 = 900000000;
    m.u.vis_center.lon_e7 = -1800000000;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.vis_center.lat_e7 = 900000001;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.vis_center.lat_e7 = -900000001;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.vis_center.lat_e7 = 0;
    m.u.vis_center.lon_e7 = -1800000001;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.vis_center.lon_e7 = 0;
    m.u.vis_center.index = 16;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    /* decode side of the same rule: lat 0x80000000 */
    T_EQ_INT(DEC("\x31\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x00\x00\x00\x00\x00\x00\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x31\x00\x00\x00\x00\x00\x00\x00\x00\x00\xca\x5b\x17\x00\x00\x00\x00\x00", &m), 0);
    T_EQ_INT(m.u.vis_center.lat_e7, -900000000);

    /* SERVER_INFO version 1..255 */
    v2_msg_init(&m, V2_MSG_SERVER_INFO);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.server_info.version = 1;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.server_info.version = 256;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* EDGE_LIST: port 0 is invalid; sig empty or 64 bytes */
    v2_msg_init(&m, V2_MSG_EDGE_LIST);
    m.u.edge_list.count = 1;
    m.u.edge_list.e[0].host = slice_cstr("a.example");
    m.u.edge_list.e[0].port = 6809;
    m.u.edge_list.e[0].key = slice_make(secret, 32);
    T_EQ_INT(enc(&b, &m), 0);
    m.u.edge_list.e[0].key = slice_make(secret, 31);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.edge_list.e[0].key = slice_make(secret, 32);
    m.u.edge_list.e[0].port = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.edge_list.e[0].port = 1;
    m.u.edge_list.sig = slice_make(secret, 10);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.edge_list.sig = slice_make(secret, 64);
    T_EQ_INT(enc(&b, &m), 0);
    m.u.edge_list.e[0].flags = 0x04;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* RENDEZVOUS: family and address length agree */
    v2_msg_init(&m, V2_MSG_RENDEZVOUS);
    m.u.rendezvous.count = 1;
    m.u.rendezvous.a[0].family = 4;
    m.u.rendezvous.a[0].addr = slice_make(secret, 4);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* port 0 */
    m.u.rendezvous.a[0].port = 50123;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.rendezvous.a[0].addr = slice_make(secret, 16);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.rendezvous.a[0].family = 6;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.rendezvous.a[0].family = 5;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.rendezvous.a[0].family = 6;
    m.u.rendezvous.count = V2_MAX_NET_ADDRS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* QUERY: kind 0 iff a name */
    v2_msg_init(&m, V2_MSG_QUERY);
    m.u.query.from = 1;
    m.u.query.to.kind = V2_DEST_SERVER;
    m.u.query.kind = V2_Q_OTHER;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.query.name = slice_cstr("XYZ");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.query.kind = V2_Q_CAPS;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.query.name = slice_cstr("");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.query.kind = V2_Q_KIND_COUNT;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.query.kind = V2_Q_CAPS;
    m.u.query.argc = V2_MAX_ARGS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* ATC_DATA op 1..18 */
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = V2_ATC_HELP_CANCEL;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.atc_data.op = V2_ATC_OP_COUNT;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.atc_data.op = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    buf_free(&b);
}

static void test_dest(void)
{
    v2_msg m;
    buf b;
    T_CASE("v2 dest");
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.text = slice_cstr("x");
    m.u.text.to.kind = V2_DEST_SESSION;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* session 0 is not a recipient */
    m.u.text.to.session = 5;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.text.to.kind = V2_DEST_FREQUENCY;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH); /* no frequencies */
    m.u.text.to.nfreq = V2_MAX_FREQS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.text.to.nfreq = V2_MAX_FREQS;
    {
        size_t i;
        for (i = 0; i < V2_MAX_FREQS; i++)
            m.u.text.to.freq_khz[i] = 118000u + (uint32_t)i;
    }
    T_EQ_INT(enc(&b, &m), 0);
    m.u.text.to.freq_khz[3] = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.text.to.freq_khz[3] = V2_MAX_FREQ_KHZ + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.text.to.freq_khz[3] = V2_MAX_FREQ_KHZ;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.text.to.kind = V2_DEST_KIND_COUNT;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    /* every kind is allowed in TEXT */
    {
        uint8_t k;
        for (k = 0; k < V2_DEST_KIND_COUNT; k++) {
            m.u.text.to.kind = k;
            T_EQ_INT(enc(&b, &m), 0);
        }
    }
    /* FLIGHT_PLAN accepts SERVER, SESSION, ALL_ATC and ATC_NEARBY only */
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.fp.to.kind = V2_DEST_ATC_NEARBY;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.fp.to.kind = V2_DEST_ALL;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.fp.to.kind = V2_DEST_NEARBY;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.op = 4;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.plan.route = slice_make(NULL, 3); /* length without bytes */
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);

    /* decode: dest kind byte past the table, a frequency list of 0 or 9, freq 0 */
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x0a\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x06\x00\x00", &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x06\x09\x01\x01\x01\x01\x01\x01\x01\x01\x01\x00", &m),
             V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x06\x01\x00\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x06\x01\xc0\x84\x3d\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x06\x01\xbf\x84\x3d\x00", &m), 0);
    T_EQ_INT(m.u.text.to.freq_khz[0], 999999);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x18\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00", &m), 0);
    /* FLIGHT_PLAN with dest ALL */
    T_EQ_INT(DEC("\x40\x01\x00\x00\x00\x00\x00\x00\x00\x00\x02", &m), V2_MSG_RANGE);
    buf_free(&b);
}

static void test_tunnel_rules(void)
{
    v2_msg m;
    buf b;
    T_CASE("v2 tunnel rules");
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_TUNNEL);
    m.u.tunnel.flags = V2_TUNNEL_HEADER;
    m.u.tunnel.from = 1;
    m.u.tunnel.to.kind = V2_DEST_SESSION;
    m.u.tunnel.to.session = 2;
    m.u.tunnel.tag = slice_cstr("$PI");
    T_EQ_INT(enc(&b, &m), 0);
    m.u.tunnel.body = slice_cstr("1");
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* a body needs HAS_BODY */
    m.u.tunnel.flags |= V2_TUNNEL_HAS_BODY;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.tunnel.tag = slice_cstr("");
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* header mode needs a tag */
    m.u.tunnel.tag = slice_cstr("#PCX");
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    /* raw mode: no tag, a body, to SERVER */
    m.u.tunnel.flags = V2_TUNNEL_HAS_BODY;
    m.u.tunnel.tag = slice_cstr("");
    m.u.tunnel.body = slice_cstr("#MUX:Y");
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* to is a session */
    m.u.tunnel.to.kind = V2_DEST_SERVER;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.tunnel.body = slice_cstr("");
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* raw mode needs a line */
    m.u.tunnel.body = slice_cstr("#MUX:Y");
    m.u.tunnel.tag = slice_cstr("#MU");
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.tunnel.tag = slice_cstr("");
    m.u.tunnel.flags = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.tunnel.flags = 0x04 | V2_TUNNEL_HAS_BODY;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    buf_free(&b);
}

/* ---- voice --------------------------------------------------------------------- */

static void test_radio_set(void)
{
    v2_msg m;
    buf b;
    static char ids[V2_MAX_SITES + 1];
    size_t i, len = 0;
    T_CASE("v2 RADIO_SET");
    buf_init(&b, 2 * V2_MSG_MAX);
    for (i = 0; i < sizeof ids; i++)
        ids[i] = (char)(unsigned char)(255u - i);

    /* radios-atc, decoded: the sites borrow from the input */
    {
        static const char in[] = "\x60\x02\x03" "\x00\xc8\x9e\x07\x03\x01\x02\x01\x02"
                                 "\x01\xc8\xb7\x07\x03\x01\x02\x01\x02"
                                 "\x1f\x9c\xb5\x07\x01\x00\x01\x01";
        T_EQ_INT(DEC(in, &m), 0);
        T_EQ_INT(m.u.radio_set.gen, 2);
        T_EQ_INT(m.u.radio_set.count, 3);
        T_EQ_INT(m.u.radio_set.r[0].freq_khz, 118600);
        T_EQ_INT(m.u.radio_set.r[0].flags, V2_RADIO_RX | V2_RADIO_TX);
        T_EQ_INT(m.u.radio_set.r[0].group, 1);
        T_EQ_SLICE(m.u.radio_set.r[0].sites, "\x01\x02");
        T_ASSERT(m.u.radio_set.r[0].sites.p == in + 10);
        T_EQ_INT(m.u.radio_set.r[2].index, 31);
        T_EQ_INT(m.u.radio_set.r[2].freq_khz, 121500);
        T_EQ_INT(m.u.radio_set.r[2].flags, V2_RADIO_RX);
        T_EQ_SLICE(m.u.radio_set.r[2].sites, "\x01");
    }

    /* the largest set: 32 radios with 64 sites each */
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    m.u.radio_set.gen = 255;
    m.u.radio_set.count = V2_MAX_RADIOS;
    for (i = 0; i < V2_MAX_RADIOS; i++) {
        v2_radio *r = &m.u.radio_set.r[i];
        r->index = (uint8_t)(V2_MAX_RADIOS - 1u - i);
        r->freq_khz = V2_MAX_FREQ_KHZ;
        r->flags = V2_RADIO_RX | V2_RADIO_TX;
        r->group = V2_MAX_RADIOS;
        r->sites = slice_make(ids, V2_MAX_SITES);
    }
    T_EQ_INT(v2_msg_check(&m, &len), 0);
    T_EQ_INT(len, 3 + 32 * (1 + 3 + 1 + 1 + 1 + 64));
    T_EQ_INT(enc(&b, &m), 0);
    {
        v2_msg back;
        T_EQ_INT(v2_msg_decode(buf_slice(&b), &back), 0);
        T_EQ_INT(back.u.radio_set.count, V2_MAX_RADIOS);
        T_ASSERT(slice_eq(back.u.radio_set.r[31].sites, m.u.radio_set.r[31].sites));
    }
    m.u.radio_set.count = V2_MAX_RADIOS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.radio_set.count = 255;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.radio_set.count = V2_MAX_RADIOS;
    m.u.radio_set.r[31].index = m.u.radio_set.r[0].index; /* an index twice */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.r[31].index = V2_MAX_RADIOS;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.count = 1;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.radio_set.r[0].flags = 0; /* off, but listed */
    m.u.radio_set.r[0].group = 0;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.radio_set.r[0].flags = 0x04;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.r[0].flags = V2_RADIO_TX;
    m.u.radio_set.r[0].group = V2_MAX_RADIOS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.r[0].group = 1;
    m.u.radio_set.r[0].freq_khz = 0;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.r[0].freq_khz = 121500;
    m.u.radio_set.r[0].sites = slice_make(ids, V2_MAX_SITES + 1);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.radio_set.r[0].sites = slice_make(NULL, 2);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.radio_set.r[0].sites = slice_make("\x07\x08\x07", 3); /* a site twice */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.radio_set.r[0].sites = slice_make("\xff\x1f\x00", 3);
    T_EQ_INT(enc(&b, &m), 0);

    /* the decoder's side of the same rules */
    T_EQ_INT(DEC("\x60\x00\x21", &m), V2_MSG_LENGTH);                                   /* 33 radios */
    T_EQ_INT(DEC("\x60\x00\x01\x20\x01\x01\x00\x00", &m), V2_MSG_RANGE);                 /* index 32 */
    T_EQ_INT(DEC("\x60\x00\x01\x1f\x01\x01\x00\x00", &m), 0);
    T_EQ_INT(DEC("\x60\x00\x02\x05\x01\x01\x00\x00\x05\x02\x01\x00\x00", &m), V2_MSG_RANGE); /* 5 twice */
    T_EQ_INT(DEC("\x60\x00\x01\x05\x01\x01\x00\x02\x09\x09", &m), V2_MSG_RANGE);          /* site 9 twice */
    T_EQ_INT(DEC("\x60\x00\x01\x05\x01\x01\x00\x41", &m), V2_MSG_LENGTH);                /* 65 sites */
    T_EQ_INT(DEC("\x60\x00\x01\x05\x01\x01\x21\x00", &m), V2_MSG_RANGE);                 /* group 33 */
    buf_free(&b);
}

static void test_site_set(void)
{
    v2_msg m;
    buf b;
    size_t i, len = 0;
    T_CASE("v2 SITE_SET");
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_SITE_SET);
    m.u.site_set.count = V2_MAX_SITES;
    for (i = 0; i < V2_MAX_SITES; i++) {
        v2_site *s = &m.u.site_set.s[i];
        s->id = (uint8_t)(255u - i);
        s->lat_e7 = 534213000;
        s->lon_e7 = -62701000;
        s->height_ft = V2_SITE_HEIGHT_MAX_FT;
        s->ref = V2_SITE_AGL;
    }
    T_EQ_INT(v2_msg_check(&m, &len), 0);
    T_EQ_INT(len, 2 + 64 * 14);
    T_EQ_INT(enc(&b, &m), 0);
    {
        v2_msg back;
        T_EQ_INT(v2_msg_decode(buf_slice(&b), &back), 0);
        T_EQ_INT(back.u.site_set.count, V2_MAX_SITES);
        T_EQ_INT(back.u.site_set.s[63].id, 192);
        T_EQ_INT(back.u.site_set.s[63].lon_e7, -62701000);
        T_EQ_INT(back.u.site_set.s[63].height_ft, V2_SITE_HEIGHT_MAX_FT);
        T_EQ_INT(back.u.site_set.s[63].ref, V2_SITE_AGL);
    }
    m.u.site_set.count = V2_MAX_SITES + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.site_set.count = 255;
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.site_set.count = V2_MAX_SITES;
    m.u.site_set.s[63].id = 255; /* an id twice */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.site_set.count = 1;
    m.u.site_set.s[0].height_ft = -1; /* below the ground */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.site_set.s[0].ref = V2_SITE_MSL; /* below the sea */
    T_EQ_INT(enc(&b, &m), 0);
    m.u.site_set.s[0].height_ft = -V2_SITE_HEIGHT_MAX_FT - 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.site_set.s[0].height_ft = 0;
    m.u.site_set.s[0].ref = 2;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.site_set.s[0].ref = V2_SITE_AGL;
    m.u.site_set.s[0].lat_e7 = 900000001;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x61\x41", &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x61\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xff\xff\xff\x00", &m), 0);
    T_EQ_INT(m.u.site_set.s[0].height_ft, -1);
    T_EQ_INT(DEC("\x61\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xff\xff\xff\x01", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x61\x02\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
                 "\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", &m), V2_MSG_RANGE);
    buf_free(&b);
}

static void test_voice_rules(void)
{
    v2_msg m;
    buf b;
    static char data[V2_LOOP_CHUNK_MAX + 1];
    T_CASE("v2 voice messages");
    buf_init(&b, V2_MSG_MAX);

    v2_msg_init(&m, V2_MSG_VOICE_STATE);
    m.u.voice_state.state = V2_VOICE_CUT;
    m.u.voice_state.max_radios = V2_MAX_RADIOS;
    m.u.voice_state.max_sites = V2_MAX_SITES;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.voice_state.state = V2_VOICE_CUT + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.voice_state.state = V2_VOICE_READY;
    m.u.voice_state.max_radios = V2_MAX_RADIOS + 1;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    v2_msg_init(&m, V2_MSG_VOICE_TALK);
    m.u.voice_talk.freq_khz = 118600;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE); /* transmission 0 */
    m.u.voice_talk.tx = 0xFFFF;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.voice_talk.on = 2;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    /* talk-begins */
    T_EQ_INT(DEC("\x63\x01\x2c\x00\x01\x02\x03\x04\x05\x06\x07\xc8\x9e\x07\x01", &m), 0);
    T_EQ_INT(m.u.voice_talk.tx, 300);
    T_ASSERT(m.u.voice_talk.session == 0x0001020304050607ull);
    T_EQ_INT(m.u.voice_talk.freq_khz, 118600);
    T_EQ_INT(m.u.voice_talk.on, 1);

    v2_msg_init(&m, V2_MSG_VOICE_MUTE);
    m.u.voice_mute.session = 7;
    m.u.voice_mute.minutes = 0xFFFF;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.voice_mute.minutes = 0x10000;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    v2_msg_init(&m, V2_MSG_LOOP_PUT);
    m.u.loop_put.loop = V2_MAX_LOOPS - 1;
    m.u.loop_put.freq_khz = 124525;
    m.u.loop_put.total = V2_LOOP_MAX;
    m.u.loop_put.offset = V2_LOOP_MAX - V2_LOOP_CHUNK_MAX;
    m.u.loop_put.data = slice_make(data, V2_LOOP_CHUNK_MAX);
    T_EQ_INT(enc(&b, &m), 0);
    m.u.loop_put.offset++; /* past the total */
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.loop_put.offset = 0xFFFFFFFFu;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.loop_put.offset = 0;
    m.u.loop_put.total = V2_LOOP_CHUNK_MAX - 1u;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.loop_put.total = V2_LOOP_CHUNK_MAX;
    T_EQ_INT(enc(&b, &m), 0);
    m.u.loop_put.total = V2_LOOP_MAX + 1u;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.loop_put.total = V2_LOOP_MAX;
    m.u.loop_put.data = slice_make(data, V2_LOOP_CHUNK_MAX + 1u);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.loop_put.data = slice_make(data, 0);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    m.u.loop_put.data = slice_make(data, 1);
    m.u.loop_put.sites = slice_make("\x01\x01", 2);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    m.u.loop_put.sites = slice_make("\x01\x00", 2);
    T_EQ_INT(enc(&b, &m), 0);
    m.u.loop_put.loop = V2_MAX_LOOPS;
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x65\x00\x01\x00\x03\x01\x02\xaa\xbb", &m), 0);
    T_EQ_MEM(m.u.loop_put.data.p, m.u.loop_put.data.n, "\xaa\xbb");
    T_EQ_INT(DEC("\x65\x00\x01\x00\x03\x02\x02\xaa\xbb", &m), V2_MSG_RANGE); /* 2 + 2 > 3 */

    T_EQ_INT(DEC("\x66\x03", &m), 0);
    T_EQ_INT(m.u.loop_drop.loop, 3);
    T_EQ_INT(DEC("\x66\x04", &m), V2_MSG_RANGE);
    buf_free(&b);

    /* the voice lists do not make every message dear */
    T_ASSERT(sizeof(v2_msg) <= 1100);
}

/* ---- framing, sizes, unknown types ----------------------------------------- */

static void test_framing(void)
{
    v2_msg m;
    buf b;
    static char big[V2_MSG_MAX];
    size_t len;
    T_CASE("v2 framing");
    buf_init(&b, 4 * V2_MSG_MAX);

    T_EQ_INT(v2_msg_decode(slice_make("", 0), &m), V2_MSG_TRUNCATED);
    T_EQ_INT(DEC("\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x80\x00", &m), V2_MSG_VARINT);
    T_EQ_INT(DEC("\x80", &m), V2_MSG_TRUNCATED);
    T_EQ_INT(DEC("\x80\x80\x80\x80\x10", &m), V2_MSG_RANGE); /* type > 2^32-1 */
    T_EQ_INT(DEC("\xff\xff\xff\xff\x0f", &m), V2_MSG_UNKNOWN);
    T_EQ_INT(m.type, 0xFFFFFFFFu);

    /* unknown types: the body is handed back in ext */
    T_EQ_INT(DEC("\x67\x01\x02\x03", &m), V2_MSG_UNKNOWN);
    T_EQ_INT(m.type, 0x67);
    T_EQ_MEM(m.ext.p, m.ext.n, "\x01\x02\x03");
    T_EQ_INT(DEC("\x80\x01", &m), V2_MSG_UNKNOWN);
    T_EQ_INT(m.type, 0x80);
    T_EQ_INT(m.ext.n, 0);
    v2_msg_init(&m, 0x67);
    T_EQ_INT(enc(&b, &m), V2_MSG_UNKNOWN);
    v2_msg_init(&m, 0);
    T_EQ_INT(enc(&b, &m), V2_MSG_RANGE);

    /* body-less messages: a short one is truncated */
    T_EQ_INT(DEC("\x52", &m), V2_MSG_TRUNCATED);
    T_EQ_INT(DEC("\x52\x02", &m), V2_MSG_TRUNCATED);
    T_EQ_INT(DEC("\x52\x02\x00", &m), 0);
    T_EQ_INT(m.u.p2p_prefs.mode, V2_P2P_NEARBY);
    T_EQ_INT(DEC("\x52\x03\x00", &m), V2_MSG_RANGE);
    T_EQ_INT(DEC("\x52\x01\x00", &m), V2_MSG_RANGE); /* my group needs a group code */
    T_EQ_INT(DEC("\x52\x01\x01" "G", &m), 0);
    T_EQ_INT(DEC("\x52\x01\x01" ":", &m), V2_MSG_CHARSET);

    /* length prefix longer than the input; length over the field limit */
    T_EQ_INT(DEC("\x0b\x06" "BAW12", &m), V2_MSG_TRUNCATED);
    T_EQ_INT(DEC("\x0b\xff\xff\xff\xff\x0f", &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x0b\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01", &m), V2_MSG_LENGTH);
    T_EQ_INT(DEC("\x0b\x86\x00" "BAW123", &m), V2_MSG_VARINT);

    /* list counts over their limits */
    T_EQ_INT(DEC("\x13\x01\x11", &m), V2_MSG_LENGTH);  /* 17 candidates */
    T_EQ_INT(DEC("\x0a\x00\x00\x00\x01\x11", &m), V2_MSG_LENGTH); /* 17 edges */
    T_EQ_INT(DEC("\x0a\x00\x00\x00\x01\x00\x00", &m), 0);
    T_EQ_INT(DEC("\x13\x01\x10", &m), V2_MSG_TRUNCATED);

    /* the largest TEXT fits */
    memset(big, 'x', sizeof big);
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = V2_DEST_ALL;
    m.u.text.text = slice_make(big, 4096);
    T_EQ_INT(v2_msg_check(&m, &len), 0);
    T_EQ_INT(len, 1 + 8 + 1 + 2 + 4096);
    m.u.text.text = slice_make(big, 4097);
    T_EQ_INT(v2_msg_check(&m, &len), V2_MSG_LENGTH);
    T_EQ_INT(len, 0);

    /* a QUERY whose fields are each legal but whose total is too big */
    v2_msg_init(&m, V2_MSG_QUERY);
    m.u.query.to.kind = V2_DEST_ALL;
    m.u.query.kind = V2_Q_ACC;
    m.u.query.argc = 2;
    m.u.query.argv[0] = slice_make(big, 4096);
    m.u.query.argv[1] = slice_make(big, 4096);
    T_EQ_INT(enc(&b, &m), V2_MSG_TOO_BIG);
    T_EQ_INT(b.len, 0);
    m.u.query.argv[1] = slice_make(big, 4096 - 30);
    T_EQ_INT(enc(&b, &m), 0);
    T_ASSERT(b.len <= V2_MSG_MAX);
    /* ext counts towards the limit too */
    v2_msg_init(&m, V2_MSG_P2P_PREFS); /* type, mode, empty group: 3 bytes */
    m.ext = slice_make(big, V2_MSG_MAX - 3);
    T_EQ_INT(enc(&b, &m), 0);
    T_EQ_INT(b.len, V2_MSG_MAX);
    m.ext = slice_make(big, V2_MSG_MAX - 2);
    T_EQ_INT(enc(&b, &m), V2_MSG_TOO_BIG);
    m.ext = slice_make(NULL, 1);
    T_EQ_INT(enc(&b, &m), V2_MSG_LENGTH);
    buf_free(&b);

    /* NOSPACE: nothing appended, the buf keeps its contents */
    {
        buf small;
        buf_init(&small, 20);
        buf_puts(&small, "abc");
        v2_msg_init(&m, V2_MSG_TEXT);
        m.u.text.to.kind = V2_DEST_ALL;
        m.u.text.text = slice_cstr("this text is long enough");
        T_EQ_INT(v2_msg_encode(&small, &m), V2_MSG_NOSPACE);
        T_EQ_INT(small.len, 3);
        T_EQ_MEM(small.p, small.len, "abc");
        small.err = 0;
        m.u.text.text = slice_cstr("hi");
        T_EQ_INT(v2_msg_encode(&small, &m), 0);
        T_EQ_INT(small.len, 3 + 13);
        /* a buf already in error is refused */
        small.err = 1;
        T_EQ_INT(v2_msg_encode(&small, &m), V2_MSG_NOSPACE);
        buf_free(&small);
    }
}

/* ---- deterministic mutation round trip ---------------------------------------- */

enum { SEEDS = 256 }; /* room for every fixture */

typedef struct {
    unsigned char data[SEEDS][512];
    size_t len[SEEDS];
    size_t n;
} seeds;

static void collect_seed(const v2_fixture *fx, void *user)
{
    seeds *s = user;
    if (s->n < SEEDS && fx->hex_n <= sizeof s->data[0]) {
        memcpy(s->data[s->n], fx->hex, fx->hex_n);
        s->len[s->n++] = fx->hex_n;
    }
}

static uint32_t rnd(uint64_t *st)
{
    *st = *st * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(*st >> 33);
}

/* Whatever the decoder accepts re-encodes to the same bytes, and whatever it
 * rejects makes no difference to the next call (no state). */
static void test_mutations(void)
{
    static seeds s;
    unsigned char in[600];
    uint64_t st = 0x5eed;
    v2_msg m;
    buf b;
    int iter, ok = 0, bad = 0;
    T_CASE("v2 mutation round trip");
    memset(&s, 0, sizeof s);
    (void)v2fx_each(collect_seed, &s);
    T_CASE("v2 mutation round trip");
    T_ASSERT(s.n > 100 && s.n < SEEDS);
    if (s.n == 0)
        return;
    buf_init(&b, 2 * V2_MSG_MAX);
    for (iter = 0; iter < 60000; iter++) {
        size_t k = rnd(&st) % s.n, n = s.len[k], j, flips = 1 + rnd(&st) % 4;
        int r;
        memcpy(in, s.data[k], n);
        for (j = 0; j < flips; j++) {
            switch (rnd(&st) % 4) {
            case 0: in[rnd(&st) % n] ^= (unsigned char)(1u << (rnd(&st) % 8)); break;
            case 1: in[rnd(&st) % n] = (unsigned char)rnd(&st); break;
            case 2: n = 1 + rnd(&st) % n; break;
            default:
                if (n + 4 < sizeof in) {
                    in[n++] = (unsigned char)rnd(&st);
                }
                break;
            }
        }
        r = v2_msg_decode(bytes_of(in, n), &m);
        if (r == V2_MSG_OK) {
            ok++;
            buf_reset(&b);
            if (v2_msg_encode(&b, &m) != 0 || b.len != n || memcmp(b.p, in, n) != 0) {
                t_fail(__FILE__, __LINE__, "mutation %d: accepted input does not re-encode", iter);
                break;
            }
        } else {
            T_ASSERT(r == V2_MSG_UNKNOWN || (r < 0 && r >= V2_MSG_NOSPACE));
            bad++;
        }
    }
    T_ASSERT(ok > 1000);
    T_ASSERT(bad > 1000);
    buf_free(&b);
}

static void test_edge_host(void)
{
    static const char *const same[][2] = {{"syd.example.net", "syd.example.net"},
                                          {"203.0.113.7", "203.0.113.7"},
                                          {"2001:db8::1", "[2001-db8--1]"},
                                          {"::", "[--]"},
                                          {"::ffff:203.0.113.7", "[--ffff-203.0.113.7]"},
                                          {"a-b", "a-b"}};
    static const char *const bad[] = {"", "[", "[]", "[-]", "[2001-db8--1", "[syd-1]", "[2001-db8--1%25en0]"};
    char out[64], back[64];
    v2_msg m, r;
    uint8_t key[32];
    buf b;
    size_t i;
    T_CASE("v2: the host of an EDGE_LIST entry");
    memset(key, 5, sizeof key);
    buf_init(&b, V2_MSG_MAX);
    for (i = 0; i < sizeof same / sizeof same[0]; i++) {
        size_t n = strlen(same[i][1]);
        T_EQ_INT(v2_edge_host_put(out, sizeof out, same[i][0]), 0);
        T_EQ_STR(out, same[i][1]);
        T_EQ_INT(v2_edge_host_get(back, sizeof back, slice_cstr(out)), 0);
        T_EQ_STR(back, same[i][0]);
        T_EQ_INT(v2_edge_host_put(out, n, same[i][0]), -1); /* no room for the end */
        T_EQ_INT(v2_edge_host_put(out, n + 1u, same[i][0]), 0);
        v2_msg_init(&m, V2_MSG_EDGE_LIST);
        m.u.edge_list.count = 1;
        m.u.edge_list.sig = slice_make("", 0);
        m.u.edge_list.e[0].host = slice_cstr(out);
        m.u.edge_list.e[0].port = 6810;
        m.u.edge_list.e[0].key = slice_make((const char *)key, 32);
        buf_reset(&b);
        T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
        T_EQ_INT(v2_msg_decode(buf_slice(&b), &r), V2_MSG_OK);
        T_ASSERT(slice_eq_cstr(r.u.edge_list.e[0].host, same[i][1]));
    }
    T_EQ_INT(v2_edge_host_put(out, sizeof out, ""), -1);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(v2_edge_host_get(back, sizeof back, slice_cstr(bad[i])), -1);
    T_EQ_INT(v2_edge_host_get(back, 4, slice_cstr("abcd")), -1);
    buf_free(&b);
}

void suite_v2_msg(void)
{
    test_edge_host();
    test_varint();
    test_catalog();
    test_fixtures();
    test_fixture_fields();
    test_labels();
    test_text();
    test_classes();
    test_ranges();
    test_dest();
    test_tunnel_rules();
    test_radio_set();
    test_site_set();
    test_voice_rules();
    test_framing();
    test_mutations();
}
