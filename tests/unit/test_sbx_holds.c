/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Nobody comes onto a runway before it was let on, whatever it was told to taxi along, each time and from everywhere:
 * the holds of way.c, and what ground.c and obey.c do with them. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"

/* 09/27 and 18/36 cross. A leaves 09 before the crossing and goes over 18/36 to the east side, D ends on 18/36. C leaves 09 beyond it.
 * E and H cross 18/36 in the north; F joins them in the east, G in the west. J is by itself in the grass, west of 18/36. */
static const char XCRS[] = "icao=XCRS\nmagnetic variation=0\nfield elevation=100\npattern elevation=1100\npattern size=1\n"
                           "initial climb props=3000\ninitial climb jets=5000\nregistration=E\n"
                           "[RUNWAY 09/27]\n53.0 -6.045\n53.0 -5.99\n[RUNWAY 18/36]\n53.012 -6.0028\n52.988 -6.0028\n"
                           "[TAXIWAY A]\n53.0 -6.007\n53.0005 -6.004\n53.0005 -5.998\n53.003 -5.998\n"
                           "[TAXIWAY D]\n53.0 -6.012\n52.9995 -6.0085\n52.9995 -6.0028\n"
                           "[TAXIWAY C]\n53.0 -5.996\n52.997 -5.994\n52.997 -5.992\n"
                           "[TAXIWAY E]\n53.006 -6.006\n53.006 -5.998\n[TAXIWAY H]\n53.003 -6.006\n53.003 -5.998\n"
                           "[TAXIWAY F]\n53.006 -5.998\n53.003 -5.998\n[TAXIWAY G]\n53.006 -6.006\n53.003 -6.006\n"
                           "[TAXIWAY K]\n53.009 -5.998\n53.006 -5.998\n[TAXIWAY L]\n53.0115 -6.0028\n53.0115 -5.998\n53.009 -5.998\n"
                           "[TAXIWAY J]\n53.0045 -6.005\n53.004 -6.005\n"
                           "[PARKING W1]\n53.0065 -6.006\n[PARKING W2]\n53.0025 -6.006\n[PARKING E1]\n53.003 -5.9972\n";

static sbx_sim *begin(void)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(sbx_apt_read(slice_cstr(XCRS), &a, NULL), 0);
    (void)sbx_apt_join(&a, -1); /* as the server does */
    s = play_start_on(&a, 4);
    sbx_apt_free(&a);
    return s;
}

/* Is any of it on that runway? */
static int on_runway(sbx_sim *s, uint32_t id, const char *name)
{
    const ac *c = sim_get(s, id);
    rwview v;
    int k;
    T_EQ_INT(rw_find(&s->f->g, name, &v), 0);
    for (k = -1; k <= 1; k++) {
        xy p = xy_go(c->p, c->pub.hdg, k * c->t->length_ft / 2.0);
        if (fabs(rw_w(&v, p)) <= v.half && rw_u(&v, p) >= 0.0 && rw_u(&v, p) <= v.len)
            return 1;
    }
    return 0;
}

/* It taxies until it holds short of that runway, without having been on it. */
static void stops_at(sbx_sim *s, uint32_t id, const char *name, const char *rw, int line)
{
    int i, on = 0;
    for (i = 0; i < 5 * 900 && play_at(s, id)->st != SBX_ST_HOLD_SHORT; i++) {
        play_step(s);
        on |= on_runway(s, id, rw);
    }
    t_checks++;
    if (on || strcmp(play_at(s, id)->hold_short, name) != 0)
        t_fail(__FILE__, line, "%s runway %s: \"%s\", want it to hold short of %s", on ? "it was on" : "not on", rw, play_at(s, id)->status, name);
}
#define STOPS(id, name) stops_at(s, (id), (name), (name), __LINE__)

/* It goes over that runway without a stop, to its end or a stand. */
static void goes_over(sbx_sim *s, uint32_t id, const char *rw, int line)
{
    int i, on = 0;
    for (i = 0; i < 5 * 900; i++) {
        int st = (int)play_at(s, id)->st;
        if (st == SBX_ST_HOLD_SHORT || st == SBX_ST_PARKED || st == SBX_ST_HOLD || st == SBX_ST_CLEAR || (on && !on_runway(s, id, rw)))
            break;
        play_step(s);
        on |= on_runway(s, id, rw);
    }
    t_checks++;
    if (!on || play_at(s, id)->st == SBX_ST_HOLD_SHORT)
        t_fail(__FILE__, line, "%s runway %s: \"%s\", want it to go over that", on ? "on" : "not on", rw, play_at(s, id)->status);
}
#define OVER(id, rw) goes_over(s, (id), (rw), __LINE__)

static void on_the_way(void)
{
    sbx_sim *s = begin(), *o;
    uint32_t id;
    char err[200];
    buf b;

    T_CASE("the taxiways are named: it holds short of the runway all the same");
    id = play_add(s, "v s p @W1 C172");
    OK(id, "taxi e");
    T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via_hold), "E", "18"));
    STOPS(id, "18");
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_YOU);
    play_run(s, 60);
    T_ASSERT(!on_runway(s, id, "18") && play_at(s, id)->gs_kt < 0.1);
    OK(id, "res");
    T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via), "E")); /* it holds short of nothing any more */
    OVER(id, "18");
    UNTIL(id, SBX_ST_HOLD, 300);
    NO(id, "cross 18", play_text(TE(sweatbox_refused_cross_not_there), "18"));

    T_CASE("over the same runway twice: let on once, it holds the second time");
    OK(id, "taxi e g h f");
    T_ASSERT(sim_get(s, id)->way->nhold == 2);
    OK(id, "cross 36"); /* the first time, while it taxies */
    T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via_hold), "E G H F", "18"));
    OVER(id, "18");
    STOPS(id, "18");
    buf_init(&b, 4u << 20); /* a session that is saved there knows that the first is behind it */
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    o = begin();
    T_EQ_INT(sbx_sim_load(o, buf_slice(&b), err, sizeof err), 0);
    buf_free(&b);
    T_EQ_STR(play_at(o, id)->todo, play_at(s, id)->todo);
    T_EQ_INT(sim_get(o, id)->held, sim_get(s, id)->held);
    sbx_sim_free(o);
    OK(id, "cross 18");
    OVER(id, "18");
    UNTIL(id, SBX_ST_HOLD, 300);

    T_CASE("said twice in the instruction, it goes over it both times");
    T_EQ_INT(play_say(s, id, "taxi e g h, cross 18, cross 18"), 0);
    T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via), "E G H"));
    OVER(id, "18");
    OVER(id, "18");
    UNTIL(id, SBX_ST_HOLD, 300);
    sbx_sim_delete_all(s);

    T_CASE("over the runway that it departs from, to its other side: once to cross it, once before the take-off");
    id = play_add(s, "v s p @W1 C172");
    OK(id, "taxi e k l 18");
    STOPS(id, "18");
    NO(id, "pos", play_text(TE(sweatbox_refused_pos_not_there), "18", "18"));
    OK(id, "cto"); /* that is for later, and lets it cross nothing */
    play_run(s, 30);
    T_ASSERT(!on_runway(s, id, "18"));
    OK(id, "ctoc");
    OK(id, "cross 18");
    OVER(id, "18");
    STOPS(id, "18");
    NO(id, "cross 18", TE(sweatbox_refused_at_departure_runway));
    NO(id, "res", TE(sweatbox_refused_at_departure_runway));
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 200);
    sbx_sim_delete_all(s);

    T_CASE("along a line that somebody has drawn");
    id = play_add(s, "v s p @W2 C172");
    OK(id, "taxi 53.0020/-6.0050 53.0020/-5.9990");
    T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via_hold), TE(sweatbox_todo_points), "18"));
    STOPS(id, "18");
    OK(id, "cross 18");
    OVER(id, "18");
    sbx_sim_delete_all(s);

    T_CASE("to a taxiway behind its stand, over a runway: it is not pushed over that, tail first");
    id = play_add(s, "i l j @E1 A320");
    OK(id, "taxi j");
    STOPS(id, "18");
    OK(id, "cross 18");
    OVER(id, "18");
    sbx_sim_free(s);
}

/* "cross" is part of what is said: before `taxi`, after it, or later. */
static void in_one_line(void)
{
    static const char *const SAID[] = {"taxi e f @e1, cross 18", "taxi e f @e1 cross 18", "cross runway 18, taxi to stand E1 via E, F",
                                       "taxi e f @e1; cross 36", "taxi to stand E1 via E, F, cross runway 18"};
    sbx_sim *s = begin();
    uint32_t id;
    size_t i;
    for (i = 0; i < sizeof SAID / sizeof SAID[0]; i++) {
        T_CASE(SAID[i]);
        id = play_add(s, "v s p @W1 C172");
        if (i == 2) { /* there has to be something to cross when it is said */
            OK(id, "taxi e");
            play_run(s, 2);
        }
        T_EQ_INT(play_say(s, id, SAID[i]), 0);
        T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_to_via), "@E1", "E F"));
        OVER(id, "18");
        UNTIL(id, SBX_ST_PARKED, 400);
        sbx_sim_delete_all(s);
    }

    T_CASE("cross one, hold short of it after all");
    id = play_add(s, "v s p @W1 C172");
    T_EQ_INT(play_say(s, id, "taxi e f @e1, cross 18"), 0);
    play_run(s, 5);
    OK(id, "hs 36");
    STOPS(id, "18");
    sbx_sim_delete_all(s);

    T_CASE("cross, and nothing to cross");
    id = play_add(s, "v s p @W1 C172");
    OK(id, "taxi g cross 18"); /* it goes, and the answer says so */
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_route_not_crossed), "18")));
    NO(id, "taxi g cross", TE(sweatbox_refused_cross_what));
    NO(id, "taxi g cross zz", "");
    NO(id, "taxi e cross f", play_text(TE(sweatbox_route_no_runway), "F"));
    sbx_sim_delete_all(s);

    T_CASE("another way in a later line: what it was let on before counts for the old one only");
    id = play_add(s, "v s p @W1 C172");
    T_EQ_INT(play_say(s, id, "taxi e f @e1, cross 18"), 0);
    play_run(s, 5);
    T_EQ_INT(play_say(s, id, "taxi e k"), 0);
    STOPS(id, "18");
    sbx_sim_free(s);
}

/* Let onto the runway, past the line and not on it yet, it gets another way. */
static void on_its_way_on(void)
{
    sbx_sim *s = begin();
    static const char *const TYPES[] = {"C172", "A320"};
    uint32_t id;
    size_t i;
    int k;
    for (i = 0; i < 2; i++) {
        char add[40];
        const ac *c;
        T_CASE("let on, past its line, and then another way: it does not stop again");
        snprintf(add, sizeof add, "v s p @W1 %s", TYPES[i]);
        id = play_add(s, add);
        OK(id, "taxi e f h");
        STOPS(id, "18");
        OK(id, "cross 18");
        T_EQ_INT(play_say(s, id, "taxi e k"), 0); /* at the line, not a foot further */
        T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via), "E K"));
        c = sim_get(s, id);
        for (k = 0; k < 5 * 60 && c->s < c->way->hold[0].at - 25.0; k++)
            play_step(s);
        T_ASSERT(!on_runway(s, id, "18") && play_at(s, id)->gs_kt > 1.0);
        T_EQ_INT(play_say(s, id, "taxi e f h g"), 0);
        T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_todo_taxi_via_hold), "E F H G", "18")); /* only of the second time */
        OVER(id, "18");
        STOPS(id, "18");
        sbx_sim_delete_all(s);
    }

    T_CASE("not let on: at the line, another way changes nothing");
    id = play_add(s, "v s p @W1 C172");
    OK(id, "taxi e f h");
    STOPS(id, "18");
    T_EQ_INT(play_say(s, id, "taxi e k"), 0);
    play_run(s, 30);
    T_ASSERT(!on_runway(s, id, "18"));
    T_EQ_STR(play_at(s, id)->hold_short, "18");
    sbx_sim_free(s);
}

/* The way off the runway leads over another one. */
static void after_landing(void)
{
    sbx_sim *s = begin(), *o;
    uint32_t id;
    int i;
    char err[200];
    buf b;

    T_CASE("landed: the way off leads over another runway, and it holds short of that");
    id = play_add(s, "v s p 9 5 C172");
    OK(id, "exit a");
    UNTIL(id, SBX_ST_LANDING, 400);
    STOPS(id, "18");
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_YOU);
    T_EQ_INT(sim_get(s, id)->way->req.kind, W_EXIT);
    play_run(s, 60);
    T_ASSERT(!on_runway(s, id, "18"));
    buf_init(&b, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    o = begin();
    T_EQ_INT(sbx_sim_load(o, buf_slice(&b), err, sizeof err), 0);
    buf_free(&b);
    T_EQ_STR(play_at(o, id)->status, play_at(s, id)->status);
    sbx_sim_free(o);
    OK(id, "res");
    OVER(id, "18");
    UNTIL(id, SBX_ST_CLEAR, 200);
    T_ASSERT(!on_runway(s, id, "18") && !on_runway(s, id, "9"));
    sbx_sim_delete_all(s);

    T_CASE("then taxi: the hold stays, and it goes on when it is let on");
    id = play_add(s, "v s p 9 5 C172");
    OK(id, "exit a");
    UNTIL(id, SBX_ST_LANDING, 400);
    OK(id, "taxi a f @e1");
    STOPS(id, "18");
    OK(id, "cross 18");
    OVER(id, "18");
    UNTIL(id, SBX_ST_PARKED, 400);
    sbx_sim_delete_all(s);

    T_CASE("taxi there, cross that, in one line: on final, on the landing roll and on its way off");
    for (i = 0; i < 9; i++) {
        static const char *const ADD[] = {"v s p 9 5 C172", "i l j 9 5 A320", "i m t 9 5 AT76"};
        static const int WHEN[] = {SBX_ST_FINAL, SBX_ST_LANDING, SBX_ST_CLEARING};
        id = play_add(s, ADD[i % 3]);
        OK(id, "exit a");
        UNTIL(id, WHEN[i / 3], 600);
        T_EQ_INT(play_say(s, id, "taxi a f @e1, cross 18"), 0);
        OVER(id, "18");
        UNTIL(id, SBX_ST_PARKED, 400);
        sbx_sim_delete_all(s);
    }

    T_CASE("nobody said where: it takes the way off that leads over no other runway");
    id = play_add(s, "v s p 9 5 C172");
    UNTIL(id, SBX_ST_LANDING, 400);
    UNTIL(id, SBX_ST_CLEAR, 400);
    T_EQ_STR(play_at(s, id)->on, "C");
    sbx_sim_delete_all(s);

    T_CASE("the way off ends on the other runway: it goes on only with a route");
    id = play_add(s, "v s p 9 5 C172");
    OK(id, "exit d");
    UNTIL(id, SBX_ST_LANDING, 400);
    STOPS(id, "18");
    NO(id, "cross 18", play_text(TE(sweatbox_refused_cross_no_way), "18", "18"));
    NO(id, "res", play_text(TE(sweatbox_refused_cross_no_way), "18", "18"));
    play_run(s, 20);
    T_ASSERT(!on_runway(s, id, "18"));
    T_EQ_INT(play_say(s, id, "taxi d 18 h f, cross 18"), 0);
    STOPS(id, "9"); /* the runway that it landed on is one like all others now */
    OK(id, "cross 27");
    UNTIL(id, SBX_ST_HOLD, 600);
    T_EQ_STR(play_at(s, id)->on, "F");
    sbx_sim_free(s);
}

/* While the tug has it, `cross` is for the way after that. */
static void pushed_back(void)
{
    sbx_sim *s = play_start(5);
    uint32_t id = play_add(s, "i l j @101 A320");
    T_CASE("pushed back: taxi, and cross while the tug has it");
    OK(id, "push");
    play_run(s, 5);
    OK(id, "taxi f m @GA10");
    play_run(s, 3);
    NO(id, "cross 28L", "");
    T_EQ_INT(play_say(s, id, "cross 16"), 0);
    OVER(id, "16");
    UNTIL(id, SBX_ST_PARKED, 600);
    sbx_sim_delete_all(s);

    T_CASE("and hold short of it after all, before it has begun to taxi");
    id = play_add(s, "i l j @101 A320");
    OK(id, "push");
    play_run(s, 5);
    T_EQ_INT(play_say(s, id, "taxi f m @GA10, cross 16"), 0);
    play_run(s, 3);
    OK(id, "hs 16");
    STOPS(id, "34");
    sbx_sim_free(s);
}

void suite_sbx_holds(void)
{
    sbx_check_init(&play_check);
    on_the_way();
    in_one_line();
    on_its_way_on();
    after_landing();
    pushed_back();
    T_CASE("the checks after every step");
    if (play_check.bad)
        printf("%s\n", play_check.first);
    T_EQ_INT(play_check.bad, 0);
}
