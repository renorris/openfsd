/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What was said is what the aircraft does: several instructions in one transmission, in either order; a later one against an earlier
 * one; and nothing that was accepted is dropped. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"
#include "sweatbox/text.h"

static void with_data(sbx_sim *s)
{
    const sbx_nav *n = nav_world();
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
}

static sbx_sim *world(uint64_t seed)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    with_data(s);
    return s;
}

/* One transmission, as the server carries it out: up to the first part that is refused. play_said is what the last one answered, and
 * told has all of it. */
static char told[4000];

static int say(sbx_sim *s, uint32_t id, const char *line)
{
    char one[SBX_LINE_MAX + 1];
    const char *p = line;
    size_t n = 0;
    told[0] = '\0';
    sbx_sim_next_line(s);
    while (p != NULL) {
        p = sbx_cmd_split(p, one, sizeof one);
        if (one[0] == '\0')
            continue;
        if (play_cmd(s, id, one) != 0)
            return -1;
        n += (size_t)text_snprintf(told + n, sizeof told - n, "%s", play_answer);
    }
    return 0;
}

#define SAY(id, line)                                                                      \
    do {                                                                                   \
        t_checks++;                                                                        \
        if (say(s, (id), (line)) != 0)                                                     \
            t_fail(__FILE__, __LINE__, "\"%s\" was refused: %s", (line), play_said);       \
    } while (0)
#define NOT(id, line, why)                                                                 \
    do {                                                                                   \
        t_checks++;                                                                        \
        if (say(s, (id), (line)) == 0)                                                     \
            t_fail(__FILE__, __LINE__, "\"%s\" was done", (line));                         \
        else if (!play_like(play_said, (why)) && !play_like(play_said, play_text(TE(sweatbox_refused_now), "%s", (why)))) \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\", want \"%s\"", (line), play_said, (why)); \
    } while (0)
#define NEAR(got, want, by)                                                                \
    do {                                                                                   \
        double g_ = (got), w_ = (want);                                                    \
        t_checks++;                                                                        \
        if (!(fabs(g_ - w_) <= (by)))                                                      \
            t_fail(__FILE__, __LINE__, #got " is %.1f, want %.1f", g_, w_);                \
    } while (0)

static double mag(double t) { return sbx_norm360(t + 3.0); }

static uint32_t on_vectors(sbx_sim *s) { return play_add(s, "i l j -90 18 8000 B738"); }

static uint32_t arriving(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j lumi2r.lumix 28l b738");
    play_run(s, 20.0);
    return id;
}

/* Cleared for the ILS 28L, still well before the final. */
static uint32_t cleared(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j -90 18 4000 B738");
    OK(id, "app ils28l");
    play_run(s, 60.0);
    return id;
}

/* The same, on the way down along it: until that altitude. */
static uint32_t coming_down(sbx_sim *s, double alt)
{
    uint32_t id = play_add(s, "i l j -110 17 3000 B738");
    int i;
    OK(id, "fh 310");
    play_run(s, 30.0);
    OK(id, "app ils28l vectors");
    for (i = 0; i < 900 && play_at(s, id)->alt_ft > alt; i++)
        play_run(s, 1.0);
    T_ASSERT(play_at(s, id)->alt_ft <= alt && !play_at(s, id)->on_ground);
    return id;
}

/* On the runway 28L with a route to an airport far away, and rolling. */
static uint32_t rolling(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j -90 18 8000 B738");
    ac *c = sim_get(s, id);
    rwview v;
    T_ASSERT(c != NULL && rw_find(&s->f->g, "28L", &v) == 0);
    c->nav = NAV_HEADING;
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    OK(id, "fp b738 350 xxdb lumi1a.lumix dct xxfa");
    OK(id, "cto");
    play_run(s, 12.0);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAKEOFF);
    return id;
}

static uint32_t just_off(sbx_sim *s)
{
    uint32_t id = rolling(s);
    UNTIL(id, SBX_ST_DEPARTING, 100);
    play_run(s, 1.0);
    return id;
}

static const char *flies_to(sbx_sim *s, uint32_t id)
{
    const ac *c = sim_get(s, id);
    return c != NULL && c->nav == NAV_FMS && c->plan != NULL && c->fms.leg >= 0 && (size_t)c->fms.leg < c->plan->n ? c->plan->v[c->fms.leg].fix.id : "";
}

/* It passes that fix within so many seconds: its altitude there. -1: it does not. */
static double over(sbx_sim *s, uint32_t id, const char *fix, double secs)
{
    fms_answer a;
    sbx_nav_pt q;
    double nm, was = 1e9;
    int i;
    memset(&a, 0, sizeof a);
    if (fms_place(s, sim_get(s, id), fix, &q, &a) != 0)
        return -1.0;
    for (i = 0; i < (int)(secs * 5.0); i++) {
        nm = sbx_dist_nm(play_at(s, id)->pos, q.pos);
        if (nm > was && was < 0.5)
            return play_at(s, id)->alt_ft;
        was = nm;
        play_step(s);
    }
    return -1.0;
}

static void lands_on(sbx_sim *s, uint32_t id, const char *rw)
{
    UNTIL(id, SBX_ST_LANDING, 2400);
    T_EQ_STR(play_at(s, id)->runway, rw);
}

/* ---- in one transmission ------------------------------------------------------------------------- */

static void test_direct_and_cleared(void)
{
    sbx_sim *s = world(1);
    uint32_t id = on_vectors(s);
    T_CASE("direct a fix, cleared for the approach: there first, and then the approach");
    SAY(id, "direct LUMIX, cleared ILS runway 28L approach");
    play_run(s, 20.0);
    T_EQ_STR(flies_to(s, id), "LUMIX");
    T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
    T_ASSERT(over(s, id, "LUMIX", 2000.0) > 0.0);
    lands_on(s, id, "28L");
    sbx_sim_delete_all(s);
    T_CASE("with an altitude to cross it at");
    id = on_vectors(s);
    SAY(id, "direct LUMIX, cross LUMIX at 7000, cleared ILS runway 28L approach");
    NEAR(over(s, id, "LUMIX", 2000.0), 7000.0, 100.0);
    lands_on(s, id, "28L");
    sbx_sim_delete_all(s);
    T_CASE("the same with a visual approach");
    id = on_vectors(s);
    SAY(id, "direct BANOR, cleared visual approach runway 28L");
    play_run(s, 20.0);
    T_EQ_STR(flies_to(s, id), "BANOR");
    T_ASSERT(over(s, id, "BANOR", 2000.0) > 0.0);
    lands_on(s, id, "28L");
    sbx_sim_delete_all(s);
    T_CASE("a direct that was given before leads away from the approach: that is over");
    id = on_vectors(s);
    SAY(id, "direct LUMIX");
    play_run(s, 30.0);
    SAY(id, "cleared ILS runway 28L approach");
    T_ASSERT(strcmp(flies_to(s, id), "LUMIX") != 0);
    sbx_sim_free(s);
}

static void test_one_after_another(void)
{
    sbx_sim *s = world(2);
    uint32_t id = on_vectors(s);
    T_CASE("direct one fix, then direct another: both, in that order");
    SAY(id, "direct GERPA, then direct LUMIX");
    T_EQ_STR(flies_to(s, id), "GERPA");
    T_ASSERT(over(s, id, "GERPA", 1500.0) > 0.0);
    play_run(s, 5.0);
    T_EQ_STR(flies_to(s, id), "LUMIX");
    sbx_sim_delete_all(s);
    T_CASE("a heading behind a fix waits for the fix");
    id = on_vectors(s);
    SAY(id, "direct GERPA, then fly heading 090");
    T_EQ_STR(flies_to(s, id), "GERPA");
    T_ASSERT(over(s, id, "GERPA", 1500.0) > 0.0);
    play_run(s, 105.0);
    NEAR(sbx_angle(mag(play_at(s, id)->hdg), 90.0), 0.0, 2.0);
    sbx_sim_delete_all(s);
    id = on_vectors(s);
    SAY(id, "direct GERPA; at GERPA turn left heading 090");
    T_EQ_STR(flies_to(s, id), "GERPA");
    sbx_sim_free(s);
}

static void test_cross_and_descend(void)
{
    static const struct {
        const char *line;
        double low, high;
    } v[] = {
        {"cross DB501 at or above 9000, descend and maintain 5000", 8950.0, 12000.0},
        {"descend and maintain 5000, cross DB501 at or above 9000", 8950.0, 12000.0},
        {"cross DB501 at 9000, descend and maintain 5000", 8900.0, 9100.0},
        {"descend and maintain 5000, cross DB501 at 9000", 8900.0, 9100.0},
    };
    size_t i;
    T_CASE("a fix to cross and an altitude, in both orders: the fix counts, and then it goes on to the altitude");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        sbx_sim *s = world(3 + i);
        uint32_t id = arriving(s);
        double alt;
        SAY(id, v[i].line);
        play_run(s, 30.0);
        T_ASSERT(play_at(s, id)->alt_ft < 17500.0); /* it begins at once */
        alt = over(s, id, "DB501", 1500.0);
        t_checks++;
        if (alt < v[i].low || alt > v[i].high)
            t_fail(__FILE__, __LINE__, "\"%s\": over DB501 at %.0f ft", v[i].line, alt);
        play_run(s, 240.0);
        NEAR(play_at(s, id)->alt_ft, 5000.0, 60.0);
        sbx_sim_free(s);
    }
    {
        sbx_sim *s = world(9);
        uint32_t id = arriving(s);
        T_CASE("so many miles before a fix, but not at a side of it");
        NOT(id, "cfix 5nm north of DB501 9000", play_text(TE(sweatbox_phrase_ask_side), "cfix 5nm before DB501 9000"));
        NOT(id, "cross 5 miles north of DB501 at 9000", play_text(TE(sweatbox_phrase_ask_side), "cross 5 miles before DB501 at 9000"));
        SAY(id, "cross 5 miles before DB501 at 9000");
        sbx_sim_free(s);
    }
}

static void test_altitude_stays(void)
{
    static const char *const v[] = {"cm 4000; dct GERPA", "dct GERPA; cm 4000", "cm 4000; fh 250", "fh 250; cm 4000", "cm 4000; capp", "cm 4000",
                                    "cm 4000, cleared ILS runway 28R approach"};
    size_t i;
    int from;
    T_CASE("an altitude that was just given stays, whatever comes with it, on the final and on the way down to it");
    for (from = 0; from < 2; from++)
        for (i = 0; i < sizeof v / sizeof v[0]; i++) {
            sbx_sim *s = world(11 + i);
            uint32_t id = coming_down(s, from ? 1900.0 : 2700.0);
            SAY(id, v[i]);
            t_checks++;
            if (sim_get(s, id)->hold_alt != 4000.0)
                t_fail(__FILE__, __LINE__, "\"%s\" from %.0f ft: %.0f ft", v[i], play_at(s, id)->alt_ft, sim_get(s, id)->hold_alt);
            if (strstr(v[i], "ILS") == NULL) {
                play_run(s, 100.0);
                NEAR(play_at(s, id)->alt_ft, 4000.0, 60.0);
            }
            sbx_sim_free(s);
        }
}

static void test_around(void)
{
    int from;
    T_CASE("go around with a heading and an altitude: to that altitude, by that side");
    for (from = 0; from < 2; from++) {
        sbx_sim *s = world(21);
        uint32_t id = coming_down(s, from ? 1900.0 : 2700.0);
        SAY(id, "go around, turn right heading 250, climb and maintain 4000");
        T_ASSERT(sim_get(s, id)->hold_alt == 4000.0);
        T_EQ_INT(sim_get(s, id)->want_dir != 0 ? sim_get(s, id)->want_dir : sim_get(s, id)->dep_turn, 1);
        play_run(s, 30.0);
        T_ASSERT(sbx_angle(mag(play_at(s, id)->hdg), 278.0) > 5.0 || sbx_angle(mag(play_at(s, id)->hdg), 278.0) < -5.0);
        T_ASSERT(sin((mag(play_at(s, id)->hdg) - 278.0) * RAD) > 0.0); /* to the right, the long way */
        play_run(s, 200.0);
        NEAR(play_at(s, id)->alt_ft, 4000.0, 60.0);
        NEAR(sbx_angle(mag(play_at(s, id)->hdg), 250.0), 0.0, 2.0);
        sbx_sim_free(s);
    }
}

/* ---- the runway ---------------------------------------------------------------------------------- */

static void same_after_loading(sbx_sim *s, uint32_t id, int line)
{
    sbx_sim *t = world(99);
    buf b;
    char err[300] = "";
    const sbx_ac *a = play_at(s, id), *c;
    buf_init(&b, 1u << 24);
    sbx_sim_save(s, &b);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&b), err, sizeof err), 0);
    with_data(t);
    buf_free(&b);
    c = sbx_sim_find(t, a->callsign);
    t_checks++;
    if (c == NULL || strcmp(c->runway, a->runway) != 0 || strcmp(c->status, a->status) != 0 || c->cleared_land != a->cleared_land)
        t_fail(__FILE__, line, "loaded: runway \"%s\", \"%s\", want \"%s\", \"%s\"", c != NULL ? c->runway : "gone", c != NULL ? c->status : "", a->runway, a->status);
    sbx_sim_free(t);
}

static void test_other_runway(void)
{
    sbx_sim *s = world(31);
    uint32_t id = coming_down(s, 1900.0);
    int i;
    T_CASE("sidestep on the final: it lands there, and everybody sees which runway that is");
    T_EQ_STR(play_at(s, id)->runway, "28L");
    SAY(id, "sidestep 28r");
    T_EQ_STR(play_at(s, id)->runway, "28R");
    T_ASSERT(strstr(play_at(s, id)->status, play_text(TE(sweatbox_remark_lands_on), "28R")) != NULL);
    NOT(id, "cl 28l", play_text(TE(sweatbox_refused_other_runway), "28R", "28L"));
    SAY(id, "cl 28r");
    same_after_loading(s, id, __LINE__);
    play_run(s, 30.0);
    T_ASSERT(sbx_sim_rewind(s, 12) > 0);
    T_EQ_STR(play_at(s, id)->runway, "28R");
    T_EQ_INT(play_at(s, id)->cleared_land, 1);
    T_ASSERT(sbx_sim_rewind(s, 35) > 0);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    sbx_sim_set_paused(s, 0);
    SAY(id, "sidestep 28r");
    lands_on(s, id, "28R");
    sbx_sim_delete_all(s);
    T_CASE("the same on the way down to it, and in other words; and back again");
    for (i = 0; i < 2; i++) {
        id = coming_down(s, 2700.0);
        SAY(id, i ? "change to runway 28R" : "sidestep 28r");
        T_EQ_STR(play_at(s, id)->runway, "28R");
        same_after_loading(s, id, __LINE__);
        if (i)
            SAY(id, "sidestep 28l");
        lands_on(s, id, i ? "28L" : "28R");
        sbx_sim_delete_all(s);
    }
    T_CASE("too near to the runway for that");
    id = coming_down(s, 740.0);
    NOT(id, "sidestep 28r", TE(sweatbox_fms_too_near_to_change));
    T_EQ_STR(play_at(s, id)->runway, "28L");
    lands_on(s, id, "28L");
    sbx_sim_delete_all(s);
    T_CASE("circle to land");
    id = cleared(s);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    SAY(id, "circle 16");
    T_EQ_STR(play_at(s, id)->runway, "16");
    same_after_loading(s, id, __LINE__);
    SAY(id, "cl 16");
    lands_on(s, id, "16");
    sbx_sim_delete_all(s);
    T_CASE("cleared for an approach right after the take-off: no longer the runway that it left");
    id = just_off(s);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    SAY(id, "cleared ILS runway 28R approach");
    T_EQ_STR(play_at(s, id)->runway, "28R");
    SAY(id, "cl 28r");
    T_CASE("the landing clearance is taken back");
    SAY(id, "cancel landing clearance");
    T_EQ_INT(play_at(s, id)->cleared_land, 0);
    NOT(id, "cl off", TE(sweatbox_refused_not_cleared_land));
    sbx_sim_free(s);
}

/* ---- a return that waits ------------------------------------------------------------------------- */

static void test_return_waits(void)
{
    sbx_sim *s = world(41);
    uint32_t id;
    int i;
    T_CASE("told to return during the take-off, and then an altitude: it returns, that high");
    for (i = 0; i < 2; i++) {
        id = i ? just_off(s) : rolling(s);
        SAY(id, "return");
        play_run(s, 1.0);
        SAY(id, "climb and maintain 6000");
        play_run(s, 200.0);
        T_EQ_STR(play_at(s, id)->arr, "XXDB");
        T_ASSERT(sim_get(s, id)->hold_alt == 6000.0);
        NEAR(play_at(s, id)->alt_ft, 6000.0, 60.0);
        sbx_sim_delete_all(s);
    }
    id = just_off(s);
    SAY(id, "climb and maintain 6000, return to the airport");
    play_run(s, 60.0);
    T_EQ_STR(play_at(s, id)->arr, "XXDB");
    T_ASSERT(sim_get(s, id)->hold_alt == 6000.0);
    sbx_sim_delete_all(s);
    T_CASE("then a heading, a fix or a route: that, and it does not return");
    {
        static const char *const v[] = {"fh 250", "dct BANOR", "rte BANOR", "tl 180"};
        for (i = 0; i < (int)(sizeof v / sizeof v[0]); i++) {
            id = just_off(s);
            SAY(id, "return");
            play_run(s, 1.0);
            SAY(id, v[i]);
            T_ASSERT(strstr(told, TE(sweatbox_navcmd_return_off)) != NULL);
            T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 0);
            play_run(s, 60.0);
            t_checks++;
            if (strcmp(play_at(s, id)->arr, "XXDB") == 0)
                t_fail(__FILE__, __LINE__, "\"%s\": it comes back all the same: %s", v[i], play_at(s, id)->status);
            sbx_sim_delete_all(s);
        }
    }
    T_CASE("then an approach: that one, and the clearance is not lost");
    id = just_off(s);
    SAY(id, "return 28l");
    play_run(s, 1.0);
    SAY(id, "cleared ILS runway 28R approach");
    play_run(s, 60.0);
    T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
    lands_on(s, id, "28R");
    sbx_sim_delete_all(s);
    T_CASE("the take-off is cancelled: nothing waits for the next one");
    id = rolling(s);
    SAY(id, "return");
    SAY(id, "cancel takeoff clearance");
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 0);
    sbx_sim_delete_all(s);
    T_CASE("what is wrong is said at once, not after the take-off");
    id = rolling(s);
    T_ASSERT(say(s, id, "return nowhere") != 0);
    SAY(id, "return 28r at 5000");
    play_run(s, 120.0);
    T_ASSERT(sim_get(s, id)->hold_alt == 5000.0 && sim_get(s, id)->plan != NULL);
    T_EQ_STR(sim_get(s, id)->plan->app, "I28R");
    sbx_sim_delete_all(s);
    T_CASE("then the airport, to one that is cleared for an approach there: the clearance stays");
    id = cleared(s);
    NOT(id, "then XXDB", TE(sweatbox_navcmd_return_cleared));
    T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
    lands_on(s, id, "28L");
    sbx_sim_free(s);
}

/* ---- numbers and words --------------------------------------------------------------------------- */

static void test_climb_or_descend(void)
{
    sbx_sim *s = world(51);
    uint32_t id = on_vectors(s);
    T_CASE("climb to an altitude below it: it goes there, and says that it descends");
    SAY(id, "climb and maintain 4000");
    T_ASSERT(sim_get(s, id)->hold_alt == 4000.0 && strstr(told, play_text(TE(sweatbox_navcmd_it_descends), 8000)) != NULL);
    SAY(id, "descend and maintain 10000");
    T_ASSERT(sim_get(s, id)->hold_alt == 10000.0 && strstr(told, play_text(TE(sweatbox_navcmd_it_climbs), 8000)) != NULL);
    SAY(id, "descend and maintain 4000");
    T_EQ_STR(told, "");
    SAY(id, "cm 10000");
    T_EQ_STR(told, "");
    T_CASE("three figures are a flight level in words");
    SAY(id, "climb and maintain 350");
    T_ASSERT(sim_get(s, id)->hold_alt == 35000.0 && strstr(told, play_text(TE(sweatbox_navcmd_taken_level), 350)) != NULL);
    sim_get(s, id)->pub.alt_ft = 30000.0;
    SAY(id, "descend and maintain 240");
    T_ASSERT(sim_get(s, id)->hold_alt == 24000.0);
    SAY(id, "descend and maintain 350 feet");
    T_ASSERT(sim_get(s, id)->hold_alt == 350.0);
    sbx_sim_free(s);
}

static void test_speeds(void)
{
    sbx_sim *s = world(52);
    uint32_t id = play_add(s, "v s p -180 10 2500 c172");
    T_CASE("slow 60 is a speed, slow by 20 a difference");
    SAY(id, "slow 60");
    T_ASSERT(sim_get(s, id)->hold_kt == 60.0);
    SAY(id, "spd 100");
    SAY(id, "slow by 20");
    T_ASSERT(sim_get(s, id)->hold_kt == 80.0);
    SAY(id, "speed your discretion");
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0 && sim_get(s, id)->fms.no_limits);
    SAY(id, "resume normal speed");
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0 && !sim_get(s, id)->fms.no_limits);
    sbx_sim_delete_all(s);
    T_CASE("a 270 in the circuit goes to its side, and elsewhere it is asked what that is");
    id = play_add(s, "v s p 28l 3 c172");
    OK(id, "erd 28r");
    UNTIL(id, SBX_ST_DOWNWIND, 900);
    NOT(id, "make a right 270", TE(sweatbox_refused_m2_right));
    SAY(id, "make a left 270");
    sbx_sim_delete_all(s);
    id = on_vectors(s);
    NOT(id, "make a left 270", TE(sweatbox_phrase_ask_270));
    sbx_sim_free(s);
}

/* "fh 250 cm 4000": both or none. */
static void test_never_half(void)
{
    static const struct {
        const char *line, *word;
    } v[] = {
        {"fh 250 cm 4000", "cm"}, {"tl 250 spd 210", "spd"}, {"fph cm 4000", "cm"}, {"rns cm 4000", "cm"}, {"orbit l cm 4000", "cm"}, {"sq 1234 id", "id"},
        {"at LUMIX fh 250 cm 4000", "cm"}, {"in 30 fh 250 cm 4000", "cm"}, {"erd 28r cm 4000", "cm"},
    };
    sbx_sim *s = world(53);
    uint32_t id = on_vectors(s);
    size_t i;
    T_CASE("two commands without a comma: nothing is done");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        char ends[40];
        int rc = say(s, id, v[i].line);
        const ac *c = sim_get(s, id);
        text_snprintf(ends, sizeof ends, "\"%s\"", v[i].word);
        t_checks++;
        if (rc == 0 || strstr(play_said, ends) == NULL || c->hold_alt != 8000.0 || c->hold_kt != 0.0 || c->nav != NAV_HEADING || c->man != MAN_NONE ||
            fabs(sbx_angle(mag(c->want), 270.0)) > 0.5 || s->st.nl != 0)
            t_fail(__FILE__, __LINE__, "\"%s\": %d, %s", v[i].line, rc, play_said);
    }
    SAY(id, "fh 250, cm 4000");
    T_ASSERT(sim_get(s, id)->hold_alt == 4000.0);
    SAY(id, "fh 240 degrees");
    NEAR(sbx_angle(mag(sim_get(s, id)->want), 240.0), 0.0, 0.5);
    sbx_sim_free(s);
}

/* ---- kept ---------------------------------------------------------------------------------------- */

static void test_saved(void)
{
    sbx_sim *s = world(61), *t;
    uint32_t id = on_vectors(s);
    char line[120], err[300], *at;
    buf b;
    int i, k;
    T_CASE("a name that is cut is cut between two characters, and the session can be read again");
    for (i = 1; i < 24; i++) {
        text_snprintf(line, sizeof line, "contact %.*s", i, "aaaaaaaaaaaaaaaaaaaaaaaa");
        for (k = 0; k < 12; k++)
            strncat(line, "\xc3\xa9", sizeof line - strlen(line) - 1u);
        OK(id, line);
        buf_init(&b, 1u << 24);
        sbx_sim_save(s, &b);
        T_ASSERT(sbxt_is_text(buf_slice(&b)));
        t = world(62);
        T_EQ_INT(sbx_sim_load(t, buf_slice(&b), err, sizeof err), 0);
        sbx_sim_free(t);
        buf_free(&b);
    }
    T_CASE("one that an older server cut in the middle of a character is read too");
    OK(id, "contact TOWER");
    buf_init(&b, 1u << 24);
    sbx_sim_save(s, &b);
    buf_putc(&b, '\0');
    at = strstr((char *)b.p, "TOWER");
    T_ASSERT(at != NULL);
    if (at != NULL) {
        at[4] = (char)0xc3;
        t = world(63);
        T_EQ_INT(sbx_sim_load(t, slice_make((const char *)b.p, b.len - 1u), err, sizeof err), 0);
        T_EQ_INT((int)sbx_sim_count(t), 1);
        if (sbx_sim_count(t) == 1)
            T_EQ_STR(sbx_sim_at(t, 0)->contact, "TOWE?");
        sbx_sim_free(t);
    }
    buf_free(&b);
    T_CASE("the approach that it expects has the same name after loading");
    SAY(id, "expect vectors ILS runway 28L");
    T_ASSERT(strstr(play_at(s, id)->status, play_text(TE(sweatbox_remark_expects), "ILS 28L")) != NULL);
    same_after_loading(s, id, __LINE__);
    sbx_sim_free(s);
}

void suite_sbx_told(void)
{
    test_direct_and_cleared();
    test_one_after_another();
    test_cross_and_descend();
    test_altitude_stays();
    test_around();
    test_other_runway();
    test_return_waits();
    test_climb_or_descend();
    test_speeds();
    test_never_half();
    test_saved();
}
