/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flying a plan (sweatbox/fms.h), leg by leg: every path terminator, turns past a
 * fix and over it, holds from all sides, legs nobody would publish; then every
 * procedure of the invented world, to the touchdown and around again. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fms_fly.h"
#include "nav_world.h"
#include "suites.h"

#define NEAR(got, want, by)                                                                        \
    do {                                                                                           \
        double got_ = (got), want_ = (want);                                                       \
        t_checks++;                                                                                \
        if (!(fabs(got_ - want_) <= (by)))                                                         \
            t_fail(__FILE__, __LINE__, "%s: %.3f, not %.3f (within %.3f)", #got, got_, want_, (double)(by)); \
    } while (0)

/* A place by true bearing and miles from the one the hand-made legs are around, out at sea. */
static sbx_pt here(double brg, double nm)
{
    sbx_pt o;
    o.lat = 53.2;
    o.lon = -4.6;
    return sbx_offset(o, brg, nm);
}

/* Miles right of the line through `at` with that course, and along it. */
static double right_of(sbx_pt at, double crs, sbx_pt q, double *along)
{
    fseg g;
    double right, c, u;
    memset(&g, 0, sizeof g);
    g.p = at;
    g.h = crs;
    u = fseg_where(&g, q, 0.0, &right, &c);
    if (along != NULL)
        *along = u / NM_FT;
    return right / NM_FT;
}

typedef struct {
    sbx_sim *s;
    ac *c;
    fdraft d;
    flown f;
} trip;

static void trip_begin(trip *t, const char *type, sbx_pt at, double alt, double hdg, double kt)
{
    t->s = fly_world();
    t->c = fly_ac(t->s, type, at, alt, hdg, kt);
    fdraft_init(&t->d, NULL);
}

static void trip_fly(trip *t)
{
    fly_plan(t->s, t->c, &t->d);
    flown_begin(&t->f, t->s, t->c->pub.id);
}

static void trip_end(trip *t)
{
    flown_end(&t->f);
    sbx_sim_free(t->s);
}

/* ---- each terminator ------------------------------------------------------------------- */

static void to_fixes(void) /* IF TF CF DF RF AF */
{
    trip t;
    fleg *l;
    double r;
    trip_begin(&t, "A320", here(270, 12), 6000, 90, 230);
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 8));
    fly_leg(&t.d, SBX_PT_TF, "TWO", here(0, 0));
    fly_course(&t.d, SBX_PT_CF, "THREE", here(45, 12), 45);
    fly_leg(&t.d, SBX_PT_DF, "FOUR", here(80, 20));
    l = fly_leg(&t.d, SBX_PT_TF, "FIVE", here(90, 30)); /* the arc begins here, eastwards: its centre is 4 miles south */
    l->d.flags |= SBX_NL_OVERFLY;
    r = 5.0;
    fly_course(&t.d, SBX_PT_CF, "SIX", here(90, 40), 90);
    l = fly_leg(&t.d, SBX_PT_RF, "SEVEN", sbx_offset(sbx_offset(here(90, 40), 180, r), 90, r));
    l->d.turn = 'R';
    l->center.kind = SBX_NV_FIX;
    l->center.pos = sbx_offset(here(90, 40), 180, r);
    fly_course(&t.d, SBX_PT_CF, "EIGHT", sbx_offset(sbx_offset(sbx_offset(here(90, 40), 180, r), 90, r), 180, 6), 180);
    trip_fly(&t);
    T_ASSERT(t.f.p != NULL && t.f.p->n == 8);
    T_EQ_INT(flown_until(&t.f, 1800, 0), FLY_LEFT);
    flown_judge(&t.f, "to fixes");
    T_ASSERT(t.f.at[6].flown && t.f.at[6].arc > 0.0 && t.f.at[6].arc < 0.05);
    T_ASSERT(t.f.at[1].line < 0.05);
    trip_end(&t);

    trip_begin(&t, "B744", here(270, 25), 5000, 90, 220); /* a 12 mile arc anticlockwise from the west to the south */
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 20));
    fly_leg(&t.d, SBX_PT_TF, "ARC", here(270, 12));
    l = fly_course(&t.d, SBX_PT_AF, "END", here(180, 12), 270);
    l->d.turn = 'L';
    l->d.rho = 12;
    l->d.theta = 180;
    fly_rec(l, "MID", SBX_NV_VOR, here(0, 0));
    fly_course(&t.d, SBX_PT_CF, "MID", here(0, 0), 0);
    trip_fly(&t);
    T_EQ_INT(flown_until(&t.f, 1800, 0), FLY_LEFT);
    flown_judge(&t.f, "an arc");
    T_ASSERT(t.f.at[2].flown && t.f.at[2].arc > 0.0 && t.f.at[2].arc < 0.1);
    trip_end(&t);
}

static void from_fixes(void) /* FA FC FD FM */
{
    trip t;
    double along;
    trip_begin(&t, "A320", here(180, 9), 2500, 0, 230);
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(180, 5));
    fly_leg(&t.d, SBX_PT_TF, "TWO", here(0, 0));
    fly_alt(fly_course(&t.d, SBX_PT_FA, "TWO", here(0, 0), 30), SBX_ALT_ABOVE, 9500);
    fly_leg(&t.d, SBX_PT_DF, "FOUR", here(30, 40));
    fly_course(&t.d, SBX_PT_FC, "FOUR", here(30, 40), 60)->d.dist = 9;
    fly_leg(&t.d, SBX_PT_DF, "SIX", here(60, 70));
    fly_course(&t.d, SBX_PT_FD, "SIX", here(60, 70), 90)->d.dist = 12;
    fly_rec(&t.d.v[t.d.n - 1], "SIX", SBX_NV_VOR, here(60, 70));
    fly_leg(&t.d, SBX_PT_DF, "EIGHT", here(65, 95));
    fly_course(&t.d, SBX_PT_FM, "EIGHT", here(65, 95), 180);
    trip_fly(&t);
    t.c->hold_alt = 10000;
    T_EQ_INT(flown_until(&t.f, 2400, 0), FLY_WAITS);
    flown_judge(&t.f, "from fixes");
    /* until 9500 ft, along the course from TWO */
    T_ASSERT(t.f.at[2].to_alt > 9450 && t.f.at[2].to_alt < 9600);
    NEAR(right_of(here(0, 0), 30, t.f.at[2].to.p, &along), 0, 0.05);
    T_ASSERT(along > 2.0);
    /* 9 miles along the course from FOUR, but for the turn to the next one */
    NEAR(right_of(here(30, 40), 60, t.f.at[4].to.p, &along), 0, 0.05);
    NEAR(along, 9, 0.3);
    NEAR(right_of(here(60, 70), 90, t.f.at[6].to.p, NULL), 0, 0.05);
    NEAR(sbx_dist_nm(here(60, 70), t.f.at[6].to.p), 12, 0.3);
    /* and south until somebody says something else */
    NEAR(right_of(here(65, 95), 180, sim_get(t.s, t.c->pub.id)->pub.pos, NULL), 0, 0.1);
    T_ASSERT(play_was_heard(TE(sweatbox_fmsreport_vectors)));
    flown_until(&t.f, 60, 0);
    NEAR(sim_get(t.s, t.f.id)->pub.hdg, 180, 1);
    trip_end(&t);
}

/* A course leg and the heading leg like it: there is no wind, so they are the same. */
static void to_nowhere(int heading) /* CA CD CI CR, VA VD VI VR VM */
{
    trip t;
    double along;
    fleg *l;
    trip_begin(&t, "A320", here(180, 8), 3000, 0, 210);
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(180, 5));
    fly_alt(fly_course(&t.d, heading ? SBX_PT_VA : SBX_PT_CA, NULL, here(0, 0), 0), SBX_ALT_ABOVE, 5000);
    l = fly_course(&t.d, heading ? SBX_PT_VD : SBX_PT_CD, NULL, here(0, 0), 20);
    l->d.dist = 15;
    fly_rec(l, "MID", SBX_NV_DME, here(0, 0));
    l = fly_course(&t.d, heading ? SBX_PT_VR : SBX_PT_CR, NULL, here(0, 0), 90);
    l->d.theta = 45;
    fly_rec(l, "MID", SBX_NV_VOR, here(0, 0));
    fly_course(&t.d, heading ? SBX_PT_VI : SBX_PT_CI, NULL, here(0, 0), 120)->d.turn = 'R';
    fly_course(&t.d, SBX_PT_CF, "TWO", here(90, 45), 90);
    if (heading)
        fly_course(&t.d, SBX_PT_VM, NULL, here(0, 0), 230)->d.turn = 'R';
    trip_fly(&t);
    t.c->hold_alt = 5000;
    T_EQ_INT(flown_until(&t.f, 2400, 0), heading ? FLY_WAITS : FLY_LEFT);
    flown_judge(&t.f, heading ? "headings" : "courses");
    T_ASSERT(t.f.at[1].to_alt > 4900 && t.f.at[1].to_alt < 5050);
    NEAR(sbx_dist_nm(here(0, 0), t.f.at[2].to.p), 15, 0.2);
    NEAR(t.f.at[2].to.h, 20, 1);
    NEAR(sbx_bearing(here(0, 0), t.f.at[3].to.p), 45, 1.0);
    NEAR(t.f.at[3].to.h, 90, 1);
    /* it turned onto the course to TWO before it met it, and then was on it */
    NEAR(t.f.at[4].to.h, 120, 2);
    T_ASSERT(right_of(here(90, 45), 90, t.f.at[4].to.p, &along) < -0.05);
    T_ASSERT(t.f.at[5].line > 0.0 && t.f.at[5].line < 0.05);
    if (heading)
        NEAR(sim_get(t.s, t.f.id)->pub.hdg, 230, 2);
    trip_end(&t);
}

/* The turn of 45 degrees out, a minute, back round and in again: on one side, and within its miles. */
/* An approach that begins with a turn right back, a leg shorter than that turn, and an arc: it is on the line before the arc. */
static void back_onto_an_arc(void)
{
    static const int turns[] = {110, 150, 179, 200, 240};
    size_t i;
    for (i = 0; i < sizeof turns / sizeof turns[0]; i++) {
        trip t;
        fleg *l;
        double on = sbx_norm360(90.0 + turns[i]), r = 2.2;
        sbx_pt two = sbx_offset(here(0, 0), on, 2.0), mid = sbx_offset(two, sbx_norm360(on - 90.0), r);
        trip_begin(&t, "A320", here(270, 25), 8000, 90, 210);
        fly_leg(&t.d, SBX_PT_IF, "FAR", here(270, 22));
        fly_leg(&t.d, SBX_PT_TF, "ONE", here(0, 0));
        fly_leg(&t.d, SBX_PT_TF, "TWO", two);
        l = fly_leg(&t.d, SBX_PT_RF, "THREE", sbx_offset(mid, on, r));
        l->d.turn = 'L';
        l->center.kind = SBX_NV_FIX;
        l->center.pos = mid;
        trip_fly(&t);
        T_EQ_INT(flown_until(&t.f, 1800, 0), FLY_LEFT);
        t_checks++;
        if (!t.f.at[3].flown || t.f.at[3].arc > 0.1 || t.f.at[2].nm > 0.1)
            t_fail(__FILE__, __LINE__, "a turn of %d degrees: %.2f NM beside the arc, %.2f NM from where it begins", turns[i], t.f.at[3].arc,
                   t.f.at[2].nm);
        trip_end(&t);
    }
    { /* but where the arc begins a little behind it, it does not circle for that: the arc is under its nose */
        trip t;
        fleg *l;
        double turned = 0.0, was;
        trip_begin(&t, "A320", here(270, 10), 5000, 90, 150);
        fly_course(&t.d, SBX_PT_CF, "ONE", here(0, 0), 90);
        fly_leg(&t.d, SBX_PT_TF, "TWO", here(270, 0.18));
        l = fly_leg(&t.d, SBX_PT_RF, "THREE", sbx_offset(sbx_offset(here(270, 0.18), 0, 2.2), 90, 2.2));
        l->d.turn = 'L';
        l->center.kind = SBX_NV_FIX;
        l->center.pos = sbx_offset(here(270, 0.18), 0, 2.2);
        trip_fly(&t);
        was = t.c->pub.hdg;
        while (t.f.leg < 3 && t.f.t < 900 && t.c->nav == NAV_FMS) {
            flown_step(&t.f);
            turned += fabs(sbx_angle(was, t.c->pub.hdg));
            was = t.c->pub.hdg;
            if (t.f.leg == 2 && t.f.at[2].flown == 0 && turned > 120.0)
                break;
        }
        T_ASSERT(turned < 140.0);
        trip_end(&t);
    }
}

static void turn_back(int left)
{
    trip t;
    fleg *l;
    double out = 60, side = left ? 1.0 : -1.0, far_nm = 0.0, worst = 0.0;
    trip_begin(&t, "DH8D", here(240, 8), 3000, 60, 180);
    fly_leg(&t.d, SBX_PT_IF, "BEACN", here(0, 0));
    l = fly_course(&t.d, SBX_PT_PI, "BEACN", here(0, 0), out + 45.0 * side);
    l->d.turn = left ? 'L' : 'R';
    l->d.dist = 12;
    fly_rec(l, "BEACN", SBX_NV_NDB, here(0, 0));
    fly_course(&t.d, SBX_PT_CF, "BEACN", here(0, 0), out + 180);
    trip_fly(&t);
    while (t.f.leg < 2 && t.f.t < 1200) {
        double w, u;
        flown_step(&t.f);
        w = right_of(here(0, 0), out, t.c->pub.pos, &u) * side;
        if (t.f.leg == 1) {
            far_nm = fmax(far_nm, sbx_dist_nm(here(0, 0), t.c->pub.pos));
            worst = fmin(worst, w);
        }
    }
    T_EQ_INT(t.f.leg, 2);
    T_ASSERT(far_nm > 4.0 && far_nm < 12.0);
    T_ASSERT(worst > -0.6);
    T_EQ_INT(flown_until(&t.f, 900, 0), FLY_LEFT);
    T_ASSERT(t.f.at[2].line > 0.0 && t.f.at[2].line < 0.05 && t.f.at[2].nm < 0.05);
    trip_end(&t);
}

/* ---- past a fix, and over it --------------------------------------------------------------- */

static void turns_at(void)
{
    static const int turns[] = {20, 45, 90, 115, 160};
    size_t i;
    int over;
    for (over = 0; over < 2; over++)
        for (i = 0; i < sizeof turns / sizeof turns[0]; i++) {
            trip t;
            double k = turns[i], out = 0.0;
            trip_begin(&t, "A320", here(270, 15), 8000, 90, 250);
            fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 12));
            fly_leg(&t.d, SBX_PT_TF, "TWO", here(0, 0))->d.flags |= over ? SBX_NL_OVERFLY : 0;
            fly_leg(&t.d, SBX_PT_TF, "THREE", here(90 + k, 25));
            trip_fly(&t);
            while (t.f.leg < 3 && t.f.t < 900 && t.c->nav == NAV_FMS) {
                flown_step(&t.f);
                out = fmax(out, -right_of(here(0, 0), 90 + k, t.c->pub.pos, NULL)); /* beyond the second line */
                if (t.f.leg < 2)
                    out = 0.0;
            }
            T_ASSERT(t.f.at[2].line > 0.0 && t.f.at[2].line < 0.1);
            if (over) {
                T_ASSERT(t.f.at[1].nm < 0.03);
                T_ASSERT(k < 40 || out > 0.05);
            } else if (k <= 120) {
                T_ASSERT(k < 40 || t.f.at[1].nm > 0.03); /* it cuts the corner, */
                T_ASSERT(k > 90 || out < 0.1);           /* and is not carried over the next line */
            }
            flown_judge(&t.f, over ? "over a fix" : "past a fix");
            trip_end(&t);
        }
}

/* ---- limits on the way ------------------------------------------------------------------------ */

/* Limits of an arrival that leave little room: a usual descent to the lowest one would pass those before it too low, so it stays
 * up as long as they say and then goes down as steeply as it can. */
static void limits_on_the_way(void)
{
    static const struct {
        const char *name;
        double nm;
        int kind, up, low;
    } fix[] = {
        {"ONE", 90, SBX_ALT_NONE, 0, 0},
        {"TWO", 126, SBX_ALT_ABOVE, 26500, 0},
        {"THREE", 139, SBX_ALT_ABOVE, 23700, 0},
        {"FOUR", 155, SBX_ALT_BETWEEN, 22300, 19600},
        {"FIVE", 180, SBX_ALT_AT, 12400, 0},
        {"SIX", 196, SBX_ALT_BELOW, 8600, 0},
        {"SEVEN", 220, SBX_ALT_NONE, 0, 0},
    };
    int k;
    size_t i;
    for (k = 0; k < 3; k++) {
        trip t;
        trip_begin(&t, k == 1 ? "B738" : "A320", here(90, 80), 33000, 90, 280);
        for (i = 0; i < sizeof fix / sizeof fix[0]; i++) {
            fleg *l = fly_leg(&t.d, i == 0 ? SBX_PT_IF : SBX_PT_TF, fix[i].name, here(90, fix[i].nm));
            fly_alt(l, fix[i].kind, fix[i].up);
            l->d.alt2 = fix[i].low;
        }
        trip_fly(&t);
        t.c->hold_alt = 8600;
        t.c->fms.vnav = VNAV_VIA;
        if (k == 2) { /* and as filed: from its cruising altitude by itself */
            t.c->hold_alt = 33000;
            t.c->fms.filed = FFILED_DOWN;
        }
        for (i = 0; i + 1u < sizeof fix / sizeof fix[0]; i++) {
            double up = fix[i].kind == SBX_ALT_ABOVE || fix[i].kind == SBX_ALT_NONE ? 1e9 : fix[i].up;
            double low = fix[i].kind == SBX_ALT_BETWEEN ? fix[i].low : fix[i].up;
            if (fix[i].kind == SBX_ALT_BELOW || fix[i].kind == SBX_ALT_NONE)
                low = 0;
            T_ASSERT(flown_leg_over(&t.f, (int)i, 3000));
            if (t.c->pub.alt_ft < low - 150.0 || t.c->pub.alt_ft > up + 250.0)
                t_fail(__FILE__, __LINE__, "%s, %d: %.0f ft at %s", t.c->pub.type, k, t.c->pub.alt_ft, fix[i].name);
        }
        trip_end(&t);
    }
}

/* A limit of the departure, and a higher one far ahead: it comes down to the first, and then climbs. */
static void one_limit_after_the_other(void)
{
    trip t;
    int k;
    trip_begin(&t, "A320", here(270, 40), 11000, 90, 250);
    snprintf(t.d.h.sid, sizeof t.d.h.sid, "OUT1A");
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 35))->sec = FSEC_SID;
    fly_leg(&t.d, SBX_PT_TF, "TWO", here(270, 5))->sec = FSEC_SID;
    fly_alt(&t.d.v[t.d.n - 1], SBX_ALT_AT, 5700);
    fly_alt(fly_leg(&t.d, SBX_PT_TF, "THREE", here(90, 90)), SBX_ALT_ABOVE, 10000);
    fly_leg(&t.d, SBX_PT_TF, "FOUR", here(90, 120));
    trip_fly(&t);
    t.c->hold_alt = 30000;
    t.c->fms.vnav = VNAV_VIA;
    T_ASSERT(flown_leg_over(&t.f, 1, 1500));
    T_ASSERT(fabs(t.c->pub.alt_ft - 5700.0) < 150.0);
    T_ASSERT(flown_leg_over(&t.f, 2, 1500));
    T_ASSERT(t.c->pub.alt_ft > 9900.0);
    trip_end(&t);

    /* on the way down it does not climb for it, and says so */
    trip_begin(&t, "A320", here(270, 90), 16000, 90, 250);
    snprintf(t.d.h.star, sizeof t.d.h.star, "IN1A");
    for (k = 0; k < 4; k++) {
        static const char *const name[] = {"ONE", "TWO", "THREE", "FOUR"};
        fleg *l = fly_leg(&t.d, k == 0 ? SBX_PT_IF : SBX_PT_TF, name[k], here(270, 85 - 25 * k));
        l->sec = FSEC_STAR;
        if (k == 1 || k == 2)
            fly_alt(l, k == 1 ? SBX_ALT_BELOW : SBX_ALT_ABOVE, k == 1 ? 10700 : 12900);
    }
    trip_fly(&t);
    t.c->hold_alt = 7800;
    t.c->fms.vnav = VNAV_VIA;
    T_ASSERT(flown_leg_over(&t.f, 1, 1500));
    T_ASSERT(t.c->pub.alt_ft < 10900.0);
    T_ASSERT(flown_leg_over(&t.f, 2, 1500));
    T_ASSERT(t.c->pub.alt_ft < 10900.0);
    T_EQ_INT(t.c->fms.unable, 3); /* THREE */
    trip_end(&t);
}

/* ---- holds ------------------------------------------------------------------------------------ */

/* From each side, for both turns: the way in, then rounds as published. */
static void holds(void)
{
    int from, left;
    for (left = 0; left < 2; left++)
        for (from = 0; from < 360; from += 15) {
            trip t;
            fms_holding h;
            fms_answer a;
            double in = 100, side = left ? -1.0 : 1.0, w, u, far_nm = 0.0, wrong_side = 0.0, straight = 0.0, steady = 0.0, rel;
            int rounds = 0, sector, entry = -1;
            sbx_pt fix = here(0, 0);
            memset(&a, 0, sizeof a);
            trip_begin(&t, "A320", here(from + 180, 10), 6000, from, 210);
            fly_leg(&t.d, SBX_PT_DF, "HOLDN", fix);
            fly_plan(t.s, t.c, &t.d);
            h.inbound = in; /* magnetic; the plan has no variation */
            h.turn = left ? -1 : 1;
            h.minutes = 1.0;
            h.nm = 0.0;
            T_EQ_INT(fms_hold(t.s, t.c, "HOLDN", &h, &a), 0);
            T_ASSERT(fms_nm_to(t.s, t.c, 0) > 9.0);
            t.c->fms.spd_kind = 0;
            t.c->hold_kt = 210;
            in = (double)t.c->plan->v[1].crs_true;
            flown_begin(&t.f, t.s, t.c->pub.id);
            while (t.c->fms.hold_n < 4 && t.f.t < 1800) {
                int was = t.c->fms.hold_n;
                flown_step(&t.f);
                w = right_of(fix, in, t.c->pub.pos, &u) * side;
                if (t.c->fms.leg < 1)
                    continue;
                far_nm = fmax(far_nm, sbx_dist_nm(fix, t.c->pub.pos));
                steady = fabs(t.c->pub.bank) < 3.0 ? steady + DT : 0.0;
                if (entry < 0 && steady > 15.0) { /* the first straight piece shows which way it entered */
                    double out = sbx_angle(sbx_norm360(in + 180.0), t.c->pub.hdg) * side;
                    entry = fabs(out + 30.0) < 6.0 ? 2 : fabs(out) > 8.0 ? 9 : w > 0.9 ? 0 : 1;
                }
                if (t.c->fms.hold_n != was) {
                    T_ASSERT(sbx_dist_nm(fix, t.c->pub.pos) < 0.08); /* over the fix every time */
                    if (t.c->fms.hold_n > 2) {
                        rounds++;
NEAR(straight, 60, rounds > 1 ? 5 : 20); /* a minute inbound */
                        T_ASSERT(fabs(sbx_angle(in, t.c->pub.hdg)) < 2.0);
                    }
                    straight = 0.0;
                }
                if (t.c->fms.hold_n >= 2) {
                    wrong_side = fmin(wrong_side, w);
                    if (fabs(w) < 0.06 && fabs(sbx_angle(in, t.c->pub.hdg)) < 3.0)
                        straight += DT;
                }
            }
            T_EQ_INT(rounds, 2);
            T_ASSERT(far_nm < 9.0);
            T_ASSERT(wrong_side > -0.15);
            /* direct from ahead, else out in parallel or like a teardrop: 70 degrees to the side of the hold */
            rel = side * sbx_angle(in, from);
            sector = rel < -70.0 ? 1 : rel > 110.0 ? 2 : 0;
            T_EQ_INT(entry, sector);
            T_ASSERT(play_was_heard(play_text(TE(sweatbox_fmsreport_holding), "HOLDN")));
            /* and out of it again */
            T_EQ_INT(fms_leave_hold(t.s, t.c, NULL, &a), 0);
            T_EQ_INT(flown_until(&t.f, 400, 0), FLY_LEFT);
            T_ASSERT(sbx_dist_nm(fix, t.c->pub.pos) < 0.3);
            trip_end(&t);
        }
}

/* One round of a hold, as it was flown. */
typedef struct {
    double out_s;            /* from abeam the fix or the end of the turn, whichever was later, until it turned back */
    double in_s;             /* and along the inbound course, back to the fix */
    double far_nm;           /* how far out from the fix it was when it turned back */
    double off_nm;           /* the most beside its path */
    double bank, dps, kt;    /* the most */
    double over;             /* degrees between the inbound course and that over the fix, as it began */
} hold_round;

/* A hold at here(0, 0) with a course of 100 to it and right turns, that the aircraft comes to with the heading `from`. leg: how it
 * is published. v[0] is the first round, which begins with the entry. The seconds before the fix at which it began to slow down. */
static double hold_flown(const char *type, double alt, double kt, double from, const fleg *leg, hold_round *v, int n)
{
    const double in = 100.0, out = 280.0;
    trip t;
    fleg *l;
    sbx_pt fix = here(0, 0);
    double u, w, off, crs, abeam = 0.0, level = 0.0, slows = -1.0;
    int i = -1, phase = 0; /* 0: turns out, 1: flies out, 2: turns back, 3: on its way in */
    memset(v, 0, (size_t)n * sizeof v[0]);
    trip_begin(&t, type, here(from + 180.0, kt / 9.0), alt, from, kt);
    fly_leg(&t.d, SBX_PT_DF, "HOLDN", fix);
    l = fly_course(&t.d, leg->d.term, "HOLDN", fix, in);
    l->d.turn = 'R';
    l->d.dist = leg->d.dist;
    l->d.flags |= leg->d.flags;
    l->d.spd = leg->d.spd;
    l->d.kt = leg->d.kt;
    if (leg->d.term == SBX_PT_HA)
        fly_alt(l, SBX_ALT_ABOVE, leg->d.alt1);
    trip_fly(&t);
    t.c->hold_alt = fmax(alt, leg->d.alt1);
    while (t.f.t < 6000.0) {
        const ac *c = t.c;
        int was = c->fms.hold_n;
        double kt_was = c->pub.ias_kt, gs_was = c->pub.gs_kt;
        flown_step(&t.f);
        if (i < 0 && slows < 0.0 && c->pub.ias_kt < kt_was - 0.05)
            slows = sbx_dist_nm(c->pub.pos, fix) / gs_was * 3600.0;
        if (c->nav != NAV_FMS)
            break;
        if (c->fms.hold_n != was) {
            if (i >= 0)
                v[i].in_s = t.f.t - fmin(level, t.f.t);
            T_ASSERT(sbx_dist_nm(fix, c->pub.pos) < 0.08);
            if (++i >= n)
                break;
            phase = 0;
            abeam = t.f.t;
            v[i].over = fabs(sbx_angle(in, c->pub.track));
        }
        if (i < 0)
            continue;
        w = right_of(fix, in, c->pub.pos, &u);
        (void)fseg_where(&c->fms.way.v[c->fms.seg], c->pub.pos, c->fms.s, &off, &crs);
        v[i].off_nm = fmax(v[i].off_nm, fabs(off) / NM_FT);
        v[i].bank = fmax(v[i].bank, fabs(c->pub.bank));
        v[i].dps = fmax(v[i].dps, fabs(c->pub.turn_dps));
        v[i].kt = fmax(v[i].kt, c->pub.ias_kt);
        if (phase == 0 && fabs(c->pub.bank) < 2.0 && fabs(sbx_angle(out, c->pub.hdg)) < 33.0)
            phase = 1;
        if (phase == 0 || (phase == 1 && u > 0.0))
            abeam = t.f.t;
        if (phase == 1 && fabs(c->pub.bank) > 12.0) {
            phase = 2;
            v[i].out_s = t.f.t - abeam;
            v[i].far_nm = -u;
            level = 1e9;
        }
        if (phase == 2 && fabs(c->pub.bank) < 2.0 && fabs(sbx_angle(in, c->pub.hdg)) < 3.0 && fabs(w) < 0.1) {
            phase = 3;
            level = t.f.t;
        }
    }
    if (i < n)
        t_fail(__FILE__, __LINE__, "%s from %.0f: it flew %d rounds, not %d", type, from, i, n);
    trip_end(&t);
    return slows;
}

/* The FAA's rules (AIM 5-3-8): the speeds by altitude, or what is published; when it slows down for that; turns of 3 degrees a second
 * or with 25 degrees of bank; the minute of the way in; and legs in minutes, a minute and a half above 14,000 ft, or in miles. */
static void hold_rules(void)
{
    enum { ROUNDS = 3 };
    static const struct {
        const char *type;
        double alt, kt;      /* it comes with that speed */
        double most, leg_s;  /* and holds with that, and flies in for so long */
    } v[] = {
        {"A320", 5800, 250, 200, 60},  {"A320", 6200, 250, 230, 60},  {"B744", 13800, 290, 230, 60}, {"A320", 14200, 330, 265, 90},
        {"B744", 31000, 480, 265, 90}, {"DH8D", 5800, 240, 200, 60}, {"C172", 4000, 110, 110, 60},
    };
    static const struct {
        double from;
        int direct;
    } entry[] = {{100, 1}, {32, 1}, {168, 1}, {28, 0}, {212, 0}, {240, 0}, {280, 0}, {320, 0}, {5, 0}};
    hold_round r[ROUNDS];
    double slows;
    size_t i, k;
    int q;
    fleg l;
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        for (k = 0; k < sizeof entry / sizeof entry[0]; k++) {
            memset(&l, 0, sizeof l);
            l.d.term = SBX_PT_HM;
            l.d.dist = -1.0f;
            slows = hold_flown(v[i].type, v[i].alt, v[i].kt, entry[k].from, &l, r, ROUNDS);
            if (v[i].kt > v[i].most)
                T_ASSERT(slows > 170.0 && slows < 200.0);
            NEAR(r[0].out_s, entry[k].direct ? v[i].leg_s : 60, 8); /* its first way out; a parallel or a teardrop entry: one minute */
            for (q = 0; q < ROUNDS; q++) {
                T_ASSERT(r[q].kt < v[i].most + 2.0 && r[q].kt > v[i].most - 5.0);
                T_ASSERT(r[q].bank < 25.5 && r[q].dps < 3.05);
                T_ASSERT(r[q].off_nm < 0.1);
                if (q > 0)
                    T_ASSERT(r[q].bank > 24.0 || r[q].dps > 2.9);
                if (q > 0)
                    NEAR(r[q].in_s, v[i].leg_s, 3);
                if (q > 0 && r[q].over < 3.0) /* right to the fix out of an entry: the turn out ends elsewhere */
                    NEAR(r[q].out_s, v[i].leg_s, 3);
            }
            T_ASSERT(r[ROUNDS - 1].over < 1.0);
        }
    for (k = 0; k < sizeof entry / sizeof entry[0]; k++) {
        /* minutes that are published; an entry is one minute anyway */
        memset(&l, 0, sizeof l);
        l.d.term = SBX_PT_HM;
        l.d.dist = 2.0f;
        l.d.flags = SBX_NL_MINUTES;
        (void)hold_flown("A320", 9000, 230, entry[k].from, &l, r, ROUNDS);
        NEAR(r[0].out_s, entry[k].direct ? 120 : 60, 8);
        NEAR(r[1].out_s, 120, 3);
        NEAR(r[2].in_s, 120, 3);
        /* miles count from the fix, and a speed that is published comes first */
        l.d.dist = 7.0f;
        l.d.flags = 0;
        l.d.spd = SBX_SPD_MOST;
        l.d.kt = 185;
        (void)hold_flown("A320", 9000, 230, entry[k].from, &l, r, ROUNDS);
        if (sbx_norm360(entry[k].from - 210.0) > 70.0) /* a teardrop turns twice on its way out */
            NEAR(r[0].far_nm, 7, 0.15);
        for (q = 0; q < ROUNDS; q++) {
            T_ASSERT(r[q].kt < 187.0);
            if (q > 0)
                NEAR(r[q].far_nm, 7, 0.15);
        }
    }
    /* it climbs in the hold: up to 310 kt */
    memset(&l, 0, sizeof l);
    l.d.term = SBX_PT_HA;
    l.d.dist = -1.0f;
    l.d.alt1 = 38000;
    (void)hold_flown("A320", 5000, 240, 100, &l, r, 2);
    T_ASSERT(r[1].kt > 270.0 && r[1].kt < 312.0);
    T_ASSERT(r[0].bank < 25.5 && r[0].off_nm < 0.1);
    T_ASSERT(r[1].bank < 25.5 && r[1].off_nm < 0.1);
}

/* ---- every procedure of the world ---------------------------------------------------------------- */

static const char *const TYPES[] = {"A320", "C172", "B744", "DH8D"};
#define NTYPES (sizeof TYPES / sizeof TYPES[0])

/* The line others are shown is the one that is flown: what was drawn before is where it is later. */
typedef struct {
    sbx_fms line;
    double at_s, most;       /* when it was drawn; the most miles from it */
    uint32_t no;
    int how;
} drawn;

static double from_line(const sbx_fms *o, sbx_pt q)
{
    double best = 1e9;
    size_t i;
    for (i = 0; i + 1u < o->npt; i++) {
        double len = sbx_dist_nm(o->pt[i], o->pt[i + 1u]), u, w;
        if (len < 1e-4)
            continue;
        w = right_of(o->pt[i], sbx_bearing(o->pt[i], o->pt[i + 1u]), q, &u);
        if (u < 0.0 || u > len)
            w = fmin(sbx_dist_nm(o->pt[i], q), sbx_dist_nm(o->pt[i + 1u], q));
        best = fmin(best, fabs(w));
    }
    return best;
}

static void look(drawn *d, flown *f, const ac *c)
{
    if (c->nav != NAV_FMS || c->fms.around != d->how || (c->plan != NULL && c->plan->no != d->no) || f->t > d->at_s + 240.0) {
        d->at_s = f->t;
        d->no = c->plan != NULL ? c->plan->no : 0;
        d->how = c->fms.around;
        if (c->nav != NAV_FMS || !sbx_sim_fms(f->s, f->id, &d->line))
            d->line.npt = 0;
        return;
    }
    if (d->line.npt > 1 && d->line.npt < SBX_FMS_POINTS)
        d->most = fmax(d->most, from_line(&d->line, c->pub.pos));
}

static void as_drawn(const drawn *d, const char *what)
{
    t_checks++;
    if (!(d->most < 0.65)) /* a wide turn in a strong wind: it is drawn for the speed that it will have there, about */
        t_fail(__FILE__, __LINE__, "%s: %.2f NM beside the line that is shown", what, d->most);
}

/* On the runway its departure begins on, with a clearance to take off. */
static ac *lined_up(sbx_sim *s, const char *type, const char *rw)
{
    sbx_pt o = here(0, 0);
    ac *c = fly_ac(s, type, o, 5000, 0, 0);
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    c->nav = NAV_HEADING;
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    return c;
}

static void departures(void)
{
    static const struct {
        const char *rw, *route;
        int end;
    } v[] = {
        {"28L", "XXDB LUMI1A.LUMIX/28L", FLY_LEFT}, {"28R", "XXDB LUMI1A.TEVKA/28R", FLY_LEFT},
        {"10L", "XXDB BANO1B/10L", FLY_LEFT},       {"10R", "XXDB BANO1B/10R BANOR", FLY_LEFT},
        {"16", "XXDB ROSD2C/16", FLY_LEFT},         {"34", "XXDB KUGA1D/34", FLY_LEFT},
        {"10R", "XXDB OSTI1G/10R", FLY_LEFT},       {"28R", "XXDB VELB1V.ROSDI/28R", FLY_WAITS},
        {"28L", "XXDB NIDE1F/28L", FLY_LEFT},
    };
    size_t i, k;
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        for (k = 0; k < NTYPES; k++) {
            sbx_sim *s = fly_world();
            ac *c = lined_up(s, TYPES[k], v[i].rw);
            fms_answer a;
            flown f;
            drawn d;
            char what[80];
            memset(&a, 0, sizeof a);
            memset(&d, 0, sizeof d);
            T_EQ_INT(fms_route(s, c, v[i].route, NULL, NULL, &a), 0);
            T_EQ_STR(a.err, "");
            c->dep_alt = k == 1 ? 13000 : 15000;
            OK(c->pub.id, "cto");
            flown_begin(&f, s, c->pub.id);
            snprintf(what, sizeof what, "%s %s", v[i].route, TYPES[k]);
            while (c->pub.on_ground && f.t < 200)
                flown_step(&f);
            d.how = -1;
            while (f.t < 6000 && !(c->nav == NAV_HEADING) && !(c->fms.told & FTOLD_WAITS)) {
                flown_step(&f);
                look(&d, &f, c);
            }
            as_drawn(&d, what);
            T_ASSERT(v[i].end == FLY_WAITS ? (c->fms.told & FTOLD_WAITS) != 0 : c->nav == NAV_HEADING);
            T_EQ_INT(f.leg, v[i].end == FLY_WAITS ? 2 : (int)f.p->n);
            flown_judge(&f, what);
            flown_end(&f);
            sbx_sim_free(s);
        }
}

static void arrivals(void)
{
    static const char *const v[] = {"LUMIX.LUMI2R/28L XXDB", "TEVKA.LUMI2R/28R XXDB", "LUMIX.LUMI2R/10L XXDB", "ROSD1N/28L XXDB", "BANO2K XXDB"};
    size_t i, k;
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        for (k = 0; k < NTYPES; k++) {
            sbx_sim *s = fly_world();
            ac *c = fly_ac(s, TYPES[k], here(0, 0), 8000, 270, 200);
            fms_answer a;
            flown f;
            drawn d;
            char what[80], rw[4] = "";
            const char *slash = strchr(v[i], '/');
            int app = 0;
            memset(&a, 0, sizeof a);
            memset(&d, 0, sizeof d);
            d.how = -1;
            T_EQ_INT(fms_route(s, c, v[i], NULL, NULL, &a), 0);
            if (slash != NULL) {
                snprintf(rw, sizeof rw, "%.3s", slash + 1);
                app = fms_approach(s, c, rw, NULL, 0, &a) == 0;
                T_ASSERT(app);
            }
            T_EQ_INT(fms_put(s, c, NULL, -1, &a), 0);
            T_EQ_INT(fms_via(s, c, 0, app ? -1 : 4000, &a), 0);
            if (app)
                T_EQ_INT(fms_clear_approach(s, c, &a), 0);
            T_EQ_STR(a.err, "");
            flown_begin(&f, s, c->pub.id);
            snprintf(what, sizeof what, "%s %s", v[i], TYPES[k]);
            while (f.t < 6000 && !c->pub.on_ground && c->nav != NAV_HEADING && !(c->fms.told & FTOLD_WAITS)) {
                flown_step(&f);
                look(&d, &f, c);
            }
            as_drawn(&d, what);
            T_ASSERT(app ? c->pub.on_ground && c->pub.st == SBX_ST_LANDING : (c->fms.told & FTOLD_WAITS) != 0);
            if (app) {
                T_ASSERT(c->plan == NULL && c->pub.fms == 0); /* it has landed: the plan is done with */
                T_ASSERT(strcmp(play_at(s, f.id)->runway, rw) == 0);
            }
            flown_judge(&f, what);
            flown_end(&f);
            sbx_sim_free(s);
        }
}

/* How high above the runway it is with so many miles to go to where its slope meets the ground, from the way it flew. */
typedef struct {
    double at3, at1;         /* feet above the slope of 3 degrees, 3 miles and 1 mile before the threshold; 1e9: not seen */
    double down;             /* feet behind the threshold where it touched down */
    double beside;           /* and from the centre line */
} landing;

static void watch_final(landing *l, sbx_sim *s, const ac *c, const rwview *v, double was_nm)
{
    double nm = (v->thr - rw_u(v, c->p)) / NM_FT, slope = sim_field(s) + 50.0 + nm * 318.4;
    if (was_nm >= 3.0 && nm < 3.0)
        l->at3 = c->pub.alt_ft - slope;
    if (was_nm >= 1.0 && nm < 1.0)
        l->at1 = c->pub.alt_ft - slope;
    if (c->pub.on_ground && l->down > 1e8) {
        l->down = -nm * NM_FT;
        l->beside = rw_w(v, c->p);
    }
}

static void fly_final(landing *o, flown *f, const char *rw, double secs)
{
    const ac *c = sim_get(f->s, f->id);
    rwview v;
    double end = f->t + secs, nm = 1e9;
    T_EQ_INT(rw_find(&f->s->f->g, rw, &v), 0);
    o->at3 = o->at1 = o->down = 1e9;
    while (f->t < end && !c->pub.on_ground) {
        flown_step(f);
        watch_final(o, f->s, c, &v, nm);
        nm = (v.thr - rw_u(&v, c->p)) / NM_FT;
    }
}

/* Every approach with every transition, to the touchdown; and each once more to 300 ft and around. */
static void approaches(void)
{
    const sbx_nav_route *r;
    const sbx_nav *n = nav_world();
    size_t i, k, count = sbx_nav_routes(n, "XXDB", &r);
    int seen = 0;
    for (i = 0; i < count; i++)
        for (k = 0; k < 2u * NTYPES; k++) {
            int around = k >= NTYPES, trans = r[i].part == SBX_NR_TRANSITION, rc;
            sbx_sim *s;
            ac *c;
            fms_answer a;
            flown f;
            landing l;
            char what[80], name[24];
            if (r[i].kind != SBX_NP_APPROACH || (around && trans))
                continue;
            s = fly_world();
            c = fly_ac(s, TYPES[k % NTYPES], here(0, 0), 8000, 270, 200);
            memset(&a, 0, sizeof a);
            snprintf(what, sizeof what, "%s%s%s %s", r[i].id, trans ? "." : "", trans ? r[i].trans : "", TYPES[k % NTYPES]);
            T_EQ_INT(fms_approach(s, c, r[i].id, trans ? r[i].trans : NULL, 1, &a), 0);
            T_EQ_INT(fms_put(s, c, NULL, -1, &a), 0);
            T_EQ_STR(a.err, "");
            T_EQ_STR(c->plan->app, r[i].id);
            flown_begin(&f, s, c->pub.id);
            play_heard[0] = '\0';
            seen++;
            if (!around) {
                fly_final(&l, &f, r[i].rwy, 3000);
                T_ASSERT(c->pub.on_ground && c->pub.st == SBX_ST_LANDING);
                T_ASSERT(l.down > 300.0 && l.down < 2600.0 && fabs(l.beside) < 25.0);
                NEAR(l.at1, 0, 60);
                if (r[i].id[0] == 'I' || r[i].id[0] == 'R' || r[i].id[0] == 'H')
                    NEAR(l.at3, 0, 80);
                sbx_app_words(name, sizeof name, r[i].type, r[i].id, r[i].rwy);
                T_ASSERT(play_was_heard(play_text(TE(sweatbox_fmsreport_established), name)));
                flown_judge(&f, what);
            } else {
                while (f.t < 3000 && c->pub.alt_ft > sim_field(s) + 300.0)
                    flown_step(&f);
                T_ASSERT(fms_can_miss(c));
                OK(f.id, "ga");
                T_ASSERT(c->fms.around && c->nav == NAV_FMS);
                T_ASSERT(play_was_heard(TE(sweatbox_fmsreport_missed)));
                rc = flown_until(&f, 3000, 1);
                T_EQ_INT(rc, FLY_HOLDS); /* D34 publishes none: at its last fix, by itself */
                T_ASSERT(c->pub.alt_ft > 2900.0);
                snprintf(what, sizeof what, "%s missed %s", r[i].id, TYPES[k % NTYPES]);
                for (; f.p->missed_at > 0 && f.p->missed_at <= f.p->n && rc >= 0; rc = -1)
                    flown_judge(&f, what);
            }
            flown_end(&f);
            sbx_sim_free(s);
        }
    T_ASSERT(seen > 100);
    sbx_nav_drop(n);
}

/* ---- from a heading, beside the route, round and round ------------------------------------------- */

/* On radar vectors: a heading, the clearance, and it finds the final by itself, from below its slope. */
static void vectors(void)
{
    static const struct {
        const char *type;
        double brg, nm, alt, hdg; /* from the threshold of 28L, magnetic; and the heading */
    } v[] = {{"A320", 98 + 12, 13, 2500, 308}, {"A320", 98 - 12, 13, 3000, 248}, {"B744", 98 - 14, 15, 3000, 248}, {"C172", 98 + 12, 12, 1900, 308}};
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        sbx_sim *s = fly_world();
        sbx_nav_pt th = fly_pt(s, "XDB");
        fms_answer a;
        flown f;
        landing l;
        ac *c;
        rwview rv;
        T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
        th.pos = sbx_from_xy(&s->f->g.pl, rw_at(&rv, rv.thr, 0.0));
        c = fly_ac(s, v[i].type, sbx_offset(th.pos, v[i].brg - 3, v[i].nm), v[i].alt, v[i].hdg - 3, i == 3 ? 100 : 200);
        memset(&a, 0, sizeof a);
        T_EQ_INT(fms_approach(s, c, "ils28l", "vectors", 1, &a), 0);
        T_EQ_STR(c->plan->app, "I28L");
        T_EQ_INT(fms_lnav(c), LNAV_JOIN);
        flown_begin(&f, s, c->pub.id);
        while (c->nav == NAV_HEADING && f.t < 600) {
            flown_step(&f);
            NEAR(c->pub.alt_ft, v[i].alt, 30); /* it keeps its altitude until the slope comes down to it */
        }
        T_EQ_INT(fms_lnav(c), LNAV_ON);
        fly_final(&l, &f, "28L", 1200);
        T_ASSERT(c->pub.on_ground && c->pub.st == SBX_ST_LANDING);
        NEAR(l.at3, 0, 80);
        NEAR(l.at1, 0, 60);
        T_ASSERT(l.down > 300 && l.down < 2600 && fabs(l.beside) < 25);
        flown_end(&f);
        sbx_sim_free(s);
    }
}

/* Beside the route, and back: the line there is as straight. */
static void beside_it(void)
{
    trip t;
    fms_answer a;
    double w;
    memset(&a, 0, sizeof a);
    trip_begin(&t, "A320", here(270, 40), 9000, 90, 250);
    fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 35));
    fly_leg(&t.d, SBX_PT_TF, "TWO", here(0, 0));
    fly_leg(&t.d, SBX_PT_TF, "THREE", here(45, 40));
    trip_fly(&t);
    flown_until(&t.f, 120, 0);
    T_EQ_INT(fms_offset(t.s, t.c, 30, &a), -1);
    T_EQ_STR(a.err, TE(sweatbox_fms_offset));
    T_EQ_INT(fms_offset(t.s, t.c, 3, &a), 0);
    flown_until(&t.f, 150, 0);
    w = right_of(here(0, 0), sbx_norm360(sbx_bearing(here(0, 0), here(270, 35)) + 180), t.c->pub.pos, NULL);
    NEAR(w, 3, 0.05);
    T_ASSERT(flown_leg_over(&t.f, 1, 600));
    flown_until(&t.f, 120, 0);
    w = right_of(here(45, 40), sbx_norm360(sbx_bearing(here(45, 40), here(0, 0)) + 180), t.c->pub.pos, NULL);
    NEAR(w, 3, 0.1);
    T_EQ_INT(fms_offset(t.s, t.c, 0, &a), 0);
    flown_until(&t.f, 150, 0);
    w = right_of(here(45, 40), sbx_norm360(sbx_bearing(here(45, 40), here(0, 0)) + 180), t.c->pub.pos, NULL);
    NEAR(w, 0, 0.05);
    trip_end(&t);
}

/* Straight to a fix, with a turn the way that was said, however long that is. */
static void straight_to(void)
{
    int dir, from;
    for (dir = -1; dir <= 1; dir++)
        for (from = 0; from < 360; from += 45) {
            trip t;
            fms_answer a;
            double turned = 0.0, was;
            memset(&a, 0, sizeof a);
            trip_begin(&t, "A320", here(0, 0), 9000, from, 250);
            fly_leg(&t.d, SBX_PT_IF, "ONE", here(200, 35));
            fly_leg(&t.d, SBX_PT_TF, "TWO", here(103, 40))->d.flags |= SBX_NL_OVERFLY;
            fly_leg(&t.d, SBX_PT_TF, "THREE", here(103, 70));
            fly_plan(t.s, t.c, &t.d);
            T_EQ_INT(fms_direct_turn(t.s, t.c, "two", dir, &a), 0);
            flown_begin(&t.f, t.s, t.c->pub.id);
            while (t.f.t < 245) {
                was = t.c->pub.hdg;
                flown_step(&t.f);
                turned += sbx_angle(was, t.c->pub.hdg);
            }
            NEAR(fabs(sbx_angle(t.c->pub.hdg, sbx_bearing(t.c->pub.pos, here(103, 40)))), 0, 1.0);
            T_ASSERT(dir == 0 ? fabs(turned) < 205.0 : turned * dir > -3.0);
            T_ASSERT(flown_leg_over(&t.f, 1, 700));
            T_ASSERT(t.f.at[1].nm < 0.1);
            trip_end(&t);
        }
}

/* Told to turn left to a fix a little right of the nose: less than 10 degrees is no reason for a circle, more is. */
static void nearly_ahead(void)
{
    static const struct {
        double off;
        int dir, circle;
    } v[] = {{7, -1, 0}, {13, -1, 1}, {-7, 1, 0}, {-13, 1, 1}};
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        trip t;
        fms_answer a;
        double turned = 0.0, was;
        memset(&a, 0, sizeof a);
        trip_begin(&t, "A320", here(0, 0), 9000, 90, 250);
        fly_leg(&t.d, SBX_PT_IF, "ONE", here(200, 35));
        fly_leg(&t.d, SBX_PT_TF, "TWO", here(90 + v[i].off, 40));
        fly_plan(t.s, t.c, &t.d);
        T_EQ_INT(fms_direct_turn(t.s, t.c, "two", v[i].dir, &a), 0);
        flown_begin(&t.f, t.s, t.c->pub.id);
        while (t.f.t < 220) {
            was = t.c->pub.hdg;
            flown_step(&t.f);
            turned += sbx_angle(was, t.c->pub.hdg);
        }
        if (v[i].circle)
            T_ASSERT(turned * v[i].dir > 300.0);
        else
            T_ASSERT(fabs(turned) < 20.0);
        trip_end(&t);
    }
}

/* Onto a course to a fix, from both sides and at any angle that leads there. */
static void onto_a_course(void)
{
    static const struct {
        double side, hdg;        /* miles right of the course to the east, and the heading */
    } v[] = {{8, 45}, {8, 10}, {-8, 135}, {-5, 100}, {6, 330}, {-6, 205}};
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        trip t;
        fms_answer a;
        double most = 0.0, crs = sbx_norm360(90 + 3); /* magnetic there */
        memset(&a, 0, sizeof a);
        trip_begin(&t, "A320", sbx_offset(here(270, 45), v[i].side > 0 ? 180 : 0, fabs(v[i].side)), 8000, v[i].hdg, 230);
        fly_leg(&t.d, SBX_PT_IF, "ONE", here(270, 60));
        fly_leg(&t.d, SBX_PT_TF, "TWO", here(0, 0));
        fly_leg(&t.d, SBX_PT_TF, "THREE", here(0, 30));
        fly_plan(t.s, t.c, &t.d);
        fly_heading(t.c, v[i].hdg, 0);
        T_EQ_INT(fms_join(t.s, t.c, "TWO", crs, 0, &a), 0);
        T_EQ_STR(a.err, "");
        T_EQ_INT(fms_lnav(t.c), LNAV_JOIN);
        flown_begin(&t.f, t.s, t.c->pub.id);
        while (fms_lnav(t.c) == LNAV_JOIN && t.f.t < 900)
            flown_step(&t.f);
        T_EQ_INT(fms_lnav(t.c), LNAV_ON);
        flown_until(&t.f, 120, 0);
        while (sbx_dist_nm(t.c->pub.pos, here(0, 0)) > 6.0 && t.f.t < 1500) {
            flown_step(&t.f);
            most = fmax(most, fabs(right_of(here(0, 0), 90, t.c->pub.pos, NULL)));
        }
        T_ASSERT(most < 0.1);
        T_ASSERT(flown_leg_over(&t.f, 1, 200));
        T_ASSERT(flown_leg_over(&t.f, 2, 900)); /* and on along the plan */
        trip_end(&t);
    }
}

/* ---- legs that nobody would publish --------------------------------------------------------------- */

static uint32_t dice(uint32_t *seed, uint32_t n)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 12) % n;
}

static int is_sound(const ac *c)
{
    const fmsstate *f = &c->fms;
    return isfinite(c->pub.pos.lat) && isfinite(c->pub.pos.lon) && isfinite(c->pub.alt_ft) && isfinite(c->pub.hdg) && isfinite(c->pub.gs_kt) &&
           isfinite(c->pub.bank) && isfinite(f->s) && isfinite(f->goal) && isfinite(f->level) && f->leg >= 0 && f->seg >= 0 &&
           (c->plan == NULL || (size_t)f->leg <= c->plan->n) && f->way.n <= FSEG_MAX;
}

static void absurd(void)
{
    static const double FT[] = {0, -2000, 99999, 3000, 240, 12000};
    int run;
    for (run = 0; run < 400; run++) {
        uint32_t seed = (uint32_t)run * 7919u + 17u;
        trip t;
        sbx_fms *look_at = malloc(sizeof *look_at);
        fms_answer a;
        size_t i, n = 1u + dice(&seed, 9);
        int k;
        memset(&a, 0, sizeof a);
        trip_begin(&t, TYPES[dice(&seed, NTYPES)], here(dice(&seed, 360), dice(&seed, 15)), 2000 + dice(&seed, 9000), dice(&seed, 360), 180);
        for (i = 0; i < n; i++) {
            static const double FAR[] = {0, 0.001, 0.4, 3, 15, 900};
            fleg *l = fly_leg(&t.d, 1 + (int)dice(&seed, SBX_PT_COUNT - 1), dice(&seed, 5) ? "X" : NULL, here(dice(&seed, 360), FAR[dice(&seed, 6)]));
            if (dice(&seed, 5))
                l->d.course = l->crs_true = (float)dice(&seed, 361);
            if (dice(&seed, 5))
                l->d.dist = (float)FAR[dice(&seed, 6)];
            if (dice(&seed, 5))
                l->d.theta = (float)dice(&seed, 361);
            if (dice(&seed, 2))
                l->d.rho = (float)FAR[dice(&seed, 6)];
            if (dice(&seed, 3))
                fly_rec(l, "R", 1 + (int)dice(&seed, SBX_NV_KINDS - 1), here(dice(&seed, 360), FAR[dice(&seed, 6)]));
            if (dice(&seed, 3)) {
                l->center.kind = SBX_NV_FIX;
                l->center.pos = here(dice(&seed, 360), FAR[dice(&seed, 6)]);
            }
            l->d.turn = (unsigned char)"\0LR"[dice(&seed, 3)];
            l->d.alt = (unsigned char)dice(&seed, SBX_ALT_GLIDE + 1);
            l->d.alt1 = (int32_t)FT[dice(&seed, 6)];
            l->d.alt2 = (int32_t)FT[dice(&seed, 6)];
            l->d.spd = (unsigned char)dice(&seed, SBX_SPD_LEAST + 1);
            l->d.kt = (int32_t)dice(&seed, 2001);
            l->d.vangle = (float)dice(&seed, 61) - 30.0f;
            l->d.flags = (uint16_t)(dice(&seed, 2u * SBX_NL_STEP) | SBX_NL_TRUE);
            l->sec = (unsigned char)dice(&seed, FSEC_COUNT);
            l->gap = dice(&seed, 12) == 0;
        }
        snprintf(t.d.h.sid, sizeof t.d.h.sid, "OUT1A");
        snprintf(t.d.h.star, sizeof t.d.h.star, "INTO1A");
        snprintf(t.d.h.app, sizeof t.d.h.app, "I28L");
        t.d.h.rwy = fly_pt(t.s, "XDB");
        snprintf(t.d.h.rwy_arr, sizeof t.d.h.rwy_arr, "28L");
        snprintf(t.d.h.arr, sizeof t.d.h.arr, "XXDB");
        fly_plan(t.s, t.c, &t.d);
        t.c->fms.vnav = (int)dice(&seed, VNAV_GLIDE + 1);
        t.c->fms.cleared = (int)dice(&seed, 3);
        t.c->fms.level = t.c->hold_alt = FT[2 + dice(&seed, 4)] > 40000 ? 20000 : 5000;
        for (k = 0; k < 6000 && sbx_sim_count(t.s) > 0; k++) {
            play_step(t.s);
            if (k % 700 == 0) {
                T_ASSERT(is_sound(t.c));
                if (sbx_sim_fms(t.s, t.c->pub.id, look_at))
                    for (i = 0; i < look_at->npt; i++)
                        T_ASSERT(isfinite(look_at->pt[i].lat) && fabs(look_at->pt[i].lat) <= 90.0 && isfinite(look_at->pt[i].lon));
            }
            if (k == 2000 && dice(&seed, 2))
                fms_rejoin(t.s, t.c, NULL, &a);
            if (k == 3000)
                fms_leave_hold(t.s, t.c, NULL, &a);
            if (k == 4000 && dice(&seed, 2) && !t.c->pub.on_ground)
                pattern_go_around(t.s, t.c, AROUND_TOLD);
        }
        T_ASSERT(is_sound(t.c));
        if (play_check.bad > 0) {
            t_fail(__FILE__, __LINE__, "absurd plan %d: %s", run, play_check.first);
            run = 1000;
        }
        free(look_at);
        sbx_sim_free(t.s);
    }
}

void fly_published(void)
{
    departures();
    arrivals();
    approaches();
}

void suite_sbx_fmsfly(void)
{
    to_fixes();
    from_fixes();
    to_nowhere(0);
    to_nowhere(1);
    back_onto_an_arc();
    turn_back(1);
    turn_back(0);
    turns_at();
    limits_on_the_way();
    one_limit_after_the_other();
    holds();
    hold_rules();
    fly_published();
    vectors();
    beside_it();
    straight_to();
    nearly_ahead();
    onto_a_course();
    absurd();
}
