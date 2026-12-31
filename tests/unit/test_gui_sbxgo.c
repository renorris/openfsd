/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A route that is drawn on the map, from the click to the aircraft: where the way begins (sct_who_taxies), the command that is made of
 * the clicks (gui/sbxroute.h), and where an aircraft of the simulation taxies when it gets that command. For aircraft that stand
 * somewhere, taxi, land, roll along the runway and leave it; test_gui_sbxctl.c has those on a stand. */
#include <math.h>
#include <string.h>

#include "gui/sbxctl.h"
#include "gui/sbxroute.h"
#include "sbx_play.h"
#include "suites.h"
#include "text/gui.h"

static uint32_t rnd_x;
static unsigned rnd(unsigned n) { return ((rnd_x = rnd_x * 1664525u + 1013904223u) >> 8) % n; }

static v2_sbx_point point(sbx_pt p)
{
    v2_sbx_point o;
    o.lat_e7 = (int32_t)lround(p.lat * 1e7);
    o.lon_e7 = (int32_t)lround(p.lon * 1e7);
    return o;
}

/* What the server sends of an aircraft, and of its way: 1, or 0 when it has none. */
static int records(const sbx_sim *s, uint32_t id, v2_sbx_aircraft *a, v2_sbx_route *r)
{
    static sbx_way w;
    const sbx_ac *c = play_at(s, id);
    size_t i;
    memset(a, 0, sizeof *a);
    memset(r, 0, sizeof *r);
    snprintf(a->type, sizeof a->type, "%s", c->type);
    snprintf(a->runway, sizeof a->runway, "%s", c->runway);
    snprintf(a->on, sizeof a->on, "%s", c->on);
    snprintf(a->exit, sizeof a->exit, "%s", c->exit);
    a->exit_side = c->exit_side;
    a->engine = (uint8_t)c->engine;
    a->weight = (uint8_t)c->weight;
    a->lat_e7 = point(c->pos).lat_e7;
    a->lon_e7 = point(c->pos).lon_e7;
    a->gs_kt = (uint32_t)lround(c->gs_kt);
    a->motion = 1;
    a->hdg16 = (uint32_t)lround(sbx_norm360(c->hdg) * 65536.0 / 360.0) & 0xFFFFu;
    a->on_ground = c->on_ground != 0;
    a->st = (uint8_t)c->st;
    a->landing = (uint8_t)c->landing;
    a->way = c->way;
    a->way_ft = (uint32_t)lround(c->way_ft);
    if (!sbx_sim_way(s, id, &w))
        return 0;
    r->way = w.no;
    r->length_ft = (uint32_t)lround(w.length_ft);
    r->back = (uint32_t)w.back;
    r->push = w.push != 0;
    r->npoint = (uint32_t)w.npt;
    for (i = 0; i < w.npt; i++)
        r->point[i] = point(w.pt[i]);
    r->nhold = (uint32_t)w.nhold;
    for (i = 0; i < w.nhold; i++) {
        r->hold[i].at = (uint32_t)w.hold[i].at;
        snprintf(r->hold[i].name, sizeof r->hold[i].name, "%s", w.hold[i].name);
    }
    return 1;
}

static sbr_who who(const sbx_sim *s, uint32_t id, const char *line)
{
    static v2_sbx_aircraft a;
    static v2_sbx_route r;
    sbr_who w;
    int has = records(s, id, &a, &r);
    sct_who_taxies(sbx_sim_airport(s), NULL, NULL, &a, has ? &r : NULL, 0, line, &w);
    return w;
}

/* Feet from a place to a way. */
static double beside_way(sbx_pt p, const sbx_pt *q, size_t n)
{
    double best = 1e9, kx = 364567.0 * cos(p.lat * 0.017453292519943), ky = 364567.0;
    size_t i;
    for (i = 1; i < n; i++) {
        double ax = (q[i - 1u].lon - p.lon) * kx, ay = (q[i - 1u].lat - p.lat) * ky, dx = (q[i].lon - q[i - 1u].lon) * kx,
               dy = (q[i].lat - q[i - 1u].lat) * ky, d2 = dx * dx + dy * dy, u = d2 > 0.0 ? -(ax * dx + ay * dy) / d2 : 0.0;
        u = u < 0.0 ? 0.0 : u > 1.0 ? 1.0 : u;
        best = fmin(best, hypot(ax + u * dx, ay + u * dy));
    }
    return best;
}

/* The most feet that a way is from every taxiway and runway, but near its ends. */
static double on_grass(const sbx_apt *a, const sbx_way *w)
{
    double worst = 0.0;
    size_t i, k;
    for (i = 0; i < w->npt; i++) {
        double best = 1e9;
        for (k = 0; k < a->ns; k++)
            if (a->s[k].kind == SBX_TAXIWAY || a->s[k].kind == SBX_RUNWAY)
                best = fmin(best, beside_way(w->pt[i], a->s[k].pt, a->s[k].npt));
        if (sbx_dist_ft(w->pt[i], w->pt[0]) > 500.0 && sbx_dist_ft(w->pt[i], w->pt[w->npt - 1u]) > 500.0)
            worst = fmax(worst, best);
    }
    return worst;
}

static sbr_place stand(const sbx_apt *a, const char *name)
{
    sbr_place p;
    p.surface = sbx_apt_find(a, SBX_PARKING, name, NULL);
    T_ASSERT(p.surface >= 0);
    p.at = a->s[p.surface].pt[0];
    return p;
}

/* Anywhere on a taxiway, or a stand. */
static sbr_place any(const sbx_apt *a, sbx_kind kind)
{
    sbr_place p;
    const sbx_surface *s;
    unsigned k;
    double u = (double)rnd(1000) / 1000.0;
    do {
        p.surface = (int)rnd((unsigned)a->ns);
        s = &a->s[p.surface];
    } while (s->kind != kind);
    p.at = s->pt[0];
    if (kind == SBX_TAXIWAY) {
        k = rnd((unsigned)s->npt - 1u);
        p.at.lat = s->pt[k].lat + u * (s->pt[k + 1u].lat - s->pt[k].lat);
        p.at.lon = s->pt[k].lon + u * (s->pt[k + 1u].lon - s->pt[k].lon);
    }
    return p;
}

/* The way that it taxies in the end, once it has left the runway. exit: the way that it left the runway by, no points: it did not. */
static int taxied(sbx_sim *s, uint32_t id, sbx_way *w, sbx_way *exit)
{
    int i;
    size_t k;
    exit->npt = 0;
    for (i = 0; i < 5 * 900; i++, play_step(s)) {
        sbx_status st = play_at(s, id)->st;
        int goes_on = 0;
        if (st == SBX_ST_FINAL || !sbx_sim_way(s, id, w))
            continue;
        if (st == SBX_ST_HOLD_SHORT && play_at(s, id)->then != 0) { /* on its way off, before another runway */
            OK(id, play_text("cross %s", play_at(s, id)->hold_short));
            *exit = *w;
            continue;
        }
        for (k = 0; k < w->nhold; k++) /* without a stop beside the runway */
            goes_on |= w->hold[k].name[0] == '\0';
        if (goes_on || st == SBX_ST_TAXI || st == SBX_ST_HOLD_SHORT || st == SBX_ST_HOLD)
            return 1;
        *exit = *w;
    }
    return 0;
}

/* ---- where the way begins ------------------------------------------------------------------ */

static void test_begins(void)
{
    sbx_apt a;
    sbx_sim *s;
    sbr_who w;
    uint32_t id;
    const sbx_surface *n6;
    int rw;
    play_manual_airport(&a);
    n6 = &a.s[sbx_apt_find(&a, SBX_TAXIWAY, "N6", NULL)];
    rw = sbx_apt_find(&a, SBX_RUNWAY, "28R", NULL);
    s = play_start_on(&a, 31);

    T_CASE("sbxgo: where a way begins, on a stand and behind it");
    id = play_add(s, "i l j @401R a320");
    w = who(s, id, "taxi ");
    T_ASSERT(w.ac.parked && !w.rolls && w.exit[0] == '\0' && w.runway[0] == '\0' && w.ac.on[0] == '\0');
    T_ASSERT(sbx_dist_ft(w.ac.from, play_at(s, id)->pos) < 1.0);
    OK(id, "push");
    play_run(s, 20);
    w = who(s, id, "taxi "); /* it is pushed back still: from where it will stand */
    T_ASSERT(!w.ac.parked && w.ac.gs_kt < 0.1 && sbx_dist_ft(w.ac.from, play_at(s, id)->pos) > 20.0);

    T_CASE("sbxgo: where a way begins, on final");
    id = play_add(s, "i l j 28r 4 a320");
    w = who(s, id, "taxi ");
    T_ASSERT(w.rolls && !w.told && w.exit[0] == '\0' && w.ac.landing && w.latest.type != NULL && w.then.type != NULL);
    T_ASSERT(sct_meets(&a, (size_t)(n6 - a.s), w.runway));
    T_ASSERT(beside_way(w.ac.from, a.s[rw].pt, a.s[rw].npt) < 5.0 && beside_way(w.ahead, a.s[rw].pt, a.s[rw].npt) < 5.0);
    T_ASSERT(beside_way(w.then.from, a.s[rw].pt, a.s[rw].npt) > a.s[rw].width_ft / 2.0);
    OK(id, "exit n6");
    w = who(s, id, "taxi ");
    T_ASSERT(!w.rolls && w.told && !w.say_exit && w.ac.landing);
    T_EQ_STR(w.exit, "N6");
    T_ASSERT(beside_way(w.ac.from, n6->pt, n6->npt) < 30.0);
    w = who(s, id, "taxi n7 "); /* another one is written: not from N6 */
    T_ASSERT(w.rolls && w.exit[0] == '\0');
    OK(id, "er"); /* only a side: the first one there that it can take */
    w = who(s, id, "taxi ");
    T_ASSERT(w.told && w.exit[0] != '\0' && w.latest.type != NULL);

    T_CASE("sbxgo: where a way begins, on the runway and off it");
    id = play_add(s, "i l j 28r 2 a320");
    UNTIL(id, SBX_ST_LANDING, 300);
    w = who(s, id, "taxi ");
    T_ASSERT(w.rolls && w.latest.type == NULL && sbx_dist_ft(w.ac.from, play_at(s, id)->pos) < 30.0);
    T_ASSERT(sbx_dist_ft(w.ac.from, w.ahead) > 1000.0); /* that much it needs to be slow enough */
    PLAY_WHILE(play_at(s, id)->st == SBX_ST_LANDING && play_at(s, id)->way == 0, 120)
        play_step(s);
    w = who(s, id, "taxi "); /* it has chosen */
    T_ASSERT(!w.rolls && w.exit[0] != '\0');
    T_ASSERT(beside_way(w.ac.from, a.s[rw].pt, a.s[rw].npt) > a.s[rw].width_ft / 2.0);
    UNTIL(id, SBX_ST_CLEAR, 200);
    w = who(s, id, "taxi "); /* it stands */
    T_ASSERT(!w.rolls && w.exit[0] == '\0' && sbx_dist_ft(w.ac.from, play_at(s, id)->pos) < 1.0);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* ---- from the click to the aircraft -------------------------------------------------------- */

/* On the roll, still fast, "Then taxi..." and a click on a stand: once it went back over the runway. */
static void test_lesson(void)
{
    static sbx_way w, exit;
    static const double KTS[] = {110.0, 75.0, 50.0};
    sbx_apt a;
    sbr *g;
    size_t i, k;
    play_manual_airport(&a);
    g = sbr_new(&a);
    T_CASE("sbxgo: a stand is clicked while it rolls along the runway");
    for (i = 0; i < sizeof KTS / sizeof KTS[0]; i++) {
        sbx_sim *s = play_start_on(&a, 1);
        uint32_t id = play_add(s, "i l j 28r 2 a320");
        const sbx_surface *rw = &a.s[sbx_apt_find(&a, SBX_RUNWAY, "28R", NULL)];
        sbr_place to = stand(&a, "200T");
        sbr_route r;
        sbr_piece pc;
        sbr_who from;
        UNTIL(id, SBX_ST_LANDING, 300);
        PLAY_WHILE(play_at(s, id)->gs_kt > KTS[i], 120)
            play_step(s);
        from = who(s, id, "taxi ");
        memset(&r, 0, sizeof r);
        sbr_begin(&r, &from, "taxi ");
        T_EQ_INT(sbr_settle(g, &r, &to, &pc), 0);
        T_ASSERT(beside_way(from.ac.from, pc.pt, pc.npt) < 5.0);
        T_EQ_INT(sbr_click(g, &r, &to), 0);
        OK(id, r.line);
        T_ASSERT(taxied(s, id, &w, &exit));
        T_ASSERT(sbx_dist_ft(w.pt[w.npt - 1u], to.at) < 80.0);
        for (k = 0; k < w.npt && beside_way(w.pt[k], rw->pt, rw->npt) < rw->width_ft; k++) {}
        T_ASSERT(k < w.npt && beside_way(from.ac.from, w.pt, w.npt) < 30.0);
        for (; k < w.npt; k++) /* and never onto the runway again */
            T_ASSERT(beside_way(w.pt[k], rw->pt, rw->npt) > rw->width_ft);
        sbr_end(&r);
        sbx_sim_free(s);
    }
    sbr_free(g);
    sbx_apt_free(&a);
}

static sbr_place on_line(const sbx_apt *a, const char *name, double part)
{
    sbr_place p;
    const sbx_surface *s;
    size_t i;
    double all = 0.0, d = 0.0;
    p.surface = sbx_apt_find(a, SBX_TAXIWAY, name, NULL);
    T_ASSERT(p.surface >= 0);
    s = &a->s[p.surface];
    for (i = 1; i < s->npt; i++)
        all += sbx_dist_ft(s->pt[i - 1u], s->pt[i]);
    for (i = 1; i + 1u < s->npt && d + sbx_dist_ft(s->pt[i - 1u], s->pt[i]) < part * all; i++)
        d += sbx_dist_ft(s->pt[i - 1u], s->pt[i]);
    d = (part * all - d) / sbx_dist_ft(s->pt[i - 1u], s->pt[i]);
    p.at.lat = s->pt[i - 1u].lat + d * (s->pt[i].lat - s->pt[i - 1u].lat);
    p.at.lon = s->pt[i - 1u].lon + d * (s->pt[i].lon - s->pt[i - 1u].lon);
    return p;
}

/* The line that is seen at once, while the mouse moves, is the way that is worked out when it rests, and has its names: it does not
 * turn round on the runway for a taxiway that is behind the aircraft by the time it is slow enough. */
static void test_seen(void)
{
    static const char *const TO[] = {"200T", "621L", "415"};
    static sbx_pt was[4096];
    static sbx_way w, exit;
    sbx_apt a;
    sbr *g;
    sbx_sim *s;
    sbr_route r;
    sbr_piece pc;
    sbr_who from;
    sbr_place to;
    uint32_t id;
    char names[sizeof pc.names];
    double ft;
    size_t i, k, n;
    play_manual_airport(&a);
    g = sbr_new(&a);
    T_CASE("sbxgo: what is seen at once, before a landing");
    s = play_start_on(&a, 2);
    id = play_add(s, "i l j 28r 3 a320");
    from = who(s, id, "taxi ");
    for (i = 0; i < sizeof TO / sizeof TO[0]; i++) {
        to = stand(&a, TO[i]);
        memset(&r, 0, sizeof r);
        sbr_begin(&r, &from, "taxi ");
        T_EQ_INT(sbr_try(g, &r, &to, &pc), 0);
        n = pc.npt < sizeof was / sizeof was[0] ? pc.npt : 0;
        memcpy(was, pc.pt, n * sizeof was[0]);
        memcpy(names, pc.names, sizeof names);
        ft = pc.ft;
        T_ASSERT(strncmp(names, "N6 M ", 5) == 0);
        T_EQ_INT(sbr_settle(g, &r, &to, &pc), 0);
        T_EQ_STR(pc.names, names);
        T_ASSERT(fabs(pc.ft - ft) < 0.05 * ft);
        for (k = 0; k < pc.npt; k++)
            T_ASSERT(beside_way(pc.pt[k], was, n) < 100.0 || sbx_dist_ft(pc.pt[k], from.ac.from) < sbx_dist_ft(from.ahead, from.ac.from));
        sbr_end(&r);
    }
    sbx_sim_free(s);

    T_CASE("sbxgo: a taxiway behind it, along the taxiways and not straight over the grass");
    s = play_start_on(&a, 2);
    id = play_add(s, "i h j 28r 3 b77w");
    from = who(s, id, "taxi ");
    to = on_line(&a, "N1", 0.3);
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    OK(id, r.line);
    T_ASSERT(taxied(s, id, &w, &exit));
    T_ASSERT(sbx_dist_ft(w.pt[w.npt - 1u], to.at) < 80.0 && on_grass(&a, &w) < 100.0);
    sbr_end(&r);
    sbx_sim_free(s);
    sbr_free(g);
    sbx_apt_free(&a);
}

/* A click that adds nothing leaves nothing to take back, and one that cannot be kept is refused: why, and all is as it was. */
static void test_kept(void)
{
    static const char *const HOLD[] = {"a", "b2", "c", "s", "w2", "m", "n", "fi", "fo", "e1", "t"};
    sbx_apt a;
    sbr *g;
    sbx_sim *s;
    sbr_route r;
    sbr_piece pc;
    sbr_who from;
    sbr_place f1, to;
    uint32_t id;
    char was[SBX_LINE_MAX + 1];
    int i, why = 0;
    play_manual_airport(&a);
    g = sbr_new(&a);
    s = play_start_on(&a, 5);
    id = play_add(s, "i l j @401R a320");
    from = who(s, id, "taxi ");

    T_CASE("sbxgo: the same place clicked again");
    f1 = on_line(&a, "F1", 0.5);
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    memcpy(was, r.line, sizeof was);
    T_EQ_INT(sbr_undo(g, &r), -1);
    T_EQ_INT(sbr_click(g, &r, &f1), 0);
    T_EQ_INT(r.n, 1);
    for (i = 0; i < 3; i++) {
        char line[SBX_LINE_MAX + 1];
        memcpy(line, r.line, sizeof line);
        T_EQ_INT(sbr_settle(g, &r, &f1, &pc), 0);
        T_EQ_INT(sbr_click(g, &r, &f1), 0);
        T_EQ_INT(r.n, 1);
        T_EQ_STR(r.line, line);
    }
    T_EQ_INT(sbr_undo(g, &r), 0); /* one step back, and nothing is left */
    T_EQ_INT(r.n, 0);
    T_EQ_STR(r.line, was);
    T_EQ_INT(sbr_undo(g, &r), -1);

    T_CASE("sbxgo: a stand clicked again, and another one");
    to = stand(&a, "200T");
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_EQ_INT(r.n, 1);
    to = stand(&a, "205R"); /* in place of the first */
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_EQ_INT(r.n, 1);
    T_ASSERT(strstr(r.line, "205r") != NULL && strstr(r.line, "200t") == NULL);
    sbr_end(&r);

    T_CASE("sbxgo: more places than a command can have");
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    for (i = 0; i < 200 && why == 0; i++) {
        to = on_line(&a, i % 2 != 0 ? "F1" : "T", 0.3 + 0.01 * (i % 40));
        memcpy(was, r.line, sizeof was);
        why = sbr_click(g, &r, &to);
    }
    T_ASSERT(i > 5);
    T_ASSERT(why == SBR_TOO_LONG || why == SBR_LEFT_OUT);
    T_EQ_STR(r.line, was);
    T_EQ_INT(sbr_settle(g, &r, &to, &pc), why); /* and the mouse says so before */
    sbr_end(&r);

    T_CASE("sbxgo: it holds short of too many places");
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    T_EQ_INT(sbr_click(g, &r, &f1), 0);
    for (i = 0, why = 0; i < (int)(sizeof HOLD / sizeof HOLD[0]) && why == 0; i++) {
        memcpy(was, r.line, sizeof was);
        why = sbr_hold(g, &r, HOLD[i]);
    }
    T_EQ_INT(i, SBR_HOLDS + 1);
    T_EQ_INT(why, SBR_HOLDS_FULL);
    T_EQ_STR(r.line, was);
    sbr_end(&r);
    sbx_sim_free(s);
    sbr_free(g);
    sbx_apt_free(&a);
}

/* It is drawn from where it will probably leave the runway; then it leaves it elsewhere, and the places stay. */
static void test_other_exit(void)
{
    static sbx_way w, exit;
    sbx_apt a;
    sbr *g;
    sbx_sim *s;
    sbr_route r;
    sbr_piece pc;
    sbr_who from;
    sbr_place to;
    uint32_t id;
    play_manual_airport(&a);
    g = sbr_new(&a);
    T_CASE("sbxgo: drawn on final, then it is told another exit");
    s = play_start_on(&a, 8);
    id = play_add(s, "i l j 28r 4 a320");
    from = who(s, id, "taxi ");
    to = stand(&a, "200T");
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    OK(id, "exit n7");
    from = who(s, id, r.line);
    T_EQ_STR(from.exit, "N7");
    sbr_moved(g, &r, &from);
    T_EQ_INT(r.n, 1);
    T_EQ_INT(sbr_shown(g, &r, &pc), 0);
    T_ASSERT(sbx_dist_ft(pc.pt[0], from.ac.from) < 5.0 && sbx_dist_ft(pc.pt[pc.npt - 1u], to.at) < 80.0);
    OK(id, r.line);
    T_ASSERT(taxied(s, id, &w, &exit));
    T_ASSERT(sbx_dist_ft(w.pt[w.npt - 1u], to.at) < 80.0);
    T_ASSERT(fmin(beside_way(from.ac.from, w.pt, w.npt), beside_way(from.ac.from, exit.pt, exit.npt)) < 60.0);
    sbr_end(&r);
    sbx_sim_free(s);
    sbr_free(g);
    sbx_apt_free(&a);
}

enum { STANDS, MOVES, ON_FINAL, ROLLS, CLEARS, WHERE };
typedef struct {
    int sent, off, told;         /* so many commands, and of those that were told an exit, so many taxied beside what was drawn */
    int kept, refused;           /* clicks */
} tally;

/* An aircraft somewhere in that state. 0: it did not get there. */
static uint32_t put(sbx_sim *s, const sbx_apt *a, int where, int *told)
{
    static const char *const RW[] = {"28r", "28l", "10r", "10l", "16", "34"};
    static const char *const TYPE[][2] = {{"l j", "a320"}, {"l j", "b738"}, {"h j", "b77w"}, {"l t", "at76"}, {"s p", "c172"}};
    static const char *const AT[] = {"i l j @401R a320", "i l j @110R b738", "i h j @311L b77w", "i l t @201 at76", "i s p @412 c172"};
    const char *rw = RW[rnd(6)];
    char line[80];
    uint32_t id;
    int i, k;
    *told = 0;
    if (where == STANDS || where == MOVES) {
        id = play_add(s, AT[rnd(5)]);
        snprintf(line, sizeof line, "taxi @%s", a->s[any(a, SBX_PARKING).surface].name);
        if (play_cmd(s, id, line) != 0)
            return 0;
        play_run(s, 40.0 + rnd(150));
        if (where == STANDS && play_cmd(s, id, "hold") == 0)
            play_run(s, 15);
        return play_at(s, id)->st == SBX_ST_PARKED ? 0 : id;
    }
    k = (int)rnd(5);
    id = play_add(s, play_text("i %s %s 3 %s", TYPE[k][0], rw, TYPE[k][1]));
    if (where == ON_FINAL)
        play_run(s, rnd(60));
    else {
        UNTIL(id, SBX_ST_LANDING, 300);
        play_run(s, (double)rnd(30) / 5.0);
    }
    for (i = where != CLEARS && rnd(3) != 0 ? 0 : 200; i < 200 && !*told; i++) {
        int x = any(a, SBX_TAXIWAY).surface;
        snprintf(line, sizeof line, "exit %s", a->s[x].name);
        *told = sct_meets(a, (size_t)x, rw) && play_cmd(s, id, line) == 0;
    }
    for (i = 0; where == CLEARS && i < 5 * 120 && play_at(s, id)->st != SBX_ST_CLEARING; i++)
        play_step(s);
    return id;
}

/* One or two clicks, and then what the aircraft does. */
static void go(const sbx_apt *a, const sbr *g, int where, tally *t)
{
    static sbx_way w, exit;
    sbx_sim *s = play_start_on(a, rnd_x);
    int told, i, n = 0, clicks = 1 + (int)rnd(2);
    uint32_t id = put(s, a, where, &told);
    sbr_place to[2];
    sbr_route r;
    sbr_piece pc;
    sbr_who from;
    sbx_pt mark;
    if (id == 0 || sbx_sim_get(s, id) == NULL) {
        sbx_sim_free(s);
        return;
    }
    from = who(s, id, "taxi ");
    if (told)
        T_ASSERT(from.told && strcmp(from.exit, play_at(s, id)->exit) == 0); /* what is drawn begins there */
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &from, "taxi ");
    for (i = 0; i < clicks; i++) {
        char was[SBX_LINE_MAX + 1];
        int why;
        to[n] = any(a, i + 1 < clicks || rnd(3) == 0 ? SBX_TAXIWAY : SBX_PARKING);
        memcpy(was, r.line, sizeof was);
        T_EQ_INT(sbr_try(g, &r, &to[n], &pc), 0);
        why = sbr_click(g, &r, &to[n]);
        if (why == 0) {
            n++;
            t->kept++;
        } else { /* in words, and the line is as it was */
            T_ASSERT(why == SBR_NO_WAY || why == SBR_LEFT_OUT || why == SBR_TOO_LONG);
            T_EQ_STR(r.line, was);
            t->refused++;
        }
    }
    if (n > 0) {
        OK(id, r.line);
        t_checks++;
        if (!taxied(s, id, &w, &exit))
            t_fail(__FILE__, __LINE__, "never taxied: %s, \"%s\"", r.line, play_at(s, id)->status);
        else {
            double end = sbx_dist_ft(w.pt[w.npt - 1u], to[n - 1].at);
            t->sent++;
            t_checks += 2;
            if (end > 80.0) /* it stops where it was clicked */
                t_fail(__FILE__, __LINE__, "%s ends %.0f ft from the click", r.line, end);
            if (n == 2 && sbr_mark(g, &r, 0, &mark) == 1 &&
                fmin(beside_way(mark, w.pt, w.npt), beside_way(mark, exit.pt, exit.npt)) > 175.0)
                t_fail(__FILE__, __LINE__, "%s leaves out the first click by %.0f ft", r.line, beside_way(mark, w.pt, w.npt));
            if (where >= ON_FINAL)
                T_ASSERT(on_grass(a, &w) < 150.0);
            if (told && !play_was_heard(play_text(TE(sweatbox_report_exit_missed), from.exit))) {
                double off = fmin(beside_way(from.ac.from, w.pt, w.npt), beside_way(from.ac.from, exit.pt, exit.npt));
                T_ASSERT(off < 60.0);
                T_EQ_INT(sbr_shown(g, &r, &pc), 0);
                t->told++;
                for (i = 0; i < (int)w.npt; i++) /* the way that was drawn, behind the turn off the runway */
                    if (sbx_dist_ft(w.pt[i], w.pt[0]) > 600.0 && beside_way(w.pt[i], pc.pt, pc.npt) > 200.0)
                        break;
                t->off += i < (int)w.npt;
            }
        }
    }
    sbr_end(&r);
    sbx_sim_free(s);
}

static void test_go(void)
{
    static const char *const NAME[WHERE] = {
        "sbxgo: any click is where it goes: standing", "sbxgo: any click is where it goes: taxiing",
        "sbxgo: any click is where it goes: on final", "sbxgo: any click is where it goes: on the runway",
        "sbxgo: any click is where it goes: on its way off the runway"};
    sbx_apt a;
    sbr *g;
    int where, i;
    tally t;
    play_manual_airport(&a);
    g = sbr_new(&a);
    rnd_x = 20261228u;
    for (where = 0; where < WHERE; where++) {
        memset(&t, 0, sizeof t);
        T_CASE(NAME[where]);
        for (i = 0; i < 40; i++)
            go(&a, g, where, &t);
        T_ASSERT(t.sent >= 25);
        T_ASSERT(t.refused * 50 <= t.kept); /* a rare thing */
        if (where == ON_FINAL || where == ROLLS)
            T_ASSERT(t.told >= 10 && t.off * 10 <= t.told);
    }
    sbr_free(g);
    sbx_apt_free(&a);
}

/* ---- a push back ----------------------------------------------------------------------------- */

static sbr_who who_is_pushed(const sbx_sim *s, uint32_t id)
{
    static v2_sbx_aircraft a;
    static v2_sbx_route r;
    sbr_who w;
    (void)records(s, id, &a, &r);
    sct_who_taxies(sbx_sim_airport(s), NULL, NULL, &a, NULL, 1, "push ", &w);
    return w;
}

/* Sent: how far beside the way that was drawn (sbr_plan of the line) the aircraft's own way leads, at the most. < 0: refused. */
static double pushed_beside(sbx_sim *s, uint32_t id, const sbr *g, const sbr_who *from, const char *line, sbx_route *drawn, sbx_way *w)
{
    char err[400];
    double worst = 0.0;
    size_t i;
    memset(drawn, 0, sizeof *drawn);
    if (sbr_plan(g, from, line + 5, drawn, err, sizeof err) != 0 || play_cmd(s, id, line) != 0 || !sbx_sim_way(s, id, w))
        return -1.0;
    for (i = 0; i < w->npt; i++)
        worst = fmax(worst, beside_way(w->pt[i], drawn->pt, drawn->npt));
    for (i = 0; i < drawn->npt; i++)
        worst = fmax(worst, beside_way(drawn->pt[i], w->pt, w->npt));
    return worst;
}

static sbr_place middle_of(const sbx_apt *a, const char *name)
{
    sbr_place p;
    const sbx_surface *s;
    size_t k;
    p.surface = sbx_apt_find(a, SBX_TAXIWAY, name, NULL);
    T_ASSERT(p.surface >= 0);
    s = &a->s[p.surface];
    k = s->npt / 2u;
    p.at.lat = (s->pt[k - 1u].lat + s->pt[k].lat) / 2.0;
    p.at.lon = (s->pt[k - 1u].lon + s->pt[k].lon) / 2.0;
    return p;
}

static void test_push(void)
{
    static sbx_way w;
    static v2_sbx_aircraft rec;
    static v2_sbx_route told;
    sbx_apt a;
    sbr *g;
    sbx_sim *s;
    sbr_route r;
    sbr_piece pc;
    sbr_who from, then;
    sbr_place f1, e1, st;
    sbx_route drawn;
    char one[SBX_LINE_MAX + 1], two[SBX_LINE_MAX + 1];
    double nose;
    uint32_t id;
    int hdg = 0;
    play_manual_airport(&a);
    g = sbr_new(&a);
    s = play_start_on(&a, 41);
    id = play_add(s, "i l j @401R a320");
    from = who_is_pushed(s, id);
    T_ASSERT(from.push && from.ac.parked);
    T_ASSERT(from.ac.hdg_true == a.s[sbx_apt_find(&a, SBX_PARKING, "401R", NULL)].heading); /* not what the record has room for */
    f1 = middle_of(&a, "F1");
    e1 = middle_of(&a, "E1");
    st = stand(&a, "402R");
    memset(&r, 0, sizeof r);

    T_CASE("sbxgo: a push back is clicked from taxiway to taxiway");
    sbr_begin(&r, &from, "push ");
    T_EQ_INT(sbr_try(g, &r, &f1, &pc), 0);
    T_ASSERT(pc.npt > 2 && pc.back == pc.npt - 1u && sbx_dist_ft(pc.pt[pc.npt - 1u], f1.at) < 45.0);
    T_EQ_INT(sbr_click(g, &r, &f1), 0);
    T_ASSERT(r.n == 1 && strncmp(r.line, "push ", 5) == 0 && strchr(r.line, '/') != NULL);
    snprintf(one, sizeof one, "%s", r.line);
    T_EQ_INT(sbr_click(g, &r, &e1), 0);
    T_ASSERT(r.n == 2 && r.exact && strncmp(r.line, "push ", 5) == 0 && strstr(r.line, "e1 53.") != NULL);
    snprintf(two, sizeof two, "%s", r.line);
    T_ASSERT(sbr_click(g, &r, &st) != 0); /* a stand and a runway are nothing for a tug */
    st.surface = sbx_apt_find(&a, SBX_RUNWAY, "28L", NULL);
    st.at = a.s[st.surface].pt[0];
    T_ASSERT(sbr_click(g, &r, &st) != 0);
    T_EQ_STR(r.line, two);
    { /* it can go there, but its end would be too far from the click: that is said, for the click and before it */
        sbr_who big = who_is_pushed(s, play_add(s, "i l j @414 b77w"));
        sbr_route q;
        sbr_place l6;
        memset(&q, 0, sizeof q);
        l6.surface = sbx_apt_find(&a, SBX_TAXIWAY, "LINK6", NULL);
        l6.at.lat = 53.42193;
        l6.at.lon = -6.24725;
        sbr_begin(&q, &big, "push ");
        T_EQ_INT(sbr_settle(g, &q, &l6, &pc), SBR_NO_WAY);
        T_EQ_STR(sbr_why(&q), T(gui_sweatbox_map_push_spot));
        T_EQ_INT(sbr_click(g, &q, &l6), SBR_NO_WAY);
        T_EQ_STR(sbr_why(&q), T(gui_sweatbox_map_push_spot));
        T_EQ_STR(q.line, "push ");
        sbr_end(&q);
    }

    T_CASE("sbxgo: the last click or drag turns the nose, and all of it is taken back one by one");
    T_EQ_INT(sbr_shown(g, &r, &pc), 0);
    nose = pc.nose;
    T_ASSERT(sbr_by_nose(g, &r, &e1, 100.0) && !sbr_by_nose(g, &r, &f1, 100.0));
    st.at = sbx_offset(pc.pt[pc.npt - 1u], sbx_norm360(nose + 180.0), 0.1);
    T_EQ_INT(sbr_nose_try(g, &r, st.at, -1, &pc, &hdg), 0);
    T_ASSERT(pc.back + 1u < pc.npt); /* it cannot turn there: farther back, and forward again */
    T_EQ_INT(sbr_nose(g, &r, st.at, -1), 0);
    T_ASSERT(strncmp(r.line, two, strlen(two)) == 0 && strstr(r.line, " facing ") != NULL);
    T_EQ_INT(sbr_shown(g, &r, &pc), 0);
    T_ASSERT(fabs(sbx_angle(pc.nose, nose)) > 150.0);
    snprintf(one, sizeof one, "%s", r.line);
    T_ASSERT(sbr_can_undo(&r) && sbr_undo(g, &r) == 0);
    T_EQ_STR(r.line, two);
    T_ASSERT(sbr_undo(g, &r) == 0 && r.n == 1 && sbr_undo(g, &r) == 0 && r.n == 0 && !sbr_can_undo(&r));
    T_EQ_STR(r.line, "push ");

    T_CASE("sbxgo: what is sent is what was drawn, and a taxi route behind it begins at its end");
    T_ASSERT(pushed_beside(s, id, g, &from, one, &drawn, &w) >= 0.0);
    T_ASSERT(w.push && w.back + 1u < w.npt && sbx_dist_ft(w.pt[w.npt - 1u], drawn.pt[drawn.npt - 1u]) < 3.0);
    T_ASSERT(records(s, id, &rec, &told));
    sct_who_taxies(&a, NULL, NULL, &rec, &told, 0, "taxi ", &then);
    T_ASSERT(!then.push && !then.ac.parked && sbx_dist_ft(then.ac.from, w.pt[w.npt - 1u]) < 1.0);
    T_ASSERT(fabs(sbx_angle(then.ac.hdg_true, drawn.nose)) < 5.0); /* it was pulled forward: the nose is in front */
    told.push = 0;
    told.back = told.npoint - 1u; /* an older server's: tail first to its end */
    sct_who_taxies(&a, NULL, NULL, &rec, &told, 0, "taxi ", &then);
    T_ASSERT(fabs(sbx_angle(then.ac.hdg_true, drawn.nose)) > 150.0);
    sbx_route_free(&drawn);
    sbr_end(&r);
    sbr_free(g);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* From any stand, one or two clicks anywhere on the taxiways near it, and sometimes the nose: drawn, and sent. */
static void test_push_any(void)
{
    static sbx_way w;
    static const char *const TYPE[] = {"a320", "b77w", "c172", "at76"};
    sbx_apt a;
    sbr *g;
    int i, k, sent = 0, refused = 0, told = 0, turned = 0, two = 0, near_ = 0;
    play_manual_airport(&a);
    g = sbr_new(&a);
    rnd_x = 20261229u;
    T_CASE("sbxgo: any push back that is clicked goes there as it was drawn");
    for (i = 0; i < 160; i++) {
        sbx_sim *s = play_start_on(&a, rnd_x);
        sbr_route r;
        sbr_piece pc;
        sbr_who from;
        sbr_place to, last;
        const char *from_stand;
        sbx_route drawn;
        char z[80];
        int hdg, clicks = 1 + (int)rnd(2), got = 0;
        uint32_t id;
        double off, end;
        const char *type = TYPE[rnd(4)];
        to = any(&a, SBX_PARKING);
        snprintf(z, sizeof z, "i l j @%s %s", a.s[to.surface].name, type);
        id = play_add(s, z);
        from_stand = a.s[to.surface].name;
        last = to;
        from = who_is_pushed(s, id);
        memset(&r, 0, sizeof r);
        sbr_begin(&r, &from, "push ");
        for (k = 0; k < clicks; k++) {
            char was[SBX_LINE_MAX + 1];
            int tries = 0, can, why;
            do
                to = any(&a, SBX_TAXIWAY);
            while (sbx_dist_ft(to.at, from.ac.from) > 2200.0 && ++tries < 5000);
            memcpy(was, r.line, sizeof was);
            can = sbr_try(g, &r, &to, &pc);
            if ((why = sbr_click(g, &r, &to)) == 0) {
                T_EQ_INT(can, 0);
                last = to;
                got++;
            } else {
                T_EQ_STR(r.line, was);
                T_ASSERT(sbr_why(&r)[0] == '\0' || strcmp(sbr_why(&r), TE(sweatbox_route_push_beside)) != 0); /* it is on one */
                T_ASSERT(why != SBR_NO_WAY || sbr_why(&r)[0] != '\0'); /* never without a reason */
                refused++;
                told += sbr_why(&r)[0] != '\0';
            }
        }
        if (got > 0) {
            int nosed = 0;
            two += got == 2;
            if (rnd(3) == 0) {
                sbx_pt p = sbx_offset(last.at, (double)rnd(360), 0.1);
                if (sbr_nose_try(g, &r, p, -1, &pc, &hdg) == 0) {
                    double nose = pc.nose;
                    T_EQ_INT(sbr_nose(g, &r, p, -1), 0);
                    T_ASSERT(sbr_shown(g, &r, &pc) == 0 && (strstr(r.line, "facing") == NULL || fabs(sbx_angle(pc.nose, nose)) < 5.0));
                    nosed = 1;
                    turned++;
                }
            }
            off = pushed_beside(s, id, g, &from, r.line, &drawn, &w);
            t_checks += 2;
            if (off < 0.0 || off > 6.0)
                t_fail(__FILE__, __LINE__, "%s from %s, %s: %.0f ft beside what was drawn", type, from_stand, r.line, off);
            else {
                end = sbx_dist_ft(w.pt[w.npt - 1u], last.at);
                sent++;
                near_ += end <= 45.0;
                if (end > 120.0)
                    t_fail(__FILE__, __LINE__, "%s, %s ends %.0f ft from the click%s", type, r.line, end, nosed ? ", nose" : "");
            }
            sbx_route_free(&drawn);
        }
        sbr_end(&r);
        sbx_sim_free(s);
    }
    /* refused: beyond a runway, or farther than a tug goes, and it says so */
    T_ASSERT(sent >= 120 && refused <= 70 && told * 4 >= refused * 3 && turned >= 30 && two >= 35 && near_ * 20 >= sent * 19);
    sbr_free(g);
    sbx_apt_free(&a);
}

void suite_gui_sbxgo(void)
{
    test_begins();
    test_lesson();
    test_seen();
    test_kept();
    test_other_exit();
    test_go();
    test_push();
    test_push_any();
}
