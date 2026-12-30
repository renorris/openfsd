/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How the sweatbox's aircraft move for those who see them, 60 times a second: on the map of its window (gui/sbxpose.h), from a
 * record each second that comes up to 300 ms late, and in a pilot's simulator, from the network's STATEs. Both are compared
 * with the simulation itself (sbx_flights.h). FLIGHTS_SAY=1 prints the numbers. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "fms_fly.h"
#include "sbx_flights.h"
#include "sbx_play.h"
#include "suites.h"

#include "gui/sbxpose.h"
#include "v2/filter.h"

#define LATE_MS 300u     /* a record, at most */
#define STATE_MS 100u    /* a STATE */
#define ANG_DEG (360.0 / 65536.0)

/* The most each flight may be off, by its number: on the map, where bank and pitch are not drawn, and on the network. What is
 * left is what begins or ends between two records: a roll into a turn, and most of all a corner on the ground. */
static const struct {
    double map[FL_AXES], net[FL_AXES]; /* heading, bank, pitch in degrees; altitude, position in feet */
} MOST[] = {
    {{0.8, 12, 2, 2.5, 2.5}, {1.1, 4.5, 1, 4, 4.5}}, /* jet: turns */
    {{2.6, 14, 2, 1.5, 4}, {0.9, 4.5, 1, 1, 4.5}},   /* light aircraft: turns */
    {{0.6, 6, 1, 0.1, 2}, {1, 2, 1, 0.1, 4.5}},      /* heavy: turns */
    {{6, 22, 2.5, 3.5, 4}, {2, 6.5, 1.5, 3, 4.5}},   /* helicopter */
    {{0.8, 11, 2, 0.1, 2.5}, {0.8, 3, 1, 0.1, 4.5}}, /* hold */
    {{7, 10, 2, 5.5, 5}, {3, 3, 1.5, 4.5, 4.5}},     /* approach with an arc of constant radius; leaves the runway */
    {{36, 18, 3.5, 4, 4}, {6.5, 4.5, 1.5, 3.5, 4.5}}, /* circuits; taxis */
    {{14, 10, 2, 5, 4}, {7.5, 3, 1.5, 4.5, 4.5}},    /* airliner: from stand to stand */
    {{26, 0.1, 0.1, 0.1, 4}, {4, 0.1, 0.1, 0.1, 2}}, /* corners, on the ground */
    {{0.8, 11, 2, 0.1, 2.5}, {1, 3, 1, 0.1, 4.5}}    /* time: pause, back, forward */
};

static void test_flights(void)
{
    size_t i;
    int k;
    const int say = getenv("FLIGHTS_SAY") != NULL;
    T_ASSERT(flights_count() == sizeof MOST / sizeof MOST[0]);
    for (i = 0; i < flights_count() && i < sizeof MOST / sizeof MOST[0]; i++) {
        flight f;
        flight_score older, map, wire;
        flight_cost c;
        T_CASE(flights_name(i));
        T_EQ_INT(flight_fly(i, &f), 0);
        if (f.n == 0)
            continue;
        flight_on_map(&f, 1, LATE_MS, &older, &c, NULL, NULL);
        flight_on_map(&f, 0, LATE_MS, &map, &c, NULL, NULL);
        if (say) {
            score_print(&older, "map, older");
            score_print(&map, "map");
        }
        T_ASSERT((double)c.told < 1.05 * f.v[f.n - 1u].at / 1000.0); /* a record each second */
        T_ASSERT((double)c.bytes / (double)c.told < 160.0);
        for (k = 0; k < FL_AXES; k++)
            T_ASSERT(map.err[k] <= MOST[i].map[k]);
        T_ASSERT(map.err[FL_POS] < older.err[FL_POS]);
        T_ASSERT(map.off2[FL_HDG] < older.off2[FL_HDG] / 4.0 && map.off2[FL_POS] < older.off2[FL_POS] / 20.0);
        flight_on_network(&f, V2_TIER_A, 100000u, STATE_MS, &wire, &c, NULL, NULL);
        if (say)
            score_print(&wire, "network, tier A");
        for (k = 0; k < FL_AXES; k++)
            T_ASSERT(wire.err[k] <= MOST[i].net[k]);
        flight_free(&f);
    }
}

static void strong(sbx_sim *s)
{
    T_EQ_INT(play_cmd(s, 0, "wind 250/20"), 0);
    T_EQ_INT(play_cmd(s, 0, "wind 3000 270/40 fl300 280/80"), 0);
}

/* A turn in the wind is no circle over the ground, but what draws it takes it for one until the next record comes: a little more is
 * right, a jump is not. */
static void test_in_wind(void)
{
    size_t i;
    fly_weather = strong;
    for (i = 0; i < flights_count() && i < sizeof MOST / sizeof MOST[0]; i++) {
        const int lands = i == 5 || i == 7; /* the nose comes round to the runway, and the way does not */
        flight f;
        flight_score map, wire;
        flight_cost c;
        T_CASE(flights_name(i));
        T_EQ_INT(flight_fly(i, &f), 0);
        if (f.n == 0)
            continue;
        flight_on_map(&f, 0, LATE_MS, &map, &c, NULL, NULL);
        T_ASSERT(map.err[FL_HDG] <= MOST[i].map[FL_HDG] && map.err[FL_ALT] <= MOST[i].map[FL_ALT] + 3.0);
        T_ASSERT(map.err[FL_POS] <= (lands ? 16.0 : 7.0));
        flight_on_network(&f, V2_TIER_A, 100000u, STATE_MS, &wire, &c, NULL, NULL);
        if (getenv("FLIGHTS_SAY") != NULL) {
            score_print(&map, "wind, map");
            score_print(&wire, "wind, network");
        }
        T_ASSERT(wire.err[FL_HDG] <= MOST[i].net[FL_HDG] && wire.err[FL_ALT] <= MOST[i].net[FL_ALT] + 1.5 && wire.err[FL_POS] <= (lands ? 7.0 : 5.0));
        flight_free(&f);
    }
    fly_weather = NULL;
}

/* ---- a turn that goes on ---- */

typedef struct {
    double from, to;         /* s */
    double hdg, pos;         /* the most it was off */
    double least, most;      /* degrees from one frame to the next */
    flight_pose was;
    int n;
} steady;

static void look(void *ud, double ms, const flight_pose *shown, const flight_pose *exact)
{
    steady *s = ud;
    if (exact == NULL || ms < s->from * 1000.0 || ms > s->to * 1000.0)
        return;
    s->hdg = fmax(s->hdg, fabs(sbx_angle(shown->hdg, exact->hdg)));
    s->pos = fmax(s->pos, hypot(shown->x - exact->x, shown->y - exact->y));
    if (s->n++ > 0) {
        double d = fabs(sbx_angle(s->was.hdg, shown->hdg));
        s->least = fmin(s->least, d);
        s->most = fmax(s->most, d);
    }
    s->was = *shown;
}

static void test_steady(void)
{
    static const struct {
        size_t flight;
        double from, to, dps, ft, late; /* the turn, degrees/s; how far off at most on the map, on the network: more without an
                                           * autothrottle, as the speed drifts */
    } T[] = {{0, 90, 145, 1.9, 0.3, 1.0}, {1, 62, 95, 3.0, 0.3, 4.5}, {2, 135, 175, 1.8, 0.3, 1.3}, {5, 285, 325, 1.1, 0.4, 8.0}};
    size_t i;
    T_CASE("a turn that goes on: evenly, on the map and on the network");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        flight f;
        flight_score s;
        flight_cost c;
        steady y;
        T_EQ_INT(flight_fly(T[i].flight, &f), 0);
        memset(&y, 0, sizeof y);
        y.from = T[i].from;
        y.to = T[i].to;
        y.least = 1e9;
        flight_on_map(&f, 0, LATE_MS, &s, &c, look, &y);
        T_ASSERT(y.n > 1000 && y.hdg < 0.1 && y.pos < T[i].ft);
        /* as much in every frame, but for the step of a binary angle and the milliseconds a frame does not have */
        T_ASSERT(y.least > 0.9 * T[i].dps / 60.0 - 1.5 * ANG_DEG && y.most < 1.15 * T[i].dps / 60.0 + 1.5 * ANG_DEG);
        memset(&y, 0, sizeof y);
        y.from = T[i].from;
        y.to = T[i].to;
        flight_on_network(&f, V2_TIER_A, 100000u, STATE_MS, &s, &c, look, &y);
        T_ASSERT(y.n > 1000 && y.hdg < 0.7 && y.pos < T[i].late);
        flight_free(&f);
    }
}

/* ---- the poses themselves ---- */

static v2_sbx_aircraft rec_at(double lat, double lon, uint32_t t0) /* 100 m/s to the east, turning right 3 degrees/s */
{
    v2_sbx_aircraft a;
    v2_motion m;
    memset(&a, 0, sizeof a);
    memset(&m, 0, sizeof m);
    a.session = 7;
    a.lat_e7 = (int32_t)lround(lat * 1e7);
    a.lon_e7 = (int32_t)lround(lon * 1e7);
    a.gs_kt = 194;
    a.hdg = a.track = 90;
    m.t0 = t0;
    m.kind = V2_MODEL_FULL;
    m.hdg = 16384;
    m.ve = 10000;
    m.alt = 100000;
    m.yaw_rate = V2_RATE_PER_DEG(3);
    v2_sbx_motion_put(&a, &m);
    return a;
}

static double ft(sbx_pt a, sbx_pt b) { return sbx_dist_ft(a, b); }

static void test_pose(void)
{
    const uint32_t t0 = 4294967000u; /* over 2^32 on the way */
    v2_sbx_aircraft a = rec_at(53.42, -6.27, t0);
    sbp_frame f = {1.0 / 60.0, 0, 0.0, 0};
    sbp_pose p, q, r;
    const sbx_pt begin = {53.42, -6.27};
    T_CASE("sweatbox pose: from its motion");
    f.net_ms = t0 + 100;
    T_EQ_INT(sbp_step(&p, NULL, &a, &f), 1);
    T_ASSERT(p.told && fabs(ft(p.at, begin) - 32.8) < 0.3 && fabs(p.dir - 90.3) < 0.02 && fabs(p.track - 90.3) < 0.05);
    T_ASSERT(fabs(p.gs_kt - 194.4) < 0.1 && fabs(p.age - 0.1) < 1e-6 && fabs(p.alt_ft - 3280.8) < 0.1);
    f.net_ms = t0 + 1100; /* still the same record */
    T_EQ_INT(sbp_step(&q, &p, &a, &f), 1);
    T_ASSERT(fabs(q.dir - 93.3) < 0.02 && fabs(ft(q.at, begin) - 360.8) < 1.0);

    T_CASE("sweatbox pose: the next record is joined, not jumped to");
    a = rec_at(53.42 + 10.0 / 364567.0, -6.27, t0 + 1100); /* it went another way; now 10 ft north of where it began */
    a.lon_e7 = (int32_t)lround(q.at.lon * 1e7);
    f.net_ms = t0 + 1100;
    T_EQ_INT(sbp_step(&r, &q, &a, &f), 1);
    T_ASSERT(ft(r.at, q.at) < 0.1 && fabs(sbx_angle(r.dir, q.dir)) < 0.02);
    f.net_ms += 400;
    p = r;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 1);
    T_ASSERT(fabs(r.dir - 91.2) < 0.02);

    T_CASE("sweatbox pose: put somewhere else, or far away: there at once");
    p = r;
    a = rec_at(53.4201, -6.27, f.net_ms);
    a.mflags = V2_MF_TELEPORT;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 1);
    T_ASSERT(ft(r.at, (sbx_pt){53.4201, -6.27}) < 0.1 && fabs(r.dir - 90.0) < 0.01);
    p = r;
    a = rec_at(53.5, -6.27, f.net_ms + 1);
    f.net_ms += 1;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 1);
    T_ASSERT(ft(r.at, (sbx_pt){53.5, -6.27}) < 0.1);

    T_CASE("sweatbox pose: paused it stands, and goes on from there");
    a = rec_at(53.5, -6.27, f.net_ms);
    a.mflags = V2_MF_PAUSED;
    p = r;
    (void)sbp_step(&r, &p, &a, &f);
    f.net_ms += 60000;
    p = r;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 0); /* nothing to draw */
    T_ASSERT(ft(r.at, p.at) < 0.1 && r.dir == p.dir && r.age == 0.0);
    a = rec_at(53.5, -6.27, f.net_ms);
    p = r;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 1);
    T_ASSERT(ft(r.at, p.at) < 0.1);

    T_CASE("sweatbox pose: without a word for long it does not fly away");
    f.net_ms += 1999;
    p = r;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 1);
    f.net_ms += 60000;
    p = r;
    T_EQ_INT(sbp_step(&r, &p, &a, &f), 0);
    T_ASSERT(ft(r.at, p.at) < 1.0);
    a = rec_at(53.5, -6.27 + 0.0040, f.net_ms); /* 140 m on: heard of again */
    p = r;
    (void)sbp_step(&r, &p, &a, &f);
    T_ASSERT(ft(r.at, (sbx_pt){53.5, -6.266}) < 0.1);

    T_CASE("sweatbox pose: an older server's record, without its motion");
    memset(&a, 0, sizeof a);
    a.session = 7;
    a.lat_e7 = 534200000;
    a.lon_e7 = -62700000;
    a.hdg = 95; /* magnetic */
    a.track = 90;
    a.gs_kt = 100;
    a.alt_ft = 1000;
    f.magvar = 5.0;
    T_EQ_INT(sbp_step(&p, NULL, &a, &f), 1);
    T_ASSERT(!p.told && fabs(p.dir - 90.0) < 1e-9 && ft(p.at, begin) < 0.1);
    f.dt = 1.0;
    T_EQ_INT(sbp_step(&q, &p, &a, &f), 1);
    T_ASSERT(fabs(ft(q.at, begin) - 168.8) < 1.0 && q.track == 90.0);
    f.paused = 1;
    T_EQ_INT(sbp_step(&p, &q, &a, &f), 0);
    T_ASSERT(ft(p.at, q.at) < 0.1);
}

void suite_sbx_motion(void)
{
    test_pose();
    test_steady();
    test_flights();
    test_in_wind();
}
