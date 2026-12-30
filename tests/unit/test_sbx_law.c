/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Speed limits: what the law of each country says (sweatbox/speedlaw.h), and that aircraft keep to it however they fly
 * (sweatbox/law.c). They fly in the invented world of nav_world.h, which is in the USA, in Canada or nowhere in particular,
 * with invented airspaces:
 *
 *   around XXDB            6 NM from the ground to 10,000 ft and 20 NM from 2,500 ft up: class B in the USA, else C
 *   XXHI, 45 NM east       class D, 4 NM from the ground up; it is 4,000 ft high
 *   CYXX, 60 NM south      class C, 5 NM; in Canada, when the world is in the USA
 *
 * After every step the speed is compared with rules that are written down here once more. */
#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define A (1u << SBX_NA_A)
#define B (1u << SBX_NA_B)
#define C (1u << SBX_NA_C)
#define D (1u << SBX_NA_D)
#define Z (1u << SBX_NA_ZONE)
#define GROUND SPEEDLAW_GROUND

/* ---- the law ------------------------------------------------------------------------------------- */

static const char *region_of; /* where all of these are */

/* `near` is the height above a controlled airport, which is `nm` away. */
static speedlaw_limit law(unsigned in, char rules, double alt, double nm, double near, int lifted)
{
    speedlaw_here h;
    memset(&h, 0, sizeof h);
    h.alt_ft = alt;
    h.in = in;
    h.near_nm = nm;
    h.near_ft = near;
    h.vfr = rules == 'V';
    h.lifted = lifted;
    return speedlaw_at(speedlaw_country(region_of), &h);
}

static int kt_in(unsigned in, char rules, double alt, int lifted) { return law(in, rules, alt, -1.0, 0.0, lifted).kt; }
static int kt_near(unsigned in, double nm, double near, int lifted) { return law(in, 'I', near + 500.0, nm, near, lifted).kt; }

/* The limits at 8,000 ft for IFR and VFR in A, B, C, D and outside of all, and what is left when a controller lifts them. */
static void country(const char *region, const char *ifr, const char *vfr, const char *ifr_lifted, const char *vfr_lifted)
{
    static const unsigned in[] = {A, B, C, D, 0};
    const char *const must_be[] = {ifr, vfr, ifr_lifted, vfr_lifted};
    size_t i, k;
    region_of = region;
    for (k = 0; k < 4; k++)
        for (i = 0; i < N(in); i++) {
            int kt = kt_in(in[i], k % 2 ? 'V' : 'I', 8000.0, k >= 2), must = must_be[k][i] == 'x' ? 250 : must_be[k][i] == 'z' ? 200 : 0;
            t_checks++;
            if (kt != must)
                t_fail(__FILE__, __LINE__, "%s, %s%s, airspace %d: %d kt, want %d", region, k % 2 ? "VFR" : "IFR", k >= 2 ? " lifted" : "", (int)i, kt, must);
            T_EQ_INT(kt_in(in[i], k % 2 ? 'V' : 'I', 12000.0, k >= 2), region[0] == 'Y' && in[i] == D && k < 2 ? 250 : 0);
        }
}

static void test_countries(void)
{
    speedlaw_limit l;
    T_CASE("the law: 250 knots below 10,000 ft");
    /*             A B C D and outside: IFR, VFR, and both when lifted. x: 250 */
    country("K2", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("PA", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("TJ", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("CY", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("EG", "---xx", "--xxx", "---xx", "--xxx");
    country("ED", "---xx", "--xxx", "---xx", "--xxx");
    country("LF", "x-xxx", "--xxx", "---xx", "--xxx");
    country("EI", "---xx", "--xxx", "---xx", "--xxx");
    country("NZ", "---xx", "--xxx", "---xx", "--xxx");
    country("SB", "---xx", "--xxx", "---xx", "--xxx");
    country("VI", "---xx", "--xxx", "---xx", "--xxx");
    country("OM", "---xx", "--xxx", "---xx", "--xxx");
    country("YM", "---xx", "--xxx", "----x", "--x-x");
    country("RJ", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("RK", "-xxxx", "-xxxx", "-xxxx", "-xxxx");
    country("ZB", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("ZK", "---xx", "--xxx", "---xx", "--xxx"); /* not China */
    country("VH", "xxxxx", "xxxxx", "xxxxx", "xxxxx");
    country("WS", "--xxx", "--xxx", "--xxx", "--xxx");
    country("FA", "----x", "----x", "----x", "----x");
    country("SA", "xxxxx", "xxxxx", "-----", "-----");
    country("OO", "xxxxx", "xxxxx", "-----", "-----");
    country("OB", "----x", "--xxx", "----x", "--xxx");
    country("", "---xx", "--xxx", "---xx", "--xxx");    /* nobody knows where: ICAO's */
    country("XX", "---xx", "--xxx", "---xx", "--xxx");

    T_CASE("the law: a limit begins below its altitude, not at it");
    region_of = "K2";
    T_EQ_INT(kt_in(0, 'I', 10000.0, 0), 0);
    T_EQ_INT(kt_in(0, 'I', 9990.0, 0), 0); /* it keeps 10,000 ft */
    T_EQ_INT(kt_in(0, 'I', 9900.0, 0), 250);

    T_CASE("the law: beneath class B, 14 CFR 91.117 (c)");
    {
        speedlaw_here h;
        memset(&h, 0, sizeof h);
        h.alt_ft = 2000.0;
        h.near_nm = -1.0;
        h.under = B;
        h.lifted = 1;
        l = speedlaw_at(speedlaw_country("K6"), &h);
        T_EQ_INT(l.kt, 200);
        T_EQ_INT(l.why, SPEEDLAW_UNDER);
        T_ASSERT(!l.may_lift);
        h.in = B; /* another part of it reaches down to where it is */
        T_EQ_INT(speedlaw_at(speedlaw_country("K6"), &h).kt, 250);
        h.in = 0;
        T_EQ_INT(speedlaw_at(speedlaw_country("CY"), &h).kt, 250);
    }
    T_CASE("the law: near an airport");
    region_of = "K2"; /* (b) */
    T_EQ_INT(kt_near(D, 3.5, 2400.0, 0), 200);
    T_EQ_INT(kt_near(0, 3.5, 2500.0, 0), 200);
    T_EQ_INT(kt_near(D, 4.5, 2400.0, 0), 250);
    T_EQ_INT(kt_near(D, 3.5, 2600.0, 0), 250);
    T_EQ_INT(kt_near(B, 3.5, 2400.0, 0), 250); /* not in class B */
    T_EQ_INT(kt_near(D, 3.5, 2400.0, 1), 250); /* a controller may lift this one, and the other limit stays */
    T_ASSERT(law(D, 'I', 2000.0, 3.0, 2000.0, 0).may_lift);
    region_of = "CY";
    T_EQ_INT(kt_near(0, 9.0, 2900.0, 0), 200);
    T_EQ_INT(kt_near(0, 11.0, 2900.0, 0), 250);
    T_EQ_INT(kt_near(0, 9.0, 3200.0, 0), 250);
    T_EQ_INT(kt_near(0, 9.0, 2900.0, 1), 250);
    region_of = "YS";
    T_EQ_INT(kt_near(D, 3.0, 2000.0, 0), 200);
    T_EQ_INT(kt_near(D, 3.0, 2000.0, 1), 0);
    region_of = "ZS";
    T_EQ_INT(kt_near(0, 3.0, 2000.0, 0), 200);
    T_EQ_INT(kt_near(0, 3.0, 2000.0, 1), 250);
    region_of = "RK";
    T_EQ_INT(kt_near(D, 3.0, 2000.0, 1), 200); /* never lifted */
    region_of = "EG";
    T_EQ_INT(kt_near(0, 3.0, 2000.0, 0), 250);
    T_CASE("the law: South Africa's control zones");
    region_of = "FA";
    T_EQ_INT(kt_in(Z | GROUND, 'I', 3000.0, 0), 200);
    T_EQ_INT(kt_in(Z | GROUND, 'V', 3000.0, 1), 0);
    {
        speedlaw_here h;
        memset(&h, 0, sizeof h);
        h.alt_ft = 3000.0;
        h.near_nm = -1.0;
        h.in = Z | GROUND;
        h.piston = 1;
        T_EQ_INT(speedlaw_at(speedlaw_country("FA"), &h).kt, 160);
        T_EQ_INT(speedlaw_least(1), 160);
        T_EQ_INT(speedlaw_least(0), 200);
    }
    T_CASE("the law: whoever cannot fly that slowly flies as slowly as it can");
    memset(&l, 0, sizeof l);
    T_ASSERT(speedlaw_kt(l, 130.0) > 1e6);
    l.kt = 200;
    T_ASSERT(speedlaw_kt(l, 130.0) == 200.0);
    T_ASSERT(speedlaw_kt(l, 215.0) == 215.0);
}

/* ---- the world ------------------------------------------------------------------------------------- */

static const sbx_pt field = {NAV_WORLD_LAT, NAV_WORLD_LON};
static const char *where; /* "K2", "CY" or "XX" */
static sbx_pt high, south;

static sbx_pt off(sbx_pt p, double true_deg, double nm) { return sbx_offset(p, true_deg, nm); }

static int round_one(sbx_navb *b, int kind, sbx_navb_level low, int high_ft, sbx_pt mid, double nm)
{
    sbx_pt p[72];
    sbx_navb_level top;
    int i;
    for (i = 0; i < 72; i++)
        p[i] = off(mid, 5.0 * i, nm);
    top.ft = high_ft;
    top.ground = 0;
    return sbx_navb_space(b, kind, low, top, p, 72);
}

static int airport(sbx_navb *b, const char *id, const char *region, sbx_pt at, float elev)
{
    sbx_nav_pt p;
    memset(&p, 0, sizeof p);
    snprintf(p.id, sizeof p.id, "%s", id);
    snprintf(p.region, sizeof p.region, "%s", region);
    p.kind = SBX_NV_AIRPORT;
    p.pos = at;
    p.elev_ft = elev;
    return sbx_navb_point(b, &p);
}

/* A departure with two limits, the lower one behind the other. */
static int two_limits(sbx_navb *b)
{
    static const char *const fix[] = {"DB401", "DB402", "DB403", "LUMIX"};
    static const int kt[] = {0, 240, 210, 0};
    sbx_navb_leg v[5];
    size_t i;
    memset(v, 0, sizeof v);
    for (i = 0; i < 5; i++) {
        sbx_nav_leg *l = &v[i].leg;
        l->theta = l->rho = l->course = l->dist = -1;
        l->term = i == 0 ? SBX_PT_CA : i == 1 ? SBX_PT_DF : SBX_PT_TF;
        if (i == 0) {
            l->course = 278;
            l->alt = SBX_ALT_ABOVE;
            l->alt1 = 800;
            continue;
        }
        snprintf(v[i].fix.id, sizeof v[i].fix.id, "%s", fix[i - 1]);
        snprintf(v[i].fix.region, sizeof v[i].fix.region, "%s", where);
        snprintf(v[i].fix.apt, sizeof v[i].fix.apt, "%s", i < 4 ? "XXDB" : "");
        v[i].fix.kind = SBX_NV_FIX;
        l->spd = kt[i - 1] > 0 ? SBX_SPD_MOST : SBX_SPD_NONE;
        l->kt = (int16_t)kt[i - 1];
    }
    return sbx_navb_route(b, "XXDB", SBX_NP_SID, "TWOS1A", SBX_NR_COMMON, "", "", '\0', v, 5);
}

static const sbx_nav *data_in(const char *region, int spaces)
{
    static const sbx_navb_level ground = {0, 1}, shelf = {2500, 0};
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    sbx_issues is;
    char err[300] = "";
    int kind = region[0] == 'K' ? SBX_NA_B : SBX_NA_C;
    size_t i, told = 0;
    where = region;
    high = off(field, 90.0, 45.0);
    south = off(field, 180.0, 60.0);
    memset(&cut, 0, sizeof cut);
    cut.icao = "XXDB";
    sbx_issues_init(&is);
    T_EQ_INT(nav_world_fill_in(b, region), 0);
    T_EQ_INT(two_limits(b), 0);
    T_EQ_INT(airport(b, "XXHI", region, high, 4000.0f), 0);
    T_EQ_INT(airport(b, "CYXX", region[0] == 'K' ? "CY" : region, south, 100.0f), 0);
    if (spaces) {
        sbx_navb_have_spaces(b);
        T_EQ_INT(round_one(b, kind, ground, 10000, field, 6.0), 0);
        T_EQ_INT(round_one(b, kind, shelf, 10000, field, 20.0), 0);
        T_EQ_INT(round_one(b, SBX_NA_D, ground, 6500, high, 4.0), 0);
        T_EQ_INT(round_one(b, SBX_NA_C, ground, 3000, south, 5.0), 0);
    }
    T_EQ_INT(sbx_navb_make(b, &cut, &n, &is, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_STR(err, "");
    for (i = 0; i < is.n; i++)
        told += strcmp(is.v[i].text, TE(sweatbox_nav_no_airspaces)) == 0;
    T_EQ_INT(told, !spaces);
    sbx_issues_free(&is);
    sbx_navb_free(b);
    return n;
}

static sbx_sim *start(const char *region, int spaces)
{
    const sbx_nav *n = data_in(region, spaces);
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, 7);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    return s;
}

/* The same rules in other words. 0: none. */
static double legal(const ac *c)
{
    double alt = c->pub.alt_ft, d = sbx_dist_nm(c->pub.pos, field), e = sbx_dist_nm(c->pub.pos, high), f = sbx_dist_nm(c->pub.pos, south);
    int low = alt < 9900.0;
    if (where[0] == 'K' && f < d && f < e) /* Canada begins half way */
        return f < 10.0 && alt < 3050.0 ? 200.0 : low ? 250.0 : 0.0;
    if (where[0] == 'K') {
        int b = d < 5.95 || (d < 19.95 && alt > 2550.0);
        if (!b && d < 19.95 && alt < 2440.0)
            return 200.0;
        if (e < 3.95 && alt < 6500.0 && c->hold_kt <= 0.0)
            return 200.0;
        return low ? 250.0 : 0.0;
    }
    if (c->law.lifted || c->hold_kt > 0.0)
        return low && !(d < 5.95 || (d < 20.05 && alt > 2440.0)) ? 250.0 : 0.0;
    return low ? 250.0 : 0.0; /* what pilots do */
}

static struct {
    double over;             /* the most that it was above the limit */
    double kt, alt, least;
    int turns;               /* from faster to slower and back */
    char text[160];
} seen;

static void begin(void)
{
    memset(&seen, 0, sizeof seen);
    seen.least = 1e9;
}

/* One step, with a look at everybody. */
static void watch(sbx_sim *s, uint32_t id)
{
    static double before;
    static int dir;
    const ac *c;
    double most, d;
    play_step(s);
    c = sim_get(s, id);
    if (c == NULL || c->pub.on_ground)
        return;
    most = legal(c);
    d = c->pub.ias_kt - most;
    if (most > 0.0 && d > seen.over) {
        seen.over = d;
        snprintf(seen.text, sizeof seen.text, "%.0f kt at %.0f ft, %.1f NM from XXDB, %.1f from XXHI: %s", c->pub.ias_kt, c->pub.alt_ft,
                 sbx_dist_nm(c->pub.pos, field), sbx_dist_nm(c->pub.pos, high), c->pub.status);
    }
    d = c->pub.ias_kt - before;
    if (fabs(d) > 0.02 && (d > 0.0) != (dir > 0)) {
        dir = d > 0.0 ? 1 : -1;
        seen.turns++;
    }
    before = c->pub.ias_kt;
    seen.kt = fmax(seen.kt, c->pub.ias_kt);
    seen.least = fmin(seen.least, c->pub.ias_kt);
    seen.alt = fmax(seen.alt, c->pub.alt_ft);
}

static void watch_for(sbx_sim *s, uint32_t id, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0); i++)
        watch(s, id);
}

#define KEPT()                                                                                     \
    do {                                                                                           \
        t_checks++;                                                                                \
        if (seen.over > 2.0)                                                                       \
            t_fail(__FILE__, __LINE__, "%.1f kt above the limit: %s", seen.over, seen.text);       \
    } while (0)
#define NEAR(a, b, within)                                                                          \
    do {                                                                                            \
        double a_ = (a), b_ = (b);                                                                  \
        t_checks++;                                                                                 \
        if (!(fabs(a_ - b_) <= (within)))                                                           \
            t_fail(__FILE__, __LINE__, #a " is %.2f, want %.2f within %g", a_, b_, (double)(within)); \
    } while (0)

/* Moved to so many miles from there on a true bearing, on that heading, at that altitude and speed. */
static ac *at(sbx_sim *s, uint32_t id, sbx_pt from, double brg, double nm, double alt, double hdg, double kt)
{
    ac *c = sim_get(s, id);
    ac_place(s, c, off(from, brg, nm), alt, hdg, kt);
    c->hold_alt = alt;
    fly_heading(c, hdg, 0);
    c->law.next_ms = 0;
    c->pub.jumps++;
    ac_refresh(s, c);
    begin();
    return c;
}

static uint32_t one(sbx_sim *s, const char *type)
{
    uint32_t id = play_add(s, play_text("i l j -10 35 12000 %s", type));
    T_ASSERT(id != 0);
    return id;
}

/* ---- all ways to fly, in the USA --------------------------------------------------------------------- */

static void test_headings(void)
{
    sbx_sim *s = start("K2", 1);
    uint32_t id = one(s, "A320");
    ac *c = at(s, id, field, 270.0, 90.0, 14000.0, 270.0, 300.0);
    T_CASE("a heading: slower before 10,000 ft, and faster again above it");
    OK(id, "spd 300");
    T_EQ_INT(play_lines, 0);
    OK(id, "cm 6000");
    watch_for(s, id, 420.0);
    KEPT();
    c = sim_get(s, id);
    NEAR(c->pub.alt_ft, 6000.0, 30.0);
    NEAR(c->pub.ias_kt, 250.0, 1.0);
    NEAR(c->pub.gs_kt, 272.4, 1.5); /* the law is about indicated airspeed */
    T_ASSERT(c->hold_kt == 300.0); /* it does not forget what it was told */
    OK(id, "cm 13000");
    watch_for(s, id, 330.0);
    KEPT();
    NEAR(sim_get(s, id)->pub.ias_kt, 300.0, 1.5);
    T_ASSERT(seen.turns <= 4);

    T_CASE("level towards the class B shelf: 200 kt when it is beneath it, and 250 again behind it");
    at(s, id, field, 270.0, 45.0, 2000.0, 80.0, 250.0);
    OK(id, "rns");
    watch_for(s, id, 1150.0);
    KEPT();
    NEAR(seen.least, 200.0, 2.0);
    NEAR(sim_get(s, id)->pub.ias_kt, 250.0, 1.5);
    T_ASSERT(sbx_dist_nm(sim_get(s, id)->pub.pos, field) > 20.0);

    T_CASE("no faster for a short way between two limits, and no hunting along an edge");
    at(s, id, field, 0.0, 19.6, 2000.0, 90.0, 200.0); /* it leaves the shelf at a flat angle */
    watch_for(s, id, 400.0);
    KEPT();
    T_ASSERT(seen.turns <= 3);
    at(s, id, field, 330.0, 25.0, 2480.0, 110.0, 250.0); /* and just below its floor */
    watch_for(s, id, 500.0);
    KEPT();
    T_ASSERT(seen.turns <= 3);

    T_CASE("down through the shelf: slow before it is beneath it");
    at(s, id, field, 270.0, 17.0, 5000.0, 200.0, 250.0);
    OK(id, "cm 1500");
    watch_for(s, id, 150.0);
    KEPT();
    T_CASE("a turn towards it");
    at(s, id, field, 270.0, 24.0, 2000.0, 0.0, 250.0);
    watch_for(s, id, 1.0);
    OK(id, "tr 093");
    watch_for(s, id, 200.0);
    T_ASSERT(seen.over < 30.0); /* told too late to be slow at once */
    NEAR(sim_get(s, id)->pub.ias_kt, 200.0, 1.5);

    T_CASE("near an airport with class D: the height is that above this airport");
    at(s, id, high, 270.0, 15.0, 6000.0, 90.0, 250.0);
    watch_for(s, id, 400.0);
    KEPT();
    NEAR(seen.least, 200.0, 2.0);
    at(s, id, high, 270.0, 15.0, 6800.0, 90.0, 250.0); /* 2,800 ft above it */
    watch_for(s, id, 400.0);
    KEPT();
    T_ASSERT(seen.least > 248.0);
    sbx_sim_free(s);
}

static void test_ways(void)
{
    static const char *const types[] = {"A320", "B744", "C25A", "DH8D", "C172", "AS50"};
    sbx_sim *s = start("K2", 1);
    size_t i;
    for (i = 0; i < N(types); i++) {
        uint32_t id = one(s, types[i]);
        const sbx_type *t = sbx_type_find(types[i]);
        double kt = fmin(250.0, t->cruise_kt);
        T_CASE("straight to a fix beneath the shelf");
        at(s, id, field, 270.0, 40.0, 2000.0, 90.0, kt);
        OK(id, "dct db402");
        watch_for(s, id, 500.0);
        KEPT();
        T_CASE("a hold, an orbit and a circle around a point beneath it");
        at(s, id, field, 200.0, 40.0, 2000.0, 30.0, kt);
        OK(id, "dct rosdi");
        if (t->engine != 'H') /* helicopters bank more in a hold than sbx_check.h lets them */
            OK(id, "hfix rosdi");
        watch_for(s, id, 700.0);
        KEPT();
        at(s, id, field, 270.0, 22.0, 2000.0, 0.0, kt);
        OK(id, "orbit r");
        watch_for(s, id, 500.0);
        T_ASSERT(seen.over < 25.0);
        T_CASE("as fast as it can, and told a speed");
        at(s, id, field, 270.0, 40.0, 2000.0, 90.0, kt);
        OK(id, "fastest");
        watch_for(s, id, 400.0);
        KEPT();
        T_CASE("into the circuit, and around");
        at(s, id, field, 10.0, 16.0, 1700.0, 190.0, fmin(kt, 200.0));
        sim_get(s, id)->hold_kt = 0.0;
        OK(id, "rns");
        OK(id, "eld 28r");
        watch_for(s, id, 400.0);
        KEPT();
        T_CASE("an approach");
        at(s, id, field, 95.0, 30.0, 4000.0, 275.0, kt);
        OK(id, "app ils28l vectors");
        watch_for(s, id, 500.0);
        KEPT();
        if (sim_get(s, id) != NULL)
            play_cmd(s, id, "del");
    }
    T_CASE("a helicopter to a stand");
    {
        uint32_t id = play_add(s, "v s h -10 12 1500 AS50");
        OK(id, "land @S1");
        begin();
        watch_for(s, id, 500.0);
        KEPT();
    }
    T_CASE("new aircraft come at a legal speed");
    {
        uint32_t id = play_add(s, "i l j LUMI2R B738");
        const ac *c = sim_get(s, id);
        T_ASSERT(legal(c) == 0.0 || c->pub.ias_kt <= legal(c) + 0.1);
        id = play_add(s, "i l j -10 12 2000 B738");
        c = sim_get(s, id);
        NEAR(c->pub.ias_kt, 200.0, 0.1);
        OK(id, "sln 280"); /* at once */
        T_ASSERT(sim_get(s, id)->pub.ias_kt <= 200.1);
    }
    sbx_sim_free(s);

    T_CASE("also in the middle of a flight, wherever that is");
    {
        static const struct {
            const char *line;
            double most; /* legal where it begins; 0: anything */
        } t[] = {
            {"xxdb-24 2000 b738 rte SOKRA UX14 LUMIX LUMI2R XXDB", 250}, /* not there yet, but soon */
            {"xxdb-40 9000 b738 rte SOKRA UX14 LUMIX LUMI2R XXDB", 250},
            {"xxdb-40 11000 b738 rte SOKRA UX14 LUMIX LUMI2R XXDB", 0},
            {"xxdb-26 b738 rte SOKRA UX14 LUMIX LUMI2R XXDB", 250},
            {"xxdb+13 2000 b738 rte XXDB LUMI1A LUMIX UX14 SOKRA", 200}, /* beneath class B */
            {"xxdb+18 2400 b77w rte XXDB LUMI1A LUMIX UX14 SOKRA", 200},
            {"xxdb+18 2400 f16 rte XXDB LUMI1A LUMIX UX14 SOKRA", 200},
            {"xxdb+16 b738 rte XXDB LUMI1A LUMIX UX14 SOKRA", 250},
            {"xxdb+40 b738 rte XXDB LUMI1A LUMIX UX14 SOKRA", 0},
        };
        size_t k;
        for (k = 0; k < sizeof t / sizeof t[0]; k++) {
            uint32_t id;
            const ac *c;
            s = start("KX", 1);
            id = play_add(s, t[k].line);
            c = sim_get(s, id);
            t_checks++;
            if (c == NULL || legal(c) != t[k].most || (t[k].most > 0.0 && c->pub.ias_kt > t[k].most + 0.1))
                t_fail(__FILE__, __LINE__, "%s: %.0f kt at %.0f ft, legal %.0f", t[k].line, c ? c->pub.ias_kt : 0.0, c ? c->pub.alt_ft : 0.0, c ? legal(c) : 0.0);
            begin();
            watch_for(s, id, 120.0);
            KEPT();
            sbx_sim_free(s);
        }
    }
}

/* ---- what is said ------------------------------------------------------------------------------------ */

static int answered(const char *sentence)
{
    char *p = play_answer;
    while (*p != '\0') {
        char line[SAY_MAX];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof line, "%.*s", (int)n, p);
        if (strcmp(line, sentence) == 0)
            return 1;
        p += n + (p[n] == '\n');
    }
    return 0;
}

#define ANSWERED(sentence)                                                                               \
    do {                                                                                                 \
        const char *want_ = (sentence);                                                                  \
        t_checks++;                                                                                      \
        if (!answered(want_))                                                                            \
            t_fail(__FILE__, __LINE__, "it said \"%s\", want \"%s\"", play_answer, want_);               \
    } while (0)

static void test_answers(void)
{
    sbx_sim *s = start("K2", 1);
    uint32_t id = one(s, "A320");
    char told[60];
    const char *under = play_text(TE(sweatbox_law_under), 200), *below = play_text(TE(sweatbox_law_below), 250, 10000);
    snprintf(told, sizeof told, "%s", play_text(TE(sweatbox_remark_law), 200));

    T_CASE("a speed above the law: it flies what is legal, and the answer says why");
    at(s, id, field, 270.0, 30.0, 8000.0, 270.0, 250.0);
    OK(id, "spd 280");
    T_EQ_INT(play_lines, 2);
    ANSWERED(below);
    ANSWERED(play_text(TE(sweatbox_law_flies), 250, 280));
    watch_for(s, id, 3.0);
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_law), 250)) != NULL);
    OK(id, "spd 250");
    T_EQ_INT(play_lines, 0);
    watch_for(s, id, 3.0);
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_law), 250)) == NULL);
    OK(id, "spd 280 or less"); /* it does that */
    T_EQ_INT(play_lines, 0);
    OK(id, "spd 280 or greater");
    ANSWERED(below);
    OK(id, "fastest");
    ANSWERED(below);
    OK(id, "slowest");
    T_EQ_INT(play_lines, 0);
    OK(id, "spd 280 until 20");
    ANSWERED(below);
    OK(id, "mach .70");
    T_EQ_INT(play_lines, 1);
    ANSWERED(below);
    watch_for(s, id, 60.0);
    KEPT();
    at(s, id, field, 270.0, 30.0, 14000.0, 270.0, 280.0);
    OK(id, "mach .70");
    T_EQ_INT(play_lines, 0);
    OK(id, "mach off");

    T_CASE("beneath class B nobody may lift it");
    at(s, id, field, 270.0, 15.0, 2000.0, 0.0, 200.0);
    OK(id, "spd 230");
    ANSWERED(under);
    ANSWERED(play_text(TE(sweatbox_law_flies), 200, 230));
    watch_for(s, id, 20.0);
    KEPT();
    T_ASSERT(strstr(play_at(s, id)->todo, told) != NULL);
    t_checks++;
    if (play_cmd(s, id, "no speed restrictions") == 0)
        t_fail(__FILE__, __LINE__, "it was done");
    ANSWERED(under);
    ANSWERED(TE(sweatbox_law_not_lifted));
    T_ASSERT(!sim_get(s, id)->law.lifted && sim_get(s, id)->hold_kt == 230.0); /* and nothing has changed */

    T_CASE("near a class D airport a controller may: with a speed, or with high speed approved");
    at(s, id, high, 270.0, 3.0, 5000.0, 180.0, 200.0);
    OK(id, "rns");
    watch_for(s, id, 10.0);
    NEAR(sim_get(s, id)->pub.ias_kt, 200.0, 1.0);
    OK(id, "spd 230");
    T_EQ_INT(play_lines, 0);
    watch_for(s, id, 30.0);
    T_ASSERT(seen.kt > 215.0);
    at(s, id, high, 270.0, 3.0, 5000.0, 180.0, 200.0);
    OK(id, "rns");
    OK(id, "high speed approved");
    ANSWERED(below); /* this one stays */
    watch_for(s, id, 45.0);
    T_ASSERT(seen.kt > 215.0 && seen.kt < 250.5);

    T_CASE("a speed at a fix");
    at(s, id, field, 270.0, 90.0, 9000.0, 90.0, 250.0);
    OK(id, "dct lumix db403");
    OK(id, "cfix lumix 8000 280");
    ANSWERED(below);
    ANSWERED(play_text(TE(sweatbox_law_passes), "LUMIX", 250));
    OK(id, "cfix lumix 8000 230");
    T_ASSERT(!answered(below));
    sbx_sim_free(s);

    T_CASE("elsewhere IFR in class C has no limit: 250 kt is what pilots do, until a controller wants more");
    s = start("XX", 1);
    id = one(s, "A320");
    at(s, id, field, 270.0, 15.0, 5000.0, 0.0, 250.0);
    OK(id, "rns");
    watch_for(s, id, 40.0);
    KEPT();
    NEAR(sim_get(s, id)->pub.ias_kt, 250.0, 1.0);
    at(s, id, field, 270.0, 15.0, 5000.0, 0.0, 250.0);
    OK(id, "spd 280");
    T_EQ_INT(play_lines, 0);
    watch_for(s, id, 45.0);
    NEAR(sim_get(s, id)->pub.ias_kt, 280.0, 1.0);
    at(s, id, field, 270.0, 15.0, 5000.0, 0.0, 250.0);
    OK(id, "no speed restrictions");
    T_EQ_INT(play_lines, 0);
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0);
    watch_for(s, id, 60.0);
    T_ASSERT(sim_get(s, id)->pub.ias_kt > 265.0);
    watch_for(s, id, 500.0); /* and out of it, where the law holds */
    KEPT();
    NEAR(sim_get(s, id)->pub.ias_kt, 250.0, 1.0);
    T_CASE("and resume normal speed ends that, as any other speed does");
    at(s, id, field, 270.0, 15.0, 5000.0, 0.0, 280.0);
    T_ASSERT(sim_get(s, id)->law.lifted);
    OK(id, "resume normal speed");
    T_ASSERT(!sim_get(s, id)->law.lifted);
    watch_for(s, id, 60.0);
    NEAR(sim_get(s, id)->pub.ias_kt, 250.0, 1.0);
    OK(id, "spd high");
    OK(id, "spd 220");
    T_ASSERT(!sim_get(s, id)->law.lifted);
    OK(id, "delete speed restrictions");
    T_ASSERT(!sim_get(s, id)->law.lifted);
    T_CASE("VFR has a limit in class C");
    id = play_add(s, "v l j -270 15 5500 A320");
    at(s, id, field, 270.0, 15.0, 5500.0, 0.0, 250.0);
    NO(id, "spd fast", "");
    OK(id, "spd 280");
    ANSWERED(below);
    sbx_sim_free(s);
}

/* ---- from one country to another, and without data ----------------------------------------------------- */

static void test_border(void)
{
    sbx_sim *s = start("K2", 1);
    uint32_t id = one(s, "A320");
    speedlaw_limit l;
    const ac *c;
    T_CASE("from the USA to Canada: each country's rules, on the way");
    at(s, id, field, 180.0, 10.0, 2000.0, 180.0, 200.0);
    watch_for(s, id, 960.0); /* from beneath class B to within 10 NM of the other airport */
    KEPT();
    NEAR(seen.least, 200.0, 1.0);
    NEAR(seen.kt, 250.0, 1.5);
    c = sim_get(s, id);
    T_ASSERT(sbx_dist_nm(c->pub.pos, south) < 12.0);
    l = law_at(s, c, off(south, 0.0, 8.0), 2500.0, 0);
    T_EQ_INT(l.kt, 200);
    T_EQ_INT(l.nm, 10);
    T_EQ_INT(l.ft, 3000);
    l = law_at(s, c, off(high, 180.0, 3.5), 6300.0, 0); /* 2,300 ft above that airport, not above the session's */
    T_EQ_INT(l.kt, 200);
    T_EQ_INT(l.nm, 4);
    l = law_at(s, c, off(high, 180.0, 8.0), 6300.0, 0);
    T_EQ_INT(l.kt, 250);
    sbx_sim_free(s);

    T_CASE("data that was imported before there were airspaces: what needs none holds");
    s = start("K2", 0);
    id = one(s, "A320");
    at(s, id, field, 270.0, 45.0, 2000.0, 90.0, 250.0);
    watch_for(s, id, 400.0);
    T_ASSERT(seen.kt < 251.0 && seen.least > 249.0);
    OK(id, "spd 300");
    ANSWERED(play_text(TE(sweatbox_law_below), 250, 10000));
    sbx_sim_free(s);

    T_CASE("no navigation data at all");
    {
        sbx_apt a;
        T_EQ_INT(nav_world_apt(&a), 0);
        s = play_start_on(&a, 7);
        sbx_apt_free(&a);
        id = one(s, "A320");
        at(s, id, field, 270.0, 45.0, 14000.0, 90.0, 300.0);
        OK(id, "spd 300");
        OK(id, "cm 5000");
        begin();
        watch_for(s, id, 400.0);
        T_ASSERT(sim_get(s, id)->pub.ias_kt < 251.0 && seen.kt > 299.0);
        sbx_sim_free(s);
    }
}

/* ---- published limits ------------------------------------------------------------------------------------ */

static double passed_at(sbx_sim *s, uint32_t id, const char *fix, double secs, double *most)
{
    sbx_nav_pt q;
    uint32_t i;
    double d = 1e9, kt = 0.0;
    int k;
    T_EQ_INT(sbx_nav_place(sbx_sim_nav(s), fix, field, "XXDB", &q, &i), 0);
    *most = 0.0;
    for (k = 0; k < (int)(secs * 5.0); k++) {
        const ac *c;
        double now;
        watch(s, id);
        c = sim_get(s, id);
        now = sbx_dist_nm(c->pub.pos, q.pos);
        if (!c->pub.on_ground)
            *most = fmax(*most, c->pub.ias_kt);
        if (now > d + 0.05 && d < 1.5)
            return kt;
        if (now < d) {
            d = now;
            kt = c->pub.ias_kt;
        }
    }
    t_fail(__FILE__, __LINE__, "never at %s", fix);
    return kt;
}

/* On the runway, cleared for that departure and to take off. */
static uint32_t leaves(sbx_sim *s, const char *route)
{
    uint32_t id = one(s, "B738");
    ac *c = sim_get(s, id);
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, "28L", &v), 0);
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    c->pub.jumps++;
    ac_refresh(s, c);
    OK(id, route);
    OK(id, "cto");
    play_run(s, 5.0);
    OK(id, "cm 14000");
    begin();
    return id;
}

static void test_published(void)
{
    sbx_sim *s = start("XX", 1);
    uint32_t id;
    double most;
    T_CASE("a departure's limit holds from the limit before it to its fix");
    id = leaves(s, "sid twos1a");
    (void)passed_at(s, id, "DB402", 600.0, &most);
    T_ASSERT(most < 241.0);
    T_ASSERT(most > 225.0);
    watch_for(s, id, 1.0);
    NEAR(passed_at(s, id, "DB403", 600.0, &most), 210.0, 2.0);
    T_ASSERT(most < 219.0);
    watch_for(s, id, 100.0);
    T_ASSERT(sim_get(s, id)->pub.ias_kt > 245.0);
    sbx_sim_free(s);
}

/* ---- one flight through all of it --------------------------------------------------------------------------- */

static void test_flight(void)
{
    sbx_sim *s = start("K2", 1), *t;
    uint32_t id = play_add(s, "i l j LUMIX.LUMI2R B738"), out;
    const ac *c, *d;
    buf x;
    char err[200] = "";
    int i;
    T_CASE("an arrival from high up to the runway keeps to every limit");
    at(s, id, field, 290.0, 90.0, 17000.0, 110.0, 330.0);
    OK(id, "rte lumix lumi2r");
    OK(id, "dct lumix");
    OK(id, "spd 320");
    OK(id, "dvia 3000");
    begin();
    watch_for(s, id, 700.0);
    KEPT();
    T_ASSERT(seen.kt > 280.0);
    T_CASE("a session with it goes on the same after it was saved and opened");
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    t = start("K2", 1);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_EQ_STR(err, "");
    sbx_sim_set_paused(t, 0);
    buf_free(&x);
    for (i = 0; i < 500; i++) {
        watch(s, id);
        sbx_sim_step(t);
    }
    c = sim_get(s, id);
    d = sim_get(t, id);
    T_ASSERT(d != NULL);
    if (d != NULL) { /* what it knows of the law is in the file too */
        NEAR(d->pub.ias_kt, c->pub.ias_kt, 1e-6);
        NEAR(d->pub.alt_ft, c->pub.alt_ft, 1e-6);
        T_ASSERT(sbx_dist_nm(d->pub.pos, c->pub.pos) < 1e-5);
        T_ASSERT(d->law.next_ms == c->law.next_ms && d->law.kt == c->law.kt && fabs(d->law.then_ft - c->law.then_ft) < 1.0);
    }
    sbx_sim_free(t);
    T_CASE("an arrival from high up to the runway keeps to every limit");
    OK(id, "app ils28l");
    for (i = 0; i < 12000 && sim_get(s, id) != NULL && !sim_get(s, id)->pub.on_ground; i++) {
        watch(s, id);
        if (sim_get(s, id) != NULL && sim_get(s, id)->pub.alt_ft < 3000.0 && !sim_get(s, id)->pub.cleared_land)
            play_cmd(s, id, "ctl");
    }
    KEPT();
    T_ASSERT(sim_get(s, id) != NULL && sim_get(s, id)->pub.on_ground);
    T_CASE("and a departure");
    out = leaves(s, "sid lumi1a.lumix");
    watch_for(s, out, 700.0);
    KEPT();
    T_ASSERT(seen.kt > 260.0 && seen.alt > 13900.0);
    sbx_sim_free(s);
}

void suite_sbx_law(void)
{
    test_countries();
    test_headings();
    test_ways();
    test_answers();
    test_border();
    test_published();
    test_flight();
}
