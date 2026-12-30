/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data that somebody made to stop the server (sweatbox/navdata.h): as much
 * of one name, on one airway, at one airport as a file may have, so that every word of a
 * command finds all of it. No command may take long (internal.h: NAV_WORK_MAX), and
 * one that would take long is refused as a whole. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/navset.h"

#define COMMAND_S 1.0        /* of processor time, on the slowest machine and with sanitizers; it is 0.01 where this was written */

/* ---- such files ------------------------------------------------------------------------------- */

typedef struct {
    sbx_nav *n;
    size_t pts, wps, rts, legs; /* room for so many */
} world;

static world world_new(size_t pts, size_t aws, size_t wps, size_t rts, size_t legs)
{
    world w;
    w.n = nav_new();
    w.pts = pts;
    w.wps = wps;
    w.rts = rts;
    w.legs = legs;
    w.n->pt = calloc(pts + 1u, sizeof *w.n->pt);
    w.n->aw = calloc(aws + 1u, sizeof *w.n->aw);
    w.n->wp = calloc(wps + 1u, sizeof *w.n->wp);
    w.n->rt = calloc(rts + 1u, sizeof *w.n->rt);
    w.n->leg = calloc(legs + 1u, sizeof *w.n->leg);
    w.n->hold = calloc(1, sizeof *w.n->hold);
    memcpy(w.n->about.icao, "XXDB", 5);
    return w;
}

static uint32_t point(world *w, const char *id, int kind, const char *apt, double lat, double lon)
{
    sbx_nav_pt *p = &w->n->pt[w->n->npt++];
    if (w->n->npt > w->pts)
        abort();
    snprintf(p->id, sizeof p->id, "%s", id);
    snprintf(p->region, sizeof p->region, "XX");
    snprintf(p->apt, sizeof p->apt, "%s", apt);
    p->kind = (unsigned char)kind;
    p->pos.lat = (double)nav_fixed(lat, NAV_PER_DEG) / NAV_PER_DEG;
    p->pos.lon = (double)nav_fixed(lon, NAV_PER_DEG) / NAV_PER_DEG;
    p->length_ft = kind == SBX_NV_RUNWAY ? 9000.0f : 0.0f;
    return (uint32_t)(w->n->npt - 1u);
}

/* "S00", "S01"..., "S0Z", "S10": in the order of a set. */
static const char *numbered(const char *begin, size_t i, int digits)
{
    static char z[4][8];
    static int turn;
    char *s = z[turn = (turn + 1) % 4];
    size_t n = strlen(begin);
    memcpy(s, begin, n);
    s[n + (size_t)digits] = '\0';
    for (; digits > 0; digits--, i /= 36u)
        s[n + (size_t)digits - 1u] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[i % 36u];
    return s;
}

static void route(world *w, uint32_t apt, int kind, const char *id, int part, const char *trans, const char *rwy, size_t legs, const uint32_t *fix)
{
    sbx_nav_route *r = &w->n->rt[w->n->nrt++];
    size_t i;
    if (w->n->nrt > w->rts || w->n->nleg + legs > w->legs)
        abort();
    snprintf(r->id, sizeof r->id, "%s", id);
    snprintf(r->trans, sizeof r->trans, "%s", trans);
    snprintf(r->rwy, sizeof r->rwy, "%s", rwy);
    r->type = kind == SBX_NP_APPROACH ? 'I' : '\0';
    r->kind = (unsigned char)kind;
    r->part = (unsigned char)part;
    r->apt = apt;
    r->leg = w->n->leg + w->n->nleg;
    r->nleg = legs;
    for (i = 0; i < legs; i++) {
        sbx_nav_leg *l = &w->n->leg[w->n->nleg++];
        l->term = i == 0 ? SBX_PT_IF : SBX_PT_TF;
        l->fix = fix[i];
        l->rec = l->center = SBX_NAV_NONE;
        l->theta = l->rho = l->course = l->dist = -1.0f;
    }
}

/* As a file, and read again: what a server gets. NULL: it is not taken. */
static const sbx_nav *as_file(world *w)
{
    buf b;
    char err[300] = "";
    const sbx_nav *n = NULL;
    buf_init(&b, 2u * SBX_NAV_FILE_MAX);
    T_EQ_INT(nav_index(w->n), 0);
    nav_count(w->n);
    T_EQ_INT(sbx_nav_write(w->n, &b), 0);
    (void)sbx_nav_read(buf_slice(&b), &n, TEXT_ENGLISH, err, sizeof err);
    buf_free(&b);
    sbx_nav_drop(w->n);
    return n;
}

/* 100 airways that go through the same points, to and fro. */
static const sbx_nav *airways(size_t each)
{
    enum { AIRWAYS = 100, POINTS = 1000 };
    world w = world_new(POINTS + 1u, AIRWAYS, AIRWAYS * each, 1, 1);
    size_t i, k;
    for (i = 0; i < POINTS; i++)
        point(&w, numbered("P", i, 3), SBX_NV_FIX, "", 53.6, -9.0 + 0.004 * (double)i);
    point(&w, "XXDB", SBX_NV_AIRPORT, "", NAV_WORLD_LAT, NAV_WORLD_LON);
    for (k = 0; k < AIRWAYS; k++) {
        sbx_nav_airway *a = &w.n->aw[w.n->naw++];
        snprintf(a->id, sizeof a->id, "%s", numbered("U", k, 2));
        a->p = w.n->wp + w.n->nwp;
        a->n = each;
        for (i = 0; i < each; i++) /* the places that two of them share are far from each other on both */
            w.n->wp[w.n->nwp++].pt = (uint32_t)(i + 1u < each ? (i * (k % 2u ? 1u : 7u)) % POINTS : 500u + k);
        w.n->wp[w.n->nwp - 1u].end = 1;
    }
    return as_file(&w);
}

/* 120 names, and each of them that often, beside each other. */
static const sbx_nav *names(size_t each)
{
    enum { NAMES = 120 };
    world w = world_new(NAMES * each + 1u, 0, 0, 1, 1);
    size_t i, k;
    for (k = 0; k < NAMES; k++)
        for (i = 0; i < each; i++)
            point(&w, numbered("N", k, 2), SBX_NV_FIX, "", 53.6, -9.0 + 0.002 * (double)i + 0.01 * (double)(k % 20u));
    point(&w, "XXDB", SBX_NV_AIRPORT, "", NAV_WORLD_LAT, NAV_WORLD_LON);
    return as_file(&w);
}

/* Everything that an airport may have. The fixes are beside each other. */
typedef struct {
    size_t stars, star_trans, sids, sid_trans, apps, app_trans, legs;
    int real; /* the transitions of arrivals begin at 10 fixes, and the fixes are not all in one line */
} much;

static const sbx_nav *airport(const much *m, const char *icao)
{
    enum { FIXES = 460 };
    uint32_t fix[FIXES], apt, home, rw;
    size_t i, k, rts = m->stars * m->star_trans + m->sids * m->sid_trans + m->apps * (m->app_trans + 1u);
    world w = world_new(FIXES + 4u, 1, FIXES, rts, rts * m->legs + 1u);
    for (i = 0; i < FIXES; i++)
        fix[i] = point(&w, numbered("F", i, 2), SBX_NV_FIX, "", 53.6 + (m->real ? 0.02 * (double)(i % 23u) : 0.0), -9.0 + 0.004 * (double)i);
    home = apt = point(&w, "XXDB", SBX_NV_AIRPORT, "", NAV_WORLD_LAT, NAV_WORLD_LON);
    if (strcmp(icao, "XXDB") != 0)
        apt = point(&w, icao, SBX_NV_AIRPORT, "", 53.6, -4.0);
    rw = home;
    for (i = 0; i < m->sids * m->sid_trans; i++)
        route(&w, apt, SBX_NP_SID, numbered("D", i / m->sid_trans, 3), i % m->sid_trans == 0 ? SBX_NR_RUNWAY : SBX_NR_ENROUTE,
              i % m->sid_trans == 0 ? "09" : numbered("T", i % m->sid_trans, 3), "", m->legs, fix + i % 200u);
    for (i = 0; i < m->stars * m->star_trans; i++)
        route(&w, apt, SBX_NP_STAR, numbered("S", i / m->star_trans, 3), i % m->star_trans == 0 ? SBX_NR_COMMON : SBX_NR_ENROUTE,
              i % m->star_trans == 0 ? "" : numbered("T", i % m->star_trans, 3), "", m->legs, fix + (i % m->star_trans == 0 ? 200u : m->real ? 6u * (i % 10u) : 0u));
    for (k = 0; k < m->apps; k++) {
        for (i = 0; i < m->app_trans; i++)
            route(&w, apt, SBX_NP_APPROACH, numbered("I", k, 3), SBX_NR_TRANSITION, numbered("T", i, 3), "", m->legs, fix + i % 200u);
        route(&w, apt, SBX_NP_APPROACH, numbered("I", k, 3), SBX_NR_FINAL, "", numbered("", k + 36u * 36u, 3), m->legs, fix + 220);
    }
    (void)rw;
    w.n->aw[0].p = w.n->wp; /* along all of its fixes */
    w.n->aw[0].n = FIXES;
    w.n->naw = 1;
    snprintf(w.n->aw[0].id, sizeof w.n->aw[0].id, "UX1");
    for (i = 0; i < FIXES; i++)
        w.n->wp[i].pt = fix[i];
    w.n->wp[FIXES - 1].end = 1;
    w.n->nwp = FIXES;
    return as_file(&w);
}

/* ---- and commands ------------------------------------------------------------------------------------- */


/* A session with n, which is the session's then. */
static sbx_sim *session(const sbx_nav *n)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, 7);
    sbx_apt_free(&a);
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "made.nav");
    sbx_nav_drop(n);
    return s;
}

static void saved(const sbx_sim *s, buf *b)
{
    buf_init(b, 64u * 1024u * 1024u);
    T_EQ_INT(sbx_sim_save(s, b), 0);
}

static long most_work; /* that one command took */

/* One command: in time, and if it is too much, then nothing has changed and that is said. 1: it was too much. */
static int cmd(sbx_sim *s, uint32_t id, const char *line)
{
    buf a, b;
    clock_t t;
    double took;
    int rc, over;
    size_t count = sbx_sim_count(s);
    saved(s, &a);
    t = clock();
    rc = play_cmd(s, id, line);
    took = (double)(clock() - t) / CLOCKS_PER_SEC;
    t_checks++;
    if (took > COMMAND_S)
        t_fail(__FILE__, __LINE__, "\"%.60s\" took %.3f s", line, took);
#ifdef NAVWORK_TIMES
    if (took > 0.002)
        printf("%7.2f ms %8ld %s %.90s\n", took * 1e3, NAV_WORK_MAX - s->looks, rc != 0 && play_like(play_said, TE(sweatbox_fms_too_much)) ? "OVER" : rc != 0 ? "no  " : "done", line);
#endif
    over = rc != 0 && play_like(play_said, TE(sweatbox_fms_too_much));
    most_work = over ? NAV_WORK_MAX : NAV_WORK_MAX - s->looks > most_work ? NAV_WORK_MAX - s->looks : most_work;
    if (over && id != 0) {
        saved(s, &b);
        T_ASSERT(a.len == b.len && memcmp(a.p, b.p, a.len) == 0);
        buf_free(&b);
    } else if (over) /* who did not come has had a name and a number */
        T_EQ_INT(sbx_sim_count(s), count);
    buf_free(&a);
    return over;
}

/* begin and then the names from `from` on, as many as go into a line. */
static const char *line_of(const char *begin, const char *stem, int digits, size_t from, size_t of, size_t cap)
{
    static char z[SBX_LINE_MAX + 1];
    size_t n = (size_t)snprintf(z, sizeof z, "%s", begin), i;
    for (i = 0; n + strlen(stem) + (size_t)digits + 1u < cap; i++)
        n += (size_t)snprintf(z + n, sizeof z - n, " %s", numbered(stem, of > 0 ? (from + i) % of : 0, digits));
    return z;
}

static uint32_t in_air(sbx_sim *s)
{
    OK(0, "add i l j -270 60 11000");
    return sbx_sim_at(s, sbx_sim_count(s) - 1u)->id;
}

static uint32_t at_stand(sbx_sim *s)
{
    char z[80];
    size_t i;
    for (i = 0; i < s->f->apt.ns; i++)
        if (s->f->apt.s[i].kind == SBX_PARKING) {
            snprintf(z, sizeof z, "add i l j @%s", s->f->apt.s[i].name);
            if (play_cmd(s, 0, z) == 0)
                return sbx_sim_at(s, sbx_sim_count(s) - 1u)->id;
        }
    t_fail(__FILE__, __LINE__, "no stand");
    return 0;
}

static void along(void)
{
    sbx_sim *s = session(airways(NAV_AIRWAY_MAX));
    uint32_t id = in_air(s);
    int over = 0;
    over += cmd(s, id, line_of("rte P000", "U", 2, 0, 100, SBX_LINE_MAX));
    over += cmd(s, id, line_of("rte P00A", "U", 2, 1, 2, SBX_LINE_MAX));
    OK(id, "rte P000 U01 P00A");
    over += cmd(s, id, line_of("then", "U", 2, 1, 100, SBX_LINE_MAX));
    over += cmd(s, id, "via U01 P0A0");
    over += cmd(s, id, line_of("dct P000", "U", 2, 1, 100, 80));
    over += cmd(s, 0, line_of("add i l j -270 60 11000 rte P000", "U", 2, 0, 100, SBX_LINE_MAX));
    over += cmd(s, 0, line_of("add i l j P000 11000 rte P000", "U", 2, 0, 100, SBX_LINE_MAX));
    T_ASSERT(over > 0);
    play_run(s, 2);
    sbx_sim_free(s);
}

static void of_one_name(void)
{
    sbx_sim *s = session(names(NAV_NAMED_MAX));
    uint32_t id = in_air(s);
    cmd(s, id, line_of("rte", "N", 2, 0, 200, SBX_LINE_MAX));
    cmd(s, id, line_of("dct", "N", 2, 0, 200, SBX_LINE_MAX));
    cmd(s, id, line_of("dct", "N", 2, 0, 200, 60));
    cmd(s, id, "dct N00 N01 N02");
    cmd(s, id, line_of("then", "N", 2, 7, 200, SBX_LINE_MAX));
    cmd(s, id, "int N0A 270");
    cmd(s, id, "hfix N0B");
    cmd(s, id, "arc N0C 20");
    cmd(s, id, "where");
    cmd(s, id, "fix N0D");
    cmd(s, id, "fix N0D090010");
    cmd(s, 0, "arrivals N0E 50 5");
    cmd(s, id, "at N0F fh 180");
    play_run(s, 2);
    sbx_sim_free(s);
}

/* Its procedures, and commands for each kind of them. */
static void of_one_airport(const much *m, int most)
{
    sbx_sim *s = session(airport(m, "XXDB"));
    uint32_t id = in_air(s), gnd = at_stand(s);
    size_t i;
    static const char *const LINE[] = {
        "procs", "procs sid", "procs 28L", "chart D000", "chart S000", "chart I000", "rte F00 UX1 F5K S000 XXDB", "star S000", "star S000.T001", "star T002 S001",
        "star S99", "dct F00", "then F01 F02 S000", "app I000", "app 100", "app I001 from T003", "app I001 via F05", "expect 101", "capp", "missed", "rwy 100", "star S001 100",
        "app vectors 102", "cvia", "dvia", "rejoin", "loc 100", "ptac tr 090 3000 ils 100", "asfiled",
    };
    int over = 0;
    for (i = 0; i < sizeof LINE / sizeof *LINE; i++)
        over += cmd(s, id, LINE[i]);
    over += cmd(s, id, line_of("rte F00 UX1 F5K", "S", 3, 0, 1, SBX_LINE_MAX));
    over += cmd(s, id, line_of("rte F00 UX1 F5K", "S", 3, 0, m->stars, SBX_LINE_MAX));
    over += cmd(s, id, line_of("rte", "D", 3, 0, m->sids, SBX_LINE_MAX));
    over += cmd(s, id, line_of("rte S000", "I", 3, 0, m->apps, SBX_LINE_MAX));
    over += cmd(s, gnd, line_of("rte", "D", 3, 0, m->sids, SBX_LINE_MAX));
    over += cmd(s, gnd, "sid D000");
    over += cmd(s, gnd, "sid D001.T001 28L");
    over += cmd(s, gnd, "rwy 28L");
    over += cmd(s, gnd, "ct 28L");
    over += cmd(s, gnd, "fp A320 340 XXDB D000 F00 UX1 F5K S000 XXDB");
    over += cmd(s, gnd, line_of("fp A320 340 XXDB", "D", 3, 0, m->sids, SBX_LINE_MAX));
    over += cmd(s, 0, "arrivals S000 50 5");
    over += cmd(s, 0, "arrivals S001.T001 50 5");
    over += cmd(s, 0, "departures 50 j");
    over += cmd(s, 0, "add i l j S000 rte F00 UX1 F5K S000");
    over += cmd(s, 0, line_of("add i l j S000 rte F00 UX1 F5K", "S", 3, 0, m->stars, SBX_LINE_MAX));
    T_ASSERT(over >= most);
    play_run(s, 5);
    sbx_sim_free(s);
}

static void procedures(void)
{
    static const much M[] = {
        {26, 150, 0, 1, 0, 0, 10, 0}, {3999, 1, 0, 1, 0, 0, 10, 0}, {0, 1, 26, 150, 0, 0, 10, 0}, {0, 1, 2000, 2, 0, 0, 20, 0}, {0, 1, 0, 1, 26, 149, 10, 0},
        {0, 1, 0, 1, 4000, 0, 20, 0}, {8, 150, 8, 150, 8, 149, 10, 0}, {1000, 1, 1000, 1, 1900, 0, 10, 0}, {4, 2, 4, 2, 4, 2, 240, 0},
    };
    size_t i;
    for (i = 0; i < sizeof M / sizeof *M; i++)
        of_one_airport(&M[i], 0);
}

/* Flights to another airport look for the arrival, the runway and the approach that fit best. */
static void elsewhere(void)
{
    static const much M[] = {{1000, 1, 0, 1, 2900, 0, 10, 0}, {13, 150, 0, 1, 13, 149, 10, 0}, {2000, 1, 0, 1, 1000, 1, 5, 0}, {20, 100, 0, 1, 60, 30, 10, 0}};
    size_t i;
    int over = 0;
    for (i = 0; i < sizeof M / sizeof *M; i++) {
        sbx_sim *s = session(airport(&M[i], "YYDB"));
        uint32_t id = in_air(s), gnd = at_stand(s);
        over += cmd(s, id, "rte F00 YYDB");
        over += cmd(s, id, "rte F5K YYDB");
        over += cmd(s, id, "rte F00 UX1 F5K YYDB");
        over += cmd(s, id, "rte F00 S000 YYDB");
        over += cmd(s, gnd, "fp A320 340 XXDB F00 YYDB");
        over += cmd(s, 0, "add i l j -270 60 11000 rte F00 YYDB");
        over += cmd(s, 0, "add i l j F00 11000 rte F00 YYDB");
        play_run(s, 2);
        sbx_sim_free(s);
    }
    T_ASSERT(over > 0);
}

/* A controller amends the flight plan of an aircraft on the ground, which no command limits. */
static void amended(void)
{
    static const much M = {1000, 1, 0, 1, 2900, 0, 10, 0};
    sbx_sim *s = session(airport(&M, "YYDB"));
    uint32_t gnd = at_stand(s);
    clock_t t;
    const sbx_ac *c;
    OK(gnd, "fp A320 340 XXDB F00 F0A XXDB");
    T_ASSERT(sim_get(s, gnd)->plan != NULL);
    play_heard[0] = '\0';
    t = clock();
    T_EQ_INT(sbx_sim_amend(s, gnd, NULL, NULL, "YYDB", -1, 0, "F00", NULL), 0);
    T_ASSERT((double)(clock() - t) / CLOCKS_PER_SEC < COMMAND_S);
    c = sbx_sim_get(s, gnd);
    T_ASSERT(sim_get(s, gnd)->plan == NULL && strcmp(c->arr, "YYDB") == 0);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_route_too_much), c->callsign)));
    sbx_sim_free(s);
}

/* 200 aircraft with long flight plans of their own: as large as a session may be, and quickly. */
static void long_plans(void)
{
    enum { AIRCRAFT = 200, SESSION_MAX = 1024 * 1024 }; /* what v2srv/sweatbox.c keeps of one */
    sbx_sim *s = session(airways(1000)), *t;
    buf a, b;
    size_t i, legs = 0;
    char z[200], err[300] = "";
    clock_t took;
    for (i = 0; i < AIRCRAFT; i++) {
        snprintf(z, sizeof z, "add i l j -%u 60 11000 rte %s %s %s", (unsigned)(1u + i), numbered("P", (i * 7u) % 900u, 3), numbered("U", 1u + 2u * (i % 40u), 2),
                 numbered("P", (i * 7u) % 900u + 70u, 3));
        OK(0, z);
        if (sbx_sim_count(s) != i + 1u || sim_get(s, sbx_sim_at(s, i)->id)->plan == NULL) {
            t_fail(__FILE__, __LINE__, "%s: %s", z, play_said);
            break;
        }
        legs += sim_get(s, sbx_sim_at(s, i)->id)->plan->n;
    }
    T_ASSERT(legs >= 60u * AIRCRAFT);
    buf_init(&a, SESSION_MAX);
    took = clock();
    T_EQ_INT(sbx_sim_save(s, &a), 0);
    took = clock() - took;
    T_ASSERT((double)took / CLOCKS_PER_SEC < COMMAND_S); /* 0.006 */
    t = session(airways(3));
    T_EQ_INT(sbx_sim_load(t, buf_slice(&a), err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT(sbx_sim_count(t), AIRCRAFT);
    saved(t, &b);
    T_ASSERT(a.len == b.len && memcmp(a.p, b.p, a.len) == 0);
    buf_free(&a);
    buf_free(&b);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* As much as the largest airport has, the longest airway and the name that is used most: whoever has real data never hears that it is too
 * much, and there is room for five times as much. */
static void ordinary(void)
{
    static const much M = {40, 8, 100, 2, 25, 7, 6, 1}; /* 720 routes */
    enum { ALIKE = 142, LONG = 221, WORDS = 45 * 5 };
    sbx_sim *s;
    uint32_t id, gnd;
    most_work = 0;
    of_one_airport(&M, 0);
    s = session(airport(&M, "YYDB"));
    id = in_air(s);
    gnd = at_stand(s);
    T_EQ_INT(cmd(s, id, "rte F00 UX1 F5K YYDB"), 0);
    T_EQ_INT(cmd(s, id, "rte F00 S000 YYDB"), 0);
    T_EQ_INT(cmd(s, gnd, "fp A320 340 XXDB F00 UX1 F5K S001 YYDB"), 0);
    T_EQ_INT(cmd(s, 0, "add i l j -270 60 11000 rte F00 UX1 F5K YYDB"), 0);
    sbx_sim_free(s);
    s = session(names(ALIKE));
    id = in_air(s);
    T_EQ_INT(cmd(s, id, line_of("rte", "N", 2, 0, 200, WORDS)), 0);
    T_EQ_INT(cmd(s, 0, line_of("add i l j -270 60 11000 rte", "N", 2, 0, 200, WORDS)), 0);
    sbx_sim_free(s);
    s = session(airways(LONG));
    id = in_air(s);
    T_EQ_INT(cmd(s, id, line_of("rte P000", "U", 2, 0, 100, WORDS)), 0);
    sbx_sim_free(s);
    T_ASSERT(most_work > 0);
    t_checks++;
    if (most_work > NAV_WORK_MAX / 5)
        t_fail(__FILE__, __LINE__, "one command took %ld of %ld", most_work, NAV_WORK_MAX);
#ifdef NAVWORK_TIMES
    printf("ordinary data: %ld of %ld\n", most_work, NAV_WORK_MAX);
#endif
}

/* What no source has is refused, and one less is not. */
static void not_more(void)
{
    much m = {27, 150, 0, 1, 0, 0, 1, 0};
    const sbx_nav *n;
#define TAKEN(call, yes)                  \
    do {                                  \
        n = call;                         \
        T_EQ_INT(n != NULL, (yes));       \
        sbx_nav_drop(n);                  \
    } while (0)
    TAKEN(airways(NAV_AIRWAY_MAX), 1);
    TAKEN(airways(NAV_AIRWAY_MAX - 1u), 1);
    TAKEN(names(NAV_NAMED_MAX), 1);
    TAKEN(names(NAV_NAMED_MAX + 1u), 0);
    TAKEN(airport(&m, "XXDB"), 0); /* 4050 routes of one airport */
    m.stars = 26;
    TAKEN(airport(&m, "XXDB"), 1);
    m.star_trans = 151;
    TAKEN(airport(&m, "XXDB"), 0);
    m.star_trans = 150;
    m.legs = 10;
    TAKEN(airport(&m, "XXDB"), 1); /* 1500 legs of each */
    m.legs = 11;
    TAKEN(airport(&m, "XXDB"), 0);
#undef TAKEN
    {
        world w = world_new(3, 1, NAV_AIRWAY_MAX + 1u, 1, 1);
        size_t i;
        point(&w, "A", SBX_NV_FIX, "", 53.6, -9);
        point(&w, "B", SBX_NV_FIX, "", 53.7, -9);
        point(&w, "XXDB", SBX_NV_AIRPORT, "", NAV_WORLD_LAT, NAV_WORLD_LON);
        w.n->naw = 1;
        w.n->aw[0].p = w.n->wp;
        w.n->aw[0].n = w.n->nwp = NAV_AIRWAY_MAX + 1u;
        snprintf(w.n->aw[0].id, sizeof w.n->aw[0].id, "UX1");
        for (i = 0; i < w.n->nwp; i++)
            w.n->wp[i].pt = (uint32_t)(i % 2u);
        w.n->wp[i - 1u].end = 1;
        T_ASSERT(as_file(&w) == NULL);
    }
}

void suite_sbx_navwork(void)
{
    not_more();
    ordinary();
    along();
    of_one_name();
    procedures();
    elsewhere();
    amended();
    long_plans();
}
