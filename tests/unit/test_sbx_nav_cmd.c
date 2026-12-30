/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The commands for navigation and approaches, typed and then flown, around the
 * invented airport of nav_world.h: is the fix crossed at the altitude, the course
 * joined, the hold left? Its variation is 3 degrees west. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"
#include "sweatbox/native.h"

static sbx_sim *world_with(uint64_t seed, int data)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    if (data) {
        const sbx_nav *n = nav_world();
        T_ASSERT(n != NULL);
        sbx_sim_set_nav(s, n, "world");
        sbx_nav_drop(n);
    }
    return s;
}

static sbx_sim *world(uint64_t seed) { return world_with(seed, 1); }

static sbx_pt place(const sbx_sim *s, const char *fix)
{
    static const sbx_pt field = {NAV_WORLD_LAT, NAV_WORLD_LON};
    sbx_nav_pt q;
    uint32_t i;
    memset(&q, 0, sizeof q);
    T_EQ_INT(sbx_nav_place(sbx_sim_nav(s), fix, field, "XXDB", &q, &i), 0);
    return q.pos;
}

static double nm_from(const sbx_sim *s, uint32_t id, const char *fix) { return sbx_dist_nm(play_at(s, id)->pos, place(s, fix)); }
static int mag(double t) { return (int)floor(sbx_norm360(t + 3.0) + 0.5) % 360; }
static double off(double a, double b) { return fabs(sbx_angle(a, b)); }

static struct {
    double nm, alt, kt, track;
} crossed;

/* Flies until it is nearest to the fix. */
static void passes(sbx_sim *s, uint32_t id, const char *fix, double secs)
{
    sbx_pt p = place(s, fix);
    int i;
    crossed.nm = 1e9;
    for (i = 0; i < (int)(secs * 5.0); i++) {
        const sbx_ac *c = play_at(s, id);
        double d = sbx_dist_nm(c->pos, p);
        if (d < crossed.nm) {
            crossed.nm = d;
            crossed.alt = c->alt_ft;
            crossed.kt = c->ias_kt;
            crossed.track = c->track;
        } else if (crossed.nm < 2.0 && d > crossed.nm + 0.3)
            return;
        play_step(s);
    }
}

#define PASSES(id, fix, secs, within)                                                                          \
    do {                                                                                                       \
        passes(s, (id), (fix), (secs));                                                                        \
        t_checks++;                                                                                            \
        if (!(crossed.nm <= (within)))                                                                         \
            t_fail(__FILE__, __LINE__, "%.2f NM from %s at the nearest: %s", crossed.nm, (fix), play_at(s, (id))->status); \
    } while (0)
#define NEAR(a, b, within)                                                                          \
    do {                                                                                            \
        double a_ = (a), b_ = (b);                                                                  \
        t_checks++;                                                                                 \
        if (!(fabs(a_ - b_) <= (within)))                                                           \
            t_fail(__FILE__, __LINE__, #a " is %.2f, want %.2f within %g", a_, b_, (double)(within)); \
    } while (0)
#define SAID(why)                                                                                   \
    do {                                                                                            \
        const char *want_ = (why);                                                                  \
        t_checks++;                                                                                 \
        if (!play_like(play_said, want_))                                                           \
            t_fail(__FILE__, __LINE__, "it said \"%s\", want \"%s\"", play_said, want_);           \
    } while (0)
#define STATUS(id, want) T_EQ_STR(play_at(s, (id))->status, (want))

/* ---- without data ---------------------------------------------------------------------------- */

static void test_no_data(void)
{
    static const char *const need[] = {
        "rte kugan banor", "then kugan", "via x7 banor", "rejoin", "int dub 280", "radial dub 100 out", "offset r 5", "arc dub 12 l",
        "depart dub 180", "skipfix dub", "sid lumi1a", "star lumi2r", "rwy 28l", "cvia", "dvia 3000", "cfix dub 5000", "xalt", "xspd dub",
        "hfix dub", "fix dub", "at dub fh 120", "report dub", "app ils28l", "app rnav z 28l", "app 28l from dub",
        "expect 28l", "ptac 250 3000 28l", "loc 28l", "circle 34", "sidestep 28r", "procs", "chart ils28l"};
    sbx_sim *s = world_with(1, 0);
    uint32_t id = play_add(s, "i l j -10 14 4000 B738");
    size_t i;
    T_CASE("without navigation data: how to get some");
    for (i = 0; i < sizeof need / sizeof need[0]; i++)
        NO(id, need[i], TE(sweatbox_fms_no_data));
    T_CASE("without navigation data: names of fixes");
    NO(id, "dct dub", play_text(TE(sweatbox_navcmd_fix_no_data), "DUB"));
    NO(id, "dct 99", TE(sweatbox_refused_runway));
    NO(0, "add i l j LUMIX 9000", play_text(TE(sweatbox_refused_add_no_data), "LUMIX"));
    NO(0, "add i l j 99 9", TE(sweatbox_refused_no_runway));
    T_CASE("without navigation data: what needs none");
    OK(id, "where");
    OK(id, "cm 5000 in 10");
    OK(id, "at 5000 fh 100");
    OK(id, "at 10nm fh 100");
    OK(id, "atx");
    OK(id, "report 5000");
    OK(id, "hhere l");
    play_run(s, 200.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_HOLD);
    OK(id, "xhold");
    OK(id, "app 28l"); /* as always: its own way to the final */
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    OK(id, "visual 28l");
    UNTIL(id, SBX_ST_FINAL, 900.0);
    sbx_sim_free(s);
}

/* ---- the route ------------------------------------------------------------------------------------- */

static void test_direct(void)
{
    sbx_sim *s = world(2);
    uint32_t id = play_add(s, "i l j LUMIX 9000 B738");
    T_CASE("dct: straight to a fix");
    NEAR(nm_from(s, id, "LUMIX"), 0.0, 0.05);
    NEAR(play_at(s, id)->alt_ft, 9000.0, 1.0);
    OK(id, "dct kugan");
    play_run(s, 60.0);
    STATUS(id, play_text(TE(sweatbox_status_direct_to), "KUGAN"));
    NEAR(off(play_at(s, id)->track, sbx_bearing(play_at(s, id)->pos, place(s, "KUGAN"))), 0.0, 1.0);
    OK(id, "proceed xdb");
    OK(id, "direct to the fix xdb");
    NO(id, "dct", "");
    NO(id, "dct nowhere", play_text(TE(sweatbox_fms_no_fix), "NOWHERE"));
    NO(id, "dct banor kugan nowhere", play_text(TE(sweatbox_fms_no_fix), "NOWHERE"));
    T_EQ_STR(play_at(s, id)->next, "XDB"); /* all of it or nothing */
    T_CASE("dct: several fixes");
    OK(id, "dct xdb kugan");
    PASSES(id, "XDB", 900.0, 2.5); /* it turns before it */
    PASSES(id, "KUGAN", 1500.0, 1.5);
    T_CASE("dct: with a course to the fix");
    OK(id, "dct xdb 180");
    PASSES(id, "XDB", 1800.0, 0.3);
    NEAR(mag(crossed.track), 180.0, 3.0);
    T_CASE("tl, tr: direct with a turn that way round");
    OK(id, "fh 360");
    play_run(s, 120.0);
    OK(id, "tl xdb");
    play_run(s, 20.0);
    T_ASSERT(play_at(s, id)->turn_dps < -0.5);
    OK(id, "tr xdb");
    play_run(s, 30.0);
    T_ASSERT(play_at(s, id)->turn_dps > 0.5);
    PASSES(id, "XDB", 900.0, 2.5);
    T_CASE("dct: runways, stands and coordinates as before");
    OK(id, "dct 28l");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    OK(id, "dct 53.4 -6.2");
    OK(id, "dct @s1");
    NO(id, "dct @nope", "");
    sbx_sim_free(s);
}

static void test_route(void)
{
    sbx_sim *s = world(3);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX B738");
    T_CASE("rte, route: show it and change it");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "LUMIX.LUMI2R"));
    OK(id, "reroute kugan banor lumi2r.tevka");
    SAID(play_text(TE(sweatbox_navcmd_filed_flown), play_at(s, id)->next)); /* KUGAN is far behind it */
    NO(id, "route nowhere", "");
    OK(id, "dct kugan");
    T_EQ_STR(play_at(s, id)->next, "KUGAN");
    OK(id, "route dct kugan xdb");
    T_CASE("then: more of it, behind the last and after a fix");
    OK(id, "dct xdb");
    OK(id, "then kugan");
    OK(id, "then banor");
    OK(id, "then after kugan velbo");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "XDB KUGAN VELBO BANOR"));
    NO(id, "then", "");
    NO(id, "then after kugan", "");
    NO(id, "then after nowhere banor", "");
    T_CASE("skipfix");
    OK(id, "skipfix velbo");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "XDB KUGAN BANOR"));
    NO(id, "skipfix velbo", "");
    NO(id, "skipfix", "");
    T_CASE("depart: a heading after a fix");
    OK(id, "depart kugan 200");
    NO(id, "depart kugan", "");
    NO(id, "depart kugan 400", "");
    PASSES(id, "XDB", 1200.0, 3.5); /* it cuts the corner */
    PASSES(id, "KUGAN", 1500.0, 1.5);
    play_run(s, 150.0);
    NEAR(mag(play_at(s, id)->hdg), 200.0, 1.5);
    sbx_sim_free(s);
}

static void test_airway(void)
{
    sbx_sim *s = world(4);
    const sbx_nav_airway *w = sbx_nav_airway_find(sbx_sim_nav(s), "X7");
    uint32_t id = play_add(s, "i l j KUGAN 12000 B738");
    char line[64], from[8], to[8];
    size_t n = 0;
    T_CASE("via: along an airway");
    T_ASSERT(w != NULL && w->n >= 3u);
    while (n + 1u < w->n && !w->p[n].end)
        n++;
    snprintf(from, sizeof from, "%s", sbx_nav_point(sbx_sim_nav(s), w->p[0].pt)->id);
    snprintf(to, sizeof to, "%s", sbx_nav_point(sbx_sim_nav(s), w->p[n].pt)->id);
    snprintf(line, sizeof line, "dct %s", from);
    OK(id, line);
    snprintf(line, sizeof line, "via x7 to %s", to);
    OK(id, line);
    OK(id, "rte");
    snprintf(line, sizeof line, "%s X7 %s", from, to);
    T_EQ_STR(play_said, play_text(TE(sweatbox_navcmd_route), line));
    NO(id, "via q99 kugan", play_text(TE(sweatbox_navcmd_no_airway), "Q99"));
    NO(id, "via x7 lumix", play_text(TE(sweatbox_navcmd_not_along), "X7", "LUMIX"));
    NO(id, "via x7", "");
    sbx_sim_free(s);
}

/* How far it is beside the line through a fix with that magnetic course. */
static double beside(const sbx_sim *s, uint32_t id, const char *fix, double course)
{
    sbx_pt p = place(s, fix);
    double b = sbx_bearing(p, play_at(s, id)->pos);
    return fabs(sin((b - (course - 3.0)) * RAD)) * sbx_dist_nm(p, play_at(s, id)->pos);
}

static void test_courses(void)
{
    sbx_sim *s = world(5);
    uint32_t id = play_add(s, "i l j -180 25 6000 B738");
    T_CASE("int: keeps its heading until it meets the course");
    OK(id, "fh 330");
    OK(id, "int xdb 030");
    STATUS(id, play_text(TE(sweatbox_status_with), play_text(TE(sweatbox_status_heading), 330),
                         play_text(TE(sweatbox_remark_to_course), 30, "XDB")));
    PASSES(id, "XDB", 1200.0, 0.3);
    NEAR(mag(crossed.track), 30.0, 3.0);
    OK(id, "intercept the course xdb 210 inbound");
    NO(id, "int xdb", "");
    NO(id, "int xdb 400", TE(sweatbox_fms_which_course));
    NO(id, "int 28l", "");
    NO(id, "int xdb 030 sideways", TE(sweatbox_navcmd_too_much));
    T_CASE("radial: out");
    OK(id, "fh 90");
    play_run(s, 60.0);
    OK(id, "radial xdb 040 out");
    play_run(s, 240.0);
    if (beside(s, id, "XDB", 40.0) > 0.5) { /* it was beyond it: from the other side */
        OK(id, "fh 330");
        play_run(s, 60.0);
        OK(id, "radial xdb 040 out");
        play_run(s, 300.0);
    }
    NEAR(beside(s, id, "XDB", 40.0), 0.0, 0.5);
    NEAR(mag(play_at(s, id)->track), 40.0, 4.0);
    STATUS(id, play_text(TE(sweatbox_status_outbound), "XDB", 40));
    T_CASE("radial: which way it was taken, when nobody says");
    OK(id, "jrad xdb 040");
    SAID(play_text(TE(sweatbox_navcmd_radial_out), 40, "XDB"));
    OK(id, "fh 220");
    play_run(s, 90.0);
    OK(id, "radial xdb 030");
    SAID(play_text(TE(sweatbox_navcmd_radial_in), 30, "XDB"));
    NO(id, "radial xdb", "");
    NO(id, "radial xdb 500", TE(sweatbox_navcmd_which_radial));
    sbx_sim_free(s);
}

static void test_offset_and_arc(void)
{
    sbx_sim *s = world(6);
    uint32_t id = play_add(s, "i l j -90 60 9000 B738");
    double crs;
    T_CASE("offset: beside its route, and back");
    OK(id, "dct xdb");
    play_run(s, 30.0);
    crs = sbx_bearing(place(s, "XDB"), play_at(s, id)->pos) + 180.0 + 3.0;
    OK(id, "offset 4 r");
    play_run(s, 200.0);
    NEAR(beside(s, id, "XDB", crs), 4.0, 0.4);
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_offset_right), 4.0)) != NULL);
    OK(id, "offset off");
    play_run(s, 240.0);
    NEAR(beside(s, id, "XDB", crs), 0.0, 0.3);
    OK(id, "offset left 5nm");
    OK(id, "offset 0");
    NO(id, "offset 5", "");
    NO(id, "offset r 50", TE(sweatbox_fms_offset));
    NO(id, "offset l r x", "");
    T_CASE("arc: around a navigation aid, until a radial");
    OK(id, "arc xdb 12 l until 360");
    play_run(s, 340.0);
    NEAR(nm_from(s, id, "XDB"), 12.0, 0.4);
    STATUS(id, play_text(TE(sweatbox_status_arc), 12.0, "XDB"));
    NO(id, "arc xdb 12", TE(sweatbox_navcmd_arc_side));
    NO(id, "arc xdb l", "");
    NO(id, "arc xdb 90 l", TE(sweatbox_fms_arc_miles));
    NO(id, "arc xdb 12 l until 400", TE(sweatbox_navcmd_which_radial));
    OK(id, "arc 14 dme xdb right radial 100");
    sbx_sim_free(s);
}

static void test_rejoin(void)
{
    sbx_sim *s = world(7);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX B738");
    T_CASE("rejoin: back to its flight plan");
    OK(id, "fh 180");
    play_run(s, 60.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    OK(id, "rejoin");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    OK(id, "fh 180");
    OK(id, "own db502");
    T_EQ_STR(play_at(s, id)->next, "DB502");
    OK(id, "ron");
    OK(id, "lnav");
    NO(id, "rejoin nowhere", "");
    T_CASE("return: back to the airport (more of it in test_sbx_return.c)");
    OK(id, "return 28l");
    OK(id, "rtb");
    NO(id, "return nowhere", "");
    sbx_sim_free(s);
    s = world(8);
    id = play_add(s, "i l j -90 60 9000 B738");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    OK(id, "fp b738 90 eidw kugan banor xxdb");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON); /* it was told nothing yet */
    T_EQ_STR(play_at(s, id)->next, "BANOR"); /* it comes from the east: KUGAN is 60 miles behind that */
    OK(id, "fh 270");
    OK(id, "rejoin");
    T_EQ_STR(play_at(s, id)->next, "BANOR");
    sbx_sim_free(s);
}

/* Procedures are those of the airport it leaves or goes to. */
static void test_no_airport(void)
{
    static const char TEXT[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"XXDB\",\"aircraft\":["
                               "{\"callsign\":\"EIN1\",\"type\":\"B738\",\"at\":{\"stand\":\"S1\"}}]}";
    const char *fp = sbx_cmd_find("fp", 2)->example;
    sbx_sim *s = world(46);
    uint32_t id = play_add(s, "i l j -90 60 9000 B738");
    sbx_fms f;
    sbx_air a;
    sbx_issues is;
    T_CASE("sid without a departure airport: what is missing, and how to give it");
    NO(id, "sid lumi1a", play_text(TE(sweatbox_navcmd_no_departure), fp));
    OK(id, "dct xdb");
    NO(id, "sid lumi1a", play_text(TE(sweatbox_navcmd_no_departure), fp));
    OK(id, "fp b738 90 xxdb xdb xxdb");
    OK(id, "sid lumi1a");
    T_CASE("star, app, procs without a destination: those of the session's airport");
    id = play_add(s, "v s p -10 10 3000 C172");
    OK(id, "star lumi2r");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.arr, "XXDB");
    OK(id, "rwy 28l");
    OK(id, "app 28l");
    OK(id, "procs star");
    T_CASE("on the ground there may be none");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr(TEXT), &a, &is, NULL), 0);
    T_EQ_INT(sbx_sim_add_scenario(s, &a, &is), 1);
    if (sbx_sim_find(s, "EIN1") != NULL) {
        id = sbx_sim_find(s, "EIN1")->id;
        NO(id, "star lumi2r", play_text(TE(sweatbox_navcmd_no_destination), fp));
        OK(id, "sid lumi1a"); /* it leaves from where it is */
    }
    sbx_air_free(&a);
    sbx_issues_free(&is);
    sbx_sim_free(s);
}

/* ---- the flight plan, all of it --------------------------------------------------------------------- */

/* On its way over fixes in a line to the south-west, to an airport that is not here. */
static const char LONG[] = "KUGAN CAV XDB BRV VELBO";

static uint32_t on_its_way(sbx_sim *s, const char *add)
{
    uint32_t id = play_add(s, add);
    char line[SBX_LINE_MAX + 1];
    snprintf(line, sizeof line, "fp b738 90 eidw %s xxdk", LONG);
    OK(id, line);
    return id;
}

static void test_on_course(void)
{
    static const char *const words[] = {"on course", "proceed on course", "resume own navigation", "resume nav", "resume flight plan",
                                        "oncourse", "onc", "rejoin", "Own Navigation"};
    sbx_sim *s = world(40);
    uint32_t id = on_its_way(s, "i l j KUGAN 9000 B738");
    char would[12];
    size_t i;
    T_CASE("the plan it was given is flown, and a heading only interrupts it");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    T_EQ_STR(play_at(s, id)->next, "CAV");
    for (i = 0; i < sizeof words / sizeof words[0]; i++) {
        OK(id, "fh 200");
        play_run(s, 5.0);
        T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
        T_EQ_INT(sbx_sim_off_route(s, id, would), 1);
        T_ASSERT(strstr(play_at(s, id)->status, play_text(TE(sweatbox_remark_own_navigation), would)) != NULL);
        OK(id, words[i]);
        T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
        T_EQ_STR(play_at(s, id)->next, would);
        T_EQ_INT(sbx_sim_off_route(s, id, would), 0);
    }
    T_CASE("a circuit interrupts it too");
    OK(id, "eld 28l");
    T_EQ_INT(sbx_sim_off_route(s, id, would), 1);
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_own_navigation), would)) != NULL ||
             strstr(play_at(s, id)->status, play_text(TE(sweatbox_remark_own_navigation), would)) != NULL);
    OK(id, "dct cav");
    PASSES(id, "CAV", 1500.0, 1.5);
    T_CASE("back onto it is ahead, never behind");
    OK(id, "fh 180");
    PASSES(id, "XDB", 1500.0, 60.0);
    play_run(s, 60.0);
    OK(id, "on course");
    T_ASSERT(strcmp(play_at(s, id)->next, "CAV") != 0 && strcmp(play_at(s, id)->next, "KUGAN") != 0);
    T_CASE("a hold interrupts it too");
    OK(id, "hhere l");
    play_run(s, 60.0);
    OK(id, "on course");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    PASSES(id, "VELBO", 3000.0, 1.5);
    sbx_sim_free(s);
}

static void test_direct_on_course(void)
{
    static const char *const words[] = {"dct lumix on course", "proceed dct lumix proceed on course", "proceed direct to LUMIX, then on course",
                                        "dct lumix onc", "direct lumix, resume own navigation", "dct lumix as filed", "dct lumix"};
    sbx_sim *s = world(41);
    uint32_t id = on_its_way(s, "i l j KUGAN 9000 B738");
    char joins[12] = "";
    size_t i;
    fms_answer a;
    T_CASE("dct to a fix that is not on the route: then along the rest of it");
    for (i = 0; i < sizeof words / sizeof words[0]; i++) {
        char line[SBX_LINE_MAX + 1];
        snprintf(line, sizeof line, "fp b738 90 eidw %s xxdk", LONG); /* LUMIX is in the one before, by now */
        OK(id, line);
        OK(id, "fh 200");
        OK(id, words[i]);
        T_EQ_STR(play_at(s, id)->next, "LUMIX");
        SAID(TE(sweatbox_navcmd_joins));
    }
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    {
        const char *f = "LUMIX";
        T_EQ_INT(fms_direct_to(s, sim_get(s, id), &f, 1, FDCT_ON, &a), 0);
        snprintf(joins, sizeof joins, "%s", a.joins);
    }
    T_ASSERT(joins[0] != '\0');
    PASSES(id, "LUMIX", 3000.0, 1.5);
    PASSES(id, joins, 3000.0, 1.5);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    T_CASE("dct to one on the route: from there as planned, and nothing to say");
    OK(id, "dct velbo on course");
    T_EQ_INT((int)play_lines, 0);
    T_EQ_STR(play_at(s, id)->next, "VELBO");
    sbx_sim_free(s);

    s = world(42);
    id = on_its_way(s, "i l j KUGAN 9000 B738");
    T_CASE("several fixes, one after the other, and then on");
    OK(id, "dct lumix then brv");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "LUMIX BRV VELBO XXDK"));
    OK(id, "dct lumix, banor and then xdb on course");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "LUMIX BANOR XDB BRV VELBO XXDK"));
    T_CASE("then: with the same words around it");
    OK(id, "dct tevka");
    OK(id, "then lumix, then proceed on course");
    OK(id, "then on course");
    OK(id, "rte");
    T_ASSERT(strncmp(play_said, play_text(TE(sweatbox_navcmd_route), "TEVKA LUMIX "), strlen(play_text(TE(sweatbox_navcmd_route), "TEVKA LUMIX "))) == 0);
    NO(id, "then lumix only", play_text(TE(sweatbox_navcmd_too_much), "only", "%s"));
    OK(id, "dct lumix, banor and then xdb on course");
    T_CASE("all or nothing");
    NO(id, "dct tevka nowhere", "");
    OK(id, "rte");
    SAID(play_text(TE(sweatbox_navcmd_route), "LUMIX BANOR XDB BRV VELBO XXDK"));
    T_CASE("dct to a fix from which everything is behind it");
    {
        uint32_t other = play_add(s, "i s j LUMI2R.LUMIX 14000 E190");
        OK(other, "dct banor");
        SAID(play_text(TE(sweatbox_navcmd_nothing_left), "BANOR"));
    }
    T_CASE("dct ... only: nothing after it");
    OK(id, "dct lumix only");
    SAID(play_text(TE(sweatbox_navcmd_only), "LUMIX"));
    PASSES(id, "LUMIX", 3000.0, 1.5);
    play_run(s, 60.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    T_CASE("places from which there is no way on along a route");
    NO(id, "dct @s1 on course", "");
    OK(id, "dct 53.4 -6.2 only"); /* but nothing after it is easy */
    NO(id, "dct only", "");
    NO(id, "dct lumix 280 only", play_text(TE(sweatbox_navcmd_too_much), "only", "%s"));
    sbx_sim_free(s);
}

static void test_as_filed(void)
{
    sbx_sim *s = world(43);
    uint32_t id = on_its_way(s, "i l j KUGAN 9000 B738");
    sbx_fms f;
    T_CASE("as filed: everything that was told is over");
    OK(id, "cm 5000");
    OK(id, "spd 210");
    OK(id, "rte lumix banor");
    OK(id, "fh 100");
    play_run(s, 60.0);
    OK(id, "cleared as filed");
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    play_run(s, 600.0);
    NEAR(play_at(s, id)->alt_ft, 9000.0, 60.0);
    OK(id, "rte");
    T_ASSERT(strstr(play_said, "LUMIX") == NULL && strstr(play_said, "VELBO") != NULL);
    T_CASE("as filed: on the ground, and without anything filed");
    id = play_add(s, "i l j @S1 B738 rte LUMI1A LUMIX");
    OK(id, "sid osti1g 10r");
    OK(id, "asfiled");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    id = play_add(s, "v s p -10 10 3000 C172");
    NO(id, "asfiled", TE(sweatbox_navcmd_nothing_filed));
    sbx_sim_free(s);
}

static void test_filed(void)
{
    static const char TEXT[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"XXDB\",\"aircraft\":["
                               "{\"callsign\":\"EIN1\",\"type\":\"B738\",\"at\":{\"radial\":330,\"distance\":40,\"altitude\":14000},"
                               "\"plan\":{\"rules\":\"IFR\",\"from\":\"EIDW\",\"to\":\"XXDB\",\"route\":\"LUMIX LUMI2R\"}}]}";
    sbx_sim *s = world(44);
    uint32_t id = on_its_way(s, "i l j KUGAN 9000 B738");
    sbx_air a;
    sbx_issues is;
    T_CASE("fp: an aircraft that follows its plan follows the new one");
    OK(id, "fp b738 90 eidw kugan lumix banor xxdk");
    T_ASSERT(strstr(play_answer, play_text(TE(sweatbox_navcmd_filed_flown), "LUMIX")) != NULL);
    T_EQ_STR(play_at(s, id)->next, "LUMIX");
    T_CASE("fp: what is farther along changes, and it goes on to the same fix");
    OK(id, "fp b738 90 eidw kugan lumix xdb velbo xxdk");
    T_EQ_STR(play_at(s, id)->next, "LUMIX");
    OK(id, "fp b738 90 eidw lumix velbo xxdk");
    T_EQ_STR(play_at(s, id)->next, "LUMIX");
    T_CASE("fp: something comes before that fix now");
    OK(id, "fp b738 90 eidw kugan tevka lumix velbo xxdk");
    T_ASSERT(strcmp(play_at(s, id)->next, "KUGAN") != 0);
    T_CASE("fp: it is past all that is left of its route: to the airport, not back");
    {
        uint32_t in = play_add(s, "i l j LUMIX 9000 B738");
        double nm;
        OK(in, "fp b738 90 xxdk lumix brv xxdb");
        passes(s, in, "LUMIX", 30);
        play_run(s, 60.0);
        OK(in, "fp b738 90 xxdk lumix xxdb");
        nm = nm_from(s, in, "XDB");
        play_run(s, 120.0);
        T_ASSERT(nm_from(s, in, "XDB") < nm - 5.0);
        T_ASSERT(nm_from(s, in, "LUMIX") > 10.0);
        T_EQ_INT(sbx_sim_delete(s, in), 0);
    }
    T_CASE("fp: one that flies as it was told goes on like that, and knows the new one");
    OK(id, "fh 200");
    OK(id, "fp b738 90 eidw banor xdb velbo xxdk");
    T_ASSERT(strstr(play_answer, TE(sweatbox_navcmd_filed_in_air)) != NULL);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_OFF);
    OK(id, "on course");
    OK(id, "rte");
    T_ASSERT(strstr(play_said, "VELBO") != NULL && strstr(play_said, "LUMIX") == NULL);
    T_CASE("fp: the route ends at a fix on the arrival's way: it joins there, and does not go to where the arrival begins");
    {
        sbx_fms f;
        size_t i, begins = 0, joins = 0;
        uint32_t in = play_add(s, "i l j LUMIX 16000 B738");
        OK(in, "fp b738 160 eidw kugan db502 lumi2r xxdb");
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_EQ_STR(f.star, "LUMI2R");
        for (i = 0; i < f.nleg; i++) {
            begins += strcmp(f.leg[i].name, "LUMIX") == 0 || strcmp(f.leg[i].name, "DB501") == 0;
            joins += strcmp(f.leg[i].name, "DB502") == 0;
        }
        T_EQ_INT((int)begins, 0);
        T_EQ_INT((int)joins, 1);
        OK(in, "expect ils 28l"); /* now the arrival has a runway, and goes on from there */
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_EQ_STR(f.star, "LUMI2R");
        for (i = begins = joins = 0; i < f.nleg; i++) {
            begins += strcmp(f.leg[i].name, "LUMIX") == 0 || strcmp(f.leg[i].name, "DB501") == 0;
            joins += strcmp(f.leg[i].name, "DB502") == 0 || strcmp(f.leg[i].name, "DB503") == 0 || strcmp(f.leg[i].name, "GERPA") == 0;
        }
        T_EQ_INT((int)begins, 0);
        T_EQ_INT((int)joins, 3);
        T_EQ_INT(sbx_sim_delete(s, in), 0);
    }
    T_CASE("fp: the approach that it expects stays, for the same airport and runway");
    {
        sbx_fms f;
        uint32_t in = play_add(s, "i l j LUMIX 16000 B738");
        OK(in, "star lumi2r.lumix 28l");
        OK(in, "expect ils 28l");
        OK(in, "fp b738 160 eidw lumix kugan lumi2r xxdb");
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_EQ_STR(f.app, "I28L");
        T_EQ_STR(f.rwy_arr, "28L");
        T_EQ_INT((int)play_at(s, in)->lnav, LNAV_ON);
        T_EQ_INT((int)play_at(s, in)->app_cleared, 0);
        OK(in, "app ils 28l");
        OK(in, "fp b738 160 eidw lumix lumi2r xxdb");
        T_EQ_INT((int)play_at(s, in)->app_cleared, 1);
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_EQ_STR(f.app, "I28L");
        T_CASE("another route than the one it has filed");
        T_EQ_INT(play_at(s, in)->rerouted, 0);
        OK(in, "dct lumix");
        OK(in, "rte");
        T_EQ_INT(play_at(s, in)->rerouted, 0);
        OK(in, "star tevka.lumi2r");
        T_EQ_INT(play_at(s, in)->rerouted, 1);
        OK(in, "asfiled");
        T_EQ_INT(play_at(s, in)->rerouted, 0);
        OK(in, "rte lumix banor xxdk");
        T_EQ_INT(play_at(s, in)->rerouted, 1);
        OK(in, "fp b738 160 eidw lumix lumi2r xxdb"); /* the same words again: that is what it flies now */
        T_EQ_INT(play_at(s, in)->rerouted, 0);
        T_CASE("fp: the approach that it expects stays, for the same airport and runway");
        OK(in, "app ils 28l");
        OK(in, "capp");
        OK(in, "fh 200");
        OK(in, "fp b738 160 eidw kugan lumix lumi2r xxdb");
        T_EQ_INT((int)play_at(s, in)->lnav, LNAV_OFF);
        T_EQ_INT((int)play_at(s, in)->want_hdg, 200);
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_EQ_STR(f.app, "I28L");
        OK(in, "on course");
        T_EQ_INT((int)play_at(s, in)->lnav, LNAV_ON);
        T_ASSERT(strcmp(play_at(s, in)->next, "LUMIX") == 0 || strcmp(play_at(s, in)->next, "KUGAN") == 0 || strncmp(play_at(s, in)->next, "DB", 2) == 0);
        OK(in, "fp b738 160 eidw lumix banor xxdk"); /* another airport */
        T_EQ_INT(sbx_sim_fms(s, in, &f), 1);
        T_ASSERT(strcmp(f.app, "I28L") != 0);
        OK(in, "del");
    }
    T_CASE("fp: a route that nobody can fly is filed all the same");
    OK(id, "fp b738 90 eidw nowhere xxdk");
    SAID(TE(sweatbox_navcmd_filed_but));
    T_CASE("fp on the ground");
    id = play_add(s, "i l j @S1 B738");
    OK(id, "fp b738 340 xxdb lumi1a lumix eidw");
    SAID(TE(sweatbox_navcmd_filed_ground));
    T_CASE("a scenario's aircraft follows the plan it has");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr(TEXT), &a, &is, NULL), 0);
    T_EQ_INT(sbx_sim_add_scenario(s, &a, &is), 1);
    T_EQ_INT((int)is.n, 0);
    T_ASSERT(sbx_sim_find(s, "EIN1") != NULL);
    if (sbx_sim_find(s, "EIN1") != NULL) {
        id = sbx_sim_find(s, "EIN1")->id;
        sbx_sim_set_paused(s, 0);
        T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
        PASSES(id, play_at(s, id)->next, 3000.0, 1.5);
    }
    sbx_air_free(&a);
    sbx_issues_free(&is);
    sbx_sim_free(s);
}

/* ---- procedures ------------------------------------------------------------------------------------- */

static void test_procedures(void)
{
    sbx_sim *s = world(9);
    uint32_t id = play_add(s, "i l j LUMIX 16000 B738");
    sbx_fms f;
    T_CASE("star: names with and without transition and runway, in any order");
    OK(id, "star lumi2r.lumix 28l");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.star, "LUMI2R");
    T_EQ_STR(f.star_trans, "LUMIX");
    T_EQ_STR(f.rwy_arr, "28L");
    OK(id, "star tevka.lumi2r");
    OK(id, "star tevka lumi2r");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.star_trans, "TEVKA");
    OK(id, "star the LUMI2R arrival runway 28L");
    NO(id, "star lumi2r x y", TE(sweatbox_navcmd_too_much));
    NO(id, "star", "");
    NO(id, "star nowhere", "");
    T_CASE("dvia: down with all its altitudes");
    OK(id, "star lumi2r.lumix 28l");
    OK(id, "dct db501");
    OK(id, "dvia");
    PASSES(id, "DB501", 600.0, 1.5);
    T_ASSERT(crossed.alt > 9900.0 && crossed.alt < 13100.0);
    STATUS(id, play_text(TE(sweatbox_status_descend_via), "LUMI2R", play_at(s, id)->next));
    PASSES(id, "DB502", 900.0, 1.5);
    T_ASSERT(crossed.alt > 6900.0);
    PASSES(id, "DB503", 900.0, 1.5);
    T_ASSERT(crossed.alt > 4900.0 && crossed.alt < 7100.0);
    OK(id, "dvia except maintain 5000");
    NO(id, "dvia 100 200", TE(sweatbox_navcmd_too_much));
    NO(id, "dvia high", TE(sweatbox_refused_altitude));
    T_CASE("rwy: another one, and its procedures fit themselves to it");
    OK(id, "rwy 28r");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.rwy_arr, "28R");
    NO(id, "rwy", "");
    NO(id, "rwy 05", "");
    NO(id, "rwy north", TE(sweatbox_refused_runway));
    T_CASE("procs, chart");
    OK(0, "procs");
    T_ASSERT(play_lines >= 15u);
    OK(0, "procedures star 28l");
    T_EQ_INT((int)play_lines, 3);
    OK(0, "procs app 34");
    T_EQ_INT((int)play_lines, 2);
    NO(0, "procs 05", TE(sweatbox_refused_runway));
    NO(0, "procs star what", TE(sweatbox_navcmd_too_much));
    OK(0, "chart lumi2r");
    OK(0, "chart ils 28l");
    T_ASSERT(play_lines > 8u);
    NO(0, "chart", "");
    NO(0, "chart nowhere", "");
    /* the data can be private, and what comes later is for everybody */
    NO(id, "in 5 procs", play_text(TE(sweatbox_refused_cannot_wait), "procs"));
    NO(id, "at 5nm chart ils28l", play_text(TE(sweatbox_refused_cannot_wait), "chart"));
    NO(id, "in 5 at 5nm procedures", play_text(TE(sweatbox_refused_cannot_wait), "procs"));
    sbx_sim_free(s);
}

static uint32_t departs(sbx_sim *s, const char *add, const char *cto)
{
    uint32_t id = play_add(s, add);
    int i;
    OK(id, "taxi 28L hs 28L");
    for (i = 0; i < 8 && strcmp(play_at(s, id)->hold_short, "28L") != 0; i++) {
        if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
            OK(id, "cross 16");
        play_run(s, 100.0);
    }
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    OK(id, cto);
    return id;
}

static void test_departures(void)
{
    sbx_sim *s = world(10);
    uint32_t id;
    sbx_fms f;
    T_CASE("cto: along the departure it has filed");
    id = departs(s, "i l j @S1 B738 rte LUMI1A LUMIX", "cto");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    T_EQ_STR(f.rwy_dep, "28L");
    PASSES(id, "DB401", 600.0, 1.5);
    T_ASSERT(play_at(s, id)->lnav == LNAV_ON);
    STATUS(id, play_text(TE(sweatbox_status_climb_via), "LUMI1A", play_at(s, id)->next));
    PASSES(id, "DB402", 600.0, 1.5);
    T_ASSERT(crossed.alt < 5100.0); /* 5000 or below, published */
    T_CASE("cvia: the top of the climb");
    OK(id, "cvia fl100");
    play_run(s, 400.0);
    NEAR(play_at(s, id)->alt_ft, 10000.0, 60.0);
    sbx_sim_delete_all(s);
    T_CASE("fp: in the air: the departure stays the one from the runway that it left");
    id = departs(s, "i l j @S1 B738 rte LUMI1A LUMIX", "cto");
    play_run(s, 60.0);
    T_EQ_INT(play_at(s, id)->on_ground, 0);
    OK(id, "fp b738 240 xxdb lumi1a lumix kugan xxdk");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    T_EQ_STR(f.rwy_dep, "28L");
    T_EQ_INT(sbx_sim_delete(s, id), 0);
    T_CASE("cto: the one of the family that is for the runway, or none, and that is said");
    id = departs(s, "i l j @S1 B738 rte KUGA1D KUGAN", "cto");
    SAID(play_text(TE(sweatbox_navcmd_sid_none), "KUGA1D", "28L"));
    play_run(s, 150.0);
    NEAR(mag(play_at(s, id)->track), 278.0, 2.0);
    sbx_sim_delete_all(s);
    T_CASE("cto with a heading, cto rh: that, and not the departure");
    id = departs(s, "i l j @S1 B738 rte LUMI1A LUMIX", "cto 200");
    play_run(s, 200.0);
    NEAR(mag(play_at(s, id)->track), 200.0, 2.0);
    OK(id, "rejoin");
    play_run(s, 5.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    sbx_sim_delete_all(s);
    id = departs(s, "i l j @S1 B738 rte LUMI1A LUMIX", "cto rh");
    T_EQ_INT((int)play_lines, 0);
    play_run(s, 200.0);
    NEAR(mag(play_at(s, id)->track), 278.0, 2.0);
    sbx_sim_delete_all(s);
    T_CASE("sid, cvia on the ground");
    id = play_add(s, "i l j @S1 B738 rte LUMI1A LUMIX");
    OK(id, "sid osti1g 10r");
    OK(id, "sid lumi1a.tevka");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid_trans, "TEVKA");
    OK(id, "cvia 7000");
    OK(id, "clr sid lumi1a.lumix cvia 8000 sq 4321"); /* test_sbx_clearance.c has more of it */
    OK(id, "clearance cm a050");
    NO(id, "clr sid nowhere", "");
    NO(id, "dvia", TE(sweatbox_refused_not_airborne));
    NO(id, "sid", "");
    NO(id, "sid nowhere", "");
    OK(id, "clr off");
    OK(id, "fp b738 340 xxdb dct kugan eidw");
    NO(id, "cvia", TE(sweatbox_navcmd_no_sid));
    NO(id, "rejoin", TE(sweatbox_refused_not_airborne));
    T_CASE("departures have one of the airport's in their route");
    OK(0, "departures 3");
    id = sbx_sim_at(s, sbx_sim_count(s) - 1u)->id;
    T_ASSERT(play_at(s, id)->rules != 'I' || (sbx_sim_fms(s, id, &f) == 1 && f.sid[0] != '\0'));
    sbx_sim_free(s);
}

/* ---- approaches ---------------------------------------------------------------------------------------- */

static void test_approach_names(void)
{
    static const struct {
        const char *say, *is; /* "" refused */
    } T[] = {{"ils28l", "I28L"},      {"ILS28L", "I28L"},     {"I28L", "I28L"},       {"ils 28l", "I28L"},   {"28l ils", "I28L"},
             {"the ils runway 28l approach", "I28L"},         {"rnav z 28l", "R28LZ"}, {"rnav 28l z", "R28LZ"}, {"r28lz", "R28LZ"},
             {"rnavz28l", "R28LZ"},   {"rnp 16", "H16"},      {"ndb 28l", "N28L"},    {"loc 34", "L34"},     {"vor 34", "D34"},
             {"28l", "I28L"},         {"16", "I16"},          {"10r", "I10R"},        {"28r ils", "I28R"},   {"ils 34", ""},
             {"rnav y 28l", ""},      {"xyz", ""},            {"ils", ""}};
    sbx_sim *s = world(11);
    uint32_t id = play_add(s, "i l j LUMIX 7000 B738");
    char line[80];
    size_t i;
    T_CASE("app: the names people say");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        snprintf(line, sizeof line, "app %s", T[i].say);
        if (T[i].is[0] == '\0') {
            NO(id, line, "");
            continue;
        }
        OK(id, line);
        t_checks++;
        if (strcmp(play_at(s, id)->approach, T[i].is) != 0)
            t_fail(__FILE__, __LINE__, "%s: %s, want %s", line, play_at(s, id)->approach, T[i].is);
        T_EQ_INT(play_at(s, id)->app_cleared, 1);
    }
    T_CASE("app: what was taken is said");
    OK(id, "app 28l");
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_navcmd_app_from), "ILS 28L", "%s")));
    OK(id, "app ils 28l from gerpa");
    T_EQ_INT((int)play_lines, 0);
    T_EQ_STR(play_at(s, id)->next, "GERPA");
    OK(id, "app 28l nolda");
    T_EQ_STR(play_at(s, id)->next, "NOLDA");
    NO(id, "app ils 28l from nowhere", TE(sweatbox_fms_no_transition));
    NO(id, "app nowhere", "");
    sbx_sim_free(s);
}

static void test_approach_flown(void)
{
    sbx_sim *s = world(12);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX 28L B738 via");
    T_CASE("expect: the way, but not down; app: cleared, and it lands");
    OK(id, "expect ils 28l");
    T_EQ_INT(play_at(s, id)->app_cleared, 0);
    OK(id, "eapp 28l");
    NO(id, "expect", "");
    NO(id, "expect ils 05", "");
    PASSES(id, "DB503", 2400.0, 1.5);
    OK(id, "app");
    T_EQ_INT(play_at(s, id)->app_cleared, 1);
    play_run(s, 20.0);
    T_ASSERT(play_like(play_at(s, id)->status, play_text(TE(sweatbox_status_approach_miles), "ILS 28L", 0)) ||
             strstr(play_at(s, id)->status, "ILS 28L") != NULL);
    UNTIL(id, SBX_ST_FINAL, 1200.0);
    UNTIL(id, SBX_ST_LANDING, 600.0);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    sbx_sim_delete_all(s);
    T_CASE("app ... vectors: from its heading onto the final");
    id = play_add(s, "i l j -80 14 3000 B738");
    OK(id, "fh 240");
    OK(id, "app ils 28l vectors");
    STATUS(id, play_text(TE(sweatbox_status_with), play_text(TE(sweatbox_status_heading), 240),
                         play_text(TE(sweatbox_remark_cleared_approach), "ILS 28L")));
    UNTIL(id, SBX_ST_FINAL, 600.0);
    sbx_sim_delete_all(s);
    T_CASE("ptac: heading, altitude and clearance in one");
    id = play_add(s, "i l j -80 16 5000 B738");
    OK(id, "ptac 240 3000 ils 28l");
    NEAR(play_at(s, id)->want_alt, 3000.0, 1.0);
    T_EQ_INT(play_at(s, id)->app_cleared, 1);
    NO(id, "ptac 240 3000 ils 05", "");
    NO(id, "ptac 240 3000", "");
    NO(id, "ptac 999 3000 28l", "");
    NEAR(play_at(s, id)->want_alt, 3000.0, 1.0);
    UNTIL(id, SBX_ST_FINAL, 600.0);
    sbx_sim_delete_all(s);
    T_CASE("loc: the final, but not down; capp: no longer cleared");
    id = play_add(s, "i l j -80 14 3000 B738");
    OK(id, "fh 240");
    OK(id, "loc 28l");
    play_run(s, 240.0);
    NEAR(play_at(s, id)->alt_ft, 3000.0, 60.0);
    NEAR(mag(play_at(s, id)->track), 278.0, 3.0);
    OK(id, "jloc 28l");
    NO(id, "loc 05", "");
    OK(id, "app ils 28l vectors");
    OK(id, "capp");
    NO(id, "capp", TE(sweatbox_fms_not_cleared));
    T_EQ_INT(play_at(s, id)->app_cleared, 0);
    NO(id, "capp 28l", play_text(TE(sweatbox_navcmd_capp_name), "28l"));
    T_CASE("missed: around, along the published way");
    OK(id, "app 28l");
    play_run(s, 5.0);
    OK(id, "missed");
    play_run(s, 5.0);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_missed_to)));
    NO(id, "missed", TE(sweatbox_fms_no_missed));
    NO(id, "missed now", "");
    sbx_sim_free(s);
}

/* The fixes of the missed approach are nobody's before it goes around: I28R's leads to a hold over DB503 at 4000 ft. */
static void test_missed_is_not_ahead(void)
{
    static const char *const no[] = {"skipfix db503", "cfix db503 7000", "xalt db503", "xspd db503"};
    sbx_sim *s = world(14);
    uint32_t id = play_add(s, "i l j -80 14 6000 B738");
    const ac *c;
    size_t i;
    T_CASE("app ... vectors, dct to a fix of its missed approach: there, no lower, and then on along the approach");
    OK(id, "fh 240");
    OK(id, "app i28r vectors");
    OK(id, "dct db503");
    c = sim_get(s, id);
    T_ASSERT(c->plan->v[c->fms.leg].sec != FSEC_MISSED);
    T_ASSERT(c->plan->v[c->fms.leg].d.alt == SBX_ALT_NONE && c->plan->v[c->fms.leg].d.spd == SBX_SPD_NONE);
    T_EQ_STR(play_at(s, id)->next, "DB503");
    NEAR(play_at(s, id)->want_alt, 6000.0, 1.0);
    PASSES(id, "DB503", 900.0, 1.5);
    NEAR(crossed.alt, 6000.0, 60.0);
    T_ASSERT(!play_was_heard(TE(sweatbox_fmsreport_missed)));
    sbx_sim_delete_all(s);
    T_CASE("nor for the other commands");
    id = play_add(s, "i l j LUMI2R.LUMIX 28R B738");
    OK(id, "expect i28r gerpa");
    OK(id, "dct gerpa");
    c = sim_get(s, id);
    T_EQ_INT(fms_find(c, "DB503") >= c->fms.leg, 0);
    for (i = 0; i < sizeof no / sizeof no[0]; i++)
        NO(id, no[i], TE(sweatbox_fms_not_in_plan));
    OK(id, "dct db503 only");
    c = sim_get(s, id);
    T_ASSERT(c->plan->v[c->fms.leg].d.alt == SBX_ALT_NONE && c->plan->v[c->fms.leg].d.spd == SBX_SPD_NONE);
    T_CASE("going around, they are");
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j 28R 9 B738");
    OK(id, "app i28r");
    play_run(s, 5.0);
    OK(id, "missed");
    play_run(s, 5.0);
    c = sim_get(s, id);
    T_ASSERT(fms_find(c, "DB503") >= c->fms.leg);
    OK(id, "dct db503");
    c = sim_get(s, id);
    T_EQ_INT((int)c->plan->v[c->fms.leg].sec, (int)FSEC_MISSED);
    sbx_sim_free(s);
}

static void test_around(void)
{
    sbx_sim *s = world(13);
    uint32_t id = play_add(s, "i l j 28L 6 B738");
    T_CASE("ga HEADING ALTITUDE");
    play_run(s, 5.0);
    NO(id, "ga 180 3000 now", TE(sweatbox_navcmd_too_much));
    NO(id, "ga 180 100 ft", "");
    OK(id, "ga 180 3000");
    play_run(s, 100.0);
    NEAR(mag(play_at(s, id)->track), 180.0, 2.0);
    NEAR(play_at(s, id)->alt_ft, 3000.0, 60.0);
    sbx_sim_delete_all(s);
    T_CASE("ga rh ALTITUDE");
    id = play_add(s, "i l j 28L 6 B738");
    play_run(s, 5.0);
    OK(id, "ga rh 4000");
    play_run(s, 150.0);
    NEAR(mag(play_at(s, id)->track), 278.0, 2.0);
    NEAR(play_at(s, id)->alt_ft, 4000.0, 60.0);
    NO(id, "ga 180 3000", TE(sweatbox_refused_not_on_final));
    sbx_sim_free(s);
}

static void test_visual(void)
{
    sbx_sim *s = world(14);
    uint32_t front = play_add(s, "i l j 28L 9 B738"), id = play_add(s, "i l j -60 11 3000 B738");
    char line[64];
    double nm = 1e9;
    int i;
    T_CASE("visual ... behind: waits for room, then turns to the final");
    snprintf(line, sizeof line, "visual 28l behind %s", play_at(s, front)->callsign);
    OK(id, line);
    SAID(play_text(TE(sweatbox_navcmd_behind), play_at(s, front)->callsign));
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 1);
    for (i = 0; i < 5 * 900 && play_at(s, id)->st != SBX_ST_LANDING; i++) {
        if (play_at(s, front)->st == SBX_ST_FINAL && play_at(s, id)->st == SBX_ST_FINAL)
            nm = fmin(nm, sbx_dist_nm(play_at(s, id)->pos, play_at(s, front)->pos));
        play_step(s);
    }
    T_EQ_INT((int)play_at(s, id)->st, SBX_ST_LANDING);
    T_ASSERT(nm > 2.0);
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j -60 11 3000 B738");
    NO(id, "visual 28l behind nobody", play_text(TE(sweatbox_navcmd_no_leader), "NOBODY"));
    NO(id, "visual 05", "");
    NO(id, "visual", "");
    OK(id, "cva 28r");
    T_CASE("circle, sidestep: to another runway");
    NO(id, "circle 16", TE(sweatbox_fms_none_expected));
    OK(id, "app ils 28l");
    OK(id, "sidestep 28r");
    NO(id, "sidestep 16", play_text(TE(sweatbox_fms_not_beside), "16", "28L", "16"));
    NO(id, "sidestep", "");
    OK(id, "circle to 16");
    NO(id, "circle", "");
    OK(id, "app ils 28l circle 34");
    OK(id, "app ils 28l straight");
    sbx_sim_free(s);
}

/* ---- holds ----------------------------------------------------------------------------------------------- */

/* The legs of its plan that it has not flown, a hold with "*" behind it, as others are shown them. */
static const char *to_come(const sbx_sim *s, uint32_t id)
{
    static char z[200];
    static sbx_fms f;
    size_t i, n = 0;
    z[0] = '\0';
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    for (i = 0; i < f.nleg; i++)
        if (!(f.leg[i].flags & SBX_FL_DONE) && n + 20u < sizeof z)
            n += (size_t)snprintf(z + n, sizeof z - n, "%s%s%s", n > 0 ? " " : "", f.leg[i].name, f.leg[i].flags & SBX_FL_HOLD ? "*" : "");
    return z;
}

/* On its way to KUGAN, which is far, and then on. */
static uint32_t bound(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j LUMIX 9000 B738");
    OK(id, "dct kugan");
    OK(id, "then xdb");
    OK(id, "then banor");
    OK(id, "then velbo");
    play_run(s, 20.0);
    return id;
}

static void comes_to_hold(sbx_sim *s, uint32_t id)
{
    PLAY_WHILE(play_at(s, id)->lnav != LNAV_HOLD, 2400.0)
        play_step(s);
    play_run(s, 60.0);
}

/* It flies to that fix without having been in a hold. */
static void flies_on_to(sbx_sim *s, uint32_t id, const char *fix, double secs)
{
    int held = 0;
    PLAY_WHILE(strcmp(play_at(s, id)->next, fix) != 0 && !held, secs) {
        play_step(s);
        held = play_at(s, id)->lnav == LNAV_HOLD;
    }
    T_EQ_INT(held, 0);
}

/* A hold goes again, whatever takes it out, and nothing of it stays behind. */
static void test_no_hold(void)
{
    sbx_sim *s = world(15);
    uint32_t id;
    T_CASE("skipfix: a hold at the next fix goes with it");
    id = bound(s);
    OK(id, "hfix kugan");
    T_EQ_STR(to_come(s, id), "KUGAN KUGAN* XDB BANOR VELBO");
    OK(id, "skipfix kugan");
    T_EQ_STR(to_come(s, id), "XDB BANOR VELBO");
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_then_hold), "KUGAN")) == NULL);
    STATUS(id, play_text(TE(sweatbox_status_direct_to), "XDB"));
    flies_on_to(s, id, "BANOR", 2400.0);
    sbx_sim_free(s);

    T_CASE("skipfix: one farther on, and the one it is in");
    s = world(15);
    id = bound(s);
    OK(id, "hfix xdb");
    OK(id, "skipfix xdb");
    T_EQ_STR(to_come(s, id), "KUGAN BANOR VELBO");
    OK(id, "hfix velbo"); /* the last fix has to stay: with its hold */
    NO(id, "skipfix velbo", play_text(TE(sweatbox_fms_cannot_skip), "VELBO"));
    OK(id, "hfix kugan");
    comes_to_hold(s, id);
    OK(id, "skipfix kugan");
    T_EQ_STR(to_come(s, id), "BANOR VELBO VELBO*");
    play_run(s, 1.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    sbx_sim_free(s);

    T_CASE("xhold: the fix stays, and one hold of several goes");
    s = world(15);
    id = bound(s);
    OK(id, "hfix kugan");
    OK(id, "hfix banor");
    NO(id, "xhold xdb", play_text(TE(sweatbox_fms_no_hold_at), "XDB"));
    NO(id, "xhold banor now", "");
    OK(id, "xhold banor");
    T_EQ_STR(to_come(s, id), "KUGAN KUGAN* XDB BANOR VELBO");
    OK(id, "xhold");
    T_EQ_STR(to_come(s, id), "KUGAN XDB BANOR VELBO");
    NO(id, "xhold", TE(sweatbox_fms_no_hold));
    flies_on_to(s, id, "XDB", 1500.0);
    sbx_sim_free(s);

    T_CASE("hfix: a second one at a fix takes the place of the first");
    s = world(15);
    id = bound(s);
    OK(id, "hfix kugan 280 l");
    OK(id, "hfix kugan 100 r");
    T_EQ_STR(to_come(s, id), "KUGAN KUGAN* XDB BANOR VELBO");
    comes_to_hold(s, id);
    STATUS(id, play_text(TE(sweatbox_status_holding_right), "KUGAN", 100));

    T_CASE("hfix: told anew while it holds, it flies to the fix first, and can be let go on the way");
    PLAY_WHILE(nm_from(s, id, "KUGAN") < 3.0, 600.0)
        play_step(s);
    OK(id, "hfix kugan 280 l");
    STATUS(id, play_text(TE(sweatbox_status_direct_to), "KUGAN"));
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_then_hold), "KUGAN")) != NULL);
    play_run(s, 2.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_ON);
    OK(id, "xhold");
    T_EQ_STR(to_come(s, id), "KUGAN XDB BANOR VELBO");
    flies_on_to(s, id, "XDB", 400.0);
    sbx_sim_free(s);

    T_CASE("dct: to the fix that it holds at, out of the hold");
    s = world(15);
    id = bound(s);
    OK(id, "hfix kugan");
    comes_to_hold(s, id);
    PLAY_WHILE(nm_from(s, id, "KUGAN") < 3.0, 600.0)
        play_step(s);
    OK(id, "dct kugan");
    T_EQ_STR(to_come(s, id), "KUGAN XDB BANOR VELBO");
    STATUS(id, play_text(TE(sweatbox_status_direct_to), "KUGAN"));
    flies_on_to(s, id, "XDB", 400.0);

    T_CASE("efc: was of a hold that it left; the next one lasts");
    OK(id, "hfix xdb");
    OK(id, "efc 1");
    OK(id, "skipfix xdb");
    play_run(s, 90.0);
    OK(id, "hfix banor");
    comes_to_hold(s, id);
    play_run(s, 600.0);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_HOLD);
    sbx_sim_free(s);
}

static void test_holds(void)
{
    sbx_sim *s = world(15);
    uint32_t id = play_add(s, "i l j -200 40 8000 B738");
    double far = 0.0;
    int i;
    T_CASE("hfix: as published; efc and xhold leave it");
    OK(id, "hfix kugan");
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_then_hold), "KUGAN")) != NULL); /* it says so until it is there */
    for (i = 0; i < 5 * 2400 && play_at(s, id)->lnav != LNAV_HOLD; i++)
        play_step(s);
    T_EQ_INT((int)play_at(s, id)->lnav, LNAV_HOLD);
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_then_hold), "KUGAN")) == NULL);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_holding_left)) ||
             play_like(play_at(s, id)->status, TE(sweatbox_status_holding_right)));
    for (i = 0; i < 5 * 600; i++) {
        far = fmax(far, nm_from(s, id, "KUGAN"));
        play_step(s);
    }
    T_ASSERT(far > 2.0 && far < 15.0);
    OK(id, "efc 2");
    OK(id, "efc off");
    NO(id, "efc", "");
    NO(id, "efc soon", TE(sweatbox_navcmd_time));
    NO(id, "efc 1435z", TE(sweatbox_navcmd_time_unknown));
    sbx_sim_set_utc(s, 14 * 3600);
    OK(id, "efc 1435z");
    OK(id, "efc 14:35");
    NO(id, "efc 1330z", play_text(TE(sweatbox_navcmd_time_past), "1330"));
    OK(id, "xhold");
    T_ASSERT(strstr(play_at(s, id)->status, TE(sweatbox_remark_leaving_hold)) != NULL);
    for (i = 0; i < 5 * 600 && play_at(s, id)->lnav == LNAV_HOLD; i++)
        play_step(s);
    T_ASSERT(play_at(s, id)->lnav != LNAV_HOLD);
    NO(id, "xhold", "");
    T_CASE("hfix: with everything said, in any order");
    OK(id, "hfix xdb 280 l 5nm");
    OK(id, "hold xdb inbound 280 left turns 2 min legs");
    OK(id, "hfix north of xdb right");
    OK(id, "hfix xdb radial 100 r 1.5 min");
    NO(id, "hfix xdb 280 l 80nm", TE(sweatbox_navcmd_hold_leg));
    NO(id, "hfix xdb published sideways", TE(sweatbox_navcmd_too_much));
    NO(id, "hfix lumix published", play_text(TE(sweatbox_navcmd_no_published), "LUMIX", "LUMIX"));
    NO(id, "hfix", "");
    NO(id, "hold", TE(sweatbox_navcmd_hold_how));
    OK(id, "hfix xdb 280 l 5nm");
    for (i = 0; i < 5 * 2000 && play_at(s, id)->lnav != LNAV_HOLD; i++)
        play_step(s);
    STATUS(id, play_text(TE(sweatbox_status_holding_left), "XDB", 280));
    T_CASE("hhere");
    OK(id, "hpp r");
    OK(id, "hhere l 2 min");
    play_run(s, 5.0);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_holding_here_left)));
    NO(id, "hhere sideways", TE(sweatbox_navcmd_too_much));
    sbx_sim_free(s);
}

/* ---- altitudes and speeds --------------------------------------------------------------------------------- */

static void test_altitudes(void)
{
    sbx_sim *s = world(16);
    uint32_t id = play_add(s, "i l j -90 70 12000 B738");
    double alt;
    T_CASE("cm: feet and flight levels");
    OK(id, "cm fl110");
    NEAR(play_at(s, id)->want_alt, 11000.0, 0.1);
    OK(id, "cm fl 100");
    NEAR(play_at(s, id)->want_alt, 10000.0, 0.1);
    OK(id, "cm 9,000 ft");
    NEAR(play_at(s, id)->want_alt, 9000.0, 0.1);
    OK(id, "cm 120");
    SAID(play_text(TE(sweatbox_navcmd_taken_level), 120));
    NEAR(play_at(s, id)->want_alt, 12000.0, 0.1);
    NO(id, "cm 9000 by", TE(sweatbox_navcmd_cm_how));
    NO(id, "cm 9000 sometime", TE(sweatbox_navcmd_cm_how));
    NO(id, "cm 9000 by nowhere", "");
    T_CASE("cfix: crosses it at the altitude and speed");
    OK(id, "dct xdb");
    OK(id, "cfix xdb at 6000 230");
    PASSES(id, "XDB", 1500.0, 1.0);
    NEAR(crossed.alt, 6000.0, 150.0);
    NEAR(crossed.kt, 230.0, 12.0);
    T_CASE("cfix: miles before it, above, below, at a time");
    OK(id, "fh 270");
    play_run(s, 500.0);
    OK(id, "dct xdb");
    OK(id, "cfix 10nm before xdb 4000");
    OK(id, "cross xdb at or above 3000");
    OK(id, "cfix xdb 5000 or below");
    OK(id, "cfix xdb 5000+");
    OK(id, "cfix xdb 240kt");
    OK(id, "xspd xdb");
    OK(id, "xalt xdb");
    OK(id, "xspd all");
    OK(id, "xalt");
    NO(id, "xalt nowhere", "");
    NO(id, "xspd nowhere", "");
    NO(id, "cfix xdb", "");
    NO(id, "cfix nowhere 5000", "");
    NO(id, "cfix xdb 100ft", TE(sweatbox_refused_below_field));
    NO(id, "cfix xdb 1min", TE(sweatbox_navcmd_time_early));
    NO(id, "cfix xdb 300min", TE(sweatbox_navcmd_time_late));
    T_CASE("cfix: there at that time");
    play_run(s, 90.0); /* once around */
    {
        char line[40];
        uint32_t from, due = (uint32_t)(nm_from(s, id, "XDB") / 220.0 * 60.0 + 0.5) * 60u;
        sbx_sim_state st;
        snprintf(line, sizeof line, "cfix xdb %umin", (unsigned)(due / 60u));
        sbx_sim_get_state(s, &st);
        from = st.elapsed_ms;
        OK(id, line);
        PASSES(id, "XDB", 2400.0, 1.0);
        sbx_sim_get_state(s, &st);
        NEAR((st.elapsed_ms - from) / 1000.0, due, 0.1 * due);
    }
    T_CASE("level, block, pd, exp, rate");
    OK(id, "cm 9000");
    play_run(s, 30.0);
    alt = play_at(s, id)->alt_ft;
    OK(id, "level");
    NO(id, "level 5000", play_text(TE(sweatbox_navcmd_level_altitude), "5000"));
    play_run(s, 40.0);
    NEAR(play_at(s, id)->alt_ft, alt, 400.0);
    NEAR(play_at(s, id)->vs_fpm, 0.0, 20.0);
    OK(id, "block fl200 fl180");
    NEAR(play_at(s, id)->want_alt, 18000.0, 0.1);
    NO(id, "block 5000", "");
    NO(id, "block 5000 high", TE(sweatbox_refused_altitude));
    OK(id, "expedite");
    play_run(s, 30.0);
    alt = play_at(s, id)->vs_fpm;
    OK(id, "rate 1000");
    play_run(s, 30.0);
    NEAR(play_at(s, id)->vs_fpm, 1000.0, 60.0);
    T_ASSERT(alt > 1300.0);
    OK(id, "rate normal");
    OK(id, "rate fast");
    NO(id, "rate 20", TE(sweatbox_navcmd_rate));
    NO(id, "rate", "");
    OK(id, "exp fl150");
    NO(id, "exp high", TE(sweatbox_refused_altitude));
    OK(id, "cm 5000 now");
    OK(id, "pd 4000");
    NO(id, "pd", "");
    NO(id, "pd high", TE(sweatbox_refused_altitude));
    OK(id, "cm 6000 in 5 min");
    play_run(s, 300.0);
    NEAR(play_at(s, id)->alt_ft, 6000.0, 300.0);
    sbx_sim_free(s);
}

static void test_speeds(void)
{
    sbx_sim *s = world(17);
    uint32_t id = play_add(s, "i l j -90 70 12000 B738"), prop = play_add(s, "v s p -100 20 4000 C172");
    T_CASE("spd: exact, at least, at most, and until where");
    OK(id, "spd 250kt");
    OK(id, "spd 250+");
    OK(id, "spd 210 or less");
    T_ASSERT(strstr(play_at(s, id)->todo, TE(sweatbox_remark_or_slower)) != NULL);
    OK(id, "spd +230");
    T_ASSERT(strstr(play_at(s, id)->todo, TE(sweatbox_remark_or_faster)) != NULL);
    OK(id, "dct xdb");
    OK(id, "spd 200 until xdb");
    NO(id, "spd 200 until nowhere", "");
    NO(id, "spd 200 until", TE(sweatbox_navcmd_speed_until));
    NO(id, "spd 200 whenever", TE(sweatbox_navcmd_too_much));
    play_run(s, 200.0);
    NEAR(play_at(s, id)->ias_kt, 200.0, 5.0);
    OK(id, "spd normal");
    T_ASSERT(play_at(s, id)->want_kt < 0.0);
    play_run(s, 60.0);
    T_ASSERT(play_at(s, id)->ias_kt > 210.0);
    T_CASE("mach, slowest, fastest, final approach speed, normal speed");
    OK(id, "cm fl300");
    OK(id, "mach .72");
    T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_mach), 0.72)) != NULL);
    OK(id, "mach 74");
    OK(id, "spd m.70");
    OK(id, "mach off");
    NO(id, "mach 3", TE(sweatbox_fms_mach_range));
    NO(id, "mach", "");
    NO(prop, "mach .5", "");
    OK(id, "slowest");
    OK(id, "smin");
    play_run(s, 60.0);
    T_ASSERT(strstr(play_at(s, id)->todo, TE(sweatbox_remark_slowest)) != NULL);
    OK(id, "fastest");
    OK(id, "smax");
    OK(id, "fas");
    OK(id, "rfas");
    OK(id, "rns");
    OK(id, "norm");
    T_ASSERT(strstr(play_at(s, id)->todo, TE(sweatbox_remark_final_speed)) == NULL);
    T_CASE("tld, trd: by so many degrees");
    OK(id, "fh 100");
    play_run(s, 120.0);
    OK(id, "tld 30");
    play_run(s, 60.0);
    NEAR(mag(play_at(s, id)->hdg), 70.0, 1.0);
    OK(id, "trd 20 degrees");
    play_run(s, 60.0);
    NEAR(mag(play_at(s, id)->hdg), 90.0, 1.0);
    NO(id, "tld", "");
    NO(id, "trd 400", TE(sweatbox_navcmd_degrees));
    sbx_sim_free(s);
}

/* ---- what is where, and later ------------------------------------------------------------------------------ */

static void test_where(void)
{
    sbx_sim *s = world(18);
    uint32_t id = play_add(s, "i l j LUMIX 9000 B738");
    T_CASE("fix, where");
    OK(0, "fix kugan");
    T_EQ_INT((int)play_lines, 2);
    OK(id, "fix xdb");
    SAID(play_text(TE(sweatbox_navcmd_from_aircraft), play_at(s, id)->callsign, sbx_norm360(sbx_bearing(play_at(s, id)->pos, place(s, "XDB")) + 3.0),
                   nm_from(s, id, "XDB")));
    OK(0, "fix 28l");
    OK(0, "fix XDB090010");
    NO(0, "fix nowhere", play_text(TE(sweatbox_fms_no_fix), "NOWHERE"));
    NO(0, "fix", "");
    OK(id, "where");
    sbx_sim_free(s);
}

/* Who does not have the session's navigation data asks for what is in it. */
static void test_shut(void)
{
    sbx_sim *s = world(20);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX B738"), other = play_add(s, "i l j -90 15 9000 B738");
    const char *shut = TE(sweatbox_navcmd_private);
    T_CASE("fix, where, procs, chart: for others than the owner of private data");
    sbx_sim_nav_private(s, 1, 1);
    OK(0, "fix db502");       /* in the plan of an aircraft */
    OK(id, "fix lumix");
    OK(other, "fix db502");
    OK(0, "fix xxdb");        /* the airport of the session, and its runways */
    OK(0, "fix 28l");
    NO(0, "fix kugan", shut);
    NO(id, "fix db116", shut);
    NO(id, "fix brv", shut);
    NO(id, "fix XDB090010", shut);
    NO(id, "fix xdb/090/10", shut);
    NO(id, "fix db502/090/10", shut);
    NO(0, "fix nowhere", shut); /* and that there is no such thing is not told either */
    NO(0, "procs", shut);
    NO(0, "chart lumi2r", shut);
    play_heard[0] = '\0';
    OK(0, "in 5 fix kugan");   /* and later neither */
    play_run(s, 10.0);
    T_ASSERT(strstr(play_heard, shut) != NULL);
    OK(other, "where");        /* by a point of a plan, not by the VOR that is next to it */
    T_ASSERT(strstr(play_text("%s", play_said), "XDB") == NULL);
    OK(other, "dct kugan");    /* a name that somebody typed works */
    OK(0, "fix kugan");        /* and is in a plan from then on */
    T_CASE("the same for the owner of the data, and for everybody when it is shared");
    sbx_sim_nav_private(s, 0, 1);
    OK(0, "fix brv");
    OK(0, "chart lumi2r");
    OK(other, "where");
    sbx_sim_nav_private(s, 0, 0);
    OK(0, "fix brv");
    sbx_sim_free(s);
}

typedef struct {
    char text[1000];
} heap;

static void collect(void *ud, const char *line)
{
    heap *h = ud;
    size_t n = strlen(h->text);
    snprintf(h->text + n, sizeof h->text - n, "%s\n", line);
}

static void test_at(void)
{
    sbx_sim *s = world(19);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX B738"), was;
    heap a, b;
    buf out;
    char err[400] = "";
    sbx_sim *t;
    int i;
    T_CASE("at: over a fix of its plan");
    OK(id, "at db501 fh 180");
    SAID(play_text(TE(sweatbox_navcmd_when_fix), "DB501", "fh 180"));
    PASSES(id, "DB501", 900.0, 1.5);
    play_run(s, 90.0);
    NEAR(mag(play_at(s, id)->hdg), 180.0, 1.0);
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 0);
    T_CASE("at: an altitude, passing it down and up");
    was = (uint32_t)play_at(s, id)->alt_ft;
    OK(id, "cm 9000");
    OK(id, "at 11000 fh 090");
    for (i = 0; i < 5 * 600 && play_at(s, id)->want_hdg > 100.0; i++)
        play_step(s);
    NEAR(play_at(s, id)->alt_ft, 11000.0, 100.0);
    T_ASSERT(was > 11000u);
    OK(id, "at fl95 cm 12000");
    play_run(s, 200.0);
    NEAR(play_at(s, id)->want_alt, 12000.0, 0.1);
    T_CASE("at: miles from a fix");
    OK(id, "dct xdb");
    OK(id, "at 20nm from xdb fh 010");
    for (i = 0; i < 5 * 1500 && play_at(s, id)->lnav != LNAV_OFF; i++)
        play_step(s);
    NEAR(nm_from(s, id, "XDB"), 20.0, 0.3);
    T_CASE("at: a time");
    OK(id, "at 1min fh 200");
    OK(id, "at +2 fh 210");
    play_run(s, 58.0);
    NEAR(play_at(s, id)->want_hdg, 10.0, 0.6);
    play_run(s, 4.0);
    NEAR(play_at(s, id)->want_hdg, 200.0, 0.6);
    play_run(s, 60.0);
    NEAR(play_at(s, id)->want_hdg, 210.0, 0.6);
    T_CASE("at: refused");
    NO(id, "at", "");
    NO(id, "at xdb", TE(sweatbox_refused_at_which));
    NO(id, "at xdb nonsense", "");
    NO(id, "at nowhere fh 100", play_text(TE(sweatbox_fms_no_fix), "NOWHERE"));
    NO(id, "at 5000nm fh 100", "");
    NO(id, "atx", TE(sweatbox_navcmd_at_none));
    T_CASE("report: the pilot says it, also when reports are off");
    OK(0, "reports off");
    OK(id, "dct kugan");
    OK(id, "report kugan");
    OK(id, "report 10nm from kugan");
    NO(id, "report", "");
    NO(id, "report nowhere", "");
    play_heard[0] = '\0';
    PASSES(id, "KUGAN", 2400.0, 1.5);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_navcmd_report_miles), 10.0, "KUGAN")));
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_navcmd_report_fix), "KUGAN")));
    T_CASE("at: listed, saved, loaded, and rewound");
    OK(id, "at xdb fh 120");
    OK(id, "at 5nm from banor cm 5000");
    OK(id, "at established spd 150");
    OK(id, "in 600 fh 100");
    a.text[0] = b.text[0] = '\0';
    T_EQ_INT((int)sbx_sim_told_later(s, id, collect, &a), 4);
    buf_init(&out, 4000000);
    T_EQ_INT(sbx_sim_save(s, &out), 0);
    t = world(20);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&out), err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT((int)sbx_sim_told_later(t, sbx_sim_at(t, 0)->id, collect, &b), 4);
    T_EQ_STR(b.text, a.text);
    sbx_sim_free(t);
    buf_free(&out);
    play_run(s, 30.0);
    OK(id, "atx");
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 0);
    T_ASSERT(sbx_sim_rewind(s, 20) >= 10);
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 4);
    sbx_sim_set_paused(s, 0);
    T_CASE("at: only so many");
    for (i = 0; i < 40 && play_cmd(s, id, "at xdb fh 120") == 0; i++) {}
    T_EQ_INT(i, 17);
    SAID(play_text(TE(sweatbox_navcmd_at_many), 20u));
    sbx_sim_free(s);
}

/* ---- new aircraft -------------------------------------------------------------------------------------------- */

static void test_added(void)
{
    sbx_sim *s = world(21);
    uint32_t id, before = 0;
    size_t i;
    sbx_fms f;
    T_CASE("add: on an arrival, at a fix");
    id = play_add(s, "i l j lumi2r.tevka fl150 28l b738 via");
    NEAR(play_at(s, id)->alt_ft, 15000.0, 1.0);
    NEAR(nm_from(s, id, "TEVKA"), 0.0, 0.1);
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.star_trans, "TEVKA");
    T_EQ_STR(f.rwy_arr, "28L");
    T_EQ_INT((int)play_at(s, id)->vnav, VNAV_VIA);
    id = play_add(s, "v s p KUGAN 3000 C172");
    NEAR(nm_from(s, id, "KUGAN"), 0.0, 0.1);
    NEAR(off(play_at(s, id)->hdg, sbx_bearing(place(s, "KUGAN"), play_at(s, id)->pos)), 0.0, 360.0);
    NO(0, "add i l j NOWHERE 3000", play_text(TE(sweatbox_refused_add_no_fix), "NOWHERE"));
    NO(0, "add i l j LUMI2R.NOWHERE", play_text(TE(sweatbox_refused_add_no_fix), "LUMI2R.NOWHERE"));
    NO(0, "add i l j LUMI2R 9000 B738 what", TE(sweatbox_refused_add_fix_parameters));
    sbx_sim_delete_all(s);
    T_CASE("add: with a route to another airport: that is its destination, also in the record");
    id = play_add(s, "i l j LUMIX 9000 B738 rte lumix cav banor yylo");
    T_EQ_STR(play_at(s, id)->arr, "YYLO");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.arr, "YYLO");
    id = play_add(s, "i l j LUMIX 9000 B738 rte lumix cav banor");
    T_EQ_STR(play_at(s, id)->arr, "XXDB");
    before = play_at(s, id)->plan_rev;
    OK(id, "rte cav pelix");
    T_EQ_STR(play_at(s, id)->arr, "XXDB");
    T_EQ_INT((int)play_at(s, id)->plan_rev, (int)before);
    OK(id, "rte cav pelix yylo");
    T_EQ_STR(play_at(s, id)->arr, "YYLO");
    T_ASSERT(play_at(s, id)->plan_rev != before);
    id = play_add(s, "i l j @S1 B738 rte LUMI1A LUMIX CAV YYLO");
    T_EQ_STR(play_at(s, id)->arr, "YYLO");
    T_EQ_STR(play_at(s, id)->dep, "XXDB");
    sbx_sim_delete_all(s);
    T_CASE("a refusal is one line, also when something of the filed route is left out");
    id = play_add(s, "i l j @S1 B738");
    OK(id, "fp b738 240 xxdb qqqqq cav yylo");
    fms_forget(s, sim_get(s, id)); /* as after a landing */
    NO(id, "cvia", TE(sweatbox_navcmd_no_sid));
    fms_forget(s, sim_get(s, id));
    NO(id, "sid qqq1a", "");
    sbx_sim_delete_all(s);
    T_CASE("arrivals along a STAR: one behind the other, and behind those before");
    OK(0, "arrivals lumi2r.lumix 3 8 j");
    OK(0, "arrivals lumi2r.lumix 2 8 j 28L via");
    T_EQ_INT((int)sbx_sim_count(s), 5);
    for (i = 0; i < 5u; i++) {
        const sbx_ac *c = sbx_sim_at(s, i);
        NEAR(sbx_dist_nm(c->pos, place(s, "LUMIX")), 8.0 * (double)i, 0.2);
        T_EQ_INT(sbx_sim_fms(s, c->id, &f), 1);
        T_EQ_STR(f.star, "LUMI2R");
        before = c->id;
    }
    PASSES(before, "LUMIX", 900.0, 0.5);
    PASSES(before, "DB501", 900.0, 1.5);
    NO(0, "arrivals nowhere 3", "");
    NO(0, "arrivals lumi2r", "");
    NO(0, "arrivals lumi2r 3 8 what", TE(sweatbox_refused_arrivals_star));
    sbx_sim_free(s);
}

static void test_scenario(void)
{
    static const char TEXT[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"XXDB\",\"aircraft\":["
                               "{\"callsign\":\"EIN1\",\"type\":\"B738\",\"at\":{\"fix\":\"lumix\",\"distance\":5,\"altitude\":14000},"
                               "\"plan\":{\"rules\":\"IFR\",\"to\":\"XXDB\",\"route\":\"LUMIX LUMI2R\"},\"do\":[\"dvia\"]},"
                               "{\"callsign\":\"EIN2\",\"type\":\"B738\",\"at\":{\"fix\":\"NOWHR\"}}]}";
    sbx_sim *s = world(22);
    sbx_air a, back;
    sbx_issues is;
    buf out;
    const sbx_ac *c;
    T_CASE("a scenario with aircraft at a fix");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr(TEXT), &a, &is, NULL), 0);
    T_EQ_INT((int)is.n, 0);
    T_EQ_INT((int)a.n, 2);
    T_EQ_INT(a.e[0].ac.at, SBX_AT_FIX);
    T_EQ_STR(a.e[0].ac.at_name, "LUMIX");
    buf_init(&out, 100000);
    T_EQ_INT(sbx_scenario_write(&a, &out), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &back, &is, NULL), 0);
    T_ASSERT(sbx_air_equal(&a, &back));
    sbx_air_free(&back);
    buf_free(&out);
    T_EQ_INT(sbx_sim_add_scenario(s, &a, &is), 1);
    T_EQ_INT((int)is.n, 1); /* the other fix is nowhere */
    c = sbx_sim_find(s, "EIN1");
    T_ASSERT(c != NULL);
    if (c != NULL) {
        NEAR(sbx_dist_nm(c->pos, place(s, "LUMIX")), 5.0, 0.1);
        NEAR(c->alt_ft, 14000.0, 1.0);
        sbx_sim_set_paused(s, 0);
        play_run(s, 5.0);
        T_EQ_INT((int)sbx_sim_find(s, "EIN1")->vnav, VNAV_VIA);
    }
    sbx_air_free(&a);
    sbx_issues_free(&is);
    sbx_sim_free(s);
}

static void test_parameters(void)
{
    sbx_sim *s = world(23);
    uint32_t ground = play_add(s, "i l j @S1 B738"), air = play_add(s, "i l j LUMI2R.LUMIX B738");
    T_CASE("parameters that can be left out, and those that cannot");
    play_parameters(s, ground, air, 1);
    sbx_sim_free(s);
}

/* More words than a command has room for, whatever they are: nothing is read or written that is not there. The
 * sanitizers (make asan) are the judges. */
/* Every `of`th command, from `part` on: together they are all. */
static void test_many_words(size_t part, size_t of)
{
    static const char *const filler[] = {"at", "to", "the", "of", "and", "heading", "approach", "runway", "in", "1", "kugan", "x7"};
    static const char *const tail[] = {"", " north of", " north of kugan", " circle", " kugan", " 5 nm", " 5000 ft", " 28l", " from", " fl"};
    sbx_sim *s = world(33);
    uint32_t id = play_add(s, "i l j LUMI2R 9000 B738");
    size_t c, f, t, n;
    char line[SBX_LINE_MAX + 1];
    T_CASE("commands with more words than there is room for");
    sbx_sim_set_paused(s, 1);
    for (c = 0; c < sbx_cmd_count(); c++) {
        const sbx_cmd *d = sbx_cmd_at(c);
        if (!(d->flags & SBX_C_AIRCRAFT) || (d->flags & SBX_C_DESK) || strcmp(d->name, "del") == 0 || c % of != part)
            continue;
        for (f = 0; f < sizeof filler / sizeof filler[0]; f++)
            for (t = 0; t < sizeof tail / sizeof tail[0]; t++)
                for (n = 0; n < 27; n += n == 0 ? 20 : 1) {
                    size_t k = (size_t)snprintf(line, sizeof line, "%s", d->name), i;
                    for (i = 0; i < n && k + 40u < sizeof line; i++)
                        k += (size_t)snprintf(line + k, sizeof line - k, " %s", filler[f]);
                    snprintf(line + k, sizeof line - k, "%s", tail[t]);
                    t_checks++;
                    if (play_cmd(s, id, line) != 0 && play_said[0] == '\0')
                        t_fail(__FILE__, __LINE__, "\"%s\" was refused without a word", line);
                }
    }
    sbx_sim_free(s);
}

void suite_sbx_nav_cmd(void)
{
    test_no_data();
    test_direct();
    test_route();
    test_airway();
    test_courses();
    test_offset_and_arc();
    test_rejoin();
    test_on_course();
    test_direct_on_course();
    test_as_filed();
    test_filed();
    test_no_airport();
    test_procedures();
    test_departures();
    test_approach_names();
    test_approach_flown();
    test_missed_is_not_ahead();
    test_around();
    test_visual();
    test_holds();
    test_no_hold();
    test_altitudes();
    test_speeds();
    test_where();
    test_shut();
    test_at();
    test_added();
    test_scenario();
    test_parameters();
    T_CASE("every command for navigation, by every name");
    play_none_forgotten(1);
}

/* By themselves, because they take longer than all of the others: what they say must not count for "every command, by every name"
 * there. In three parts, which can run side by side. */
void suite_sbx_words1(void) { test_many_words(0, 3); }
void suite_sbx_words2(void) { test_many_words(1, 3); }
void suite_sbx_words3(void) { test_many_words(2, 3); }
