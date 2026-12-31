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

static gold g_gold[48];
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
    while (fgets(line, sizeof line, f) != NULL && g_ngold < sizeof g_gold / sizeof g_gold[0]) {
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
    T_ASSERT(g_ngold >= V2_SBX_K_FOUND && g_ngold < sizeof g_gold / sizeof g_gold[0]);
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
        if (strcmp(g_gold[i].name, "route") == 0) /* of an older server: we add the fields that came later, all of them nothing */
            T_ASSERT(b.len == s.n + 4u && memcmp(b.p + 2, s.p + 2, s.n - 2u) == 0 && memcmp(b.p + s.n, "\0\0\0\0", 4) == 0);
        else if (b.len != s.n || memcmp(b.p, s.p, s.n) != 0)
            t_fail(__FILE__, __LINE__, "%s: other bytes", g_gold[i].name);
        T_EQ_INT(v2_sbx_next(s, &at, &r), 0);
    }
    T_EQ_INT(seen, 0x1FFFEu); /* kinds 1 to 16 */
    buf_free(&b);

    T_CASE("sweatbox records: values");
    r = rec_of("server-on");
    T_ASSERT(r.u.server.enabled && !r.u.server.forced && r.u.server.may_operate && !r.u.server.may_admin);
    T_EQ_INT(r.u.server.min_rating, 8);
    T_EQ_INT(r.u.server.max_sessions, 16);
    T_EQ_INT(r.u.server.max_aircraft, 200);
    T_EQ_INT(r.u.server.max_navdata, V2_SBX_NAVDATA_MAX);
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
    T_EQ_INT(r.u.session.taxi_kt, 15);
    T_EQ_STR(r.u.session.navdata, "EIDW 2601");
    T_EQ_STR(r.u.session.nav_cycle, "2601");
    T_EQ_STR(r.u.session.nav_to, "2026-02-18");
    T_EQ_INT(r.u.session.nav_private, 1);
    T_EQ_STR(r.u.session.wind, "270/15G25");
    T_ASSERT(r.u.session.wind_base == V2_SBX_WIND_REAL && r.u.session.wind_from == V2_SBX_WIND_REPORT && r.u.session.wind_lack == 0);
    T_ASSERT(r.u.session.forecast_min == 430 && r.u.session.report_min == 17);
    T_EQ_INT(r.u.session.nwind, 3);
    T_ASSERT(r.u.session.aloft[1].ft == 30000 && r.u.session.aloft[1].dir == 290 && r.u.session.aloft[1].kt == 90 && r.u.session.aloft[1].hand);
    T_ASSERT(!r.u.session.aloft[0].hand && r.u.session.aloft[2].ft == 39000 && r.u.session.aloft[2].dir == 0);
    r = rec_of("session-new");
    T_ASSERT(r.u.session.wind_lack == V2_SBX_WIND_NO_SOURCE && r.u.session.forecast_min == -1 && r.u.session.nwind == 0);
    T_EQ_INT(rec_of("current").u.current.id, 1);
    T_EQ_STR(rec_of("current").u.current.at, "");
    T_EQ_INT(rec_of("current-elsewhere").u.current.id, 1);
    T_EQ_STR(rec_of("current-elsewhere").u.current.at, "XXDB");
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
    T_ASSERT(r.u.ac.fms == 0 && r.u.ac.fms_leg == -1 && r.u.ac.next_nm10 == -1 && r.u.ac.next_s == -1);
    T_ASSERT(r.u.ac.exit[0] == '\0' && r.u.ac.exit_side == 0);
    T_ASSERT(r.u.ac.cleared_land == 1 && r.u.ac.contact[0] == '\0');
    r = rec_of("aircraft-arrival");
    T_EQ_INT(r.u.ac.fms, 12);
    T_EQ_INT(r.u.ac.fms_leg, 1);
    T_ASSERT(r.u.ac.lnav == 1 && r.u.ac.vnav == 1 && r.u.ac.app_cleared == 1 && r.u.ac.missed == 0);
    T_EQ_STR(r.u.ac.next, "BRAVI");
    T_EQ_INT(r.u.ac.next_nm10, 74);
    T_EQ_INT(r.u.ac.next_s, 92);
    T_EQ_STR(r.u.ac.approach, "I28L");
    T_EQ_INT(r.u.ac.motion, 0);
    T_EQ_STR(r.u.ac.exit, "S6");
    T_EQ_INT(r.u.ac.exit_side, -1);
    T_ASSERT(r.u.ac.waits == V2_SBX_WAITS_NO && r.u.ac.waits_s == -1 && r.u.ac.behind[0] == '\0');
    T_EQ_INT(r.u.ac.cleared_land, 0);
    T_EQ_STR(r.u.ac.contact, "TOWER 118.6");
    r = rec_of("aircraft-holding");
    T_ASSERT(r.u.ac.waits == V2_SBX_WAITS_YOU && r.u.ac.waits_s == 714 && r.u.ac.behind[0] == '\0');
    r = rec_of("aircraft-behind");
    T_ASSERT(r.u.ac.waits == V2_SBX_WAITS_BEHIND && r.u.ac.waits_s == 0);
    T_EQ_STR(r.u.ac.behind, "AAL123");
    T_EQ_INT(r.u.ac.clearance, V2_SBX_CLR_GIVEN);
    T_EQ_STR(r.u.ac.clr, "sid ALPHO1X cvia 10000 expect FL240 10 sq 2141");
    T_EQ_INT(r.u.ac.atc_squawk, 2141);
    T_EQ_INT(r.u.ac.atc_temp_ft, 10000);
    T_EQ_INT(r.u.ac.atc_cruise_ft, 24000);
    r = rec_of("fms");
    T_ASSERT(r.u.fms.session == v2fx_session("AAL365"));
    T_EQ_INT(r.u.fms.fms, 12);
    T_EQ_STR(r.u.fms.arr, "XXDB");
    T_EQ_STR(r.u.fms.rwy_arr, "28L");
    T_EQ_STR(r.u.fms.star, "ALPHO1X");
    T_EQ_STR(r.u.fms.app_trans, "BRAVI");
    T_EQ_INT(r.u.fms.nleg, 4);
    T_EQ_INT(r.u.fms.leg[0].flags, V2_SBX_L_DONE);
    T_EQ_INT(r.u.fms.leg[0].crs, -1);
    T_EQ_STR(r.u.fms.leg[1].name, "BRAVI");
    T_EQ_STR(r.u.fms.leg[1].via, "ALPHO1X");
    T_EQ_INT(r.u.fms.leg[1].flags, V2_SBX_L_ACTIVE | V2_SBX_L_IAF);
    T_EQ_INT(r.u.fms.leg[1].pos.lat_e7, 530500000);
    T_EQ_INT(r.u.fms.leg[1].pos.lon_e7, -56500000);
    T_ASSERT(r.u.fms.leg[1].alt == 4 && r.u.fms.leg[1].alt1 == 8000 && r.u.fms.leg[1].alt2 == 6000);
    T_ASSERT(r.u.fms.leg[1].spd == 2 && r.u.fms.leg[1].kt == 220 && r.u.fms.leg[1].crs == 302 && r.u.fms.leg[1].nm10 == 187);
    T_EQ_INT(r.u.fms.leg[1].turn, 0);
    T_EQ_STR(r.u.fms.leg[2].name, "BRAVI"); /* and the hold there that it was told */
    T_EQ_INT(r.u.fms.leg[2].flags, V2_SBX_L_HOLD | V2_SBX_L_HERE);
    T_EQ_INT(r.u.fms.leg[2].turn, 'L');
    T_EQ_INT(r.u.fms.leg[3].pos.lon_e7, -62400000);
    r = rec_of("fms-line");
    T_ASSERT(r.u.line.session == v2fx_session("AAL365") && r.u.line.fms == 12);
    T_ASSERT(r.u.line.npoint >= 3 && r.u.line.point[0].lat_e7 == 530000000 && r.u.line.point[1].lon_e7 == -56230000);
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
    T_ASSERT(r.u.route.push == 0 && r.u.route.then_back == 0 && r.u.route.nthen == 0 && r.u.route.nthen_hold == 0);
    r = rec_of("route-push");
    T_ASSERT(r.u.route.way == 8 && r.u.route.push == 1 && r.u.route.back == 2 && r.u.route.npoint == 4 && r.u.route.nhold == 0);
    T_EQ_INT(r.u.route.nthen, 3);
    T_EQ_INT(r.u.route.then[0].lat_e7, r.u.route.point[3].lat_e7);
    T_EQ_INT(r.u.route.then[2].lon_e7, -62709000);
    T_ASSERT(r.u.route.nthen_hold == 1 && r.u.route.then_hold[0].at == 1 && strcmp(r.u.route.then_hold[0].name, "28L") == 0);
    r = rec_of("route-landing");
    T_ASSERT(r.u.route.way == 0 && r.u.route.npoint == 0 && r.u.route.nthen == 2);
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
    T_EQ_INT(r.u.file.owner_cid, 1000001);
    r = rec_of("file-navdata");
    T_EQ_INT(r.u.file.kind, V2_SBX_F_NAVDATA);
    T_EQ_STR(r.u.file.cycle, "2601");
    T_EQ_STR(r.u.file.from, "2026-01-22");
    T_EQ_STR(r.u.file.to, "2026-02-18");
    T_EQ_STR(r.u.file.source, "ARINC 424");
    T_ASSERT(r.u.file.shared && !r.u.file.closed && !r.u.file.mine);
    r = rec_of("file-closed");
    T_ASSERT(!r.u.file.shared && r.u.file.closed && r.u.file.mine && r.u.file.icao[0] == '\0');
    r = rec_of("airport-primary");
    T_EQ_STR(r.u.airport.icao, "EIDW");
    T_EQ_STR(r.u.airport.name, "Dublin");
    T_EQ_INT(r.u.airport.lat_e7, 534213000);
    T_EQ_INT(r.u.airport.lon_e7, -62701000);
    T_ASSERT(r.u.airport.field_ft == 242 && r.u.airport.var10 == -15 && r.u.airport.state == V2_SBX_APT_HERE);
    T_ASSERT(r.u.airport.primary == 1 && r.u.airport.worked == 1 && r.u.airport.source == V2_SBX_FROM_LIBRARY);
    T_EQ_STR(r.u.airport.file, "EIDW");
    T_ASSERT(r.u.airport.gen == 1 && r.u.airport.aircraft == 9 && r.u.airport.inbound == 2 && r.u.airport.waiting == 1);
    T_EQ_STR(r.u.airport.wind, "270/15G25");
    T_ASSERT(r.u.airport.wind_from == V2_SBX_WIND_REPORT && r.u.airport.report_min == 17 && r.u.airport.nwind == 2);
    T_ASSERT(r.u.airport.aloft[1].ft == 30000 && r.u.airport.aloft[1].dir == 290 && r.u.airport.aloft[1].kt == 90 && r.u.airport.aloft[1].hand == 1);
    T_EQ_STR(r.u.airport.runways, "28L 28R 34");
    T_EQ_INT(r.u.airport.runway_from, V2_SBX_RUNWAY_WIND);
    r = rec_of("airport-second");
    T_ASSERT(r.u.airport.field_ft == -11 && r.u.airport.var10 == 125 && !r.u.airport.primary && !r.u.airport.worked);
    T_ASSERT(r.u.airport.source == V2_SBX_FROM_SERVER && r.u.airport.gen == 300 && r.u.airport.aircraft == 3 && r.u.airport.inbound == 0);
    T_ASSERT(r.u.airport.wind[0] == '\0' && r.u.airport.report_min == -1 && r.u.airport.nwind == 1 && r.u.airport.aloft[0].kt == 0);
    T_EQ_STR(r.u.airport.runways, "09");
    T_ASSERT(r.u.airport.runway_from == V2_SBX_RUNWAY_CALM && rec_of("airport-coming").u.airport.runways[0] == '\0');
    T_ASSERT(rec_of("airport-coming").u.airport.state == V2_SBX_APT_COMING && rec_of("airport-nobody").u.airport.state == V2_SBX_APT_NOBODY);
    T_EQ_STR(rec_of("airport-gone").u.airport.icao, "XXDB");
    T_ASSERT(rec_of("source-off").u.source.state == V2_SBX_SOURCE_OFF && rec_of("source-ready").u.source.state == V2_SBX_SOURCE_READY);
    T_ASSERT(!rec_of("source-off").u.source.places && rec_of("source-ready").u.source.places == 1);
    r = rec_of("source-coming");
    T_ASSERT(r.u.source.state == V2_SBX_SOURCE_COMING && r.u.source.percent == 42);
    r = rec_of("found");
    T_ASSERT(r.u.found.id == 12 && !r.u.found.coming && r.u.found.nhit == 2);
    T_EQ_STR(r.u.found.hit[0].icao, "XXDB");
    T_EQ_STR(r.u.found.hit[1].name, "Bravo Sand Strip");
    T_ASSERT(r.u.found.hit[0].lat_e7 == 530000000 && r.u.found.hit[0].lon_e7 == -55000000 && r.u.found.hit[0].library == 1);
    T_ASSERT(r.u.found.hit[1].lat_e7 == -1 && r.u.found.hit[1].lon_e7 == 1799999999 && r.u.found.hit[1].library == 0);
    r = rec_of("found-none");
    T_ASSERT(r.u.found.id == 300 && r.u.found.coming == 1 && r.u.found.nhit == 0);
}

/* What came with sessions of several airports is behind everything else, and not there at all while there is one: an older
 * reader finds the record it knows, and an older writer's says nothing of it. */
static void test_one_airport(void)
{
    static const struct {
        const char *without, *with, *tail;
        size_t n;
    } both[] = {{"server-on", "server-airports", "\x10", 1}, {"session-dublin", "session-two", "\x09" "EIDW XXDB", 10},
                {"aircraft-arrival", "aircraft-elsewhere", "\x04XXDB", 5}};
    size_t i;
    T_CASE("sweatbox records: a session with one airport is what it was");
    for (i = 0; i < sizeof both / sizeof both[0]; i++) {
        slice a = gold_of(both[i].without), b = gold_of(both[i].with);
        size_t head = i == 2 ? 3u : 2u; /* the kind and the length */
        T_ASSERT(b.n == a.n + both[i].n && memcmp(a.p + head, b.p + head, a.n - head) == 0);
        T_ASSERT(memcmp(b.p + a.n, both[i].tail, both[i].n) == 0);
    }
    T_ASSERT(rec_of("server-on").u.server.max_airports == 0 && rec_of("server-airports").u.server.max_airports == 16);
    T_EQ_STR(rec_of("session-dublin").u.session.airports, "");
    T_EQ_STR(rec_of("session-two").u.session.airports, "EIDW XXDB");
    T_EQ_STR(rec_of("aircraft-arrival").u.ac.at, "");
    T_EQ_STR(rec_of("aircraft-elsewhere").u.ac.at, "XXDB");
}

/* The top of descent came later still, behind the airport: that is written then, though it is the primary one. */
static void test_top_of_descent(void)
{
    slice g = gold_of("aircraft-cruise");
    v2_sbx_record r = rec_of("aircraft-cruise");
    size_t at = 0;
    buf b;
    T_CASE("sweatbox records: the top of descent of an aircraft");
    T_EQ_INT(r.u.ac.tod_nm10, 137);
    T_EQ_STR(r.u.ac.at, "");
    T_EQ_INT(r.u.ac.waits, V2_SBX_WAITS_YOU);
    T_ASSERT(memcmp(g.p + g.n - 3u, "\x00\x92\x02", 3) == 0); /* no airport; 137, zigzag */
    T_EQ_INT(rec_of("aircraft-cruise-past").u.ac.tod_nm10, -22);
    T_ASSERT(rec_of("aircraft-cruise-past").u.ac.circuit == 0 && rec_of("aircraft-cruise-past").u.ac.circuit_nm10 == 0);
    T_ASSERT(rec_of("aircraft-circuit").u.ac.circuit == V2_SBX_CIRCUIT_SHORT && rec_of("aircraft-circuit").u.ac.circuit_nm10 == 15);
    T_ASSERT(rec_of("aircraft-circuit").u.ac.tod_nm10 == 0 && rec_of("aircraft-circuit").u.ac.at[0] == '\0');
    T_EQ_STR(rec_of("aircraft-cruise-past").u.ac.at, "XXDB");
    T_EQ_INT(rec_of("aircraft-arrival").u.ac.tod_nm10, 0); /* an older server, or it has none */
    T_EQ_INT(rec_of("aircraft-elsewhere").u.ac.tod_nm10, 0);
    /* without it the record ends where it did */
    r.u.ac.tod_nm10 = 0;
    buf_init(&b, 4096);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    T_EQ_INT(b.len, g.n - 3u);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_ASSERT(r.u.ac.tod_nm10 == 0 && r.u.ac.at[0] == '\0');
    buf_free(&b);
}

/* The motion of an aircraft: the fields of a FULL state, out of the record and in again. */
static void test_motion(void)
{
    v2_sbx_record r = rec_of("aircraft-pattern"), q;
    v2_motion m, n;
    size_t at = 0;
    buf b;
    T_CASE("sweatbox records: motion");
    T_ASSERT(v2_sbx_motion(&r.u.ac, &m) && v2_motion_valid(&m));
    T_EQ_INT(m.kind, V2_MODEL_FULL);
    T_EQ_INT(m.flags, 0);
    T_ASSERT(m.t0 == 4294967295u);
    T_ASSERT(m.lat == V2_LAT_EQUATOR - 1u && m.lon == 0x80000000u); /* 1e-7 degrees south, 180 west */
    T_EQ_INT(m.alt, -335);
    T_EQ_INT(m.hdg, 65535);
    T_EQ_INT(m.pitch, -364);
    T_EQ_INT(m.bank, -3641);
    T_ASSERT(m.vn == 465 && m.ve == -3311 && m.vu == -356);
    T_ASSERT(m.yaw_rate == -7646 && m.roll_rate == -10923 && m.pitch_rate == 1456);
    T_ASSERT(m.acc_along == -51 && m.acc_vert == 20);
    q = r;
    v2_sbx_motion_put(&q.u.ac, &m);
    T_ASSERT(memcmp(&q.u.ac, &r.u.ac, sizeof q.u.ac) == 0);
    r = rec_of("aircraft-holding");
    T_ASSERT(v2_sbx_motion(&r.u.ac, &m) && v2_motion_valid(&m));
    T_ASSERT((m.flags & V2_MF_ON_GROUND) && m.vn == 0 && m.ve == 0 && m.t0 == 86400000u && m.hdg == 18386);

    T_CASE("sweatbox records: motion from an older server, and out of range");
    r = rec_of("aircraft-arrival");
    T_ASSERT(!v2_sbx_motion(&r.u.ac, &m));
    buf_init(&b, V2_SBX_BODY_MAX);
    r = rec_of("aircraft-pattern");
    r.u.ac.mflags = 0xFF;
    r.u.ac.lat_e7 = INT32_MIN;
    r.u.ac.lon_e7 = INT32_MIN;
    r.u.ac.alt_cm = INT32_MAX;
    r.u.ac.hdg16 = UINT32_MAX;
    r.u.ac.pitch16 = r.u.ac.vn = r.u.ac.yaw_rate = INT32_MIN;
    r.u.ac.bank16 = r.u.ac.ve = r.u.ac.acc_along = r.u.ac.roll_rate = INT32_MAX;
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &q), 1);
    T_ASSERT(memcmp(&q.u.ac, &r.u.ac, sizeof q.u.ac) == 0);
    T_ASSERT(v2_sbx_motion(&q.u.ac, &n) && v2_motion_valid(&n));
    q.u.ac.mflags = 0;
    q.u.ac.lat_e7 = q.u.ac.lon_e7 = INT32_MAX;
    T_ASSERT(v2_sbx_motion(&q.u.ac, &n) && v2_motion_valid(&n) && n.lat == V2_LAT_MAX);
    buf_free(&b);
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

    T_CASE("sweatbox records: an aircraft of an older server, which says nothing of what is at the end");
    for (k = 0; k < 5; k++) {
        /* From the end: its IFR clearance and what controllers entered, 5 bytes; how high its departure leads, 2; the rest of the route and whether it is another one, 2; "TOWER 118.6" and the clearance to land, 13;
         * whether it waits, 3; "S6" and the side, 4. And of one that waits: 2, 2 and 4. */
        static const struct {
            const char *of;
            size_t less;
            int exit;
        } old[5] = {{"aircraft-arrival", 24, 1}, {"aircraft-arrival", 27, 1}, {"aircraft-arrival", 31, 0}, {"aircraft-holding", 12, 0}, {"aircraft-holding", 16, 0}};
        size_t less = old[k].less;
        g = gold_of(old[k].of);
        T_ASSERT(g.n > 130 && ((unsigned char)g.p[1] & 0x7Fu) >= less && (unsigned char)g.p[1] > 0x80); /* two bytes of length */
        buf_reset(&b);
        buf_putc(&b, g.p[0]);
        buf_putc(&b, (char)(g.p[1] - (int)less));
        buf_put(&b, g.p + 2, g.n - 2 - less);
        at = 0;
        T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
        T_ASSERT(at == g.n - less && r.u.ac.cleared_land == 0 && r.u.ac.contact[0] == '\0' && r.u.ac.behind[0] == '\0' && r.u.ac.rerouted == 0 && r.u.ac.route_rest[0] == '\0');
        T_EQ_STR(r.u.ac.approach, k < 3 ? "I28L" : "");
        T_EQ_STR(r.u.ac.hold_short, k < 3 ? "" : "28L");
        T_EQ_STR(r.u.ac.exit, old[k].exit ? "S6" : "");
        T_EQ_INT(r.u.ac.exit_side, old[k].exit ? -1 : 0);
        T_EQ_INT(r.u.ac.waits, k == 3 ? V2_SBX_WAITS_YOU : 0);
        T_EQ_INT(r.u.ac.waits_s, k == 0 ? -1 : k == 3 ? 714 : 0);
        T_EQ_INT(r.u.ac.ias_kt, 0);
        T_EQ_INT(r.u.ac.clearance, V2_SBX_CLR_OLD);
    }

    g = gold_of("aircraft-departure"); /* 14000 is two bytes */
    at = 0;
    T_EQ_INT(v2_sbx_next(g, &at, &r), 1);
    T_EQ_INT(r.u.ac.sid_top, 14000);
    T_EQ_INT(r.u.ac.sid_top_by, V2_SBX_TOP_SET);
    buf_reset(&b);
    buf_putc(&b, g.p[0]);
    T_EQ_INT(r.u.ac.clearance, V2_SBX_CLR_NONE);
    buf_putc(&b, (char)(g.p[1] - 9));
    buf_put(&b, g.p + 2, g.n - 11);
    at = 0;
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.ac.want_alt, 14000);
    T_EQ_INT(r.u.ac.sid_top, 0);
    T_EQ_INT(r.u.ac.sid_top_by, V2_SBX_TOP_NONE);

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
    r.u.route.nthen = V2_SBX_ROUTE_POINTS;
    r.u.route.then[V2_SBX_ROUTE_POINTS - 1u].lon_e7 = 7;
    r.u.route.nthen_hold = V2_SBX_ROUTE_HOLDS;
    memset(r.u.route.then_hold[V2_SBX_ROUTE_HOLDS - 1u].name, 'y', sizeof r.u.route.then_hold[0].name - 1u);
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    at = 0;
    memset(&r, 0, sizeof r);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.route.npoint, V2_SBX_ROUTE_POINTS);
    T_EQ_INT(r.u.route.point[V2_SBX_ROUTE_POINTS - 1u].lat_e7, -5);
    T_EQ_INT(r.u.route.nhold, V2_SBX_ROUTE_HOLDS);
    T_EQ_INT(strlen(r.u.route.hold[V2_SBX_ROUTE_HOLDS - 1u].name), sizeof r.u.route.hold[0].name - 1u);
    T_EQ_INT(r.u.route.nthen, V2_SBX_ROUTE_POINTS);
    T_EQ_INT(r.u.route.then[V2_SBX_ROUTE_POINTS - 1u].lon_e7, 7);
    T_EQ_INT(r.u.route.nthen_hold, V2_SBX_ROUTE_HOLDS);
    T_EQ_INT(strlen(r.u.route.then_hold[V2_SBX_ROUTE_HOLDS - 1u].name), sizeof r.u.route.then_hold[0].name - 1u);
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

    T_CASE("sweatbox records: a flight plan");
    /* as long as it can be, with the longest words and the largest steps: it fits */
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_FMS;
    r.u.fms.fms = UINT32_MAX;
    memset(r.u.fms.dep, 'x', 7);
    r.u.fms.nleg = V2_SBX_FMS_LEGS;
    for (k = 0; k < V2_SBX_FMS_LEGS; k++) {
        v2_sbx_leg *l = &r.u.fms.leg[k];
        memset(l->name, 'n', sizeof l->name - 1u);
        memset(l->via, 'v', sizeof l->via - 1u);
        l->flags = 511;
        l->pos.lat_e7 = k % 2u ? 100000000 : -100000000;
        l->pos.lon_e7 = k % 2u ? 200000000 : -200000000;
        l->alt1 = l->alt2 = 45000;
        l->kt = 350;
        l->crs = 360;
        l->nm10 = 9999;
    }
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    T_ASSERT(b.len <= V2_SBX_BODY_MAX);
    at = 0;
    memset(&r, 0, sizeof r);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.fms.nleg, V2_SBX_FMS_LEGS);
    T_EQ_INT(r.u.fms.leg[V2_SBX_FMS_LEGS - 1u].pos.lat_e7, 100000000);
    T_EQ_INT(r.u.fms.leg[V2_SBX_FMS_LEGS - 1u].nm10, 9999);
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_FMS_LINE;
    r.u.line.npoint = V2_SBX_FMS_POINTS;
    for (k = 0; k < V2_SBX_FMS_POINTS; k++) {
        r.u.line.point[k].lat_e7 = k % 2u ? 10000049 : -10000049;
        r.u.line.point[k].lon_e7 = k % 2u ? 20000051 : -20000051;
    }
    buf_reset(&b);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    at = 0;
    memset(&r, 0, sizeof r);
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.line.npoint, V2_SBX_FMS_POINTS);
    T_EQ_INT(r.u.line.point[V2_SBX_FMS_POINTS - 1u].lat_e7, 10000000); /* to a metre */
    T_EQ_INT(r.u.line.point[V2_SBX_FMS_POINTS - 1u].lon_e7, 20000100);
    /* a leg of a newer server, with more fields, and one of only a name */
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x0B\x28" "\0\0\0\0\0\0\0\1" "\x05" "\0\0\0\0\0\0\0\0\0\0" "\x02"
                                    "\x0F\x01" "A\0\x02\x01\x02\x04\0\0\0\0\0\0\0\x63" "\x02\x01" "B", 42), &at, &r), 1);
    T_ASSERT(r.u.fms.fms == 5 && r.u.fms.nleg == 2);
    T_EQ_STR(r.u.fms.leg[0].name, "A");
    T_EQ_INT(r.u.fms.leg[0].pos.lat_e7, 100);
    T_EQ_INT(r.u.fms.leg[0].pos.lon_e7, 200);
    T_EQ_STR(r.u.fms.leg[1].name, "B");
    T_EQ_INT(r.u.fms.leg[1].pos.lat_e7, 100); /* where the one before is */
    /* a point that is not on the globe, and a count without its points */
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x0C\x0F" "\0\0\0\0\0\0\0\1" "\x05\x01" "\x80\x80\x80\x0A" "\0", 17), &at, &r), -1);
    at = 0;
    T_EQ_INT(v2_sbx_next(slice_make("\x0C\x0C" "\0\0\0\0\0\0\0\1" "\x05\x7F" "\0\0", 14), &at, &r), -1);
    /* one more point than anybody knows: left out */
    buf_reset(&b);
    {
        size_t n = V2_SBX_FMS_POINTS + 1u, body = 8u + 1u + 2u + 2u * n;
        buf_putc(&b, 0x0C);
        buf_putc(&b, (char)(0x80u | (body & 0x7Fu)));
        buf_putc(&b, (char)(body >> 7));
        buf_put(&b, "\0\0\0\0\0\0\0\1" "\x05", 9);
        buf_putc(&b, (char)(0x80u | (n & 0x7Fu)));
        buf_putc(&b, (char)(n >> 7));
        for (k = 0; k < 2u * n; k++)
            buf_putc(&b, 0);
    }
    at = 0;
    T_EQ_INT(v2_sbx_next(buf_slice(&b), &at, &r), 1);
    T_EQ_INT(r.u.line.npoint, V2_SBX_FMS_POINTS);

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
    m.u.sbx_file.offset = 0; /* only navigation data may be larger than the others */
    m.u.sbx_file.total = V2_SBX_FILE_MAX + 1u;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.kind = V2_SBX_F_NAVDATA;
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    m.u.sbx_file.total = V2_SBX_NAVDATA_MAX + 1u;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.total = 10;
    m.u.sbx_file.kind = V2_SBX_F_PLACES;
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    m.u.sbx_file.total = V2_SBX_PLACES_MAX + 1u;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.total = 10;
    m.u.sbx_file.kind = V2_SBX_F_PLACES + 1;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.kind = V2_SBX_F_AIRPORT;
    m.u.sbx_file.op = V2_SBX_OP_GET;
    m.u.sbx_file.offset = m.u.sbx_file.total = 0;
    T_ASSERT(v2_msg_encode(&b, &m) != V2_MSG_OK);
    m.u.sbx_file.data.n = 0;
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    buf_free(&b);
}

/* The list of the golden message sweatbox-places, written by tests/fixtures/v2/gen.py. */
static const char PLACES[] = "\x01"
                             "\x34" "XXDB" "\x1f\xd7\x3e\xc0" "\xfc\x43\x46\x20"
                             "\x14" "XXDC" "\x1f\xa6\x6a\xc0" "\xfc\x8a\xfd\x80"
                             "\x02" "X5" "\xf8\xd8\xf2\x00" "\x6b\x49\xd1\xff";
#define PLACES_N (sizeof PLACES - 1u)

static void test_places(void)
{
    static const v2_sbx_place want[] = {{"XXDB", V2_SBX_PLACE_LARGE, 534200000, -62700000},
                                        {"XXDC", V2_SBX_PLACE_TAXIWAYS, 531000000, -58000000},
                                        {"X5", V2_SBX_PLACE_STRIP, -120000000, 1799999999}};
    v2_sbx_place p;
    slice rest;
    buf b;
    size_t i, n;
    char bad[PLACES_N];
    T_CASE("the list of all airports: written and read, as the independent encoder has it");
    buf_init(&b, 256);
    T_EQ_INT(v2_sbx_places_begin(&b), 0);
    for (i = 0; i < 3; i++)
        T_EQ_INT(v2_sbx_places_put(&b, &want[i]), 0);
    T_ASSERT(b.len == PLACES_N && memcmp(b.p, PLACES, PLACES_N) == 0);
    T_EQ_INT(v2_sbx_places_open(slice_make(PLACES, PLACES_N), &rest), 0);
    for (i = 0; i < 3; i++) {
        T_EQ_INT(v2_sbx_places_next(&rest, &p), 1);
        T_EQ_STR(p.code, want[i].code);
        T_ASSERT(p.size == want[i].size && p.lat_e7 == want[i].lat_e7 && p.lon_e7 == want[i].lon_e7);
    }
    T_EQ_INT(v2_sbx_places_next(&rest, &p), 0);

    T_CASE("the list of all airports: a place that is none is not written, and damage is noticed");
    n = b.len;
    p = want[0];
    p.lat_e7 = 900000001;
    T_EQ_INT(v2_sbx_places_put(&b, &p), -1);
    p = want[0];
    p.size = V2_SBX_PLACE_LARGE + 1;
    T_EQ_INT(v2_sbx_places_put(&b, &p), -1);
    p = want[0];
    p.code[0] = 'x';
    T_EQ_INT(v2_sbx_places_put(&b, &p), -1);
    memset(&p, 0, sizeof p);
    T_EQ_INT(v2_sbx_places_put(&b, &p), -1);
    T_ASSERT(b.len == n && !b.err);
    T_EQ_INT(v2_sbx_places_open(slice_make(PLACES, 0), &rest), -1);
    T_EQ_INT(v2_sbx_places_open(slice_make("\x02", 1), &rest), -1);
    for (n = 1; n < PLACES_N; n++) { /* cut anywhere: whole airports, then nothing or an error, and never more bytes than there are */
        char *cut = malloc(n);
        int r;
        memcpy(cut, PLACES, n);
        T_EQ_INT(v2_sbx_places_open(slice_make(cut, n), &rest), 0);
        for (i = 0; (r = v2_sbx_places_next(&rest, &p)) == 1; i++) {
        }
        T_ASSERT(i < 3 && (r == 0) == (n == 1 || n == 14 || n == 27));
        free(cut);
    }
    for (i = 0; i < 256; i++) { /* any first byte */
        memcpy(bad, PLACES, PLACES_N);
        bad[1] = (char)i;
        T_EQ_INT(v2_sbx_places_open(slice_make(bad, PLACES_N), &rest), 0);
        while (v2_sbx_places_next(&rest, &p) == 1)
            T_ASSERT(p.size <= V2_SBX_PLACE_LARGE && p.code[0] != '\0' && p.code[7] == '\0');
    }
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
    char want[64];        /* the newest `watch` */
    uint32_t watch;
    char *put;            /* what PUT pieces brought */
    size_t put_n, put_total, pieces;
    uint32_t put_id, get_id;
    char get_name[64];
    int places, places_how; /* GETs for the list of all airports; how it is answered: 0 PLACES, 1 refused, 2 the test does it */
    uint32_t places_id;
    uint8_t put_kind;
    uint64_t put_first, put_last; /* sim times */
    size_t cmd_after;     /* pieces here when the newest command came */
    int several;          /* it knows several airports in a session, and tells of them who asks */
    int finds, find_mute; /* `find` commands that came; find_mute: they get no answer */
    int coming;           /* and the server's list is not there yet */
    char look[80];        /* the newest of them */
    uint32_t find;
    double tokens;        /* for pieces, as the real server counts them */
    uint64_t tokens_at;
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

/* That aircraft says which way it is on. */
static void f_way(fake *f, uint32_t way)
{
    v2_sbx_record r = rec_of("aircraft-holding");
    v2_msg m;
    buf b;
    r.u.ac.way = way;
    buf_init(&b, V2_SBX_BODY_MAX);
    T_EQ_INT(v2_sbx_put(&b, &r), 0);
    v2_msg_init(&m, V2_MSG_SWEATBOX_STATE);
    m.u.sbx_state.body = buf_slice(&b);
    f_send(f, &m);
    buf_free(&b);
}

static void f_kind(fake *f, uint32_t id, uint8_t op, uint8_t kind, const char *name, const char *data, size_t total, size_t off, size_t n)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = id;
    m.u.sbx_file.op = op;
    m.u.sbx_file.kind = kind;
    m.u.sbx_file.name = slice_cstr(name);
    m.u.sbx_file.total = (uint32_t)total;
    m.u.sbx_file.offset = (uint32_t)off;
    m.u.sbx_file.data = slice_make(data + off, n);
    f_send(f, &m);
}

static void f_file(fake *f, uint32_t id, uint8_t op, const char *name, const char *data, size_t total, size_t off, size_t n)
{
    f_kind(f, id, op, V2_SBX_F_AIRPORT, name, data, total, off, n);
}

/* One record as the test makes it. */
static void f_record(fake *f, const v2_sbx_record *r)
{
    v2_msg m;
    buf b;
    buf_init(&b, V2_SBX_BODY_MAX);
    T_EQ_INT(v2_sbx_put(&b, r), 0);
    v2_msg_init(&m, V2_MSG_SWEATBOX_STATE);
    m.u.sbx_state.body = buf_slice(&b);
    f_send(f, &m);
    buf_free(&b);
}

#define SECOND "{\"icao\": \"XXDB\"}"

/* What a server says to `watch`: all of it. */
static void f_tell(fake *f)
{
    if (f->several && strstr(f->want, " airports") != NULL) {
        f_state(f, "server-airports source-ready session-two session-new current airport-second airport-primary aircraft-elsewhere aircraft-holding");
        f_file(f, 0, V2_SBX_OP_LIVE, "XXDB", SECOND, 16, 0, 16);
        f_file(f, 0, V2_SBX_OP_LIVE, "EIDW", "{\"icao\": \"EIDW\"}", 16, 0, 16);
        return;
    }
    f_state(f, "server-on session-dublin session-new current aircraft-pattern aircraft-holding file-scenario");
    f_file(f, 0, V2_SBX_OP_LIVE, "EIDW", "{\"icao\": \"EIDW\"}", 16, 0, 10);
    f_file(f, 0, V2_SBX_OP_LIVE, "EIDW", "{\"icao\": \"EIDW\"}", 16, 10, 6);
}

/* A piece came: 40 at once and 40 a second is all that the server takes. */
static void f_piece(fake *f)
{
    f->tokens += (double)(f->sm.now - f->tokens_at) * 40.0 / 1e6;
    f->tokens_at = f->sm.now;
    if (f->tokens > 40.0)
        f->tokens = 40.0;
    f->tokens -= 1.0;
    T_ASSERT(f->tokens >= 0.0);
}

/* The answer to the newest `find`: always the same two airports, or that its list is not there yet. */
static void f_found(fake *f)
{
    v2_sbx_record r = rec_of(f->coming ? "found-none" : "found");
    r.u.found.id = f->find;
    f_record(f, &r);
    f_reply(f, f->find, V2_SBX_R_OK, 0, "");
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
        if (slice_has_prefix(m.u.sbx_command.line, "watch")) {
            snprintf(f->want, sizeof f->want, "%.*s", (int)m.u.sbx_command.line.n, m.u.sbx_command.line.p);
            f->watches++;
            f->watch = m.u.sbx_command.id;
            if (!f->mute) {
                f_tell(f);
                f_reply(f, f->watch, V2_SBX_R_OK, 0, "");
            }
            break;
        }
        if (slice_has_prefix(m.u.sbx_command.line, "find ")) {
            f->finds++;
            f->find = m.u.sbx_command.id;
            snprintf(f->look, sizeof f->look, "%.*s", (int)m.u.sbx_command.line.n, m.u.sbx_command.line.p);
            if (!f->find_mute)
                f_found(f);
            break;
        }
        f->cmd = m.u.sbx_command.id;
        f->cmd_ac = m.u.sbx_command.aircraft;
        f->cmd_after = f->pieces;
        snprintf(f->line, sizeof f->line, "%.*s", (int)m.u.sbx_command.line.n, m.u.sbx_command.line.p);
        break;
    case V2_MSG_SWEATBOX_FILE: {
        const v2_sweatbox_file *x = &m.u.sbx_file;
        if (x->op == V2_SBX_OP_GET && x->kind == V2_SBX_F_PLACES) {
            T_ASSERT(x->name.n == 0);
            f->places++;
            f->places_id = x->id;
            if (f->places_how == 0)
                f_kind(f, x->id, V2_SBX_OP_DATA, V2_SBX_F_PLACES, "", PLACES, PLACES_N, 0, PLACES_N);
            if (f->places_how < 2)
                f_reply(f, x->id, f->places_how == 0 ? V2_SBX_R_OK : V2_SBX_R_ERROR, 0, f->places_how == 0 ? "" : "Not now.");
            break;
        }
        if (x->op == V2_SBX_OP_GET) {
            f->get_id = x->id;
            snprintf(f->get_name, sizeof f->get_name, "%.*s", (int)x->name.n, x->name.p);
            break;
        }
        f_piece(f);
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

enum { NEW_SERVER = 1, SAY_AIRPORTS = 2 };

static void f_begin(fake *f, uint64_t caps, uint64_t delay_us, int how)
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
    f->several = (how & NEW_SERVER) != 0;
    f->tokens = 40.0;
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
    if (how & SAY_AIRPORTS)
        sbxc_say_airports(f->s, NULL, 0);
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

static void f_init(fake *f, uint64_t caps, uint64_t delay_us) { f_begin(f, caps, delay_us, 0); }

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

    T_CASE("sbxc: what comes after that, and a way that is told before the aircraft says it is on it");
    {
        const v2_sbx_route *r;
        uint32_t n = sbxc_routes(f->s, a1);
        T_ASSERT(sbxc_route_then(f->s, a1) == NULL); /* an older server does not say */
        T_ASSERT(sbxc_routes(f->s, a2) == 0 && n > 0);
        f_state(f, "route-push"); /* way 8 */
        f_run(f, 100);
        r = sbxc_route(f->s, a1);
        T_ASSERT(sbxc_routes(f->s, a1) != n);
        T_ASSERT(r != NULL && r->way == 7 && r->npoint == 5); /* it is on 7 still */
        f_state(f, "route-push"); /* and a second one before it says so */
        f_run(f, 100);
        r = sbxc_route(f->s, a1);
        T_ASSERT(r != NULL && r->way == 7);
        f_way(f, 7); /* it moves on there, and still has not said it */
        f_run(f, 100);
        r = sbxc_route(f->s, a1);
        T_ASSERT(r != NULL && r->way == 7);
        f_way(f, 8);
        f_run(f, 100);
        r = sbxc_route(f->s, a1);
        T_ASSERT(r != NULL && r->way == 8 && r->push == 1 && r->back == 2 && r->npoint == 4);
        T_ASSERT(r != NULL && r == sbxc_route_then(f->s, a1) && r->nthen == 3 && r->nthen_hold == 1);
        f_way(f, 7); /* the older one again: nothing false */
        f_run(f, 100);
        T_ASSERT(sbxc_route(f->s, a1) == NULL && sbxc_route_then(f->s, a1) == NULL);
        f_way(f, 0); /* no way yet, and one for after it */
        f_state(f, "route-landing");
        f_run(f, 100);
        r = sbxc_route_then(f->s, a1);
        T_ASSERT(sbxc_route(f->s, a1) == NULL && r != NULL && r->way == 0 && r->nthen == 2);
        f_state(f, "gone");
        f_run(f, 100);
        T_ASSERT(sbxc_route_then(f->s, a1) == NULL && sbxc_routes(f->s, a1) == 0);
        f_state(f, "route aircraft-holding");
        f_run(f, 100);
        T_ASSERT(sbxc_route(f->s, a1) != NULL);
    }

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

#define LIVE(name, data, total, off, n) f_kind(f, 0, V2_SBX_OP_LIVE, V2_SBX_F_NAVDATA, name, data, total, off, n)

static void test_navdata(void)
{
    fake *f = calloc(1, sizeof *f);
    char *big = malloc(V2_SBX_NAVDATA_MAX + 1u), *got = NULL;
    const sbxc_view *v;
    v2_sbx_record r;
    uint64_t arr = v2fx_session("AAL365");
    uint32_t id, gen;
    size_t i, n = 0, done, all;
    if (f == NULL || big == NULL) {
        free(f);
        free(big);
        return;
    }
    for (i = 0; i < V2_SBX_NAVDATA_MAX; i++)
        big[i] = (char)(i * 31u + (i >> 12));
    f_init(f, V2_CAP_SWEATBOX, 5000);
    v = sbxc_get(f->s);

    T_CASE("sbxc: navigation data comes to who wants it");
    T_EQ_STR(f->want, "watch");
    T_EQ_INT(sbxc_nav(f->s), SBXC_NAVDATA_PRIVATE);
    sbxc_want(f->s, f->c, SBXC_NAV_FILES, ms_of(f));
    f_run(f, 200);
    T_EQ_STR(f->want, "watch navdata world");
    sbxc_want(f->s, f->c, SBXC_NAV_ALL, ms_of(f));
    sbxc_want(f->s, f->c, SBXC_NAV_ALL, ms_of(f));
    f_run(f, 200);
    T_EQ_STR(f->want, "watch navdata live world");
    T_ASSERT(f->watches == 3 && v->state == SBXC_READY && v->nac == 2);

    T_CASE("sbxc: the navigation data of the session: private, on its way, here, another one, none");
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_SESSION;
    r.u.session = *sbxc_current(f->s);
    snprintf(r.u.session.navdata, sizeof r.u.session.navdata, "EIDW 2601");
    snprintf(r.u.session.nav_cycle, sizeof r.u.session.nav_cycle, "2601");
    r.u.session.nav_private = 1;
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(sbxc_nav(f->s) == SBXC_NAVDATA_PRIVATE && v->navdata == NULL);
    T_EQ_STR(sbxc_current(f->s)->nav_cycle, "2601");
    r.u.session.nav_private = 0;
    f_record(f, &r);
    f_run(f, 100);
    T_EQ_INT(sbxc_nav(f->s), SBXC_NAVDATA_COMING);
    gen = v->navdata_gen;
    LIVE("EIDW 2601", big, 9000, 0, 7000);
    f_run(f, 100);
    T_ASSERT(sbxc_nav(f->s) == SBXC_NAVDATA_COMING && v->navdata_gen == gen);
    T_ASSERT(sbxc_nav_progress(f->s, &done, &all) && done == 7000 && all == 9000);
    LIVE("EIDW 2601", big, 9000, 7000, 2000);
    f_run(f, 100);
    T_ASSERT(sbxc_nav(f->s) == SBXC_NAVDATA_HERE && v->navdata_len == 9000 && v->navdata_gen == gen + 1u);
    T_ASSERT(!sbxc_nav_progress(f->s, &done, &all));
    T_ASSERT(v->navdata != NULL && memcmp(v->navdata, big, 9000) == 0);
    T_EQ_STR(v->airport, "{\"icao\": \"EIDW\"}"); /* that is another file */
    LIVE("EIDW 2602", big + 100, 8000, 0, 7000); /* the one before is over with the first piece of the next */
    f_run(f, 100);
    T_ASSERT(sbxc_nav(f->s) == SBXC_NAVDATA_COMING && v->navdata == NULL);
    LIVE("EIDW 2602", big + 100, 8000, 7001, 900); /* a hole */
    f_run(f, 100);
    T_ASSERT(v->navdata == NULL && f->online);
    LIVE("EIDW 2602", big + 100, 500, 0, 500);
    f_run(f, 100);
    T_ASSERT(v->navdata_len == 500 && memcmp(v->navdata, big + 100, 500) == 0);
    LIVE("", big, 0, 0, 0); /* not any more */
    f_run(f, 100);
    T_ASSERT(v->navdata == NULL && v->navdata_len == 0 && v->airport != NULL);
    LIVE("EIDW 2602", big, 500, 0, 500);
    f_run(f, 100);
    T_ASSERT(v->navdata != NULL);
    r.kind = V2_SBX_K_CURRENT; /* it left the session */
    memset(&r.u.current, 0, sizeof r.u.current);
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(v->navdata == NULL && sbxc_nav(f->s) == SBXC_NAVDATA_NONE);

    T_CASE("sbxc: files of one name of several accounts");
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_FILE;
    r.u.file.kind = V2_SBX_F_NAVDATA;
    snprintf(r.u.file.name, sizeof r.u.file.name, "EIDW 2601");
    n = v->nfiles;
    for (i = 0; i < 3; i++) {
        r.u.file.owner_cid = i < 2 ? 1000002u - (uint32_t)i : 1000002u; /* the third is the first again */
        r.u.file.size = 100u + (uint32_t)i;
        f_record(f, &r);
    }
    f_run(f, 100);
    T_ASSERT(v->nfiles == n + 2u && v->files[n].owner_cid == 1000001 && v->files[n + 1u].owner_cid == 1000002 &&
             v->files[n + 1u].size == 102);
    r.kind = V2_SBX_K_FILE_GONE;
    r.u.file.owner_cid = 1000001;
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(v->nfiles == n + 1u && v->files[n].owner_cid == 1000002);

    T_CASE("sbxc: the flight plan of an aircraft and its line");
    f_state(f, "fms"); /* before it, too */
    f_run(f, 100);
    T_ASSERT(sbxc_fms(f->s, arr) == NULL);
    f_state(f, "aircraft-arrival");
    f_run(f, 100);
    T_ASSERT(sbxc_fms(f->s, arr) != NULL && sbxc_fms(f->s, arr)->nleg == 4 && sbxc_fms_line(f->s, arr) == NULL);
    f_state(f, "fms-line route");
    f_run(f, 100);
    T_ASSERT(sbxc_fms_line(f->s, arr) != NULL && sbxc_fms(f->s, arr) != NULL);
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_AIRCRAFT;
    r.u.ac = *sbxc_aircraft(f->s, arr);
    r.u.ac.fms++; /* it has another one, which is still to come */
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(sbxc_fms(f->s, arr) == NULL && sbxc_fms_line(f->s, arr) == NULL && sbxc_aircraft(f->s, arr)->fms_leg == 1);
    r.u.ac.fms = 0;
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(sbxc_fms(f->s, arr) == NULL && sbxc_aircraft(f->s, arr)->fms_leg == -1);

    T_CASE("sbxc: 32 MB there and back");
    T_EQ_INT(sbxc_upload(f->s, f->c, V2_SBX_F_NAVDATA, "EIDW", big, V2_SBX_NAVDATA_MAX + 1u, ms_of(f)), 0);
    id = sbxc_upload(f->s, f->c, V2_SBX_F_NAVDATA, "EIDW", big, V2_SBX_NAVDATA_MAX, ms_of(f));
    T_ASSERT(id != 0);
    f_run(f, 160000);
    T_ASSERT(f->put_kind == V2_SBX_F_NAVDATA && f->put_n == V2_SBX_NAVDATA_MAX && memcmp(f->put, big, f->put_n) == 0);
    f_run(f, 60000); /* the server writes it into its database: that takes a while */
    T_ASSERT(sbxc_pending(f->s, id));
    f_reply(f, id, V2_SBX_R_OK, 0, "Stored.");
    f_run(f, 200);
    T_ASSERT(!sbxc_pending(f->s, id));
    id = sbxc_download(f->s, f->c, V2_SBX_F_NAVDATA, "EIDW", ms_of(f));
    f_run(f, 100);
    T_ASSERT(id != 0 && f->get_id == id);
    for (i = 0; i < V2_SBX_NAVDATA_MAX; i += n) {
        n = V2_SBX_NAVDATA_MAX - i < 7000u ? V2_SBX_NAVDATA_MAX - i : 7000u;
        f_kind(f, id, V2_SBX_OP_DATA, V2_SBX_F_NAVDATA, "EIDW", big, V2_SBX_NAVDATA_MAX, i, n);
        f_run(f, 20);
    }
    f_reply(f, id, V2_SBX_R_OK, 0, "");
    f_run(f, 5000);
    T_ASSERT(sbxc_take(f->s, id, &got, &n) && n == V2_SBX_NAVDATA_MAX && memcmp(got, big, n) == 0);
    free(got);

    T_CASE("sbxc: a server that knows no navigation data");
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_SERVER;
    r.u.server = v->server;
    r.u.server.max_navdata = 0; /* it does not say anything of it */
    f_record(f, &r);
    f_run(f, 100);
    T_EQ_INT(v->state, SBXC_READY);
    T_EQ_INT(sbxc_upload(f->s, f->c, V2_SBX_F_NAVDATA, "EIDW", big, 100, ms_of(f)), 0);
    T_EQ_INT(sbxc_download(f->s, f->c, V2_SBX_F_NAVDATA, "EIDW", ms_of(f)), 0);
    id = sbxc_upload(f->s, f->c, V2_SBX_F_AIRPORT, "EIDW", big, 100, ms_of(f));
    T_ASSERT(id != 0);
    f_free(f);
    free(f);
    free(big);
}

static void f_live(fake *f, const char *icao, const char *text, size_t from, size_t n)
{
    f_file(f, 0, V2_SBX_OP_LIVE, icao, text, strlen(text), from, n);
}

static void test_airports(void)
{
    fake *f = calloc(1, sizeof *f);
    const sbxc_view *v;
    const sbxc_airport *a;
    v2_sbx_record r;
    uint32_t gen, first, many;
    size_t done = 0, all = 0;
    int i;
    if (f == NULL)
        return;

    T_CASE("sbxc: the airports of a session, the primary one first");
    f_begin(f, V2_CAP_SWEATBOX, 5000, NEW_SERVER | SAY_AIRPORTS);
    v = sbxc_get(f->s);
    T_EQ_STR(f->want, "watch airports");
    T_EQ_INT(f->watches, 1);
    T_ASSERT(v->state == SBXC_READY && v->server.max_airports == 16 && v->nairports == 2);
    if (v->nairports != 2) {
        f_free(f);
        free(f);
        return;
    }
    T_EQ_STR(v->airports[0].r.icao, "EIDW"); /* though it came second */
    T_EQ_STR(v->airports[1].r.icao, "XXDB");
    T_EQ_STR(sbxc_current(f->s)->airports, "EIDW XXDB");
    T_ASSERT(v->airports[1].len == 16 && memcmp(v->airports[1].file, SECOND, 17) == 0);
    T_ASSERT(v->airport == v->airports[0].file && v->airport_len == 16 && v->airport_gen == 1);
    T_EQ_STR(v->airport, "{\"icao\": \"EIDW\"}");
    T_ASSERT(sbxc_airport_of(f->s, "XXDB") == &v->airports[1] && sbxc_airport_of(f->s, "XXDC") == NULL);
    T_ASSERT(sbxc_airport_of(f->s, sbxc_by_callsign(f->s, "AAL365")->at) == &v->airports[1]);
    T_ASSERT(sbxc_airport_of(f->s, sbxc_by_callsign(f->s, "AAL123")->at) == &v->airports[0]);
    T_EQ_STR(sbxc_by_callsign(f->s, "AAL123")->at, "EIDW"); /* the server left it empty */

    T_CASE("sbxc: another layout, one that another takes the place of, one that goes on its way");
    first = v->airports[1].gen;
    T_ASSERT(first != 0 && v->airports[0].gen != 0 && first != v->airports[0].gen);
    f_live(f, "XXDB", "{\"icao\": \"XXDB\", \"name\": 1}", 0, 20);
    f_run(f, 100);
    T_ASSERT(v->airports[1].gen == first && v->airports[1].len == 16); /* the one before, until all of it is here */
    T_ASSERT(sbxc_layout_progress(f->s, "XXDB", &done, &all) && done == 20 && all == 27);
    T_ASSERT(!sbxc_layout_progress(f->s, "EIDW", &done, &all) && !sbxc_layout_progress(f->s, "XXDC", &done, &all));
    f_live(f, "XXDB", "{\"icao\": \"XXDB\", \"name\": 1}", 20, 7);
    f_run(f, 100);
    T_ASSERT(v->airports[1].gen != first && v->airports[1].len == 27 && v->airport_gen == 1);
    T_ASSERT(!sbxc_layout_progress(f->s, "XXDB", &done, &all));
    gen = v->airports[1].gen;
    f_live(f, "XXDB", SECOND, 0, 10);
    f_live(f, "EIDW", "{\"icao\":  \"EIDW\"}", 0, 17); /* the server thought better of it */
    f_live(f, "XXDB", SECOND, 10, 6);
    f_run(f, 100);
    T_ASSERT(v->airports[1].gen == gen && v->airports[1].len == 27);
    T_ASSERT(v->airport_len == 17 && v->airport_gen == 2 && v->airport == v->airports[0].file);
    f_live(f, "XXDB", SECOND, 0, 10);
    f_state(f, "airport-gone");
    f_live(f, "XXDB", SECOND, 10, 6);
    f_live(f, "XXDB", SECOND, 0, 16);
    f_run(f, 100);
    T_ASSERT(v->nairports == 1 && sbxc_airport_of(f->s, "XXDB") == NULL && v->airport_gen == 2);
    f_state(f, "airport-second");
    f_run(f, 100);
    T_ASSERT(v->nairports == 2 && v->airports[1].file == NULL && v->airports[1].gen == 0); /* it is there, its layout is not yet */
    f_live(f, "XXDB", SECOND, 0, 16);
    f_run(f, 100);
    T_ASSERT(v->airports[1].file != NULL && v->airports[1].gen != 0 && v->airports[1].gen != first && v->airports[1].gen != gen);

    T_CASE("sbxc: one that nobody has, and one that has no layout any more");
    f_state(f, "airport-coming");
    f_run(f, 100);
    T_ASSERT(v->nairports == 3 && v->airports[2].r.state == V2_SBX_APT_COMING && v->airports[2].r.worked && v->airports[2].file == NULL);
    f_live(f, "XXDC", "{\"icao\": \"XXDC\"}", 0, 16);
    f_run(f, 100);
    T_ASSERT(v->airports[2].file != NULL);
    f_state(f, "airport-nobody");
    f_run(f, 100);
    T_ASSERT(v->nairports == 3 && v->airports[2].r.state == V2_SBX_APT_NOBODY && v->airports[2].file == NULL && v->airports[2].gen == 0);
    f_live(f, "XXDB", "", 0, 0);
    f_run(f, 100);
    T_ASSERT(v->airports[1].file == NULL && v->airports[1].len == 0 && v->airport != NULL);
    f_live(f, "XXDB", SECOND, 0, 16);
    f_run(f, 100);

    T_CASE("sbxc: an airport without a name is none, and any number but 0 says that it is the primary one");
    r = rec_of("airport-second");
    r.u.airport.icao[0] = '\0';
    f_record(f, &r);
    r = rec_of("airport-primary");
    r.u.airport.primary = 7;
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(v->nairports == 3 && v->airports[0].r.primary == 1 && v->airports[1].r.icao[0] != '\0');
    T_EQ_STR(v->airports[0].r.icao, "EIDW");

    T_CASE("sbxc: another one is the primary one now");
    gen = v->airport_gen;
    r = rec_of("airport-primary");
    r.u.airport.primary = 0;
    f_record(f, &r);
    r = rec_of("airport-second");
    r.u.airport.primary = 1;
    f_record(f, &r);
    f_run(f, 100);
    T_EQ_STR(v->airports[0].r.icao, "XXDB");
    T_EQ_STR(v->airports[1].r.icao, "EIDW");
    T_ASSERT(v->airport == v->airports[0].file && v->airport_gen != gen && sbxc_airport_of(f->s, "") == &v->airports[0]);
    T_ASSERT(v->airport_len == 16 && v->airports[1].len == 17);

    T_CASE("sbxc: going back keeps the airports, another session does not");
    f_state(f, "reset");
    f_run(f, 100);
    T_ASSERT(v->nac == 0 && v->nairports == 3 && v->airport != NULL);
    gen = v->airport_gen;
    f_state(f, "current-none");
    f_run(f, 100);
    T_ASSERT(v->nairports == 0 && v->airport == NULL && v->airport_gen == gen + 1u && sbxc_airport_of(f->s, "") == NULL);

    T_CASE("sbxc: more airports than anybody has");
    f_state(f, "current");
    r = rec_of("airport-second");
    for (i = 0; i < 100; i++) {
        snprintf(r.u.airport.icao, sizeof r.u.airport.icao, "X%03u", (unsigned)i % 1000u);
        f_record(f, &r);
        if (i % 20 == 0)
            f_run(f, 50);
    }
    f_run(f, 200);
    many = (uint32_t)v->nairports;
    T_ASSERT(many >= 16 && many < 100);

    T_CASE("sbxc: a server that changes its mind has one airport again");
    f_state(f, "server-on session-dublin");
    f_run(f, 200);
    T_ASSERT(v->server.max_airports == 0 && v->nairports == 1 && v->airports[0].r.primary);
    T_EQ_STR(v->airports[0].r.icao, "EIDW");
    many = 1;

    T_CASE("sbxc: the airports after a new connection");
    tp_conn_close(f->conn, TP_CLOSE_APP, "go away");
    f_run(f, 100);
    T_ASSERT(!f->online && v->nairports == many); /* what was, until the answer */
    f_run(f, 8000);
    T_ASSERT(f->online && v->state == SBXC_READY && v->nairports == 2 && v->airport != NULL);
    T_EQ_STR(f->want, "watch airports");
    f_free(f);

    T_CASE("sbxc: a client that does not say that it can show several");
    f_begin(f, V2_CAP_SWEATBOX, 5000, NEW_SERVER);
    v = sbxc_get(f->s);
    T_EQ_STR(f->want, "watch");
    a = sbxc_airport_of(f->s, "");
    T_ASSERT(v->nairports == 1 && a == v->airports && a != NULL && v->airport == a->file && v->airport_gen == 1);
    if (a != NULL) {
        T_EQ_STR(a->r.icao, "EIDW");
        T_EQ_STR(a->r.file, "EIDW");
        T_ASSERT(a->r.primary && a->r.worked && a->r.state == V2_SBX_APT_HERE && a->r.aircraft == 12 && a->r.source == V2_SBX_FROM_LIBRARY);
    }
    f_state(f, "session-two aircraft-elsewhere"); /* what it is told of them does no harm */
    f_run(f, 100);
    T_ASSERT(v->nairports == 1 && v->nac == 3 && v->airport_gen == 1);

    T_CASE("sbxc: it says so later, and everything comes again");
    sbxc_say_airports(f->s, f->c, ms_of(f));
    sbxc_say_airports(f->s, f->c, ms_of(f));
    f_run(f, 200);
    T_EQ_STR(f->want, "watch airports");
    T_ASSERT(f->watches == 2 && v->nairports == 2 && v->nac == 2 && v->airport != NULL);
    f_free(f);

    T_CASE("sbxc: an older server, to a client that can show several");
    f_begin(f, V2_CAP_SWEATBOX, 5000, SAY_AIRPORTS);
    v = sbxc_get(f->s);
    sbxc_want(f->s, f->c, SBXC_NAV_ALL, ms_of(f));
    f_run(f, 200);
    T_EQ_STR(f->want, "watch navdata live airports world");
    T_ASSERT(f->watches == 2 && v->server.max_airports == 0 && v->nairports == 1 && v->airport == v->airports[0].file);
    T_ASSERT(sbxc_airport_of(f->s, sbxc_by_callsign(f->s, "AAL123")->at) == v->airports);
    gen = v->airport_gen;
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_SESSION;
    r.u.session = *sbxc_current(f->s);
    snprintf(r.u.session.icao, sizeof r.u.session.icao, "XXDB"); /* `airport NAME` there */
    snprintf(r.u.session.airport, sizeof r.u.session.airport, "Bravo easy");
    f_record(f, &r);
    f_live(f, "Bravo easy", SECOND, 0, 10);
    f_run(f, 100);
    T_ASSERT(sbxc_layout_progress(f->s, "XXDB", &done, &all) && done == 10 && all == 16); /* the only one, by its name in the library */
    f_live(f, "Bravo easy", SECOND, 10, 6);
    f_run(f, 100);
    T_ASSERT(v->nairports == 1 && v->airport_gen == gen + 1u && v->airport != NULL && strcmp(v->airport, SECOND) == 0);
    T_EQ_STR(v->airports[0].r.icao, "XXDB");
    T_EQ_STR(v->airports[0].r.file, "Bravo easy");
    r.u.session.icao[0] = r.u.session.airport[0] = '\0'; /* and none */
    f_record(f, &r);
    f_live(f, "", "", 0, 0);
    f_run(f, 100);
    T_ASSERT(v->nairports == 0 && v->airport == NULL && v->airport_gen == gen + 2u);
    snprintf(r.u.session.icao, sizeof r.u.session.icao, "XXDC");
    f_record(f, &r);
    f_run(f, 100);
    T_ASSERT(v->nairports == 1 && v->airports[0].r.state == V2_SBX_APT_COMING && v->airport == NULL && v->airport_gen == gen + 2u);
    sbxc_find(f->s, 0, "bravo"); /* it would not know the word */
    f_run(f, 20000);
    T_ASSERT(f->watches == 2 && f->finds == 0 && v->source.state == V2_SBX_SOURCE_NONE && sbxc_found(f->s, 0, NULL) == NULL);
    f_free(f);
    free(f);
}

static void test_find(void)
{
    fake *f = calloc(1, sizeof *f);
    const sbxc_line *l[8];
    const v2_sbx_found *r;
    const char *of = NULL;
    char big[200];
    size_t i;
    int n;
    if (f == NULL)
        return;

    T_CASE("sbxc: airports by name, from the server");
    f_begin(f, V2_CAP_SWEATBOX, 5000, NEW_SERVER | SAY_AIRPORTS);
    T_ASSERT(sbxc_get(f->s)->source.state == V2_SBX_SOURCE_READY && sbxc_found(f->s, 0, NULL) == NULL);
    sbxc_find(f->s, 0, "bravo");
    f_run(f, 300);
    T_EQ_STR(f->look, "find bravo");
    r = sbxc_found(f->s, 0, &of);
    T_ASSERT(f->finds == 1 && r != NULL && r->nhit == 2 && strcmp(r->hit[0].icao, "XXDB") == 0);
    T_EQ_STR(of, "bravo");
    for (i = 0; i < 50; i++) { /* as a window does it, in each of its pictures */
        sbxc_find(f->s, 0, "bravo");
        f_run(f, 100);
    }
    T_ASSERT(f->finds == 1 && sbxc_lines(f->s, 0, l, 8) == 0); /* not again, and nobody reads of it */

    T_CASE("sbxc: only the newest of what is typed is asked for, one at a time");
    f->find_mute = 1;
    sbxc_find(f->s, 0, "c");
    f_run(f, 300);
    T_ASSERT(f->finds == 2);
    sbxc_find(f->s, 0, "ch");
    f_run(f, 300);
    sbxc_find(f->s, 0, "cha");
    f_run(f, 300);
    r = sbxc_found(f->s, 0, &of);
    T_ASSERT(f->finds == 2 && r != NULL && strcmp(of, "bravo") == 0); /* what was, until there is something newer */
    f_found(f);
    f->find_mute = 0;
    f_run(f, 400);
    T_ASSERT(f->finds == 3 && strcmp(f->look, "find cha") == 0 && sbxc_found(f->s, 0, &of) != NULL && strcmp(of, "cha") == 0);
    n = f->finds;
    for (i = 0; i < 40; i++) {
        snprintf(big, sizeof big, "x%u", (unsigned)i);
        sbxc_find(f->s, 0, big);
        f_run(f, 25);
    }
    T_ASSERT(f->finds - n <= 5); /* somebody types very fast for a second */

    T_CASE("sbxc: two searches side by side");
    f_run(f, 1000);
    n = f->finds;
    sbxc_find(f->s, 1, "@53.42,-6.27");
    f_run(f, 300);
    T_ASSERT(f->finds == n + 1 && strcmp(f->look, "find @53.42,-6.27") == 0 && sbxc_found(f->s, 1, &of) != NULL && strcmp(of, "@53.42,-6.27") == 0);
    T_ASSERT(sbxc_found(f->s, 0, &of) != NULL && strcmp(of, "x39") == 0 && sbxc_found(f->s, 2, NULL) == NULL);

    T_CASE("sbxc: the server has not got its list yet");
    f->coming = 1;
    sbxc_find(f->s, 0, "delta");
    f_run(f, 400);
    n = f->finds;
    T_ASSERT((r = sbxc_found(f->s, 0, &of)) != NULL && r->coming && r->nhit == 0);
    f_run(f, 1000);
    T_EQ_INT(f->finds, n);
    f->coming = 0;
    f_run(f, 3000);
    T_ASSERT(f->finds == n + 1 && (r = sbxc_found(f->s, 0, &of)) != NULL && !r->coming && r->nhit == 2);

    T_CASE("sbxc: the server has got others in the meantime");
    f_run(f, 5000);
    n = f->finds;
    f_state(f, "source-coming"); /* only that is new */
    f_run(f, 200);
    f_state(f, "source-ready");
    f_run(f, 5000);
    T_ASSERT(f->finds > n && f->finds <= n + 4); /* each of the two */
    n = f->finds;
    f_run(f, 5000);
    T_EQ_INT(f->finds, n);

    T_CASE("sbxc: no answer, a long text, and another connection");
    f->find_mute = 1;
    sbxc_find(f->s, 0, "echo");
    f_run(f, 400);
    n = f->finds;
    f_run(f, 16000);
    T_EQ_INT(f->finds, n + 1);
    T_ASSERT(sbxc_lines(f->s, 0, l, 8) == 0);
    f->find_mute = 0;
    f_reply(f, f->find, V2_SBX_R_ERROR, 0, "Not now.");
    memset(big, 0, sizeof big);
    for (i = 0; i + 2u < sizeof big; i += 2)
        memcpy(big + i, "\xC3\xA9", 2);
    sbxc_find(f->s, 0, big);
    f_run(f, 600);
    T_ASSERT(strlen(f->look) == 5 + 62 && sbxc_found(f->s, 0, &of) != NULL && strlen(of) == 62);
    sbxc_find(f->s, 0, "");
    f_run(f, 300);
    n = f->finds;
    tp_conn_close(f->conn, TP_CLOSE_APP, "go away");
    f_run(f, 100);
    T_ASSERT(!f->online && sbxc_found(f->s, 0, NULL) == NULL);
    f_run(f, 8000);
    T_ASSERT(f->online && f->finds == n && sbxc_lines(f->s, 0, l, 8) == 0);
    f_state(f, "source-coming");
    f_run(f, 100);
    T_ASSERT(sbxc_get(f->s)->source.state == V2_SBX_SOURCE_COMING && sbxc_get(f->s)->source.percent == 42);
    f_free(f);
    free(f);
}

static void test_all_places(void)
{
    fake *f = calloc(1, sizeof *f);
    const sbxc_view *v;
    const sbxc_line *l[8];
    size_t done, all;
    uint32_t gen;
    if (f == NULL)
        return;

    T_CASE("sbxc: where all airports are, once, and only when somebody wants it");
    f_begin(f, V2_CAP_SWEATBOX, 5000, NEW_SERVER | SAY_AIRPORTS);
    v = sbxc_get(f->s);
    f_run(f, 1000);
    T_ASSERT(f->places == 0 && v->places == NULL && v->source.places);
    sbxc_want_places(f->s);
    f->places_how = 2;
    f_run(f, 300);
    T_ASSERT(f->places == 1 && sbxc_places_progress(f->s, &done, &all) && done == 0 && all == 0);
    f_kind(f, f->places_id, V2_SBX_OP_DATA, V2_SBX_F_PLACES, "", PLACES, PLACES_N, 0, 20);
    f_run(f, 200);
    T_ASSERT(sbxc_places_progress(f->s, &done, &all) && done == 20 && all == PLACES_N && v->places == NULL);
    f_kind(f, f->places_id, V2_SBX_OP_DATA, V2_SBX_F_PLACES, "", PLACES, PLACES_N, 20, PLACES_N - 20u);
    f_run(f, 200);
    T_ASSERT(v->places == NULL); /* the last word is the server's */
    gen = v->gen;
    f_reply(f, f->places_id, V2_SBX_R_OK, 0, "");
    f_run(f, 200);
    T_ASSERT(v->places != NULL && v->places_len == PLACES_N && memcmp(v->places, PLACES, PLACES_N) == 0 && v->places_gen == 1 && v->gen == gen);
    T_ASSERT(!sbxc_places_progress(f->s, &done, &all) && sbxc_lines(f->s, 0, l, 8) == 0);
    f_run(f, 200000);
    T_EQ_INT(f->places, 1);

    T_CASE("sbxc: the list stays when the connection is lost, and is not asked for again");
    tp_conn_close(f->conn, TP_CLOSE_APP, "go away");
    f_run(f, 100);
    T_ASSERT(!f->online && v->places != NULL);
    f_run(f, 8000);
    T_ASSERT(f->online && f->places == 1 && v->places_gen == 1);

    T_CASE("sbxc: another list when the server has got other airports, and the old one until then");
    f->places_how = 1;
    f_state(f, "source-coming");
    f_run(f, 500);
    T_ASSERT(f->places == 1 && v->places != NULL);
    f_state(f, "source-ready");
    f_run(f, 1000);
    T_ASSERT(f->places == 2 && v->places != NULL && v->places_gen == 1); /* refused */
    f_run(f, 50000);
    T_EQ_INT(f->places, 2);
    f->places_how = 0;
    f_run(f, 12000);
    T_ASSERT(f->places == 3 && v->places_gen == 2);
    f_state(f, "source-off");
    f_run(f, 500);
    T_ASSERT(v->places == NULL && v->places_gen == 3 && sbxc_lines(f->s, 0, l, 8) == 0);

    T_CASE("sbxc: a list that does not come, or is another file, or none");
    f->places_how = 2;
    f_state(f, "source-ready");
    f_run(f, 500);
    T_EQ_INT(f->places, 4);
    f_run(f, 16000);
    T_ASSERT(!sbxc_places_progress(f->s, &done, &all));
    f_kind(f, f->places_id, V2_SBX_OP_DATA, V2_SBX_F_PLACES, "", PLACES, PLACES_N, 0, PLACES_N); /* late: nobody's */
    f_run(f, 200);
    T_ASSERT(v->places == NULL);
    f_run(f, 60000);
    T_EQ_INT(f->places, 5);
    f_kind(f, f->places_id, V2_SBX_OP_DATA, V2_SBX_F_NAVDATA, "", PLACES, PLACES_N, 0, PLACES_N);
    f_run(f, 200);
    T_ASSERT(v->places == NULL && !sbxc_places_progress(f->s, &done, &all));
    f_run(f, 61000);
    T_EQ_INT(f->places, 6);
    f_kind(f, f->places_id, V2_SBX_OP_DATA, V2_SBX_F_PLACES, "", "\x07XXDB", 5, 0, 5); /* a version that this client does not know */
    f_reply(f, f->places_id, V2_SBX_R_OK, 0, "");
    f_run(f, 200);
    T_ASSERT(v->places == NULL && sbxc_lines(f->s, 0, l, 8) == 0);
    f_free(f);

    T_CASE("sbxc: an older server is not asked");
    f_begin(f, V2_CAP_SWEATBOX, 5000, SAY_AIRPORTS);
    sbxc_want_places(f->s);
    f_run(f, 70000);
    T_ASSERT(f->places == 0 && sbxc_get(f->s)->places == NULL);
    f_free(f);
    free(f);
}

void suite_v2_sweatbox(void)
{
    gold_load();
    test_golden();
    test_one_airport();
    test_top_of_descent();
    test_motion();
    test_lenient();
    test_names();
    test_file_message();
    test_places();
    test_view();
    test_transfers();
    test_navdata();
    test_airports();
    test_find();
    test_all_places();
}
