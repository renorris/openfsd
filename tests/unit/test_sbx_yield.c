/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What is told to an aircraft that taxies already: "hold short of 16", "give way to EIN123", "follow EIN123", and a taxi
 * instruction that begins with the runway (src/sweatbox/ground.c, way.c, giveway.c). sbx_check.c looks at every step. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"

static uint64_t dice;
static unsigned rnd(unsigned n)
{
    dice ^= dice << 13;
    dice ^= dice >> 7;
    dice ^= dice << 17;
    return (unsigned)((dice >> 11) % n);
}

/* All that is said in one line, as a window sends it. How many of its commands were refused. */
static int say_line(sbx_sim *s, uint32_t id, const char *line)
{
    char one[900];
    const char *p = line;
    int no = 0;
    while ((p = sbx_cmd_split(p, one, sizeof one)) != NULL || one[0] != '\0') {
        no += one[0] != '\0' && play_cmd(s, id, one) != 0;
        if (p == NULL)
            break;
    }
    return no;
}

/* Steps until it stands at a line: which one, "" none within that time. */
static const char *next_stop(sbx_sim *s, uint32_t id, double secs)
{
    return play_until(s, id, SBX_ST_HOLD_SHORT, secs) ? play_at(s, id)->hold_short : "";
}

/* Is all of the aircraft before that line? */
static int is_before(sbx_sim *s, uint32_t id, const char *name)
{
    const ac *c = sim_get(s, id);
    unsigned i;
    for (i = 0; c->way != NULL && i < c->way->nhold; i++)
        if (strcmp(c->way->hold[i].name, name) == 0)
            return c->s <= c->way->hold[i].s + 1.0;
    return 0;
}

static void test_hold_short(void)
{
    static const char *const AT_B[] = {"hold short of b", "hold short of taxiway B", "hs b", "hold at b", "hold short b", "hold b"};
    sbx_sim *s = play_start(5);
    uint32_t id;
    size_t i;
    char todo[200];
    for (i = 0; i < sizeof AT_B / sizeof AT_B[0]; i++) {
        T_CASE(AT_B[i]);
        id = play_add(s, "v s p @GA1 C172");
        OK(id, "taxi g1 m f b b7 28l");
        play_run(s, 50);
        snprintf(todo, sizeof todo, "%s", play_at(s, id)->todo);
        T_EQ_INT(say_line(s, id, AT_B[i]), 0);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI); /* it goes on */
        T_ASSERT(play_at(s, id)->gs_kt > 5.0);
        T_ASSERT(strncmp(play_at(s, id)->todo, todo, strlen(todo)) == 0); /* along the same way */
        T_EQ_STR(next_stop(s, id, 600), "B");
        T_ASSERT(is_before(s, id, "B"));
        T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_YOU);
        OK(id, i % 2 == 0 ? "res" : "cross b");
        T_EQ_STR(next_stop(s, id, 900), "28L");
        sbx_sim_delete_all(s);
    }

    T_CASE("hold short: what cannot be, and nothing changes then");
    id = play_add(s, "v s p @GA1 C172");
    NO(id, "hold short of b", TE(sweatbox_refused_not_taxiing));
    OK(id, "taxi g1 m f b b7 28l");
    play_run(s, 60);
    snprintf(todo, sizeof todo, "%s", play_at(s, id)->todo);
    NO(id, "hold short of n", play_text(TE(sweatbox_refused_hs_not_there), "N"));
    NO(id, "hs 10l", play_text(TE(sweatbox_refused_hs_not_there), "10L"));
    NO(id, "hs zz", "");
    for (i = 0; i < 4000 && strcmp(play_at(s, id)->on, "F") != 0; i++)
        play_step(s);
    NO(id, "hold short of m", play_text(TE(sweatbox_refused_hs_behind), "M"));
    T_EQ_STR(play_at(s, id)->todo, todo);
    { /* so near that it cannot stop any more */
        const ac *c = sim_get(s, id);
        size_t k, wi = 0;
        way *w = way_keep(c->way);
        double at = 0.0;
        OK(id, "hs b");
        for (k = 0; k < c->way->nhold; k++)
            if (strcmp(c->way->hold[k].name, "B") == 0)
                at = c->way->hold[k].s;
        T_ASSERT(at > 0.0);
        OK(id, "cross b");
        for (k = 0; k < 4000 && sim_get(s, id)->s < at - 12.0; k++)
            play_step(s);
        NO(id, "hs b", play_text(TE(sweatbox_refused_hs_near), "B"));
        T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
        T_ASSERT(sbx_xy_dist(way_xy(w, 0.0, &wi), way_xy(sim_get(s, id)->way, 0.0, &wi)) < 0.01);
        way_drop(w);
    }

    T_CASE("hold, hold position and stop: right here, as ever");
    OK(id, "hold position");
    UNTIL(id, SBX_ST_HOLD, 30);
    OK(id, "res");
    OK(id, "stop");
    UNTIL(id, SBX_ST_HOLD, 30);
    sbx_sim_free(s);
}

static void test_hold_short_alone(void)
{
    sbx_sim *s = play_start(5);
    uint32_t id;
    T_CASE("hold short, and nothing else: of the next runway");
    id = play_add(s, "v s p @GA4 C172");
    OK(id, "taxi g1 m f b b7 28l");
    play_run(s, 30);
    OK(id, "cto");
    OK(id, "hs"); /* that was about the take-off, as ever */
    T_ASSERT(!play_at(s, id)->cleared_takeoff);
    NO(id, "hs", TE(sweatbox_refused_hs_when));
    T_EQ_INT(say_line(s, id, "hold short"), 0);
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_short_of), "16"));
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    T_EQ_STR(next_stop(s, id, 600), "16"); /* M crosses it, and it would not have stopped */
    T_EQ_INT(say_line(s, id, "hold short"), 1);
    OK(id, "res");
    play_run(s, 60);
    OK(id, "hold short");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_short_of), "28L"));

    T_CASE("hold short, and nothing else, without a runway: it stops");
    OK(id, "taxi f b");
    OK(id, "hold short");
    T_EQ_STR(play_said, TE(sweatbox_answer_short_here));
    UNTIL(id, SBX_ST_HOLD, 60);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_HELD);
    OK(id, "res");
    sbx_sim_free(s);
}

static void test_hold_short_later(void)
{
    sbx_apt a;
    sbx_sim *s = play_start(5);
    uint32_t id;
    T_CASE("hold short while it is pushed back: of the taxi route behind that");
    id = play_add(s, "i l j @101 A320");
    OK(id, "push");
    play_run(s, 5);
    OK(id, "taxi f b b7 28l");
    play_run(s, 5);
    OK(id, "hold short of b");
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_pushing_back));
    NO(id, "hold short of n6", "");
    T_EQ_STR(next_stop(s, id, 900), "B");
    T_ASSERT(is_before(s, id, "B"));
    OK(id, "res");
    T_EQ_STR(next_stop(s, id, 900), "28L");
    sbx_sim_delete_all(s);

    T_CASE("cross one, hold short of another: both, in one line");
    id = play_add(s, "v s p @GA4 C172");
    T_EQ_INT(say_line(s, id, "runway 28L, taxi via G1, M, F, B, B7, hold short of runway 16"), 0);
    play_run(s, 20);
    T_EQ_INT(say_line(s, id, "cross runway 16, hold short of taxiway B"), 0);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    T_EQ_STR(next_stop(s, id, 900), "B");
    T_EQ_INT(say_line(s, id, "continue, hold short of runway 28L"), 0);
    T_EQ_STR(next_stop(s, id, 900), "28L");
    sbx_sim_delete_all(s);

    T_CASE("on a stand: taxi, cross, and hold short of the departure runway");
    id = play_add(s, "i l j @101 A320");
    T_EQ_INT(say_line(s, id, "runway 34, taxi via M, hold short of runway 34"), 0);
    T_EQ_STR(next_stop(s, id, 900), "34");
    sbx_sim_delete_all(s);
    id = play_add(s, "v s p @GA4 C172");
    T_EQ_INT(say_line(s, id, "runway 28L, taxi via G1, M, F, B, B7, cross runway 16, hold short of runway 28L"), 1); /* it does not stop there */
    T_EQ_STR(next_stop(s, id, 1500), "28L");
    sbx_sim_delete_all(s);

    T_CASE("holding short of one runway: cross it, and hold short of the departure runway");
    id = play_add(s, "v s p @GA4 C172");
    OK(id, "taxi g1 m f b b7 28l hs 16");
    T_EQ_STR(next_stop(s, id, 600), "16");
    T_EQ_INT(say_line(s, id, "cross runway 16, hold short of runway 28L"), 0);
    play_run(s, 20);
    T_ASSERT(play_at(s, id)->gs_kt > 5.0); /* it crosses */
    T_EQ_STR(next_stop(s, id, 1500), "28L");
    sbx_sim_free(s);

    T_CASE("exit, and hold short of what is on along it");
    play_manual_airport(&a);
    s = play_start_on(&a, 5);
    id = play_add(s, "i l j 28L 5 A320");
    T_EQ_INT(say_line(s, id, "runway 28L, cleared to land"), 0);
    T_EQ_INT(say_line(s, id, "exit S5, hold short of taxiway S"), 0);
    T_EQ_STR(next_stop(s, id, 600), "S");
    T_ASSERT(is_before(s, id, "S"));
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* On ways of all kinds: what is said to be done is done, never beyond the line, and the way stays the same. */
static void test_hold_short_anywhere(int manual)
{
    sbx_apt a;
    sbx_sim *s;
    size_t k, stands = 0;
    int done = 0, late = 0, i;
    if (manual)
        play_manual_airport(&a);
    else
        play_airport(EIDW, &a);
    dice = 20261229;
    s = play_start_on(&a, 5);
    T_CASE(manual ? "hold short at any time, at the airport of the manual" : "hold short at any time");
    for (k = 0; k < a.ns; k++)
        stands += a.s[k].kind == SBX_PARKING;
    for (i = 0; i < 60; i++) {
        static const char *const TYPES[] = {"A320", "C172", "B77W", "AT72"};
        static const char *const TO[] = {"28l", "28r", "34", "16", "10l"};
        char line[100];
        const ac *c;
        uint32_t id;
        size_t at = (size_t)rnd((unsigned)a.ns), n;
        unsigned pick;
        double secs, len;
        const char *stop;
        way *was;
        while (a.s[at].kind != SBX_PARKING)
            at = (at + 1u) % a.ns;
        n = (size_t)rnd(4u);
        snprintf(line, sizeof line, "add i l j @%s %s", a.s[at].name, TYPES[n]);
        if (play_cmd(s, 0, line) != 0)
            continue;
        id = sbx_sim_at(s, sbx_sim_count(s) - 1u)->id;
        n = (size_t)rnd(5u);
        snprintf(line, sizeof line, "taxi %s", TO[n]);
        if (play_cmd(s, id, line) == 0) {
            secs = (double)rnd(250u);
            while (secs > 0.0 && play_at(s, id)->st != SBX_ST_HOLD_SHORT) {
                play_step(s);
                secs -= DT;
            }
            c = sim_get(s, id);
            if (c->way != NULL && c->way->req.kind == W_TAXI) {
                /* a taxiway or runway that it comes to: from the points of its way */
                size_t q = (size_t)rnd((unsigned)c->way->n);
                xy p = c->way->p[q].p;
                double least = 1e9;
                size_t g, best = 0;
                for (g = 0; g < s->g.np; g++)
                    if (sbx_xy_dist(s->g.p[g], p) < least && a.s[s->g.surf[g]].kind != SBX_PARKING && a.s[s->g.surf[g]].name[0] != '\0') {
                        least = sbx_xy_dist(s->g.p[g], p);
                        best = g;
                    }
                snprintf(line, sizeof line, "hs %s", a.s[s->g.surf[best]].name);
                was = way_keep(c->way);
                len = c->way->len;
                pick = c->held;
                if (play_cmd(s, id, line) != 0) {
                    late++;
                    T_ASSERT(sim_get(s, id)->way == was && sim_get(s, id)->held == pick);
                } else {
                    c = sim_get(s, id);
                    T_ASSERT(fabs(c->way->len - len) < 0.01);
                    done++;
                    for (secs = 0.0, stop = ""; secs < 40.0 && *stop == '\0'; secs++) { /* past everything that it holds short of already */
                        stop = next_stop(s, id, 400);
                        if (*stop == '\0' || strcmp(stop, line + 3) == 0)
                            break;
                        if (play_cmd(s, id, "res") != 0)
                            break; /* its departure runway: it is the last one */
                        stop = "";
                    }
                    t_checks++;
                    if (*stop == '\0')
                        t_fail(__FILE__, __LINE__, "%d: \"%s\": it never stopped there, but \"%s\"", i, line, play_at(s, id)->status);
                    c = sim_get(s, id);
                    if (at_hold(c) >= 0)
                        T_ASSERT(c->s <= c->way->hold[at_hold(c)].s + 1.0);
                }
                way_drop(was);
            }
        }
        sbx_sim_delete_all(s);
        sbx_sim_step(s);
    }
    T_ASSERT(stands > 10);
    T_ASSERT(done > 15 && late > 3);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* How far that place is from a taxiway. */
static double to_taxiway(const net *g, int head, xy p)
{
    double least = 1e9;
    size_t i, k;
    for (i = 0; i < g->apt->ns; i++)
        for (k = g->first[i]; g->head[i] == head && k + 1u < g->first[i + 1u]; k++)
            least = fmin(least, seg_dist(p, g->p[k], g->p[k + 1u], NULL));
    return least;
}

/* Short of a taxiway, and not in the middle of it: random ways, with something to hold short of. */
static void test_lines(void)
{
    static const char *const TYPES[] = {"A320", "B77W", "C172"};
    sbx_apt a;
    net g;
    int k, holds = 0;
    T_CASE("where it holds, no part of it is over that taxiway");
    play_manual_airport(&a);
    T_EQ_INT(net_make(&g, &a), 0);
    dice = 20261229;
    for (k = 0; k < 1500; k++) {
        const sbx_type *t = sbx_type_find(TYPES[k % 3]);
        double half = t->length_ft / 2.0;
        long work = WAY_WORK_MAX;
        char err[400] = "";
        wayreq r;
        size_t i, j, n;
        unsigned h;
        way *w;
        memset(&r, 0, sizeof r);
        r.kind = W_TAXI;
        r.rw_surf = r.rw_end = -1;
        copy_str(r.type, sizeof r.type, TYPES[k % 3]);
        do
            i = rnd((unsigned)a.ns);
        while (a.s[i].kind != SBX_TAXIWAY);
        j = g.first[i] + rnd((unsigned)a.s[i].npt);
        r.from.p = g.p[j];
        r.from.h = g.dir[j];
        r.surf = (int)i;
        for (n = 0; n < 3u; n++) {
            do
                j = rnd((unsigned)a.ns);
            while (a.s[j].kind != SBX_TAXIWAY);
            snprintf(r.path + strlen(r.path), sizeof r.path - strlen(r.path), "%s%s", n == 0 ? "" : n == 1 ? " " : " HS ", a.s[j].name);
        }
        w = way_plan(&g, &r, &work, TEXT_ENGLISH, err, sizeof err);
        if (w == NULL)
            continue;
        for (h = 0; h < w->nhold; h++) {
            const wayhold *x = &w->hold[h];
            double e, least = 1e9;
            waypt q;
            size_t wi = 0;
            if (x->surf < 0 || a.s[x->surf].kind != SBX_TAXIWAY || to_taxiway(&g, g.head[x->surf], r.from.p) < half + 60.0)
                continue; /* it begins right beside it */
            way_at(w, x->s, &wi, &q);
            for (e = -half; e <= half; e += 5.0)
                least = fmin(least, to_taxiway(&g, g.head[x->surf], xy_go(q.p, q.h, e)));
            holds++;
            t_checks++;
            if (least < 20.0)
                t_fail(__FILE__, __LINE__, "%s: \"%s\" from %s: %.0f ft from %s", TYPES[k % 3], r.path, a.s[i].name, least, x->name);
        }
        way_drop(w);
    }
    T_ASSERT(holds > 300);
    net_free(&g);
    sbx_apt_free(&a);
}

/* ---- the runway first -------------------------------------------------------------------- */

static void test_runway_first(void)
{
    static const struct {
        const char *said, *same;
    } V[] = {
        {"taxi 28l b", "taxi b 28l"},
        {"taxi 28L via g1 m f b b7", "taxi g1 m f b b7 28l"},
        {"runway 28L, taxi via G1, M, F, B, B7", "taxi g1 m f b b7 28l"},
        {"taxi to runway 28L via G1 M F B B7", "taxi g1 m f b b7 28l"},
        {"taxi runway 28l via g1 m f b b7 hold short of b", "taxi g1 m f b b7 28l hs b"},
        {"runway 28L taxi via G1 M F B B7, hold short of 16", "taxi g1 m f b b7 28l hs 16"},
        {"taxi 34 g1 m", "taxi g1 m 34"},
        {"taxi g1 m 34", "taxi g1 m 34"},
        {"taxi g1, m, 34", "taxi g1 m 34"},
        {"taxi 34", "taxi 34"},
    };
    sbx_sim *s = play_start(5);
    size_t i;
    uint32_t id;
    char err[400], path[SBX_LINE_MAX + 1];
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        way *w;
        T_CASE(V[i].said);
        id = play_add(s, "v s p @GA4 C172");
        OK(id, V[i].same);
        w = way_keep(sim_get(s, id)->way);
        T_ASSERT(w != NULL);
        sbx_sim_delete_all(s);
        sbx_sim_step(s);
        id = play_add(s, "v s p @GA4 C172");
        T_EQ_INT(say_line(s, id, V[i].said), 0);
        T_ASSERT(sim_get(s, id)->way != NULL && fabs(sim_get(s, id)->way->len - w->len) < 0.01);
        T_EQ_INT((long long)sim_get(s, id)->way->nhold, (long long)w->nhold);
        way_drop(w);
        sbx_sim_delete_all(s);
        sbx_sim_step(s);
    }

    T_CASE("along the runway, when that is said");
    id = play_add(s, "v s p @GA4 C172");
    OK(id, "taxi g1 k 16"); /* to its end, and from there along it */
    T_EQ_STR(next_stop(s, id, 900), "16");
    OK(id, "taxi via 16 b");
    T_ASSERT(sim_get(s, id)->way->len > 1000.0);
    sbx_sim_delete_all(s);
    sbx_sim_step(s);

    T_CASE("a line that does not begin with a runway is read as it is");
    {
        static const char *const W[] = {"b", "28l", "m", "@101", "f", "k", "n6", "16", "g1", "34"};
        int k, n;
        dice = 77;
        id = play_add(s, "v s p @GA4 C172");
        for (k = 0; k < 400; k++) {
            char line[200] = "";
            int last = -1;
            for (n = 0; n < 1 + k % 5; n++) {
                int x = (int)rnd(10u);
                if (x == last || (n == 0 && (x == 1 || x == 7 || x == 9)))
                    x = 0 + 2 * (last == 0);
                snprintf(line + strlen(line), sizeof line - strlen(line), "%s%s", n > 0 ? " " : "", W[x]);
                last = x;
            }
            if (ground_read(s, sim_get(s, id), line, path, err, sizeof err) == 0)
                T_EQ_STR(path, line);
        }
    }
    sbx_sim_free(s);

    T_CASE("right beside the runway: which of the two is asked, and nothing is done");
    s = play_start(5);
    id = play_add(s, "v s p @GA4 C172");
    OK(id, "taxi g1 m f b b4");
    UNTIL(id, SBX_ST_HOLD, 1500);
    NO(id, "taxi 10r b2", play_text(TE(sweatbox_route_ask_runway), "10R", "b2 10r", "10r b2"));
    T_EQ_INT(play_at(s, id)->st, SBX_ST_HOLD);
    OK(id, "taxi via 10r b2");
    T_ASSERT(strstr(play_at(s, id)->todo, "10R") != NULL);
    OK(id, "taxi b2 10r");
    T_EQ_STR(next_stop(s, id, 900), "10R");
    sbx_sim_free(s);
}

/* ---- one lets another go first ------------------------------------------------------------- */

/* One small aircraft comes along M and F; the other one is pushed back at 101 beside F by then, and would be first. */
static void two(sbx_sim *s, uint32_t *early, uint32_t *late)
{
    *late = play_add(s, "v s p @GA1 C172");
    OK(*late, "taxi g1 m f b b7 28l");
    *early = play_add(s, "i l j @101 A320");
    OK(*early, "push");
    play_run(s, 100);
    OK(*early, "taxi f b b7 28l");
}

static const char *name_of(sbx_sim *s, uint32_t id) { return play_at(s, id)->callsign; }

/* Who comes to that taxiway first? */
static uint32_t first_on(sbx_sim *s, const char *on, uint32_t a, uint32_t b, double secs)
{
    for (; secs > 0.0; secs -= DT) {
        if (strcmp(play_at(s, a)->on, on) == 0)
            return a;
        if (strcmp(play_at(s, b)->on, on) == 0)
            return b;
        play_step(s);
    }
    return 0;
}

static void test_give_way(void)
{
    static const char *const SAID[] = {"give way to ", "yield to ", "behind ", "gw ", "follow "};
    sbx_sim *s = play_start(5);
    uint32_t a, b;
    char line[200], callsign[16], todo[200];
    size_t i;
    T_CASE("without it, the nearer one is first");
    two(s, &a, &b);
    T_ASSERT(first_on(s, "B", a, b, 900) == a);
    sbx_sim_delete_all(s);
    for (i = 0; i < sizeof SAID / sizeof SAID[0]; i++) {
        T_CASE(SAID[i]);
        two(s, &a, &b);
        snprintf(callsign, sizeof callsign, "%s", name_of(s, b));
        snprintf(todo, sizeof todo, "%s", play_at(s, a)->todo);
        play_run(s, 2);
        snprintf(line, sizeof line, "%s%s", SAID[i], i == 1 ? callsign + 3 : callsign); /* the end of it is enough */
        play_heard[0] = '\0';
        T_EQ_INT(say_line(s, a, line), 0);
        T_ASSERT(strstr(play_at(s, a)->todo, i == 4 ? play_text(TE(sweatbox_remark_follows), callsign) : play_text(TE(sweatbox_remark_gives_way), callsign)) != NULL);
        T_ASSERT(strncmp(play_at(s, a)->todo, todo, strlen(todo)) == 0);
        UNTIL(a, SBX_ST_FOLLOW, 60);
        T_EQ_STR(play_at(s, a)->status, play_text(TE(sweatbox_status_waiting_for), callsign));
        T_EQ_STR(play_at(s, a)->behind, callsign);
        T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_BEHIND);
        T_ASSERT(first_on(s, "B", a, b, 1200) == b);
        T_ASSERT(first_on(s, "B", a, a, 300) == a); /* and then by itself */
        T_EQ_INT(sim_get(s, a)->gives_to != 0, i == 4); /* a follower goes on following */
        T_EQ_STR(play_heard, "");
        sbx_sim_delete_all(s);
        sbx_sim_step(s);
    }
    sbx_sim_free(s);
}

static void test_give_way_with(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b;
    char line[200];
    const way *w;
    T_CASE("with a taxi route, in one line and in both orders");
    b = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m f b b7 28l");
    a = play_add(s, "i l j @101 A320");
    OK(a, "push");
    play_run(s, 100);
    snprintf(line, sizeof line, "give way to %s", name_of(s, b));
    NO(a, line, play_text(TE(sweatbox_refused_first_no_way), name_of(s, b)));
    snprintf(line, sizeof line, "behind %s, taxi via F, B, B7, runway 28L", name_of(s, b));
    T_EQ_INT(say_line(s, a, line), 0);
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    snprintf(line, sizeof line, "behind %s taxi f b b7 28l", name_of(s, b));
    OK(a, line);
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    OK(a, "taxi f b b7 28l"); /* that alone: it does not wait any more */
    T_EQ_INT((long long)sim_get(s, a)->gives_to, 0);
    snprintf(line, sizeof line, "after %s has passed, runway 28L, taxi via F B B7", name_of(s, b));
    T_EQ_INT(say_line(s, a, line), 0);
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    snprintf(line, sizeof line, "runway 28L, taxi via F B B7, give way to %s", name_of(s, b));
    T_EQ_INT(say_line(s, a, line), 0);
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    T_ASSERT(first_on(s, "B", a, b, 1200) == b);

    T_CASE("with a taxi route that does not meet the other one, it goes all the same, and says so");
    OK(a, "hold");
    w = sim_get(s, a)->way;
    snprintf(line, sizeof line, "behind %s taxi f k", name_of(s, b));
    OK(a, line);
    T_ASSERT(sim_get(s, a)->way != w);
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_first_apart), name_of(s, b)));
    sbx_sim_delete_all(s);
    sbx_sim_step(s);

    T_CASE("pushed back behind one that passes");
    a = play_add(s, "i l j @103 A320");
    b = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m f b b7 28l");
    snprintf(line, sizeof line, "give way to %s, pushback approved", name_of(s, b));
    T_EQ_INT(say_line(s, a, line), 0);
    play_run(s, 60);
    T_ASSERT(sim_get(s, a)->giving && play_at(s, a)->gs_kt < 0.01);
    T_EQ_STR(play_at(s, a)->on, "");
    T_ASSERT(first_on(s, "B", a, b, 900) == b);
    UNTIL(a, SBX_ST_HOLD, 400);
    T_EQ_STR(play_at(s, a)->on, "M");
    sbx_sim_free(s);
}

static void test_give_way_not(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b, c;
    char line[200];
    const way *w;
    T_CASE("give way: what is refused");
    two(s, &a, &b);
    c = play_add(s, "i l j @201 A320");
    NO(a, "give way to", "");
    NO(a, "giveway", play_text(TE(sweatbox_refused_first_who), "giveway"));
    NO(a, "follow", play_text(TE(sweatbox_refused_first_who), "follow"));
    NO(a, "give way to zzz999", play_text(TE(sweatbox_refused_first_unknown), "zzz999"));
    snprintf(line, sizeof line, "giveway %s", name_of(s, a));
    NO(a, line, TE(sweatbox_refused_first_itself));
    snprintf(line, sizeof line, "giveway %s", name_of(s, c));
    NO(a, line, play_text(TE(sweatbox_refused_first_stays), name_of(s, c)));
    snprintf(line, sizeof line, "giveway %s fp dct", name_of(s, b));
    NO(a, line, play_text(TE(sweatbox_refused_first_command), name_of(s, b)));
    OK(c, "taxi 34");
    OK(b, "taxi g1 k");
    snprintf(line, sizeof line, "giveway %s", name_of(s, b));
    NO(a, line, play_text(TE(sweatbox_refused_first_apart), name_of(s, b)));
    OK(b, "taxi m f b b7 28l");
    { /* a part that two have */
        size_t i, k;
        char part[3] = "";
        for (i = 0; name_of(s, a)[i + 1u] != '\0' && part[0] == '\0'; i++)
            for (k = 0; name_of(s, b)[k + 1u] != '\0'; k++)
                if (memcmp(name_of(s, a) + i, name_of(s, b) + k, 2) == 0)
                    memcpy(part, name_of(s, a) + i, 2);
        if (part[0] != '\0') {
            snprintf(line, sizeof line, "giveway %s", part);
            NO(c, line, "");
        }
    }

    T_CASE("give way: each to the other, and in a circle");
    snprintf(line, sizeof line, "giveway %s", name_of(s, b));
    OK(a, line);
    snprintf(line, sizeof line, "giveway %s", name_of(s, a));
    NO(b, line, play_text(TE(sweatbox_refused_first_each_other), name_of(s, a)));
    sbx_sim_delete_all(s);
    sbx_sim_step(s);

    T_CASE("give way: too late, and then a taxi instruction with it is not done either");
    a = play_add(s, "v s p @GA1 C172");
    b = play_add(s, "v s p @GA4 C172");
    OK(b, "taxi g1 m f b b7 28l");
    play_run(s, 60);
    OK(b, "hold");
    play_run(s, 10);
    OK(a, "taxi g1 m f b b7 28l"); /* it comes up behind b */
    play_run(s, 90);
    w = sim_get(s, b)->way;
    OK(b, "res");
    snprintf(line, sizeof line, "behind %s taxi m f k", name_of(s, a));
    NO(b, line, play_text(TE(sweatbox_refused_first_late), name_of(s, a)));
    T_ASSERT(sim_get(s, b)->way == w && sim_get(s, b)->gives_to == 0);
    snprintf(line, sizeof line, "giveway %s", name_of(s, b)); /* that is where it is anyway */
    OK(a, line);
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_first_ahead), name_of(s, b)));
    sbx_sim_free(s);
}

/* a waits for b by now. */
static void let_wait(sbx_sim *s, uint32_t *a, uint32_t *b)
{
    char line[100];
    two(s, a, b);
    snprintf(line, sizeof line, "giveway %s", name_of(s, *b));
    OK(*a, line);
    UNTIL(*a, SBX_ST_FOLLOW, 60);
    play_run(s, 6);
    play_heard[0] = '\0';
}

static void goes_on(sbx_sim *s, uint32_t a)
{
    play_run(s, 10);
    T_ASSERT(sim_get(s, a)->gives_to == 0);
    T_EQ_INT(play_at(s, a)->st, SBX_ST_TAXI);
}

static void test_never_for_ever(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b;
    char who[16];
    sbx_pt stood;
    T_CASE("res ends it, and continue");
    let_wait(s, &a, &b);
    OK(a, "res");
    goes_on(s, a);
    T_EQ_STR(play_heard, "");
    sbx_sim_delete_all(s);
    let_wait(s, &a, &b);
    T_EQ_INT(say_line(s, a, "continue taxi"), 0);
    goes_on(s, a);
    sbx_sim_delete_all(s);

    T_CASE("the other one is deleted");
    let_wait(s, &a, &b);
    OK(b, "del");
    goes_on(s, a);
    T_ASSERT(play_was_heard(TE(sweatbox_report_first_gone)));
    sbx_sim_delete_all(s);

    T_CASE("the other one gets another route, which does not come this way");
    let_wait(s, &a, &b);
    snprintf(who, sizeof who, "%s", name_of(s, b));
    OK(b, "taxi m g1 k");
    goes_on(s, a);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_first_apart), who)));
    sbx_sim_delete_all(s);

    T_CASE("the other one gets another route, to where this one stands");
    let_wait(s, &a, &b);
    OK(b, "taxi m f k");
    goes_on(s, a);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_first_late), name_of(s, b))));
    sbx_sim_delete_all(s);

    T_CASE("the other one gets another route, which comes this way too");
    let_wait(s, &a, &b);
    OK(b, "taxi m f b b4 b 28l");
    play_run(s, 10);
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    T_EQ_STR(play_heard, "");
    sbx_sim_delete_all(s);

    T_CASE("the other one is told to hold position: the instructor is told, and called, until it moves");
    let_wait(s, &a, &b);
    OK(b, "hold");
    play_run(s, 60);
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_BEHIND);
    play_run(s, 60);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_first_stands), name_of(s, b))));
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_YOU);
    OK(b, "res");
    play_run(s, 10);
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_BEHIND);
    T_ASSERT(first_on(s, "B", a, b, 900) == b);
    sbx_sim_delete_all(s);
    sbx_sim_step(s);

    T_CASE("the other one stands behind this one, and cannot pass");
    b = play_add(s, "v s p @GA1 C172");
    a = play_add(s, "v s p @GA4 C172");
    OK(a, "taxi g1 m f b b7 28l");
    play_run(s, 60);
    OK(b, "taxi g1 m f b b7 28l");
    {
        char line[100];
        snprintf(line, sizeof line, "giveway %s", name_of(s, b));
        play_heard[0] = '\0';
        if (play_cmd(s, a, line) == 0) { /* else it says that it is too late: it is in the way already */
            play_run(s, 300);
            T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_first_each_other), name_of(s, b))));
        }
        T_ASSERT(first_on(s, "B", a, b, 1500) == a);
    }
    sbx_sim_delete_all(s);
    sbx_sim_step(s);

    T_CASE("without spacing too");
    OK(0, "spacing off");
    let_wait(s, &a, &b);
    stood = play_at(s, a)->pos;
    T_ASSERT(first_on(s, "F", b, b, 600) == b);
    T_ASSERT(sbx_dist_ft(play_at(s, a)->pos, stood) < 60.0);
    T_ASSERT(first_on(s, "B", a, a, 300) == a); /* now it can be the first: nobody keeps a distance */
    sbx_sim_free(s);
}

static void test_give_way_saved(void)
{
    sbx_sim *s = play_start(5), *t;
    sbx_sim_config cfg;
    uint32_t a, b;
    buf x;
    char err[200] = "";
    int i;
    size_t k;
    T_CASE("saved while it waits: it goes on as the one it was made from");
    let_wait(s, &a, &b);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    sbx_sim_set_paused(t, 0);
    T_ASSERT(t->st.n == 2u && t->st.a[1].gives_to == t->st.a[0].pub.id && t->st.a[1].giving);
    T_EQ_STR(t->st.a[1].pub.status, play_at(s, a)->status);
    for (i = 0; i < 1500; i++) {
        play_step(s);
        sbx_sim_step(t);
        for (k = 0; k < 2u; k++)
            if (sbx_xy_dist(s->st.a[k].p, t->st.a[k].p) > 0.001 || strcmp(s->st.a[k].pub.status, t->st.a[k].pub.status) != 0) {
                t_fail(__FILE__, __LINE__, "after %d steps: \"%s\" and \"%s\"", i, s->st.a[k].pub.status, t->st.a[k].pub.status);
                i = 1500;
                break;
            }
    }
    T_ASSERT(s->st.a[1].gives_to == 0); /* and all of it is over */
    buf_free(&x);
    sbx_sim_free(t);

    T_CASE("back to when it waited");
    OK(0, "back 280");
    T_EQ_INT((long long)sim_get(s, a)->gives_to, (long long)b);
    T_EQ_INT(play_at(s, a)->st, SBX_ST_FOLLOW);
    sbx_sim_set_paused(s, 0);
    T_ASSERT(first_on(s, "B", a, b, 1200) == b);
    sbx_sim_free(s);
}

/* Many at once, and at random moments one is told to let another one go first: nobody goes over a line without having been
 * told, nobody through the one that it waits for, and nobody waits for ever. */
#define MANY 10
static void test_many(int manual)
{
    static const char *const TYPES[] = {"A320", "C172", "B77W", "AT72", "B738"};
    sbx_apt a;
    sbx_sim *s;
    int told = 0, round, i, k;
    if (manual)
        play_manual_airport(&a);
    else
        play_airport(EIDW, &a);
    s = play_start_on(&a, 5);
    dice = 20261229;
    OK(0, "autodel on");
    T_CASE(manual ? "many give way, at the airport of the manual" : "many give way");
    for (round = 0; round < 3; round++) {
        uint32_t id[MANY];
        double still[MANY];
        int step;
        for (i = 0; i < MANY; i++) {
            char line[100];
            size_t at;
            int tries = 0;
            still[i] = 0.0;
            do {
                do
                    at = rnd((unsigned)a.ns);
                while (a.s[at].kind != SBX_PARKING);
                snprintf(line, sizeof line, "add i l j @%s %s", a.s[at].name, TYPES[rnd(5)]);
            } while (sbx_sim_command(s, 0, line, NULL, NULL) != 0);
            id[i] = s->st.a[s->st.n - 1u].pub.id;
            do {
                do
                    at = rnd((unsigned)a.ns);
                while (a.s[at].kind != SBX_PARKING);
                snprintf(line, sizeof line, "taxi @%s", a.s[at].name);
            } while (sbx_sim_command(s, id[i], line, NULL, NULL) != 0 && tries++ < 20);
        }
        for (step = 0; step < 4500; step++) {
            sbx_sim_step(s);
            if (rnd(20) == 0 && step < 3000) {
                char line[100];
                ac *c, *o;
                i = (int)rnd(MANY);
                k = (int)rnd(MANY);
                c = sim_get(s, id[i]);
                o = sim_get(s, id[k]);
                if (i != k && c != NULL && o != NULL && c->gives_to == 0) {
                    snprintf(line, sizeof line, "%s %s", rnd(2) ? "giveway" : "follow", o->pub.callsign);
                    told += sbx_sim_command(s, id[i], line, NULL, NULL) == 0 && sim_get(s, id[i])->gives_to != 0;
                }
            }
            for (i = 0; i < MANY; i++) {
                ac *c = sim_get(s, id[i]), *o;
                unsigned h;
                if (c == NULL)
                    continue;
                for (h = 0; c->way != NULL && h < c->way->nhold; h++)
                    if (((c->held >> h) & 1u) && !(c->way->hold[h].flags & H_CLEAR) && c->s > c->way->hold[h].s + 2.0)
                        t_fail(__FILE__, __LINE__, "round %d, step %d: %s is over the line of %s", round, step, c->pub.callsign, c->way->hold[h].name);
                o = c->gives_to != 0 ? sim_get(s, c->gives_to) : NULL;
                if (o != NULL && sbx_xy_dist(c->p, o->p) < 0.35 * 0.5 * (c->t->length_ft + o->t->length_ft))
                    t_fail(__FILE__, __LINE__, "round %d, step %d: %s is where %s is", round, step, c->pub.callsign, o->pub.callsign);
                still[i] = c->giving && ac_fps(c) < 0.05 && o != NULL && ac_fps(o) < 0.05 ? still[i] + DT : 0.0;
                if (still[i] > 120.0 && c->pub.waits != SBX_WAITS_YOU) {
                    t_fail(__FILE__, __LINE__, "round %d, step %d: %s waits for %s, and nobody is told", round, step, c->pub.callsign, o->pub.callsign);
                    still[i] = 0.0;
                }
                if (at_hold(c) >= 0 && rnd(40) == 0)
                    (void)sbx_sim_command(s, id[i], "res", NULL, NULL);
                else if (c->way == NULL && c->pend[0] == '\0' && rnd(100) == 0)
                    (void)sbx_sim_command(s, id[i], "del", NULL, NULL);
            }
        }
        sbx_sim_delete_all(s);
        sbx_sim_step(s);
    }
    T_ASSERT(told >= 10);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

void suite_sbx_yield(void)
{
    test_hold_short();
    test_hold_short_alone();
    test_hold_short_later();
    test_lines();
    test_hold_short_anywhere(0);
    test_hold_short_anywhere(1);
    test_runway_first();
    test_give_way();
    test_give_way_with();
    test_give_way_not();
    test_never_for_ever();
    test_give_way_saved();
    test_many(0);
    test_many(1);
}
