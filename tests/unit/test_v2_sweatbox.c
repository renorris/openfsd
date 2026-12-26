/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox on the wire: the records of SWEATBOX_STATE against the golden
 * bytes of an independent encoder (tests/fixtures/v2/sweatbox.tsv), and an
 * operator's client (client/sweatbox.h) against a server that does as the
 * test says, on the simulated network. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"
#include "v2_fixture.h"

#include "client/client.h"
#include "client/sweatbox.h"
#include "core/buf.h"
#include "v2/msg.h"
#include "v2/sweatbox.h"

/* ---- records ----------------------------------------------------------------- */

typedef struct {
    char name[40];
    unsigned char b[600];
    size_t n;
} gold;

static gold g_gold[32];
static size_t g_ngold;

static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static void gold_load(void)
{
    static char line[4096];
    FILE *f = fopen(V2FX_DIR "sweatbox.tsv", "rb");
    g_ngold = 0;
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    while (fgets(line, sizeof line, f) != NULL && g_ngold < 32) {
        gold *g = &g_gold[g_ngold];
        char *hex = strchr(line, '\t'), *end = hex ? strchr(hex + 1, '\t') : NULL;
        if (line[0] == '#' || end == NULL)
            continue;
        memset(g, 0, sizeof *g);
        memcpy(g->name, line, (size_t)(hex - line) < sizeof g->name - 1u ? (size_t)(hex - line) : sizeof g->name - 1u);
        for (hex++; hex + 1 < end && g->n < sizeof g->b; hex += 2)
            g->b[g->n++] = (unsigned char)(hex_digit(hex[0]) << 4 | hex_digit(hex[1]));
        g_ngold++;
    }
    fclose(f);
    T_ASSERT(g_ngold >= V2_SBX_K_ROUTE);
}

static slice gold_of(const char *name)
{
    size_t i;
    for (i = 0; i < g_ngold; i++)
        if (strcmp(g_gold[i].name, name) == 0)
            return slice_make((const char *)g_gold[i].b, g_gold[i].n);
    t_fail(__FILE__, __LINE__, "no record %s", name);
    return slice_make("", 0);
}

/* The one record of a golden row. */
static v2_sbx_record rec_of(const char *name)
{
    v2_sbx_record r;
    size_t at = 0;
    memset(&r, 0, sizeof r);
    T_EQ_INT(v2_sbx_next(gold_of(name), &at, &r), 1);
    return r;
}

static void test_golden(void)
{
    v2_sbx_record r;
    unsigned seen = 0;
    size_t i;
    buf b;
    T_CASE("sweatbox records: golden");
    buf_init(&b, V2_SBX_BODY_MAX);
    for (i = 0; i < g_ngold; i++) {
        slice s = slice_make((const char *)g_gold[i].b, g_gold[i].n);
        size_t at = 0;
        T_EQ_INT(v2_sbx_next(s, &at, &r), 1);
        T_EQ_INT(at, s.n);
        seen |= 1u << r.kind;
        buf_reset(&b);
        T_EQ_INT(v2_sbx_put(&b, &r), 0);
        if (b.len != s.n || memcmp(b.p, s.p, s.n) != 0)
            t_fail(__FILE__, __LINE__, "%s: other bytes", g_gold[i].name);
        T_EQ_INT(v2_sbx_next(s, &at, &r), 0);
    }
    T_EQ_INT(seen, 0x7FEu); /* kinds 1 to 10 */
    buf_free(&b);

    T_CASE("sweatbox records: values");
    r = rec_of("server-on");
    T_ASSERT(r.u.server.enabled && !r.u.server.forced && r.u.server.may_operate && !r.u.server.may_admin);
    T_EQ_INT(r.u.server.min_rating, 8);
    T_EQ_INT(r.u.server.max_sessions, 16);
    T_EQ_INT(r.u.server.max_aircraft, 200);
    r = rec_of("session-dublin");
    T_EQ_INT(r.u.session.id, 1);
    T_EQ_STR(r.u.session.name, "Evening class");
    T_EQ_STR(r.u.session.icao, "EIDW");
    T_EQ_STR(r.u.session.airport, "EIDW");
    T_EQ_STR(r.u.session.owner, "EIDW_I_TWR");
    T_EQ_INT(r.u.session.owner_cid, 1000001);
    T_ASSERT(!r.u.session.paused && r.u.session.mine && r.u.session.delete_parked && r.u.session.spacing);
    T_EQ_INT(r.u.session.reports, 0);
    T_EQ_INT(r.u.session.elapsed_s, 754);
    T_EQ_INT(r.u.session.arrivals, 3);
    T_EQ_INT(r.u.session.departures, 5);
    T_EQ_INT(r.u.session.aircraft, 12);
    T_EQ_INT(r.u.session.waiting, 4);
    T_EQ_INT(r.u.session.next_s, 46);
    T_EQ_INT(r.u.session.freq_khz, 136975);
    T_EQ_INT(r.u.session.rewind_s, 750);
    T_EQ_STR(r.u.session.operators, "EIDW_I_TWR ABC_SUP");
    T_EQ_INT(rec_of("current").u.id, 1);
    T_EQ_INT(rec_of("session-gone").u.id, 300);
    r = rec_of("aircraft-pattern");
    T_ASSERT(r.u.ac.session == v2fx_session("GBOZI"));
    T_EQ_STR(r.u.ac.callsign, "GBOZI");
    T_EQ_STR(r.u.ac.type, "C172/G");
    T_ASSERT(r.u.ac.engine == 'P' && r.u.ac.weight == 'S' && r.u.ac.rules == 'V');
    T_EQ_STR(r.u.ac.remarks, "Pilot S\xC3\xA9" "an, 1\xC2\xBA solo");
    T_EQ_INT(r.u.ac.squawk, 1200);
    T_EQ_INT(r.u.ac.xpdr, 2);
    T_EQ_INT(r.u.ac.lat_e7, -1);
    T_EQ_INT(r.u.ac.lon_e7, -1800000000);
    T_EQ_INT(r.u.ac.alt_ft, -11);
    T_EQ_INT(r.u.ac.vs_fpm, -700);
    T_EQ_INT(r.u.ac.gs_kt, 65);
    T_EQ_INT(r.u.ac.hdg, 360);
    T_EQ_INT(r.u.ac.track, 278);
    T_EQ_INT(r.u.ac.st, 13);
    T_EQ_STR(r.u.ac.status, "Left base for 28R");
    T_EQ_STR(r.u.ac.runway, "28R");
    T_EQ_INT(r.u.ac.want_hdg, 250);
    T_EQ_INT(r.u.ac.want_alt, 1000);
    T_EQ_INT(r.u.ac.want_kt, 70);
    T_EQ_INT(r.u.ac.landing, 1);
    T_EQ_INT(r.u.ac.traffic, -1);
    r = rec_of("aircraft-holding");
    T_EQ_STR(r.u.ac.dep, "EIDW");
    T_EQ_STR(r.u.ac.arr, "KJFK");
    T_EQ_INT(r.u.ac.cruise_ft, 35000);
    T_EQ_STR(r.u.ac.route, "SUROX DCT 54N015W");
    T_EQ_STR(r.u.ac.todo, "Taxi to 28L via A B");
    T_EQ_STR(r.u.ac.hold_short, "28L");
    T_EQ_STR(r.u.ac.on, "B");
    T_ASSERT(r.u.ac.on_ground && !r.u.ac.helo && !r.u.ac.cleared_takeoff);
    T_EQ_INT(r.u.ac.want_hdg, -1);
    T_EQ_INT(r.u.ac.way, 7);
    T_EQ_INT(r.u.ac.way_ft, 2310);
    T_EQ_INT(r.u.ac.way_held, 2);
    r = rec_of("route");
    T_ASSERT(r.u.route.session == v2fx_session("AAL123"));
    T_EQ_INT(r.u.route.way, 7);
    T_EQ_INT(r.u.route.length_ft, 2580);
    T_EQ_INT(r.u.route.back, 1);
    T_EQ_INT(r.u.route.npoint, 5);
    T_EQ_INT(r.u.route.point[0].lat_e7, 534250000);
    T_EQ_INT(r.u.route.point[4].lon_e7, -62709000);
    T_EQ_INT(r.u.route.nhold, 2);
    T_EQ_INT(r.u.route.hold[0].at, 2);
    T_EQ_STR(r.u.route.hold[0].name, "34");
    T_EQ_STR(r.u.route.hold[1].name, "28L");
    T_ASSERT(rec_of("gone").u.gone == v2fx_session("AAL123"));
    r = rec_of("file-scenario");
    T_EQ_INT(r.u.file.kind, V2_SBX_F_SCENARIO);
    T_EQ_STR(r.u.file.name, "EIDW morning (2)");
    T_EQ_STR(r.u.file.owner, "Jane Roe");
    T_EQ_INT(r.u.file.size, 7178);
    T_EQ_INT(r.u.file.aircraft, 23);
    T_ASSERT(r.u.file.changed == 1798000000u && r.u.file.mine);
    r = rec_of("file-gone");
    T_EQ_INT(r.u.file.kind, V2_SBX_F_SCENARIO);
    T_EQ_STR(r.u.file.name, "EIDW morning (2)");
}

static void test_lenient(void)
{
    v2_sbx_record r;
    slice g = gold_of("server-on");
    size_t at = 0, i, k;
    char c[64];
    buf b;
    T_CASE("sweatbox records: other versions");
    buf_init(&b, V2_SBX_BODY_MAX);
    /* a kind nobody knows, a RESET with fields, a SERVER with two more bytes
     * and one with only its first two fields */
    buf_put(&b, "\x3F\x03" "abc" "\x09\x01" "x", 8);
    buf_putc(&b, 1);
    buf_putc(&b, (char)(g.p[1] + 2));
    buf_put(&b, g.p + 2, g.n - 2);
    buf_put(&b, "zz" "\x01\x02\x01\x01", 6);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.kind, V2_SBX_K_RESET);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.server.max_aircraft, 200);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_ASSERT(r.u.server.enabled && r.u.server.forced);
    T_EQ_INT(r.u.server.max_aircraft, 0);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 0);

    T_CASE("sweatbox records: broken");
    /* cut anywhere: never a crash, and never a record longer than the body */
    for (i = 0; i < g_ngold; i++)
        for (k = 0; k < g_gold[i].n; k++) {
            at = 0;
            T_ASSERT(v2_sbx_next(slice_make((const char *)g_gold[i].b, k), &at, &r) == (k == 0 ? 0 : -1));
        }
    /* a string longer than its record, control characters, a number too large */
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x02\x03\x01\x20x", 5), &at, &r), -1);
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x02\x03\x01\x01\x07", 5), &at, &r), -1);
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x03\x05\xFF\xFF\xFF\xFF\x7F", 7), &at, &r), -1);

    T_CASE("sweatbox records: text is cut at a character");
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_SESSION;
    r.u.session.id = 1;
    memset(r.u.session.name, 'a', 31);
    memcpy(r.u.session.name + 31, "\xC3\xA9", 2); /* no room for its NUL either */
    memcpy(r.u.session.icao, "E\xFFI\x01", 5);
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    at = 0;
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(strlen(r.u.session.name), 31);
    T_EQ_STR(r.u.session.icao, "E?I?");
    /* a newer writer's longer text: cut on reading */
    memset(c, 'x', sizeof c);
    buf_reset(&b);
    buf_put(&b, "\x02\x2A\x01\x28", 4);
    buf_put(&b, c, 40);
    at = 0;
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(strlen(r.u.session.name), 32);

    T_CASE("sweatbox records: lists");
    /* as long as they can be */
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_ROUTE;
    r.u.route.npoint = V2_SBX_ROUTE_POINTS;
    r.u.route.point[V2_SBX_ROUTE_POINTS - 1u].lat_e7 = -5;
    r.u.route.nhold = V2_SBX_ROUTE_HOLDS;
    memset(r.u.route.hold[V2_SBX_ROUTE_HOLDS - 1u].name, 'x', sizeof r.u.route.hold[0].name - 1u);
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    at = 0;
    memset(&r, 0, sizeof r);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.route.npoint, V2_SBX_ROUTE_POINTS);
    T_EQ_INT(r.u.route.point[V2_SBX_ROUTE_POINTS - 1u].lat_e7, -5);
    T_EQ_INT(r.u.route.nhold, V2_SBX_ROUTE_HOLDS);
    T_EQ_INT(strlen(r.u.route.hold[V2_SBX_ROUTE_HOLDS - 1u].name), sizeof r.u.route.hold[0].name - 1u);
    /* one more point, of a newer server: left out; and a count that is larger than the record */
    buf_reset(&b);
    buf_put(&b, "\x0A", 1);
    {
        size_t body = 8u + 3u + 2u + 8u * (V2_SBX_ROUTE_POINTS + 1u) + 1u, n = V2_SBX_ROUTE_POINTS + 1u;
        char zero[8] = {0};
        buf_putc(&b, (char)(0x80u | (body & 0x7Fu)));
        buf_putc(&b, (char)(body >> 7));
        buf_put(&b, zero, 8);
        buf_put(&b, "\x01\x02\x00", 3);
        buf_putc(&b, (char)(0x80u | (n & 0x7Fu)));
        buf_putc(&b, (char)(n >> 7));
        for (k = 0; k < n; k++)
            buf_put(&b, zero, 8);
        buf_putc(&b, 0);
    }
    at = 0;
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.route.npoint, V2_SBX_ROUTE_POINTS);
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x0A\x0E" "\0\0\0\0\0\0\0\0" "\x01\x02\x00\xFF\x7F\x00", 16), &at, &r), -1);

    T_CASE("sweatbox records: a body has a limit");
    r = rec_of("aircraft-holding");
    buf_reset(&b);
    for (k = 0; v2_sbx_put(&b, &r) == 0; k++)
        i = b.len;
    T_ASSERT(k > 10 && b.len == i && !b.err);
    for (at = 0; v2_sbx_next(buf_slice(&b), &at, &r) == 1; k--)
        ;
    T_EQ_INT(k, 0);
    r.kind = 77;
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), -1);
    buf_free(&b);
}

static void test_names(void)
{
    static const char *const good[] = {"EIDW", "EIDW morning (2)", "a", "v1.2-final_x"};
    static const char *const bad[] = {"", " a", "a ", ".a", "a.", "a/b", "a\\b", "a\nb", "\xC3\xA9", "a:b", "a*"};
    char z[50];
    size_t i;
    T_CASE("sweatbox: file names");
    for (i = 0; i < sizeof good / sizeof good[0]; i++)
        T_ASSERT(v2_sbx_filename_ok(slice_cstr(good[i])));
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_ASSERT(!v2_sbx_filename_ok(slice_cstr(bad[i])));
    memset(z, 'x', sizeof z);
    T_ASSERT(v2_sbx_filename_ok(slice_make(z, V2_SBX_FILENAME_MAX)));
    T_ASSERT(!v2_sbx_filename_ok(slice_make(z, V2_SBX_FILENAME_MAX + 1u)));
}

/* What the catalog's field table cannot say: a piece lies inside its file. */
static void test_file_message(void)
{
    v2_msg m;
    buf b;
    T_CASE("SWEATBOX_FILE: a piece lies inside its file");
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = 1;
    m.u.sbx_file.op = V2_SBX_OP_PUT;
    m.u.sbx_file.kind = V2_SBX_F_AIRPORT;
    m.u.sbx_file.name = slice_cstr("EIDW");
    m.u.sbx_file.total = 10;
    m.u.sbx_file.offset = 6;
    m.u.sbx_file.data = slice_cstr("1234");
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    m.u.sbx_file.offset = 7;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.offset = V2_SBX_FILE_MAX;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.op = V2_SBX_OP_GET;
    m.u.sbx_file.offset = m.u.sbx_file.total = 0;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.data.n = 0;
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    buf_free(&b);
}

/* ---- an operator's client ------------------------------------------------------ */

#define SEC 1000000u

/* What the server under test got: the newest messages. */
typedef struct {
    sim sm;
    tp_endpoint *ep;
    tp_conn *conn;
    uint64_t caps;        /* what it says it can do */
    uint64_t session;
    int logins, mute;     /* mute: it does not answer a `watch` */
    uint32_t cmd;         /* the newest SWEATBOX_COMMAND but `watch` */
    uint64_t cmd_ac;
    char line[256];
    int watches;
    uint32_t watch;
    char *put;            /* what PUT pieces brought */
    size_t put_n, put_total, pieces;
    uint32_t put_id, get_id;
    char get_name[64];
    uint8_t put_kind;
    uint64_t put_first, put_last; /* sim times */
    size_t cmd_after;     /* pieces here when the newest command came */
    v2c *c;
    sbxc *s;
    int online;
} fake;

static long long ms_of(const fake *f) { return (long long)(f->sm.now / 1000u); }

static void f_send(fake *f, const v2_msg *m)
{
    buf b;
    buf_init(&b, V2_MSG_MAX);
    T_EQ_INT(v2_msg_encode(&b, m), V2_MSG_OK);
    T_ASSERT(f->conn != NULL && tp_conn_send_message(f->conn, b.p, b.len) == 0);
    buf_free(&b);
}

static void f_reply(fake *f, uint32_t id, uint8_t kind, uint64_t ac, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_REPLY);
    m.u.sbx_reply.id = id;
    m.u.sbx_reply.kind = kind;
    m.u.sbx_reply.aircraft = ac;
    m.u.sbx_reply.text = slice_cstr(text);
    f_send(f, &m);
}

/* Golden records, one body: names with a blank between. */
static void f_state(fake *f, const char *names)
{
    v2_msg m;
    buf b;
    slice rest = slice_cstr(names), w;
    buf_init(&b, V2_SBX_BODY_MAX);
    while (rest.n > 0) {
        char z[40];
        size_t k = 0;
        while (k < rest.n && rest.p[k] != ' ')
            k++;
        w = gold_of((memcpy(z, rest.p, k), z[k] = '\0', z));
        buf_put(&b, w.p, w.n);
        rest = slice_drop(rest, k < rest.n ? k + 1u : k);
    }
    v2_msg_init(&m, V2_MSG_SWEATBOX_STATE);
    m.u.sbx_state.body = buf_slice(&b);
    f_send(f, &m);
    buf_free(&b);
}

static void f_file(fake *f, uint32_t id, uint8_t op, const char *name, const char *data, size_t total, size_t off, size_t n)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = id;
    m.u.sbx_file.op = op;
    m.u.sbx_file.kind = V2_SBX_F_AIRPORT;
    m.u.sbx_file.name = slice_cstr(name);
    m.u.sbx_file.total = (uint32_t)total;
    m.u.sbx_file.offset = (uint32_t)off;
    m.u.sbx_file.data = slice_make(data + off, n);
    f_send(f, &m);
}

static void f_message(fake *f, slice b)
{
    v2_msg m, r;
    if (v2_msg_decode(b, &m) != V2_MSG_OK) {
        t_fail(__FILE__, __LINE__, "the client sent a message that does not decode");
        return;
    }
    switch (m.type) {
    case V2_MSG_LOGIN:
        f->logins++;
        v2_msg_init(&r, V2_MSG_SERVER_INFO);
        r.u.server_info.version = 2;
        r.u.server_info.software = slice_cstr("fake");
        r.u.server_info.caps = f->caps;
        f_send(f, &r);
        v2_msg_init(&r, V2_MSG_LOGIN_RESULT);
        r.u.login_result.result = V2_EC_OK;
        r.u.login_result.session = f->session;
        f_send(f, &r);
        v2_msg_init(&r, V2_MSG_RESUME_TOKEN);
        r.u.resume_token.token = slice_cstr("0123456789abcdef");
        r.u.resume_token.lifetime_s = 600;
        f_send(f, &r);
        break;
    case V2_MSG_SWEATBOX_COMMAND:
        if (slice_eq_cstr(m.u.sbx_command.line, "watch")) {
            f->watches++;
            f->watch = m.u.sbx_command.id;
            if (!f->mute) {
                f_state(f, "server-on session-dublin session-new current aircraft-pattern aircraft-holding file-scenario");
                f_file(f, 0, V2_SBX_OP_LIVE, "EIDW", "{\"icao\": \"EIDW\"}", 16, 0, 10);
                f_file(f, 0, V2_SBX_OP_LIVE, "EIDW", "{\"icao\": \"EIDW\"}", 16, 10, 6);
                f_reply(f, f->watch, V2_SBX_R_OK, 0, "");
            }
            break;
        }
        f->cmd = m.u.sbx_command.id;
        f->cmd_ac = m.u.sbx_command.aircraft;
        f->cmd_after = f->pieces;
        snprintf(f->line, sizeof f->line, "%.*s", (int)m.u.sbx_command.line.n, m.u.sbx_command.line.p);
        break;
    case V2_MSG_SWEATBOX_FILE: {
        const v2_sweatbox_file *x = &m.u.sbx_file;
        if (x->op == V2_SBX_OP_GET) {
            f->get_id = x->id;
            snprintf(f->get_name, sizeof f->get_name, "%.*s", (int)x->name.n, x->name.p);
            break;
        }
        T_EQ_INT(x->op, V2_SBX_OP_PUT);
        if (x->offset == 0) {
            free(f->put);
            f->put = malloc(x->total);
            f->put_n = 0;
            f->pieces = 0;
            f->put_total = x->total;
            f->put_id = x->id;
            f->put_kind = x->kind;
            f->put_first = f->sm.now;
        }
        T_ASSERT(f->put != NULL && x->id == f->put_id && x->offset == f->put_n && x->total == f->put_total);
        if (f->put == NULL || x->offset != f->put_n)
            break;
        memcpy(f->put + x->offset, x->data.p, x->data.n);
        f->put_n += x->data.n;
        f->put_last = f->sm.now;
        f->pieces++;
        break;
    }
    default: break;
    }
}

static void f_event(void *ud, const tp_event *ev)
{
    fake *f = ud;
    if (ev->type == TP_EV_ESTABLISHED)
        f->conn = ev->conn;
    else if (ev->type == TP_EV_MESSAGE)
        f_message(f, slice_make((const char *)ev->data, ev->len));
    else if (ev->type == TP_EV_CLOSED && ev->conn == f->conn)
        f->conn = NULL;
}

static void f_cev(void *ud, v2c *c, const v2c_event *ev)
{
    fake *f = ud;
    if (ev->type == V2C_EV_ONLINE) {
        f->online = 1;
        sbxc_online(f->s, c, v2c_server_caps(c), ms_of(f));
    } else if (ev->type == V2C_EV_OFFLINE || ev->type == V2C_EV_FAILOVER) {
        f->online = 0;
        sbxc_offline(f->s);
    } else if (ev->type == V2C_EV_MESSAGE) {
        (void)sbxc_message(f->s, ev->msg, ms_of(f));
    }
}

static uint64_t f_pump(sim *sm, sim_node *n, uint64_t now)
{
    fake *f = n->ud;
    (void)sm;
    (void)v2c_poll(f->c, now);
    sbxc_poll(f->s, f->c, ms_of(f));
    return now + 20000u;
}

static void f_run(fake *f, unsigned ms) { (void)sim_run(&f->sm, f->sm.now + (uint64_t)ms * 1000u, NULL, NULL); }

static void f_init(fake *f, uint64_t caps, uint64_t delay_us)
{
    tp_config tc;
    v2c_config cc;
    tp_peer peer;
    noise_keypair key;
    uint8_t priv[32];
    sim_node *n;
    size_t i;
    memset(f, 0, sizeof *f);
    sim_init(&f->sm, 42);
    f->sm.now = 5u * SEC;
    f->caps = caps;
    f->session = 77;
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 5u + 3u);
    noise_keypair_from_private(&key, priv);
    tp_config_default(&tc);
    tc.static_key = key;
    tc.accept_incoming = 1;
    tc.random = sim_random_cb;
    tc.random_ud = &f->sm;
    tc.on_event = f_event;
    tc.ud = f;
    f->ep = tp_endpoint_new(&tc, f->sm.now);
    memset(&peer, 0, sizeof peer);
    peer.addr = sim_addr4(10, 0, 0, 1, 6810);
    memcpy(peer.pub, key.pub, 32);
    n = sim_add(&f->sm, f->ep, &peer.addr, 0);
    n->out.delay_us = delay_us;
    f->s = sbxc_new();
    v2c_config_defaults(&cc);
    cc.servers[0] = peer;
    cc.nservers = 1;
    cc.cid = 1000;
    cc.secret = "pw";
    cc.label = "EIDW_I_TWR";
    cc.role = V2_ROLE_ATC;
    cc.rating = 5;
    cc.caps = V2C_CAPS | V2_CAP_SWEATBOX;
    cc.reconnect = 1;
    cc.random = sim_random_cb;
    cc.random_ud = &f->sm;
    cc.on_event = f_cev;
    cc.ud = f;
    f->c = v2c_new(&cc, f->sm.now);
    T_ASSERT(f->ep != NULL && f->c != NULL && f->s != NULL);
    {
        tp_addr a = sim_addr4(10, 0, 0, 2, 5000);
        n = sim_add(&f->sm, v2c_endpoint(f->c), &a, 0);
        n->out.delay_us = delay_us;
        n->pump = f_pump;
        n->ud = f;
    }
    T_EQ_INT(v2c_start(f->c, f->sm.now), 0);
    f_run(f, 1000);
}

static void f_free(fake *f)
{
    v2c_free(f->c);
    sbxc_free(f->s);
    tp_endpoint_free(f->ep);
    sim_free(&f->sm);
    free(f->put);
}

/* The newest line of the conversation. */
static const sbxc_line *newest(const fake *f)
{
    static const sbxc_line none;
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(f->s, 0, l, SBXC_LINES);
    return n ? l[n - 1u] : &none;
}

static void test_view(void)
{
    fake *f = calloc(1, sizeof *f);
    const sbxc_view *v;
    const sbxc_line *l[8];
    uint32_t id, gen;
    uint64_t a1 = v2fx_session("AAL123"), a2 = v2fx_session("GBOZI");
    T_CASE("sbxc: everything after `watch`");
    if (f == NULL)
        return;
    f_init(f, V2_CAP_SWEATBOX, 10000);
    v = sbxc_get(f->s);
    T_EQ_INT(f->watches, 1);
    T_EQ_INT(v->state, SBXC_READY);
    T_EQ_INT(v->server.max_aircraft, 200);
    T_EQ_INT(v->nsessions, 2);
    T_ASSERT(sbxc_current(f->s) != NULL && strcmp(sbxc_current(f->s)->name, "Evening class") == 0);
    T_EQ_INT(v->nac, 2);
    T_EQ_STR(v->ac[0].callsign, "AAL123"); /* by callsign, though it came second */
    T_ASSERT(sbxc_aircraft(f->s, a2) == &v->ac[1] && sbxc_by_callsign(f->s, "GBOZI") == &v->ac[1]);
    T_ASSERT(sbxc_aircraft(f->s, 1) == NULL && sbxc_by_callsign(f->s, "X") == NULL);
    T_EQ_INT(v->nfiles, 1);
    T_EQ_INT(v->airport_len, 16);
    T_EQ_STR(v->airport, "{\"icao\": \"EIDW\"}");
    T_EQ_INT(v->airport_gen, 1);
    T_EQ_INT(sbxc_lines(f->s, 0, l, 8), 0); /* the answer to `watch` is not conversation */

    T_CASE("sbxc: the way an aircraft taxies");
    T_ASSERT(sbxc_route(f->s, a1) == NULL);
    f_state(f, "route");
    f_run(f, 100);
    T_ASSERT(sbxc_route(f->s, a1) != NULL && sbxc_route(f->s, a1)->npoint == 5 && sbxc_route(f->s, a2) == NULL);
    f_state(f, "gone");
    f_run(f, 100);
    T_ASSERT(sbxc_route(f->s, a1) == NULL);
    f_state(f, "route aircraft-holding"); /* before it, too */
    f_run(f, 100);
    T_ASSERT(sbxc_route(f->s, a1) != NULL);

    T_CASE("sbxc: changes");
    gen = v->gen;
    f_state(f, "gone file-gone session-gone");
    f_run(f, 100);
    T_ASSERT(v->gen != gen);
    T_EQ_INT(v->nac, 1);
    T_EQ_INT(v->nfiles, 0);
    T_EQ_INT(v->nsessions, 1);
    f_state(f, "aircraft-holding");
    f_run(f, 100);
    T_EQ_INT(v->nac, 2);
    f_state(f, "reset");
    f_run(f, 100);
    T_EQ_INT(v->nac, 0);
    f_state(f, "aircraft-holding current-none");
    f_run(f, 100);
    T_ASSERT(sbxc_current(f->s) == NULL && v->nac == 0 && v->airport == NULL && v->airport_gen == 2);
    f_state(f, "current aircraft-holding");
    f_run(f, 100);

    T_CASE("sbxc: commands and answers");
    T_EQ_INT(sbxc_command(f->s, f->c, 0, "   ", ms_of(f)), 0);
    id = sbxc_command(f->s, f->c, a1, " taxi a b 28l ", ms_of(f));
    T_ASSERT(id != 0 && sbxc_pending(f->s, id));
    f_run(f, 100);
    T_EQ_STR(f->line, "taxi a b 28l");
    T_ASSERT(f->cmd == id && f->cmd_ac == a1);
    f_reply(f, id, V2_SBX_R_LINE, a1, "one");
    f_run(f, 100);
    T_ASSERT(sbxc_pending(f->s, id));
    f_reply(f, id, V2_SBX_R_OK, a1, "two");
    f_reply(f, 0, V2_SBX_R_REPORT, a1, "Holding short of 28L.");
    f_run(f, 100);
    T_ASSERT(!sbxc_pending(f->s, id));
    T_EQ_INT(sbxc_lines(f->s, 0, l, 8), 4);
    T_ASSERT(l[0]->kind == 0 && l[0]->cmd == id && l[0]->seq == 1);
    T_EQ_STR(l[0]->text, "taxi a b 28l");
    T_EQ_STR(l[0]->callsign, "AAL123");
    T_ASSERT(l[2]->kind == V2_SBX_R_OK && l[3]->kind == V2_SBX_R_REPORT && l[3]->cmd == 0);
    T_EQ_INT(sbxc_lines(f->s, 3, l, 8), 1);
    T_EQ_INT(l[0]->seq, 4);
    T_EQ_INT(sbxc_lines(f->s, 4, l, 8), 0);
    T_EQ_INT(sbxc_lines(f->s, 99, l, 8), 0);
    /* no answer: it makes one up */
    id = sbxc_command(f->s, f->c, 0, "sessions", ms_of(f));
    f_run(f, 14000);
    T_ASSERT(sbxc_pending(f->s, id));
    f_run(f, 1500);
    T_ASSERT(!sbxc_pending(f->s, id));
    T_ASSERT(newest(f)->kind == V2_SBX_R_ERROR && newest(f)->cmd == id);
    /* too many lines: the oldest go, the numbers stay */
    {
        int i;
        for (i = 0; i < 1100; i++) {
            f_reply(f, 0, V2_SBX_R_NOTICE, 0, "x");
            if (i % 50 == 0)
                f_run(f, 50);
        }
        f_run(f, 500);
        T_EQ_INT(newest(f)->seq, 6 + 1100);
        T_EQ_INT(sbxc_lines(f->s, 0, l, 1), 1);
        T_EQ_INT(l[0]->seq, 6 + 1100 - SBXC_LINES + 1);
    }

    T_CASE("sbxc: switched off, and on again");
    f_state(f, "server-off");
    f_run(f, 100);
    T_EQ_INT(v->state, SBXC_OFF);
    T_ASSERT(v->nsessions == 0 && v->current == 0 && v->nac == 0);

    T_CASE("sbxc: a new connection");
    f_state(f, "server-on session-dublin current aircraft-holding");
    f_run(f, 100);
    T_EQ_INT(v->nac, 1);
    id = sbxc_command(f->s, f->c, 0, "who", ms_of(f));
    f->mute = 1;
    tp_conn_close(f->conn, TP_CLOSE_APP, "go away");
    f_run(f, 100);
    T_ASSERT(!f->online && !sbxc_pending(f->s, id) && newest(f)->kind == V2_SBX_R_ERROR);
    T_EQ_INT(sbxc_command(f->s, f->c, 0, "who", ms_of(f)), 0);
    f_run(f, 8000);
    T_ASSERT(f->online);
    T_EQ_INT(v->state, SBXC_UNKNOWN);
    T_EQ_INT(v->nac, 1);         /* what was, until the answer */
    f->mute = 0;
    f_run(f, 16000);             /* and it asks again */
    T_EQ_INT(v->state, SBXC_READY);
    T_EQ_INT(v->nac, 2);
    f_free(f);

    T_CASE("sbxc: a server without a sweatbox");
    f_init(f, 0, 10000);
    T_EQ_INT(sbxc_get(f->s)->state, SBXC_UNSUPPORTED);
    T_ASSERT(f->watches == 0 && sbxc_command(f->s, f->c, 0, "who", ms_of(f)) == 0);
    T_ASSERT(sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "X", "x", 1, ms_of(f)) == 0);
    f_free(f);
    free(f);
}

static void test_transfers(void)
{
    fake *f = calloc(1, sizeof *f);
    char *big = malloc(V2_SBX_FILE_MAX), *got = NULL;
    size_t i, n = 0, done, all;
    uint32_t id, id2, id3;
    uint64_t seq;
    T_CASE("sbxc: an upload");
    if (f == NULL || big == NULL) {
        free(f);
        free(big);
        return;
    }
    for (i = 0; i < V2_SBX_FILE_MAX; i++)
        big[i] = (char)(' ' + i * 7u % 90u);
    f_init(f, V2_CAP_SWEATBOX, 20000);
    T_EQ_INT(sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "a/b", big, 10, ms_of(f)), 0);
    T_EQ_INT(sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "a", big, V2_SBX_FILE_MAX + 1u, ms_of(f)), 0);
    id = sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", big, V2_SBX_FILE_MAX, ms_of(f));
    id2 = sbxc_upload(f->s, f->c, V2_SBX_F_SCENARIO, "Morning", "abc", 3, ms_of(f));
    T_ASSERT(id != 0 && id2 != 0 && id != id2);
    f_run(f, 1000);
    T_ASSERT(sbxc_progress(f->s, id, &done, &all) && done > 0 && done < all && all == V2_SBX_FILE_MAX);
    T_ASSERT(sbxc_progress(f->s, id2, &done, &all) && done == 0); /* waits */
    /* a command typed meanwhile does not wait for the file */
    {
        size_t before = f->pieces;
        id3 = sbxc_command(f->s, f->c, 0, "who", ms_of(f));
        f_run(f, 200);
        T_EQ_INT(f->cmd, id3);
        T_ASSERT(f->cmd_after <= before + 4u);
    }
    f_run(f, 9000);
    T_EQ_INT(f->put_n, V2_SBX_FILE_MAX);
    T_ASSERT(f->put_n == V2_SBX_FILE_MAX && memcmp(f->put, big, V2_SBX_FILE_MAX) == 0);
    T_EQ_INT(f->put_kind, V2_SBX_F_AIRPORT);
    /* never above the server's limit: 40 at once, 40 a second */
    T_ASSERT((f->put_last - f->put_first) / 1000u >= (f->pieces - 40u) * 1000u / 40u);
    T_ASSERT(sbxc_pending(f->s, id));
    f_reply(f, id, V2_SBX_R_OK, 0, "Stored.");
    f_run(f, 200);
    T_ASSERT(!sbxc_pending(f->s, id));
    T_EQ_INT(f->put_id, id2); /* the next one went */
    T_EQ_INT(f->put_n, 3);
    f_reply(f, id2, V2_SBX_R_ERROR, 0, "Not a scenario.");
    f_run(f, 200);
    T_ASSERT(!sbxc_pending(f->s, id2) && newest(f)->kind == V2_SBX_R_ERROR);

    T_CASE("sbxc: a download");
    id = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", ms_of(f));
    f_run(f, 100);
    T_ASSERT(id != 0 && f->get_id == id);
    T_EQ_STR(f->get_name, "EIDW");
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 0, 7000);
    f_run(f, 100);
    T_ASSERT(sbxc_progress(f->s, id, &done, &all) && done == 7000 && all == 10000);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 7000, 3000);
    f_run(f, 100);
    T_ASSERT(!sbxc_take(f->s, id, &got, &n)); /* the last word is the reply's */
    f_reply(f, id, V2_SBX_R_OK, 0, "");
    f_run(f, 100);
    T_ASSERT(sbxc_take(f->s, id, &got, &n));
    T_ASSERT(n == 10000 && got != NULL && memcmp(got, big, n) == 0 && got[n] == '\0');
    free(got);
    T_ASSERT(!sbxc_take(f->s, id, &got, &n));
    /* a hole in it, nothing at all, and an answer too early */
    id = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", ms_of(f));
    f_run(f, 100);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 0, 7000);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 7001, 2000);
    f_run(f, 100);
    T_ASSERT(!sbxc_pending(f->s, id) && newest(f)->kind == V2_SBX_R_ERROR);
    id = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", ms_of(f));
    f_run(f, 100);
    f_reply(f, id, V2_SBX_R_OK, 0, "");
    f_run(f, 100);
    T_ASSERT(!sbxc_pending(f->s, id) && newest(f)->kind == V2_SBX_R_ERROR);
    id = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", ms_of(f));
    f_run(f, 15500);
    T_ASSERT(!sbxc_pending(f->s, id) && newest(f)->cmd == id && newest(f)->kind == V2_SBX_R_ERROR);
    /* pieces nobody asked for */
    f_file(f, 12345, V2_SBX_OP_DATA, "EIDW", big, 10, 0, 10);
    f_run(f, 100);
    T_ASSERT(!sbxc_take(f->s, 12345, &got, &n));

    T_CASE("sbxc: an upload is given up");
    id = sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", big, V2_SBX_FILE_MAX, ms_of(f));
    id2 = sbxc_upload(f->s, f->c, V2_SBX_F_SCENARIO, "Morning", "abc", 3, ms_of(f));
    f_run(f, 1000);
    T_EQ_INT(sbxc_cancel(f->s, id, ms_of(f)), 0);
    T_ASSERT(!sbxc_pending(f->s, id) && newest(f)->cmd == id && newest(f)->kind == V2_SBX_R_ERROR);
    T_EQ_INT(sbxc_cancel(f->s, id, ms_of(f)), -1);
    seq = newest(f)->seq;
    f_reply(f, id, V2_SBX_R_LINE, 0, "Line 3: no such thing."); /* late words about it */
    f_reply(f, id, V2_SBX_R_ERROR, 0, "Not all of it came.");
    f_run(f, 1000);
    T_ASSERT(newest(f)->seq == seq && !sbxc_pending(f->s, id) && !sbxc_progress(f->s, id, &done, &all));
    T_ASSERT(f->put_id == id2 && f->put_n == 3 && memcmp(f->put, "abc", 3) == 0); /* the next one goes, whole */
    T_EQ_INT(sbxc_cancel(f->s, id2, ms_of(f)), -1); /* the server has it */
    T_ASSERT(sbxc_pending(f->s, id2));
    f_reply(f, id2, V2_SBX_R_OK, 0, "Stored.");
    f_run(f, 100);
    T_ASSERT(!sbxc_pending(f->s, id2) && newest(f)->cmd == id2 && newest(f)->kind == V2_SBX_R_OK);
    /* one that has not begun */
    id = sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", big, V2_SBX_FILE_MAX, ms_of(f));
    id2 = sbxc_upload(f->s, f->c, V2_SBX_F_SCENARIO, "Morning", "abc", 3, ms_of(f));
    f_run(f, 100);
    T_EQ_INT(sbxc_cancel(f->s, id2, ms_of(f)), 0);
    T_EQ_INT(sbxc_cancel(f->s, id, ms_of(f)), 0);
    f_run(f, 1000);
    T_ASSERT(f->put_id == id && !sbxc_pending(f->s, id) && !sbxc_pending(f->s, id2));

    T_CASE("sbxc: a download is given up");
    id = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", ms_of(f));
    id2 = sbxc_download(f->s, f->c, V2_SBX_F_AIRPORT, "EINN", ms_of(f));
    f_run(f, 100);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 0, 7000);
    f_run(f, 100);
    T_EQ_INT(sbxc_cancel(f->s, id, ms_of(f)), 0);
    seq = newest(f)->seq;
    f_run(f, 14000);
    T_EQ_INT(f->get_id, id2);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 10000, 7000, 3000); /* the rest was on its way */
    f_run(f, 5000); /* and the next one is not late because of it */
    T_ASSERT(sbxc_progress(f->s, id2, &done, &all) && done == 0 && all == 0);
    f_file(f, id, V2_SBX_OP_DATA, "EIDW", big, 5, 0, 5); /* it seems to begin again */
    f_file(f, id2, V2_SBX_OP_DATA, "EINN", big + 1, 5, 0, 3);
    f_reply(f, id, V2_SBX_R_OK, 0, "");
    f_file(f, id2, V2_SBX_OP_DATA, "EINN", big + 1, 5, 3, 2);
    f_run(f, 100);
    T_ASSERT(newest(f)->seq == seq && !sbxc_pending(f->s, id) && sbxc_pending(f->s, id2));
    T_ASSERT(!sbxc_take(f->s, id, &got, &n));
    f_reply(f, id2, V2_SBX_R_OK, 0, "");
    f_run(f, 100);
    T_ASSERT(sbxc_take(f->s, id2, &got, &n) && n == 5 && memcmp(got, big + 1, 5) == 0);
    free(got);
    got = NULL;
    T_ASSERT(!sbxc_take(f->s, id, &got, &n) && !sbxc_progress(f->s, id, &done, &all));

    T_CASE("sbxc: a transfer when the connection goes");
    /* one under way when the connection goes */
    id = sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", big, V2_SBX_FILE_MAX, ms_of(f));
    f_run(f, 300);
    tp_conn_close(f->conn, TP_CLOSE_APP, "go away");
    f_run(f, 100);
    T_ASSERT(!sbxc_pending(f->s, id));
    f_free(f);
    free(f);
    free(big);
}

void suite_v2_sweatbox(void)
{
    gold_load();
    test_golden();
    test_lenient();
    test_names();
    test_file_message();
    test_view();
    test_transfers();
}
