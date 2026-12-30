/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The grid and the scope index of src/world/grid.c against a plain one with
 * a list for every cell (world_ref.c): what is in each cell, range queries,
 * and all that comes of a pass, over many rounds in worlds where aircraft
 * and scopes come, move, change and go; against the distance to everybody,
 * all over the earth; and rounds without memory. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "world_ref.h"

#define NM V2_NM_CM
#define MAX_N 400u

/* ---- two worlds with the same people in them ------------------------------------------------- */

enum { AT_REGION, AT_WORLD, AT_POLES, AT_DATE_LINE, AT_KINDS };

typedef struct {
    world *a, *b; /* the server's, and the one with the plain index */
    fjpool *pool; /* for a */
    uint64_t seed;
    uint32_t now, slot[MAX_N], n;
    int where;
    uint16_t seq;
} duo;

static uint32_t rnd(duo *d, uint32_t below)
{
    d->seed = d->seed * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)((d->seed >> 32) * below >> 32);
}

/* Binary angles: 1/360 of a turn is a degree. */
static uint32_t deg(uint32_t milli) { return (uint32_t)((uint64_t)milli * 4294967296ull / 360000u); }

static void somewhere(duo *d, int where, uint32_t *lat, uint32_t *lon)
{
    switch (where) {
    case AT_REGION:
        *lat = V2_LAT_EQUATOR + deg(48000u + rnd(d, 8000));
        *lon = deg(rnd(d, 20000)) - deg(10000);
        break;
    case AT_POLES:
        *lat = deg(rnd(d, 6000));
        if (rnd(d, 2))
            *lat = V2_LAT_MAX - *lat;
        if (rnd(d, 40) == 0)
            *lat = rnd(d, 2) ? V2_LAT_MAX : 0;
        *lon = deg(rnd(d, 360000));
        break;
    case AT_DATE_LINE:
        *lat = V2_LAT_EQUATOR + deg(rnd(d, 60000)) - deg(20000);
        *lon = 0x80000000u + deg(rnd(d, 12000)) - deg(6000);
        break;
    default:
        *lat = deg(rnd(d, 180001));
        *lon = deg(rnd(d, 360000));
        break;
    }
}

/* Close by, or anywhere. */
static void place(duo *d, uint32_t *lat, uint32_t *lon) { somewhere(d, rnd(d, 10) ? d->where : AT_WORLD, lat, lon); }

static void state(duo *d, uint32_t s, uint32_t lat, uint32_t lon)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.seq = ++d->seq;
    m.t0 = d->now;
    m.lat = lat;
    m.lon = lon;
    m.alt = (int32_t)rnd(d, 1200000);
    m.kind = rnd(d, 3) ? V2_MODEL_LINEAR : V2_MODEL_STATIC;
    if (m.kind == V2_MODEL_LINEAR) {
        m.vn = (int32_t)rnd(d, 50000) - 25000;
        m.ve = (int32_t)rnd(d, 50000) - 25000;
    }
    world_update(d->a, s, &m);
    world_update(d->b, s, &m);
}

static uint32_t some_range(duo *d)
{
    static const uint32_t nm[] = {0, 1, 5, 40, 150, 300, 600, 1500, 4000};
    return rnd(d, 3) ? nm[rnd(d, 9)] * NM : rnd(d, 1500 * NM);
}

static void scope(duo *d, uint32_t s)
{
    world_scope sc;
    world_scope_default(&sc, (uint8_t)rnd(d, 7), some_range(d));
    world_set_scope(d->a, s, &sc);
    world_set_scope(d->b, s, &sc);
}

static void centre(duo *d, uint32_t s)
{
    uint32_t lat, lon, i = rnd(d, WORLD_MAX_VIS);
    place(d, &lat, &lon);
    world_set_vis(d->a, s, i, lat, lon);
    world_set_vis(d->b, s, i, lat, lon);
}

static void come(duo *d)
{
    static const uint8_t flags[] = {WE_V2, WE_V2, WE_V2, WE_FSD, WE_REMOTE, 0};
    uint8_t f = flags[rnd(d, 6)];
    uint32_t s, lat, lon;
    uint64_t id = 1u + rnd(d, UINT32_MAX);
    world_info in;
    if (d->n == MAX_N)
        return;
    memset(&in, 0, sizeof in);
    in.kind = rnd(d, 5) ? V2_ROLE_PILOT : V2_ROLE_ATC;
    s = world_add(d->a, id, f, &in, NULL);
    T_EQ_INT(world_add(d->b, id, f, &in, NULL), s);
    d->slot[d->n++] = s;
    if (in.kind == V2_ROLE_ATC) {
        scope(d, s);
        while (rnd(d, 3) == 0)
            centre(d, s);
    }
    place(d, &lat, &lon);
    if (rnd(d, 12)) /* else: nothing from it yet */
        state(d, s, lat, lon);
}

static void go(duo *d, uint32_t i)
{
    world_remove(d->a, d->slot[i], V2_UNBIND_LOGOFF);
    world_remove(d->b, d->slot[i], V2_UNBIND_LOGOFF);
    d->slot[i] = d->slot[--d->n];
}

static void something(duo *d)
{
    uint32_t i, s, lat, lon;
    if (d->n == 0 || rnd(d, 8) == 0) {
        come(d);
        return;
    }
    i = rnd(d, d->n);
    s = d->slot[i];
    switch (rnd(d, 8)) {
    case 0:
        go(d, i);
        return;
    case 1: /* a jump */
        place(d, &lat, &lon);
        state(d, s, lat, lon);
        return;
    case 2:
        scope(d, s);
        return;
    case 3:
        centre(d, s);
        return;
    case 4: /* its client came back */
        T_EQ_INT(world_obs_reset(d->a, s), world_obs_reset(d->b, s));
        return;
    default: { /* flies on, into the next cell now and then */
        const v2_motion *m = world_latest(d->a, s);
        if (m == NULL)
            return;
        lat = m->lat + rnd(d, deg(400)) - deg(200);
        state(d, s, lat > V2_LAT_MAX ? m->lat : lat, m->lon + rnd(d, deg(400)) - deg(200));
        return;
    }
    }
}

static void on_change(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *v)
{
    const duo *d = ud;
    (void)obs_slot;
    if (v->flags & WV_GONE)
        world_obs_unbound(o, idx, d->now);
    else
        world_obs_bound(o, idx, 0);
}

static void on_demand(void *ud, uint32_t slot, world_ent *e)
{
    (void)ud;
    (void)slot;
    (void)e;
}

static void applied(duo *d)
{
    world_each_change(d->a, on_change, d);
    world_each_change(d->b, on_change, d);
    world_each_demand_change(d->a, on_demand, NULL);
    world_each_demand_change(d->b, on_demand, NULL);
    world_forward(d->a, d->now);
    world_forward(d->b, d->now);
}

/* ---- the same came of it ---------------------------------------------------------------------- */

static int obs_same(const world_obs *x, const world_obs *y)
{
    uint32_t i;
    unsigned t;
    if (x == NULL || y == NULL)
        return x == y;
    if (x->nsorted != y->nsorted || x->visible != y->visible || x->nchanges != y->nchanges || x->n != y->n)
        return 0;
    if (x->far_all != y->far_all || x->hurry != y->hurry || x->moved != y->moved || x->keep_cm != y->keep_cm)
        return 0;
    for (i = 0; i < x->n; i++) {
        const world_vis *p = &x->v[i], *q = &y->v[i];
        if (p->flags != q->flags)
            return 0;
        if ((p->flags & WV_USED) &&
            (p->slot != q->slot || p->gen != q->gen || p->tier != q->tier || p->handle != q->handle ||
             p->session != q->session || p->reason != q->reason))
            return 0;
    }
    if ((x->nsorted > 0 && memcmp(x->sorted, y->sorted, x->nsorted * sizeof *x->sorted) != 0) ||
        (x->nchanges > 0 && memcmp(x->changes, y->changes, x->nchanges * sizeof *x->changes) != 0))
        return 0;
    for (t = 0; t < WORLD_TIERS; t++)
        if (x->nb[t] != y->nb[t] || x->next_scan[t] != y->next_scan[t] ||
            (x->nb[t] > 0 && memcmp(x->bucket[t], y->bucket[t], x->nb[t] * sizeof *x->bucket[t]) != 0))
            return 0;
    return 1;
}

static int slots_same(const uint32_t *x, uint32_t nx, const uint32_t *y, uint32_t ny)
{
    return nx == ny && (nx == 0 || memcmp(x, y, nx * sizeof *x) == 0);
}

/* 0 if all is as in the other world, or where it is not. */
static int worlds_differ(const duo *d)
{
    const world *a = d->a, *b = d->b;
    world_stats x, y;
    uint32_t s;
    if (a->used != b->used || a->count != b->count || a->round_on != b->round_on || a->round_done != b->round_done)
        return 1;
    /* what the step did, and so what it thought each one costs */
    if (!slots_same(a->dlist, a->ndlist, b->dlist, b->ndlist) || !slots_same(a->olist, a->nolist, b->olist, b->nolist))
        return 2;
    for (s = 0; s < a->used; s++) {
        const world_ent *p = &a->e[s], *q = &b->e[s];
        if (p->flags != q->flags || p->demand_tier != q->demand_tier || p->nearest_cm != q->nearest_cm ||
            p->demand_dirty != q->demand_dirty || p->view_want != q->view_want || p->view_have != q->view_have)
            return 3;
        if (memcmp(&p->next, &q->next, sizeof p->next) != 0 || memcmp(&p->demand, &q->demand, sizeof p->demand) != 0 ||
            memcmp(&p->atc, &q->atc, sizeof p->atc) != 0 || p->near_ms != q->near_ms)
            return 4;
        if (!obs_same(p->obs, q->obs))
            return 5;
        if (a->odue_on[s] != b->odue_on[s] || a->odue[s] != b->odue[s])
            return 6;
    }
    world_get_stats(a, &x);
    world_get_stats(b, &y);
    if (x.rounds != y.rounds || x.pairs != y.pairs || x.step_pairs_max != y.step_pairs_max || x.prio != y.prio ||
        x.binds != y.binds || x.unbinds != y.unbinds || x.rebinds != y.rebinds || x.forwards != y.forwards ||
        x.demand_changes != y.demand_changes || x.observers != y.observers)
        return 7;
    return 0;
}

/* ---- the index itself --------------------------------------------------------------------------- */

/* Every cell of a's grid holds what the plain one has there. */
static int cells_differ(const world *w)
{
    uint32_t cell, k = 0, n;
    for (cell = 0; cell < WORLD_CELLS; cell++) {
        const uint32_t *p = ref_cell(cell, &n);
        int used = w->ncells > 0 && (w->cells[cell / 64u].used >> (cell % 64u) & 1u);
        if (used != (n > 0))
            return 1;
        if (n == 0)
            continue;
        if (k >= w->ncells || !slots_same(w->gitems + w->cell_start[k], w->cell_start[k + 1u] - w->cell_start[k], p, n))
            return 1;
        k++;
    }
    return k != w->ncells;
}

static int pops_differ(const world *w)
{
    uint32_t s;
    for (s = 0; s < w->used; s++)
        if (world_grid_pop(w, s) != ref_grid_pop(w, s) || world_grid_eyes(w, s) != ref_grid_eyes(w, s))
            return 1;
    return 0;
}

static int scopes_differ(const world *w, uint32_t cell)
{
    world_scopes it;
    uint32_t i, n;
    const uint32_t *p = ref_cell_scopes(cell, &n);
    world_scopes_at(w, cell, &it);
    for (i = 0; i < n; i++)
        if (world_scopes_next(w, &it) != p[i])
            return 1;
    return world_scopes_next(w, &it) != WORLD_NONE;
}

typedef struct {
    const world *w;
    uint32_t lat, lon, r;
    uint32_t got[MAX_N * 2u], n, hits;
} seen;

static void see(void *ud, uint32_t slot)
{
    seen *v = ud;
    if (v->n < MAX_N * 2u)
        v->got[v->n] = slot;
    v->n++;
}

/* world_query, by the plain index. */
static void see_near(void *ud, uint32_t slot)
{
    seen *v = ud;
    const world *w = v->w;
    if ((w->e[slot].flags & (WE_USED | WE_DYING)) == WE_USED &&
        world_dist_cm(v->lat, v->lon, 0, w->plat[slot], w->plon[slot], 0) <= v->r)
        see(ud, slot);
}

static int query_differs(const world *w, uint32_t lat, uint32_t lon, uint32_t r)
{
    static seen x, y;
    static uint32_t out[MAX_N * 2u];
    size_t n;
    x.n = y.n = 0;
    n = world_grid_each(w, lat, lon, r, see, &x);
    if (n != ref_grid_each(w, lat, lon, r, see, &y) || n != x.n || !slots_same(x.got, x.n, y.got, y.n))
        return 1;
    y.w = w;
    y.lat = lat;
    y.lon = lon;
    y.r = r;
    y.n = 0;
    ref_grid_each(w, lat, lon, r, see_near, &y);
    n = world_query(w, lat, lon, r, out, MAX_N * 2u);
    return !slots_same(out, (uint32_t)n, y.got, y.n);
}

/* Of the round that has just begun in both worlds: b's index is the plain one. */
static void check_index(duo *d, int every_cell)
{
    uint32_t i, lat, lon, bad = 0;
    T_ASSERT(!cells_differ(d->a));
    T_ASSERT(!pops_differ(d->a));
    if (every_cell)
        for (i = 0; i < WORLD_CELLS; i++)
            bad += (uint32_t)scopes_differ(d->a, i);
    for (i = 0; i < 300; i++) {
        place(d, &lat, &lon); /* most of these cells have nobody in them */
        bad += (uint32_t)scopes_differ(d->a, world_cell_of(lat, lon));
    }
    for (i = 0; i < d->a->used; i++)
        if (d->a->phave[i])
            bad += (uint32_t)scopes_differ(d->a, world_cell_of(d->a->plat[i], d->a->plon[i]));
    T_EQ_INT(bad, 0);
    for (i = 0; i < 60; i++) {
        place(d, &lat, &lon);
        bad += (uint32_t)query_differs(d->a, lat, lon, some_range(d));
    }
    /* a circle that all but closes around the world */
    for (i = 0; i < 20; i++)
        bad += (uint32_t)query_differs(d->a, V2_LAT_EQUATOR + deg(53700) + rnd(d, deg(40)), rnd(d, UINT32_MAX), 1650u * NM);
    T_EQ_INT(bad, 0);
}

/* ---- many rounds ---------------------------------------------------------------------------------- */

static void both_pass(duo *d, int every_cell)
{
    d->now += 1000u + rnd(d, 100);
    world_pass(d->a, d->pool, d->now);
    ref_pass(d->b, NULL, d->now);
    check_index(d, every_cell);
    T_EQ_INT(worlds_differ(d), 0);
    applied(d);
}

static void duo_new(duo *d, uint64_t seed, int where, fjpool *pool)
{
    memset(d, 0, sizeof *d);
    d->a = world_new(NULL);
    d->b = world_new(NULL);
    d->pool = pool;
    d->seed = seed;
    d->where = where;
    d->now = 0xffff0000u + rnd(d, 0x10000); /* the time wraps on the way */
}

static void duo_free(duo *d)
{
    world_free(d->a);
    world_free(d->b);
}

/* ---- against every distance ---------------------------------------------------------------------- */

/* The plain index takes its spans from world_grid_span too. This does not:
 * whoever is in range by the distance has to be found, wherever the centre is. */
#define SPREAD 3000u

typedef struct {
    uint8_t in[SPREAD + 64u];
} marks;

static void mark(void *ud, uint32_t slot) { ((marks *)ud)->in[slot] = 1; }

/* Everywhere, but often where circles are hard: at the poles, at the date
 * line, and where one of radius r (0: any) just about closes around the
 * earth, 180 degrees to each side at its edge toward the pole. */
static void hard_place(duo *d, uint32_t i, uint32_t r, uint32_t *lat, uint32_t *lon)
{
    somewhere(d, i % 4 == 0 ? AT_POLES : i % 4 == 1 ? AT_DATE_LINE : AT_WORLD, lat, lon);
    if (i % 4 == 2 && r > 0) {
        double up = (double)r / (double)V2_EARTH_CIRC_CM * 360.0, wide = 179.0 + (double)rnd(d, 1200) / 1000.0;
        double at = acos(up / wide) * (180.0 / 3.14159265358979323846) - up;
        *lat = V2_LAT_EQUATOR + (uint32_t)(int64_t)(at * (4294967296.0 / 360.0));
        if (rnd(d, 2))
            *lat = V2_LAT_MAX - *lat;
    }
}

static uint32_t hard_range(duo *d, uint32_t i)
{
    static const uint32_t nm[] = {1, 20, 55, 150, 400, 1000, 1500, 1650};
    return i % 3 ? nm[rnd(d, 8)] * NM : rnd(d, 1650u * NM);
}

static void test_every_distance(void)
{
    static marks m;
    static uint32_t out[SPREAD];
    duo d;
    uint32_t i, s, lat, lon, r, missed = 0, whole = 0, in_range = 0;
    T_CASE("world grid: nobody in range is left out, wherever the centre is and however wide the circle");
    duo_new(&d, 4000, AT_WORLD, NULL);
    for (i = 0; i < SPREAD; i++) {
        s = world_add(d.a, i + 1u, 0, NULL, NULL);
        T_EQ_INT(world_add(d.b, i + 1u, 0, NULL, NULL), s);
        hard_place(&d, i, 0, &lat, &lon);
        state(&d, s, lat, lon);
    }
    world_pass(d.a, NULL, d.now);
    for (i = 0; i < 3000; i++) {
        size_t n, want = 0;
        world_span sp;
        r = hard_range(&d, i);
        hard_place(&d, i, r, &lat, &lon);
        memset(&m, 0, sizeof m);
        (void)world_grid_each(d.a, lat, lon, r, mark, &m);
        world_grid_span(lat, lon, r, &sp);
        whole += sp.ospan == WORLD_LON_CELLS;
        for (s = 0; s < SPREAD; s++) {
            uint32_t dlo = d.a->plon[s] - lon, dla = d.a->plat[s] - lat;
            if (world_dist_cm(lat, lon, 0, d.a->plat[s], d.a->plon[s], 0) > r)
                continue;
            want++;
            missed += !m.in[s];
            /* and it is in the box that pilots' candidates have to be in */
            missed += (dla < 0x80000000u ? dla : 0u - dla) > sp.dlat;
            missed += !sp.all_lon && (dlo < 0x80000000u ? dlo : 0u - dlo) > sp.dlon;
        }
        n = world_query(d.a, lat, lon, r, out, SPREAD);
        missed += n != want;
        in_range += (uint32_t)want;
    }
    T_EQ_INT(missed, 0);
    T_ASSERT(whole > 300 && whole < 2700 && in_range > 100000);
    duo_free(&d);
}

/* A traffic map with this centre and range got nobody of 2,000 aircraft
 * around it: 10% beyond its range the circle is almost as wide as the earth
 * there, and both its ends were in one column of cells. */
static void test_map_centre(void)
{
    const uint32_t lat = (uint32_t)((90.0 + 53.7285) * (4294967296.0 / 360.0));
    const uint32_t lon = (uint32_t)(int32_t)(-0.19 * (4294967296.0 / 360.0));
    duo d;
    world_info in;
    world_scope sc;
    uint32_t i, s, map, want = 0, have = 0, told = 0;
    T_CASE("world grid: a map of 1,500 nm around 53.7285 N 0.19 W has everybody in its range");
    memset(&in, 0, sizeof in);
    duo_new(&d, 4242, AT_WORLD, NULL);
    in.kind = V2_ROLE_ATC;
    map = world_add(d.a, 1, WE_V2, &in, NULL);
    (void)world_add(d.b, 1, WE_V2, &in, NULL);
    state(&d, map, lat, lon);
    world_scope_default(&sc, 0, 1500u * NM);
    world_set_scope(d.a, map, &sc);
    in.kind = V2_ROLE_PILOT;
    for (i = 0; i < 2000; i++) {
        s = world_add(d.a, 2u + i, 0, &in, NULL);
        (void)world_add(d.b, 2u + i, 0, &in, NULL);
        state(&d, s, lat + rnd(&d, 600000000u) - 300000000u, lon + rnd(&d, 1200000000u) - 600000000u);
    }
    world_pass(d.a, NULL, d.now);
    for (s = 0; s < d.a->used; s++) {
        if (s == map || world_dist_cm(lat, lon, 0, d.a->plat[s], d.a->plon[s], 0) >= 1500u * NM)
            continue;
        want++;
        have += world_obs_find_slot(d.a->e[map].obs, s) != NULL;
        told += (d.a->e[s].flags & WE_ATC_SEEN) != 0;
    }
    T_ASSERT(want > 500);
    T_EQ_INT(have, want);
    T_EQ_INT(told, want);
    duo_free(&d);
}

static int in_scope(const world *w, uint32_t at, uint32_t s, uint32_t r)
{
    const world_ent *e = &w->e[at];
    uint32_t k;
    if (world_dist_cm(w->plat[at], w->plon[at], 0, w->plat[s], w->plon[s], 0) < r)
        return 1;
    for (k = 0; k < e->nvis; k++)
        if (world_dist_cm(e->vis_lat[k], e->vis_lon[k], 0, w->plat[s], w->plon[s], 0) < r)
            return 1;
    return 0;
}

/* The same of a pass: what is in each scope's table, in which ring, and who is
 * told that a scope sees it. */
static void test_every_scope(void)
{
    duo d;
    uint32_t i, k, s, r, round, at[10], lat, lon, bad = 0, in_range = 0, unseen = 0;
    world_info in;
    T_CASE("world grid: a scope of any width has everybody in its range, and they are told so");
    memset(&in, 0, sizeof in);
    for (round = 0; round < 4; round++) {
        duo_new(&d, 5000 + round, AT_WORLD, NULL);
        for (i = 0; i < 1000; i++) {
            in.kind = V2_ROLE_PILOT;
            s = world_add(d.a, i + 1u, 0, &in, NULL);
            (void)world_add(d.b, i + 1u, 0, &in, NULL);
            hard_place(&d, i, 0, &lat, &lon);
            state(&d, s, lat, lon);
        }
        for (i = 0; i < 10u; i++) {
            world_scope sc;
            in.kind = V2_ROLE_ATC;
            at[i] = world_add(d.a, 5000u + i, WE_V2, &in, NULL);
            (void)world_add(d.b, 5000u + i, WE_V2, &in, NULL);
            r = i % 2 ? hard_range(&d, i) : 1500u * NM;
            hard_place(&d, i, r + r / 10u, &lat, &lon); /* seen until 10% beyond */
            state(&d, at[i], lat, lon);
            world_scope_default(&sc, (uint8_t)rnd(&d, 7), r);
            world_set_scope(d.a, at[i], &sc);
            if (i % 4 == 3) {
                hard_place(&d, i + 1u, 0, &lat, &lon);
                world_set_vis(d.a, at[i], 0, lat, lon);
            }
        }
        world_pass(d.a, NULL, d.now);
        for (s = 0; s < d.a->used; s++) {
            unsigned views = 0;
            for (k = 0; k < 10u; k++) {
                const world_scope *sc = &d.a->e[at[k]].scope;
                const uint32_t edge = sc->near_cm < sc->range_cm ? sc->near_cm : sc->range_cm;
                int want = at[k] != s && in_scope(d.a, at[k], s, sc->range_cm);
                const world_vis *v = world_obs_find_slot(d.a->e[at[k]].obs, s);
                bad += want != (v != NULL);
                if (v != NULL)
                    bad += v->tier != (in_scope(d.a, at[k], s, edge) ? (unsigned)V2_TIER_ATC : (unsigned)WORLD_TIER_FAR);
                in_range += (uint32_t)want;
                /* a view is kept as far as an aircraft may stay in the ring */
                if (at[k] != s && in_scope(d.a, at[k], s, world_hyst(d.a, sc->range_cm)))
                    views |= (in_scope(d.a, at[k], s, world_hyst(d.a, edge)) ? 1u << V2_TIER_ATC : 0u) |
                             (in_scope(d.a, at[k], s, edge) ? 0u : 1u << WORLD_TIER_FAR);
            }
            unseen += views == 0;
            bad += (views != 0) != ((d.a->e[s].flags & WE_ATC_SEEN) != 0) || views != d.a->e[s].view_want;
        }
        duo_free(&d);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(in_range > 1000 && unseen > 100);
}

static void test_passes(fjpool *pool)
{
    duo d;
    uint32_t i, r, k;
    T_CASE("world grid: whole passes, each cell, scope list and query as with a list for every cell");
    for (i = 0; i < 16; i++) {
        duo_new(&d, 1000 + i, (int)(i % AT_KINDS), i % 2 ? pool : NULL);
        both_pass(&d, 1); /* nobody yet */
        T_ASSERT(d.a->cells == NULL && d.a->cell_start == NULL && d.a->cap == 0); /* and nothing kept for them */
        for (r = 0; r < 24; r++) {
            uint32_t n = r == 0 || r == 14 ? 1u + rnd(&d, i % 3 ? 60 : 350) : 0u;
            for (k = 0; k < n; k++)
                come(&d);
            for (k = r == 12 || r == 13 ? 0 : rnd(&d, 30); k > 0; k--)
                something(&d);
            if (r == 11 || r == 23) /* all gone, for three passes */
                while (d.n > 0)
                    go(&d, 0);
            both_pass(&d, r % 6 == 3 || r == 12);
            T_ASSERT(d.n > 0 || d.a->ngitems == 0);
        }
        duo_free(&d);
    }
}

/* The pass in steps: people come into cells that were empty when the round
 * began, and scopes change while their old lists are in use. */
static void test_steps(fjpool *pool)
{
    duo d;
    uint32_t i, k, step;
    int where;
    T_CASE("world grid: a pass in steps, with people coming, jumping and leaving on the way");
    for (i = 0; i < 12; i++) {
        duo_new(&d, 2000 + i, (int)(i % AT_KINDS), i % 2 ? pool : NULL);
        for (k = 0; k < (i % 3 ? 40u : 200u); k++)
            come(&d);
        for (step = 0, where = 0; step < 220 && where == 0; step++) {
            d.now += 33;
            if (step == 120)
                while (d.n > 0)
                    go(&d, 0);
            else if (step < 120 || step > 190)
                for (k = rnd(&d, 4); k > 0; k--)
                    something(&d);
            world_pass_step(d.a, d.pool, d.now, 1000);
            ref_pass_step(d.b, NULL, d.now, 1000);
            where = worlds_differ(&d);
            if (d.a->round_on && d.a->round_t0 == d.now)
                check_index(&d, 0);
            applied(&d);
        }
        T_EQ_INT(where, 0);
        T_ASSERT(d.a->st.rounds >= 6);
        duo_free(&d);
    }
}

/* ---- without memory --------------------------------------------------------------------------------- */

/* grid.c once more, under other names, with an allocator that fails when it
 * is told to. */
static int alloc_left = -1; /* so many more succeed; -1: all */

static int alloc_fails(void)
{
    if (alloc_left < 0)
        return 0;
    return alloc_left == 0 ? 1 : (alloc_left--, 0);
}

static void *wg_realloc(void *p, size_t n) { return alloc_fails() ? NULL : realloc(p, n); }

static void *wg_calloc(size_t n, size_t each) { return alloc_fails() ? NULL : calloc(n, each); }

void wg_grid_build(world *w);
uint32_t wg_grid_pop(const world *w, uint32_t s);
uint32_t wg_grid_eyes(const world *w, uint32_t s);
size_t wg_grid_each_eye(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm, void (*fn)(void *ud, uint32_t slot),
                        void *ud);
size_t wg_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm, void (*fn)(void *ud, uint32_t slot),
                    void *ud);
void wg_scopes_build(world *w);
void wg_scopes_at(const world *w, uint32_t cell, world_scopes *it);
uint32_t wg_scopes_search(const world *w, world_scopes *it);

#define realloc wg_realloc
#define calloc wg_calloc
#define world_grid_build wg_grid_build
#define world_grid_pop wg_grid_pop
#define world_grid_each wg_grid_each
#define world_grid_eyes wg_grid_eyes
#define world_grid_each_eye wg_grid_each_eye
#define world_scopes_build wg_scopes_build
#define world_scopes_at wg_scopes_at
#define world_scopes_search wg_scopes_search
#include "world/grid.c"
#undef realloc
#undef calloc
#undef world_grid_build
#undef world_grid_pop
#undef world_grid_each
#undef world_grid_eyes
#undef world_grid_each_eye
#undef world_scopes_build
#undef world_scopes_at
#undef world_scopes_search

/* As when the index was never built. */
static void forget(world *w)
{
    free(w->cells);
    free(w->cell_start);
    free(w->gitems);
    free(w->eye_start);
    free(w->eyes);
    free(w->sspans);
    free(w->scell_start);
    free(w->sitems);
    w->cells = NULL;
    w->sspans = NULL;
    w->cell_start = w->gitems = w->eye_start = w->eyes = w->scell_start = w->sitems = NULL;
    w->cell_cap = w->gitems_cap = w->eye_cap = w->eyes_cap = w->sspans_cap = w->scell_cap = w->sitems_cap = 0;
    w->row0 = w->row_end = w->ncells = w->ngitems = w->neyes = w->nsspans = w->nsitems = 0;
}

/* As if everything had to grow: the lists of the last round are still there. */
static void outgrown(world *w) { w->cell_cap = w->gitems_cap = w->eye_cap = w->eyes_cap = w->sspans_cap = w->scell_cap = w->sitems_cap = 0; }

static void test_no_memory(void)
{
    duo d;
    uint32_t i, k, s, lat, lon, grids = 0, scopes = 0, whole = 0;
    int fail, again, bad = 0;
    seen all;
    T_CASE("world grid: a build without memory leaves none of an index, and the next one is whole");
    for (again = 0; again < 2; again++)
        for (fail = 0; fail < 18; fail++) {
            duo_new(&d, 3000u + (uint32_t)fail, AT_REGION, NULL);
            for (i = 0; i < 200; i++)
                come(&d);
            both_pass(&d, 0);
            /* half way through a round */
            for (k = 0; k < 12; k++) {
                d.now += k == 0 ? 1000u : 33u;
                world_pass_step(d.a, NULL, d.now, 1000);
                ref_pass_step(d.b, NULL, d.now, 1000);
                applied(&d);
            }
            T_ASSERT(d.a->round_on);
            if (again)
                outgrown(d.a);
            else
                forget(d.a);
            ref_grid_build(d.a);
            ref_scopes_build(d.a);
            alloc_left = fail;
            wg_grid_build(d.a);
            wg_scopes_build(d.a);
            alloc_left = -1;
            all.n = 0;
            (void)world_grid_each(d.a, V2_LAT_EQUATOR, 0, 5000u * NM, see, &all);
            if (d.a->ngitems == 0) {
                grids++;
                bad += d.a->ncells != 0 || all.n != 0 || world_query(d.a, V2_LAT_EQUATOR, 0, 5000u * NM, NULL, 0) != 0;
                for (s = 0; s < d.a->used; s++)
                    bad += world_grid_pop(d.a, s) != 0 || world_grid_eyes(d.a, s) != 0;
            } else {
                bad += cells_differ(d.a) || pops_differ(d.a);
            }
            /* The scopes are all there or none is, whatever became of the grid. */
            if (d.a->nsspans == 0)
                scopes++;
            for (i = 0; i < 2000; i++) {
                world_scopes it;
                place(&d, &lat, &lon);
                world_scopes_at(d.a, world_cell_of(lat, lon), &it);
                bad += d.a->nsspans == 0 ? world_scopes_next(d.a, &it) != WORLD_NONE
                                         : scopes_differ(d.a, world_cell_of(lat, lon));
            }
            whole += d.a->ngitems != 0 && d.a->nsspans != 0;
            /* The round goes on with what there is, newcomers and all. */
            for (k = 0; k < 25; k++) {
                d.now += 33;
                something(&d);
                world_pass_step(d.a, NULL, d.now, 1000);
                ref_pass_step(d.b, NULL, d.now, 1000);
                applied(&d);
            }
            /* And the next one is as it should be. */
            world_pass(d.a, NULL, d.now += 1000);
            ref_pass(d.b, NULL, d.now);
            check_index(&d, 0);
            applied(&d);
            for (s = 0; s < d.a->used; s++) {
                const world_ent *p = world_get(d.a, s), *q = world_get(d.b, s);
                if (p != NULL)
                    bad += p->nearest_cm != q->nearest_cm || (p->flags & WE_ATC_SEEN) != (q->flags & WE_ATC_SEEN);
            }
            T_EQ_INT(bad, 0);
            duo_free(&d);
        }
    T_ASSERT(grids >= 4 && scopes >= 4 && whole >= 4); /* each of them was tried */
}

void suite_world_grid(void)
{
    fjpool *pool = fj_start(3);
    test_every_distance();
    test_map_centre();
    test_every_scope();
    test_passes(pool);
    test_steps(pool);
    test_no_memory();
    fj_stop(pool);
}
