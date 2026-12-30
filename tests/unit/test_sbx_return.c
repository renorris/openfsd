/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An aircraft that is on its way to somewhere else comes back to the airport of the session: by a route, a flight plan, a
 * clearance for an approach, or with `return`, from every phase of a flight. In the invented world of nav_world.h. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_names.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

#define FAR_AWAY "fp b738 350 xxdb lumi1a.lumix dct xxfa" /* XXFA is 320 miles away */

static sbx_sim *world(uint64_t seed, int data)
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

/* On the runway, ready for its clearance to take off. */
static uint32_t lined_up(sbx_sim *s, const char *add, const char *rw)
{
    uint32_t id = play_add(s, add);
    ac *c = sim_get(s, id);
    rwview v;
    T_ASSERT(c != NULL && rw_find(&s->f->g, rw, &v) == 0);
    c->nav = NAV_HEADING;
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    return id;
}

/* The owner's flight: it has just left the airport on a departure, for one that is far away. */
static uint32_t left_for(sbx_sim *s, const char *fp, double secs)
{
    uint32_t id = lined_up(s, "i l j -90 18 8000 B738", "28L");
    OK(id, fp);
    OK(id, "cto");
    play_run(s, secs);
    T_ASSERT(!play_at(s, id)->on_ground);
    return id;
}

static const fplan *plan(sbx_sim *s, uint32_t id)
{
    static fplan none;
    const ac *c = sim_get(s, id);
    return c != NULL && c->plan != NULL ? c->plan : &none;
}

static double from_field(const sbx_sim *s, uint32_t id) { return sbx_dist_nm(play_at(s, id)->pos, s->f->g.pl.o); }

/* The destination is here, for the simulation and in what everybody sees, and nothing of the old way is left. */
static void comes_here(sbx_sim *s, uint32_t id, const char *what)
{
    const fplan *p = plan(s, id);
    const ac *c = sim_get(s, id);
    size_t i;
    t_checks += 4;
    if (strcmp(play_at(s, id)->arr, "XXDB") != 0 || (p->n > 0 && strcmp(p->arr, "XXDB") != 0))
        t_fail(__FILE__, __LINE__, "%s: its destination is \"%s\", in its plan \"%s\"", what, play_at(s, id)->arr, p->arr);
    if (c->fms.cleared != 0)
        t_fail(__FILE__, __LINE__, "%s: it is cleared for %s already", what, p->app);
    if (p->app[0] != '\0' && fapp_find(s, "XXDB", p->app) == NULL)
        t_fail(__FILE__, __LINE__, "%s: it still has the approach %s of the other airport", what, p->app);
    for (i = (size_t)(c->fms.leg > 0 ? c->fms.leg : 0); i < p->n; i++)
        if (sbx_dist_nm(p->v[i].fix.pos, s->f->g.pl.o) > 100.0 && fleg_ends_at_fix(&p->v[i])) {
            t_fail(__FILE__, __LINE__, "%s: it still goes to %s, %.0f miles away", what, p->v[i].fix.id, sbx_dist_nm(p->v[i].fix.pos, s->f->g.pl.o));
            return;
        }
}

/* Lands here, within so many minutes and never farther away than that. */
static void lands(sbx_sim *s, uint32_t id, double minutes, double most_nm, const char *what)
{
    double far_nm = 0.0;
    int i;
    for (i = 0; i < (int)(minutes * 300.0); i++) {
        const sbx_ac *c = play_at(s, id);
        if (c->st == SBX_ST_LANDING)
            break;
        far_nm = fmax(far_nm, from_field(s, id));
        play_step(s);
    }
    t_checks += 2;
    if (play_at(s, id)->st != SBX_ST_LANDING)
        t_fail(__FILE__, __LINE__, "%s: it has not landed after %.0f minutes: %s", what, minutes, play_at(s, id)->status);
    if (far_nm > most_nm)
        t_fail(__FILE__, __LINE__, "%s: it was %.0f miles away", what, far_nm);
}

/* Waits here: it is still near after a long time. */
static void waits(sbx_sim *s, uint32_t id, double near_nm, const char *what)
{
    play_run(s, 1500.0);
    t_checks++;
    if (play_at(s, id)->on_ground || from_field(s, id) > near_nm)
        t_fail(__FILE__, __LINE__, "%s: after 25 minutes it is %.0f miles away: %s", what, from_field(s, id), play_at(s, id)->status);
}

/* ---- by a route, a flight plan or a clearance ------------------------------------------------------ */

static void test_routes(void)
{
    static const char *const back[] = {"rte xxdb", "rte dct xxdb", "rte xxdb dct xxdb", "rte xxdb xxdb", "fp b738 100 xxdb dct xxdb",
                                       "fp b738 100 xxdb kugan xxdb", "then xxdb", "dct xxdb"};
    size_t i;
    for (i = 0; i < sizeof back / sizeof back[0]; i++) {
        sbx_sim *s = world(1, 1);
        uint32_t id = left_for(s, FAR_AWAY, 100.0);
        T_CASE("back by a route: the airport is the new destination");
        T_EQ_STR(plan(s, id)->arr, "XXFA");
        OK(id, back[i]);
        T_ASSERT(play_lines > 0); /* that its destination is another one now, and what to say next */
        if (strncmp(back[i], "then", 4) != 0) /* that one comes behind the rest of its route */
            comes_here(s, id, back[i]);
        else
            T_EQ_STR(plan(s, id)->arr, "XXDB");
        OK(id, "app 28l");
        T_EQ_STR(plan(s, id)->arr, "XXDB");
        T_EQ_STR(plan(s, id)->app, "I28L");
        lands(s, id, 40.0, 45.0, back[i]);
        sbx_sim_free(s);
    }
}

static void test_old_way(void)
{
    sbx_sim *s = world(2, 1);
    uint32_t id = left_for(s, "fp b738 110 xxdb lumi1a.lumix dct lumix", 100.0);
    T_CASE("an approach, an arrival and its clearance for the old destination are gone");
    OK(id, "rte xxdb xxfa");
    T_EQ_STR(plan(s, id)->arr, "XXFA");
    OK(id, "rte xxdb");
    comes_here(s, id, "rte xxdb");
    T_EQ_STR(plan(s, id)->star, "");
    OK(id, "star lumi2r");
    OK(id, "app 28l");
    T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
    OK(id, "rte xxdb");
    T_EQ_INT(sim_get(s, id)->fms.cleared, 0);
    T_EQ_STR(plan(s, id)->star, "");
    waits(s, id, 30.0, "rte xxdb without a clearance");
    T_CASE("an airport that the data does not have: that is said, and there is a way back from it");
    OK(id, "rte lumix zzzz");
    T_ASSERT(strstr(play_answer, play_text(TE(sweatbox_navcmd_destination), "ZZZZ")) != NULL);
    OK(id, "rte xxdb");
    comes_here(s, id, "rte xxdb after zzzz");
    T_CASE("another airport is a destination too, and the approach there is not the one here");
    OK(id, "rte xxdk");
    T_EQ_STR(plan(s, id)->arr, "XXDK");
    T_EQ_STR(play_at(s, id)->arr, "XXDK");
    sbx_sim_free(s);
}

static void test_cleared(void)
{
    static const char *const how[] = {"app 28l", "app ils 28l", "cleared ILS runway 28L approach"};
    size_t i;
    for (i = 0; i < sizeof how / sizeof how[0]; i++) {
        sbx_sim *s = world(3, 1);
        uint32_t id = left_for(s, FAR_AWAY, 100.0);
        T_CASE("an approach clearance here, on the departure to somewhere else: it turns now");
        OK(id, how[i]);
        T_EQ_STR(plan(s, id)->arr, "XXDB");
        lands(s, id, 25.0, 32.0, how[i]);
        sbx_sim_delete_all(s);
        T_CASE("and when it was to come back here anyway");
        id = left_for(s, "fp b738 110 xxdb lumi1a.lumix lumix dct xxdb", 90.0);
        T_ASSERT(plan(s, id)->v[sim_get(s, id)->fms.leg].sec == FSEC_SID);
        OK(id, how[i]);
        T_ASSERT(plan(s, id)->v[sim_get(s, id)->fms.leg].sec != FSEC_SID);
        lands(s, id, 25.0, 32.0, how[i]);
        sbx_sim_free(s);
    }
}

static void test_vectors(void)
{
    sbx_sim *s = world(4, 1);
    uint32_t id = left_for(s, FAR_AWAY, 100.0);
    ac *c;
    int leg;
    uint32_t no;
    T_CASE("cleared by vectors, but its heading leads away: the answer says so");
    OK(id, "app 28l vectors");
    T_ASSERT(strstr(play_answer, play_text(TE(sweatbox_navcmd_app_leads_away), "ILS 28L", "I28L")) != NULL);
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j -110 14 3000 B738");
    OK(id, "fh 310");
    OK(id, "app 28l vectors");
    T_ASSERT(strstr(play_answer, play_text(TE(sweatbox_navcmd_app_vectors), "ILS 28L")) != NULL);
    sbx_sim_delete_all(s);
    T_CASE("expect ... vectors is only news");
    id = play_add(s, "i l j LUMI2R.LUMIX B738");
    c = sim_get(s, id);
    leg = c->fms.leg;
    no = c->plan->no;
    OK(id, "expect ils 28l vectors");
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_navcmd_expect_vectors), "ILS 28L", "I28L")));
    c = sim_get(s, id);
    T_ASSERT(c->nav == NAV_FMS && c->fms.leg == leg && c->plan->no == no && c->fms.cleared == 0);
    OK(id, "expect visual 28r");
    c = sim_get(s, id);
    T_ASSERT(c->nav == NAV_FMS && c->plan->no == no);
    T_CASE("and a clearance without a name is for that one");
    OK(id, "visual");
    T_EQ_STR(play_at(s, id)->runway, "28R");
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j -110 14 3000 B738");
    OK(id, "expect ils 28l vectors");
    OK(id, "fh 310");
    OK(id, "app");
    T_EQ_STR(plan(s, id)->app, "I28L");
    T_ASSERT(sim_get(s, id)->expects[0] == '\0');
    lands(s, id, 15.0, 16.0, "app after expect ... vectors");
    sbx_sim_free(s);
}

static void test_over(void)
{
    sbx_sim *s = world(5, 1);
    uint32_t id = left_for(s, "fp b738 110 xxdb lumi1a.lumix lumix dct xxdb", 90.0);
    T_CASE("dct to the airport: it stays about there, and says so");
    OK(id, "dct xxdb");
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_navcmd_direct_home), "XXDB")));
    waits(s, id, 12.0, "dct xxdb");
    sbx_sim_free(s);
}

/* ---- return ------------------------------------------------------------------------------------- */

#define SAYS(key_and_args)                                                                                               \
    do {                                                                                                                 \
        const char *want_ = (key_and_args);                                                                              \
        t_checks++;                                                                                                      \
        if (!play_like(play_said, want_))                                                                                \
            t_fail(__FILE__, __LINE__, "it said \"%s\", want \"%s\"", play_said, want_);                                 \
    } while (0)

static void test_return_far(void)
{
    static const char *const how[] = {"return", "rtb", "return to the field", "return to the airport", "clear flight plan",
                                      "come back to the airport", "return 28l", "return ils 28l", "return ils 28l gerpa",
                                      "return to the field, expect ILS runway 28L"};
    size_t i;
    for (i = 0; i < sizeof how / sizeof how[0]; i++) {
        sbx_sim *s = world(6, 1);
        uint32_t id = left_for(s, FAR_AWAY, 100.0);
        T_CASE("return: here, whatever the destination was, and it says what comes next");
        OK(id, how[i]);
        T_ASSERT(play_like(play_said, TE(sweatbox_navcmd_return_app)));
        comes_here(s, id, how[i]);
        T_EQ_STR(plan(s, id)->app, "I28L"); /* the runway it has left is the one in use */
        play_run(s, 1200.0);
        T_ASSERT(play_at(s, id)->alt_ft < 6100.0 && from_field(s, id) < 30.0);
        OK(id, "app");
        lands(s, id, 25.0, 32.0, how[i]);
        sbx_sim_free(s);
    }
}

static void test_return_phases(void)
{
    sbx_sim *s = world(7, 1);
    uint32_t id;
    T_CASE("return: on the ground there is nothing to bring back");
    id = lined_up(s, "i l j -90 18 8000 B738", "28L");
    NO(id, "return", TE(sweatbox_navcmd_return_ground));
    OK(id, FAR_AWAY);
    OK(id, "cto");
    play_run(s, 0.2);
    T_CASE("return: on its take-off roll, it takes off first");
    play_run(s, 12.0);
    T_EQ_INT((int)play_at(s, id)->st, SBX_ST_TAKEOFF);
    OK(id, "return");
    T_ASSERT(strstr(play_answer, TE(sweatbox_navcmd_return_first)) != NULL);
    OK(id, "return"); /* twice: only once to come */
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 1);
    play_run(s, 80.0);
    T_EQ_INT((int)sbx_sim_told_later(s, id, NULL, NULL), 0);
    comes_here(s, id, "return on the runway");
    T_EQ_STR(plan(s, id)->app, "I28L");
    waits(s, id, 30.0, "return on the runway");
    OK(id, "app");
    lands(s, id, 25.0, 32.0, "return on the runway");
    sbx_sim_delete_all(s);

    T_CASE("return: high and far away: down in time, and it waits");
    id = play_add(s, "i l j LUMIX FL350 B738");
    OK(id, "fp b738 350 xxdk lumix dct xxfa");
    play_run(s, 300.0);
    OK(id, "return");
    comes_here(s, id, "return from far away");
    waits(s, id, 40.0, "return from far away");
    T_ASSERT(play_at(s, id)->alt_ft < 8000.0);
    OK(id, "app");
    lands(s, id, 25.0, 45.0, "return from far away");
    sbx_sim_delete_all(s);

    T_CASE("return: out of a hold, to another runway");
    id = play_add(s, "i l j LUMIX 9000 B738");
    OK(id, "hfix lumix");
    play_run(s, 400.0);
    OK(id, "return 10l");
    T_EQ_STR(plan(s, id)->rwy_arr, "10L");
    OK(id, "app");
    lands(s, id, 45.0, 60.0, "return out of a hold");
    sbx_sim_delete_all(s);

    T_CASE("return: on an approach here it comes already");
    id = play_add(s, "i l j LUMI2R.LUMIX B738");
    OK(id, "app 28l");
    play_run(s, 5.0);
    OK(id, "return");
    SAYS(play_text(TE(sweatbox_navcmd_return_cleared), "ILS 28L"));
    T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
    OK(id, "return 10r");
    T_EQ_INT(sim_get(s, id)->fms.cleared, 0);
    T_EQ_STR(plan(s, id)->rwy_arr, "10R");
    sbx_sim_delete_all(s);

    T_CASE("return: what it does not know is refused, and nothing has changed");
    id = play_add(s, "i l j LUMI2R.LUMIX B738");
    NO(id, "return 99", "");
    NO(id, "return ils 34", "");
    NO(id, "return dub", "");
    NO(id, "return 28l straight", "");
    T_EQ_STR(plan(s, id)->star, "LUMI2R");
    sbx_sim_free(s);
}

static void test_return_by_sight(void)
{
    sbx_sim *s = world(8, 1);
    uint32_t id = play_add(s, "v s p -200 8 2500 C172");
    T_CASE("return: VFR goes to the downwind and lands");
    OK(id, "return");
    T_ASSERT(play_like(play_said, TE(sweatbox_navcmd_return_left)) || play_like(play_said, TE(sweatbox_navcmd_return_right)));
    lands(s, id, 20.0, 12.0, "VFR");
    sbx_sim_delete_all(s);
    T_CASE("return: in the pattern it comes already");
    id = play_add(s, "v s p -200 8 2500 C172");
    OK(id, "eld 28l");
    play_run(s, 120.0);
    OK(id, "return");
    SAYS(play_text(TE(sweatbox_navcmd_return_lands), "28L"));
    lands(s, id, 20.0, 12.0, "in the pattern");
    sbx_sim_delete_all(s);
    T_CASE("return: a helicopter too");
    id = play_add(s, "v s h -100 6 1500 H60");
    OK(id, "return");
    lands(s, id, 20.0, 10.0, "a helicopter");
    sbx_sim_delete_all(s);
    T_CASE("return: on final");
    id = play_add(s, "i l j 28r 3");
    play_run(s, 5.0);
    OK(id, "return");
    SAYS(play_text(TE(sweatbox_navcmd_return_final), "28R"));
    lands(s, id, 5.0, 5.0, "on final");
    sbx_sim_free(s);
}

static void test_return_no_data(void)
{
    sbx_sim *s = world(9, 0);
    uint32_t id = lined_up(s, "i l j -90 18 8000 B738", "28L");
    T_CASE("return: without navigation data it waits over the airport");
    OK(id, "cto");
    play_run(s, 240.0);
    OK(id, "return");
    T_ASSERT(play_like(play_said, TE(sweatbox_navcmd_return_over)));
    waits(s, id, 12.0, "without data");
    OK(id, "app 28l");
    lands(s, id, 25.0, 30.0, "without data");
    sbx_sim_free(s);
}

/* ---- names -------------------------------------------------------------------------------------- */

static void test_names(void)
{
    sbx_sim *s = world(10, 1);
    uint32_t id = play_add(s, "i l j -90 18 8000 B738");
    sbx_names n;
    T_CASE("every procedure by every name under which it is shown");
    sbx_names_try(s, id, &n);
    t_checks += (int)n.commands;
    T_ASSERT(n.approaches >= 10 && n.transitions >= 10 && n.commands >= 400);
    if (n.wrong > 0)
        t_fail(__FILE__, __LINE__, "%u of %u commands were not understood, the first: %s", n.wrong, n.commands, n.first);
    T_CASE("and the one that began it");
    OK(id, "expect r28lz gerpa");
    OK(id, "app r28lz gerpa");
    OK(id, "ptac 250 3000 r28lz");
    OK(id, "chart r28lz gerpa");
    NO(id, "app r28lz nowhere", "");
    sbx_sim_free(s);
}

/* The invented world with what real data has as well: transitions whose names are words of the commands, or one letter, and an
 * ILS to runway 28L at XXFA too, and an approach that only XXFA has. */
static const sbx_nav *hard_world(void)
{
    static const char *const words[] = {"TO", "V", "LAND", "AT", "VIA", "RIGHT", "RNAV"};
    static const char *const id[] = {"I28L", "R28LZ"};
    const sbx_nav *plain = nav_world(), *n = NULL;
    sbx_navb *b = sbx_navb_new();
    sbx_navb_cut cut;
    char err[200] = "";
    size_t i, k;
    int bad;
    T_ASSERT(plain != NULL && b != NULL);
    bad = nav_world_fill(b);
    for (i = 0; i < sizeof words / sizeof words[0]; i++) {
        sbx_nav_pt p = *sbx_nav_point(plain, sbx_nav_airport(plain, "XXDB"));
        sbx_pt at = sbx_offset(p.pos, 60.0 + 10.0 * (double)i, 25.0);
        memset(&p, 0, sizeof p);
        snprintf(p.id, sizeof p.id, "%s", words[i]);
        snprintf(p.region, sizeof p.region, "XX");
        p.kind = SBX_NV_FIX;
        p.pos = at;
        p.var = NAN;
        bad |= sbx_navb_point(b, &p);
        for (k = 0; k < 2; k++) { /* from there to where the final begins, like GERPA */
            const sbx_nav_route *r = sbx_nav_route_find(plain, "XXDB", SBX_NP_APPROACH, id[k], SBX_NR_TRANSITION, "GERPA");
            const sbx_nav_pt *to = r != NULL ? sbx_nav_point(plain, r->leg[r->nleg - 1].fix) : NULL;
            sbx_navb_leg l[2];
            T_ASSERT(to != NULL);
            memset(l, 0, sizeof l);
            l[0].leg = r->leg[0];
            l[1].leg = r->leg[r->nleg - 1];
            snprintf(l[0].fix.id, sizeof l[0].fix.id, "%s", words[i]);
            snprintf(l[1].fix.id, sizeof l[1].fix.id, "%s", to->id);
            snprintf(l[1].fix.apt, sizeof l[1].fix.apt, "XXDB");
            bad |= sbx_navb_route(b, "XXDB", SBX_NP_APPROACH, id[k], SBX_NR_TRANSITION, words[i], "28L", id[k][0], l, 2);
        }
    }
    {
        sbx_navb_leg l[2];
        memset(l, 0, sizeof l);
        for (i = 0; i < 2; i++) {
            snprintf(l[i].fix.id, sizeof l[i].fix.id, "%s", i == 0 ? "FA101" : "28L");
            snprintf(l[i].fix.apt, sizeof l[i].fix.apt, "XXFA");
            l[i].fix.kind = i == 0 ? SBX_NV_FIX : SBX_NV_RUNWAY;
            l[i].leg.term = i == 0 ? SBX_PT_IF : SBX_PT_TF;
            l[i].leg.theta = l[i].leg.rho = l[i].leg.course = l[i].leg.dist = -1;
            l[i].leg.alt = i == 0 ? SBX_ALT_ABOVE : SBX_ALT_AT;
            l[i].leg.alt1 = i == 0 ? 3000 : 50;
            l[i].leg.flags = i == 0 ? SBX_NL_IF | SBX_NL_FAF : SBX_NL_MAP;
        }
        bad |= sbx_navb_route(b, "XXFA", SBX_NP_APPROACH, "I28L", SBX_NR_FINAL, "", "28L", 'I', l, 2);
        bad |= sbx_navb_route(b, "XXFA", SBX_NP_APPROACH, "R28LX", SBX_NR_FINAL, "", "28L", 'R', l, 2);
    }
    memset(&cut, 0, sizeof cut);
    cut.icao = "XXDB";
    if (bad == 0 && sbx_navb_make(b, &cut, &n, NULL, TEXT_ENGLISH, err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "hard_world: %s", err);
    sbx_navb_free(b);
    sbx_nav_drop(plain);
    return n;
}

static void test_hard_names(void)
{
    sbx_sim *s = world(13, 0);
    const sbx_nav *n = hard_world();
    uint32_t id;
    sbx_names v;
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "hard");
    sbx_nav_drop(n);
    id = play_add(s, "i l j -90 18 8000 B738");
    T_CASE("transitions with the names of words, and of one letter");
    OK(id, "app i28l v");
    T_EQ_STR(plan(s, id)->app_trans, "V");
    OK(id, "app ils 28l to");
    T_EQ_STR(plan(s, id)->app_trans, "TO");
    OK(id, "expect r28lz land");
    T_EQ_STR(plan(s, id)->app_trans, "LAND");
    sbx_names_try(s, id, &v);
    t_checks += (int)v.commands;
    T_ASSERT(v.transitions >= 24);
    if (v.wrong > 0)
        t_fail(__FILE__, __LINE__, "%u of %u commands were not understood, the first: %s", v.wrong, v.commands, v.first);
    sbx_sim_free(s);
}

/* As it happened to an instructor: it was cleared for the approach at its destination. */
static void test_same_approach(void)
{
    static const char *const back[] = {"rte xxdb", "fp b738 100 xxdb dct xxdb", "dct xxdb", "return"};
    const sbx_nav *n = hard_world();
    size_t i;
    T_ASSERT(n != NULL);
    for (i = 0; i < sizeof back / sizeof back[0]; i++) {
        sbx_sim *s = world(14, 0);
        uint32_t id;
        sbx_sim_set_nav(s, n, "hard");
        T_CASE("cleared for an approach at the destination, and then back: nothing of it is left");
        id = left_for(s, "fp b738 350 xxdk lumi1a.lumix dct xxfa", 100.0);
        OK(id, "rte lumix fa101 xxfa");
        OK(id, "dct kugan"); /* told: a flight plan leaves that, and goes on behind it */
        OK(id, "app r28lx");
        T_EQ_STR(plan(s, id)->arr, "XXFA");
        T_EQ_STR(plan(s, id)->app, "R28LX");
        T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
        OK(id, back[i]);
        comes_here(s, id, back[i]);
        T_EQ_STR(plan(s, id)->dep, strncmp(back[i], "fp", 2) == 0 ? "XXDB" : "XXDK"); /* where it came from has not changed */
        OK(id, "app 28l");
        T_EQ_STR(plan(s, id)->arr, "XXDB");
        lands(s, id, 40.0, 45.0, back[i]);
        sbx_sim_free(s);
    }
    {
        sbx_sim *s = world(15, 0);
        uint32_t id;
        sbx_sim_set_nav(s, n, "hard");
        T_CASE("and when it goes back only behind a fix");
        id = left_for(s, "fp b738 350 xxdb lumi1a.lumix dct fa101 xxfa", 100.0);
        OK(id, "expect r28lx");
        T_EQ_STR(plan(s, id)->arr, "XXFA");
        T_EQ_STR(plan(s, id)->app, "R28LX");
        OK(id, "then after lumix xxdb");
        T_EQ_STR(plan(s, id)->arr, "XXDB");
        T_EQ_STR(plan(s, id)->app, "");
        comes_here(s, id, "then after lumix xxdb");
        T_CASE("both have an approach of that name: the one that is nearer");
        OK(id, "rte lumix dct fa101 xxfa");
        OK(id, "app i28l");
        T_EQ_STR(plan(s, id)->arr, "XXDB");
        T_CASE("and the other way round, out of the hold of an approach here: that clearance is over too");
        OK(id, "app i28l xdb");
        for (i = 0; i < 9000 && !(sim_get(s, id)->fms.hold_n > 0 && fms_told_leg(sim_get(s, id))); i++)
            play_step(s);
        T_EQ_INT(sim_get(s, id)->fms.cleared, 1);
        T_ASSERT(fms_told_leg(sim_get(s, id)));
        OK(id, "fp b738 350 xxdb lumix dct xxfa");
        T_EQ_STR(plan(s, id)->arr, "XXFA");
        T_EQ_INT(sim_get(s, id)->fms.cleared, 0);
        sbx_sim_free(s);
    }
    sbx_nav_drop(n);
}

static void test_saved(void)
{
    sbx_sim *s = world(11, 1), *t = world(12, 1);
    uint32_t id = left_for(s, FAR_AWAY, 100.0);
    char err[200] = "";
    buf b;
    int was, now;
    T_CASE("a saved session remembers what a controller has said");
    OK(id, "contact tower 118.6");
    OK(id, "expect ils 10r vectors");
    OK(id, "return 28l");
    buf_init(&b, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&b), err, sizeof err), 0);
    was = sim_get(s, id)->from_rw;
    now = sim_get(t, id)->from_rw;
    T_ASSERT(was > 0 && now > 0); /* the same runway, which can have another number now */
    T_EQ_STR(rw_name(&t->f->g, (now - 1) / 2, (now - 1) % 2), rw_name(&s->f->g, (was - 1) / 2, (was - 1) % 2));
    T_EQ_STR(play_at(t, id)->contact, "TOWER 118.6");
    T_EQ_INT((int)play_at(t, id)->contact_khz, 118600);
    buf_free(&b);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

void suite_sbx_return(void)
{
    test_routes();
    test_old_way();
    test_cleared();
    test_vectors();
    test_over();
    test_return_far();
    test_return_phases();
    test_return_by_sight();
    test_return_no_data();
    test_names();
    test_hard_names();
    test_same_approach();
    test_saved();
}
