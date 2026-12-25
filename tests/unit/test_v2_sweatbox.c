/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox on the wire: the records of SWEATBOX_STATE against the golden
 * bytes of an independent encoder (tests/fixtures/v2/sweatbox.tsv). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2_fixture.h"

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
    T_ASSERT(g_ngold >= V2_SBX_K_RESET);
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
    T_EQ_INT(seen, 0x3FEu); /* kinds 1 to 9 */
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
    T_EQ_INT(r.u.session.freq_khz, 199997);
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

void suite_v2_sweatbox(void)
{
    gold_load();
    test_golden();
    test_lenient();
    test_names();
    test_file_message();
}
