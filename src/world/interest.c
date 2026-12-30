/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Interest pass: positions, the grid, demand per entity (nearest observer
 * and ATC scopes), visible tables per observer. See world.h, "Threading". */
#include <stdlib.h>
#include <string.h>

#include "net/loop.h"
#include "world/internal.h"

#define WE_RETIRED 0x40u /* dying and unbound everywhere: freed at the next pass */

long long world_clock_us(void) { return loop_now_us(); }

/* ---- geometry of a pair ---------------------------------------------------------- */

/* How far a position has to be extrapolated to the step's time: the
 * positions are evaluated once per round. In 1/1024 s (so the velocity
 * products divide by a shift), capped, so a stalled round never flings
 * anything far. */
#define AGE_MAX_MS 4000

static int64_t pos_age(const world *w, uint32_t s)
{
    int32_t a = v2_time_diff(w->geom_now, w->ptime[s]);
    a = a < 0 ? 0 : a > AGE_MAX_MS ? AGE_MAX_MS : a;
    return ((int64_t)a * 1049) >> 10; /* ms * 1.0244: 1/1024 s, 0.04% long */
}

/* Distance from a to b (3D, cm) and closing speed (cm/s, > 0 approaching),
 * both at the step's time: each position moves on with its velocity for
 * its age. */
static uint32_t pair_geom(const world *w, uint32_t a, uint32_t b, int32_t *closing)
{
    int64_t dn, de, du, ta = pos_age(w, a), tb = pos_age(w, b);
    int64_t vn = (int64_t)w->pvn[b] - w->pvn[a], ve = (int64_t)w->pve[b] - w->pve[a];
    int64_t vu = (int64_t)w->pvu[b] - w->pvu[a];
    uint64_t r;
    uint32_t d;
    if (world_delta_cm(w->plat[a], w->plon[a], w->palt[a], w->plat[b], w->plon[b], w->palt[b], &dn, &de, &du) != 0) {
        if (closing != NULL)
            *closing = 0;
        return UINT32_MAX;
    }
    if (ta != 0 || tb != 0) {
        dn += ((int64_t)w->pvn[b] * tb - (int64_t)w->pvn[a] * ta) / 1024;
        de += ((int64_t)w->pve[b] * tb - (int64_t)w->pve[a] * ta) / 1024;
        du += ((int64_t)w->pvu[b] * tb - (int64_t)w->pvu[a] * ta) / 1024;
    }
    r = world_isqrt((uint64_t)(dn * dn) + (uint64_t)(de * de) + (uint64_t)(du * du));
    d = r > UINT32_MAX ? UINT32_MAX : (uint32_t)r;
    if (closing != NULL) {
        /* Offset b - a on the local plane, velocity b - a: closing is minus
         * the rate of change of the distance. */
        if (d == 0 || d == UINT32_MAX || dn > 0x3fffffff || dn < -0x3fffffff || de > 0x3fffffff ||
            de < -0x3fffffff || du > 0x3fffffff || du < -0x3fffffff) {
            *closing = 0;
        } else {
            int64_t c = -(dn * vn + de * ve + du * vu) / (int64_t)d;
            *closing = c > 0x7fffffff ? 0x7fffffff : c < -0x7fffffff ? -0x7fffffff : (int32_t)c;
        }
    }
    return d;
}

/* Ground distance from an ATC entity's nearest visibility centre to b: a
 * scope covers a column of airspace. */
static uint32_t scope_dist(const world *w, uint32_t atc, uint32_t b)
{
    const world_ent *e = &w->e[atc];
    uint32_t d = world_dist_cm(w->plat[atc], w->plon[atc], 0, w->plat[b], w->plon[b], 0);
    unsigned i;
    for (i = 0; i < e->nvis; i++) {
        uint32_t v = world_dist_cm(e->vis_lat[i], e->vis_lon[i], 0, w->plat[b], w->plon[b], 0);
        if (v < d)
            d = v;
    }
    return d;
}

/* Controllers and observers look at a scope; pilots look out of the window. */
static int is_display(const world_ent *e) { return e->info.kind != V2_ROLE_PILOT; }

static int is_scope(const world_ent *e) { return is_display(e) && e->scope.range_cm > 0; }

uint32_t world_hyst(const world *w, uint32_t r) { return (uint32_t)((uint64_t)r * (100u + w->cfg.vis_hyst_pct) / 100u); }

/* How far the near ring of a scope reaches that sees as far as r. */
static uint32_t scope_near(const world_scope *sc, uint32_t r) { return sc->near_cm && sc->near_cm < r ? sc->near_cm : r; }

uint32_t world_reach(const world *w, const world_ent *e, uint32_t range_cm)
{
    const world_obs *o = e->obs;
    return world_hyst(w, o != NULL && o->keep_cm > range_cm && world_held(o->keep_ms, w->now) ? o->keep_cm : range_cm);
}

/* ---- step 1: positions ------------------------------------------------------------- */

typedef struct {
    world *w;
    uint32_t now;
    uint32_t pairs[FJ_MAX_HELPERS + 1]; /* pairs looked at, in turn (priority tables not counted) */
} pass_ctx;

static void eval_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    pass_ctx *c = vctx;
    world *w = c->w;
    size_t s;
    (void)worker;
    for (s = a; s < b; s++) {
        const world_ent *e = &w->e[s];
        v2_pose p;
        if ((e->flags & (WE_USED | WE_HAS_STATE | WE_DYING)) != (WE_USED | WE_HAS_STATE)) {
            w->phave[s] = 0;
            continue;
        }
        v2_model(&w->latest[s], c->now, &p);
        w->ptime[s] = c->now;
        w->plat[s] = p.lat;
        w->plon[s] = p.lon;
        w->palt[s] = p.alt;
        w->pvn[s] = p.vn;
        w->pve[s] = p.ve;
        w->pvu[s] = p.vu;
        w->phave[s] = 1;
    }
}

/* ---- step 2: demand per entity --------------------------------------------------------- */

typedef struct {
    const world *w;
    uint32_t self;
    uint32_t best;
    int32_t closing;
    uint32_t range;
    /* peer to peer: observers that get self directly do not set its demand */
    const uint32_t *direct;
    unsigned ndirect;
    uint32_t best_all;
    int32_t closing_all;
} near_ctx;

static void near_visit(void *ud, uint32_t s)
{
    near_ctx *n = ud;
    const world *w = n->w;
    const world_ent *o = &w->e[s];
    uint32_t d;
    int32_t cl;
    unsigned i;
    if (s == n->self || !(o->flags & (WE_V2 | WE_FSD)) || (o->flags & WE_DYING) || !w->phave[s] || is_display(o))
        return;
    d = pair_geom(w, n->self, s, &cl);
    if (d >= n->range)
        return;
    if (d < n->best_all) {
        n->best_all = d;
        n->closing_all = cl;
    }
    for (i = 0; i < n->ndirect; i++)
        if (n->direct[i] == s)
            return;
    if (d < n->best) {
        n->best = d;
        n->closing = cl;
    }
}

static void demand_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    pass_ctx *c = vctx;
    const world *w = c->w;
    size_t k;
    (void)worker;
    for (k = a; k < b; k++) {
        uint32_t s = w->dlist[k];
        const world_ent *e = &w->e[s];
        world_dres *r = &w->dres[s];
        near_ctx n;
        world_scopes sit;
        uint32_t at, ceil = 0, res = UINT32_MAX, sweep = UINT32_MAX;
        int tier, is_near = 0, is_far = 0;
        r->valid = 0;
        if (!(e->flags & WE_USED) || (e->flags & WE_DYING) || !w->phave[s])
            continue;
        n.w = w;
        n.self = s;
        n.best = UINT32_MAX;
        n.closing = 0;
        n.range = world_hyst(w, w->cfg.pilot_range_cm);
        n.direct = e->direct;
        n.ndirect = e->direct ? e->ndirect : 0u;
        n.best_all = UINT32_MAX;
        n.closing_all = 0;
        world_grid_each_eye(w, w->plat[s], w->plon[s], n.range, near_visit, &n);
        /* Scopes that see it: those indexed in its cell. Each counts for as
         * long as it may have it in its table, so a view is kept for all
         * who read it. */
        world_scopes_at(w, world_cell_of(w->plat[s], w->plon[s]), &sit);
        while ((at = world_scopes_next(w, &sit)) != WORLD_NONE) {
            const world_ent *ae = &w->e[at];
            uint32_t d, edge = scope_near(&ae->scope, ae->scope.range_cm);
            if (at == s || (d = scope_dist(w, at, s)) >= world_reach(w, ae, ae->scope.range_cm))
                continue;
            if (ae->scope.ceiling_mhz > ceil)
                ceil = ae->scope.ceiling_mhz;
            if (d >= edge)
                is_far = 1;
            if (d < world_hyst(w, edge)) {
                if (ae->scope.resolution_cm < res)
                    res = ae->scope.resolution_cm;
                if (ae->scope.sweep_ms < sweep)
                    sweep = ae->scope.sweep_ms;
                is_near = 1;
            }
        }
        tier = n.best == UINT32_MAX ? V2_TIER_NOBODY : v2_tier_select(n.best, n.closing, e->demand_tier);
        if (n.ndirect > 0 && n.best_all < n.best && tier > V2_TIER_E)
            tier = V2_TIER_E; /* a floor while peers are direct: the edge can spot-check them and take over */
        r->tier = (uint8_t)tier;
        r->nearest = n.best;
        if (e->ext_tier < tier) {
            /* An observer on another edge is closer than any here. */
            tier = e->ext_tier;
            v2_demand_default(tier, tier == V2_TIER_A ? V2_TIER_EDGE_CM[0] / 2u : 0u, &r->next);
        } else {
            v2_demand_default(tier, n.best, &r->next);
        }
        r->want = 0;
        r->atc_seen = is_near || is_far;
        if (r->atc_seen)
            v2_demand_atc(ceil, is_near ? res : WORLD_FAR_RES_CM, is_near ? sweep : WORLD_FAR_SWEEP_MS, &r->atc);
        if (e->ext_atc) {
            /* Scopes on other edges see it (src/ctl). */
            if (r->atc_seen)
                world_scope_merge(&r->atc, &e->ext_atc_d);
            else
                r->atc = e->ext_atc_d;
            r->atc_seen = 1;
        }
        r->atc_near = r->atc_seen && !world_demand_far(&r->atc);
        is_near = r->atc_near;
        if (!is_near && (e->flags & WE_ATC_SEEN) && !world_demand_far(&e->atc) &&
            c->now - e->near_ms < WORLD_HOLD_MS) {
            /* It was near a moment ago: a scope that is zoomed or moved to
             * and fro does not tell its sender so each time. */
            r->atc = e->atc;
            r->atc_seen = 1;
            is_near = 1;
        }
        if (r->atc_seen)
            v2_demand_merge(&r->next, &r->atc);
        if (is_near)
            r->want |= (uint8_t)(1u << V2_TIER_ATC);
        if (is_far || e->ext_far)
            r->want |= (uint8_t)(1u << WORLD_TIER_FAR);
        r->next.seq = e->demand.seq;
        if (n.ndirect > 0 && n.best_all < n.best) {
            /* A direct peer is nearer than anyone else: its tier's views are
             * still kept (it sees the entity from what the entity sends). */
            int vt = v2_tier_select(n.best_all, n.closing_all, V2_TIER_NOBODY);
            if (vt < tier)
                tier = vt;
        }
        if (tier <= V2_TIER_E) {
            int t0 = tier > V2_TIER_A ? tier - 1 : V2_TIER_A, t;
            for (t = t0; t <= V2_TIER_E; t++)
                r->want |= (uint8_t)(1u << t);
        }
        r->valid = 1;
    }
}

/* A scope's view that nobody reads any more is not kept up to date: when
 * somebody does again, it starts from the latest state. Till then what was
 * in it may still be on its way to somebody. */
static void view_drop(world *w, uint32_t s, unsigned t)
{
    const size_t k = (size_t)s * WORLD_TIERS + t;
    if (!(w->e[s].view_have & ~w->e[s].view_want & (1u << t)))
        return;
    w->prev[k] = w->view[k];
    w->prev_have[s] = (uint8_t)(w->prev_have[s] | (1u << t));
    w->e[s].view_have = (uint8_t)(w->e[s].view_have & ~(1u << t));
}

/* Loop thread, after the join: the results become the entities' state. */
static void demand_apply(world *w, uint32_t now)
{
    uint32_t k;
    for (k = 0; k < w->ndlist; k++) {
        uint32_t s = w->dlist[k];
        world_ent *e = &w->e[s];
        const world_dres *r = &w->dres[s];
        if (!r->valid || !(e->flags & WE_USED) || (e->flags & WE_DYING))
            continue;
        e->demand_tier = r->tier;
        e->nearest_cm = r->nearest;
        e->next = r->next;
        if (r->atc_seen) {
            e->flags |= WE_ATC_SEEN;
            e->atc = r->atc;
            if (r->atc_near)
                e->near_ms = now;
        } else {
            e->flags &= (uint8_t)~WE_ATC_SEEN;
        }
        e->demand_dirty = (uint8_t)(v2_demand_changed(&e->demand, &e->next) != 0);
        e->view_want = r->want;
        view_drop(w, s, V2_TIER_ATC);
        view_drop(w, s, WORLD_TIER_FAR);
        /* Start the views of tiers that just gained observers. */
        if (r->want & (uint8_t)~e->view_have) {
            uint64_t f = 0, ch = 0;
            world_forward_one(w, s, now, &f, &ch);
            w->st.forwards += f;
        }
    }
}

/* ---- step 3: visible tables ------------------------------------------------------------- */

typedef struct {
    world_scratch *sc;
    size_t n;
    int oom;
    /* a box around the query point that holds the range: candidates from
     * the grid's cells outside it are dropped before sorting (box = 0: all) */
    const world *w;
    int box;
    uint32_t lat, lon;
    world_span sp;
} collect_ctx;

static uint32_t absdiff32(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

static void collect(void *ud, uint32_t s)
{
    collect_ctx *c = ud;
    if (c->box) {
        uint32_t dlo = c->w->plon[s] - c->lon;
        if (absdiff32(c->w->plat[s], c->lat) > c->sp.dlat)
            return;
        if (!c->sp.all_lon && (dlo < 0x80000000u ? dlo : 0u - dlo) > c->sp.dlon)
            return;
    }
    if (c->n == c->sc->cap) {
        size_t ncap = c->sc->cap ? c->sc->cap * 2u : 1024u;
        uint32_t *nc = realloc(c->sc->c, ncap * sizeof *nc);
        if (nc == NULL) {
            c->oom = 1;
            return;
        }
        c->sc->c = nc;
        c->sc->cap = ncap;
    }
    c->sc->c[c->n++] = s;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

#define NOT_SEEN WORLD_TIERS /* no tier */

/* How far observer o sees, and where it loses what it saw: a scope that has
 * just shrunk not yet. */
static uint32_t obs_range(const world *w, const world_ent *oe, uint32_t *lose)
{
    uint32_t r = is_display(oe) && oe->scope.range_cm ? oe->scope.range_cm : w->cfg.pilot_range_cm;
    *lose = world_reach(w, oe, r);
    return r;
}

/* Visibility and tier of entity x for observer o (cur: the entry's tier, or
 * NOT_SEEN if not visible yet). Returns -1 if not visible. */
static int vis_tier(const world *w, uint32_t o, uint32_t x, int cur)
{
    const world_ent *oe = &w->e[o], *xe = &w->e[x];
    int was = cur != NOT_SEEN;
    if (is_display(oe)) {
        uint32_t lose, r = obs_range(w, oe, &lose), edge = scope_near(&oe->scope, r), d = scope_dist(w, o, x);
        if (d >= (was ? lose : r))
            return -1;
        return d < (cur == V2_TIER_ATC ? world_hyst(w, edge) : edge) ? V2_TIER_ATC : WORLD_TIER_FAR;
    }
    {
        int32_t closing;
        uint32_t d = pair_geom(w, o, x, &closing);
        int t;
        if (cur == V2_TIER_ATC)
            cur = V2_TIER_E;
        t = v2_tier_select(d, closing, cur);
        if (t != V2_TIER_NOBODY)
            return t;
        if (is_scope(xe) && scope_dist(w, x, o) < (was ? world_hyst(w, xe->scope.range_cm) : xe->scope.range_cm))
            return V2_TIER_E; /* a controller whose scope covers this pilot */
        return -1;
    }
}

static void mark_gone(world_obs *o, uint32_t idx, uint8_t reason)
{
    world_vis *v = &o->v[idx];
    if (v->flags & WV_GONE)
        return;
    v->flags = (uint8_t)((v->flags | WV_GONE) & ~(WV_REBIND | WV_PROMOTED | WV_SLOW));
    v->reason = reason;
    world_obs_change(o, idx);
}

/* An entry came into tier t: its bucket is due now. Scan times are relative
 * to now: a bucket idle for weeks (or a new table's zeros) must not look far
 * in the future once the 32-bit network time has passed 2^31 ms. Into a
 * scope's outer ring somebody comes all the time, but only the first is
 * waited for: who comes from the near ring is looked at by itself
 * (world_obs_look), and a newcomer's state goes out when its bind has
 * arrived. */
static void tier_start(world_obs *o, int t, uint32_t now)
{
    if (t == WORLD_TIER_FAR && o->nb[t] > 0)
        return;
    o->next_scan[t] = now;
    o->far_all |= t == WORLD_TIER_FAR;
}

static void table_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    pass_ctx *c = vctx;
    world *w = c->w;
    world_scratch *sc = &w->scratch[worker];
    size_t k;
    for (k = a; k < b; k++) {
        uint32_t os = w->olist[k], i, j, nn = 0, t;
        world_ent *oe = &w->e[os];
        world_obs *o = oe->obs;
        collect_ctx cc;
        size_t ncand;
        uint32_t *nsorted;
        if (o == NULL)
            continue;
        cc.sc = sc;
        cc.n = 0;
        cc.oom = 0;
        cc.w = w;
        cc.box = 0;
        if (w->phave[os]) {
            uint32_t r;
            (void)obs_range(w, oe, &r);
            if (!is_display(oe)) {
                /* Pilots: one circle, so a box filter (the 3D distance is at
                 * least the ground one); scopes keep every cell's entries. */
                cc.box = 1;
                cc.lat = w->plat[os];
                cc.lon = w->plon[os];
                world_grid_span(cc.lat, cc.lon, r, &cc.sp);
            }
            world_grid_each(w, w->plat[os], w->plon[os], r, collect, &cc);
            cc.box = 0;
            if (is_display(oe))
                for (i = 0; i < oe->nvis; i++)
                    world_grid_each(w, oe->vis_lat[i], oe->vis_lon[i], r, collect, &cc);
            {
                world_scopes sit;
                uint32_t at;
                world_scopes_at(w, world_cell_of(w->plat[os], w->plon[os]), &sit);
                while ((at = world_scopes_next(w, &sit)) != WORLD_NONE)
                    if (at != os && scope_dist(w, at, os) < world_hyst(w, w->e[at].scope.range_cm))
                        collect(&cc, at);
            }
        }
        if (cc.oom)
            o->oom = 1;
        ncand = cc.n;
        if (ncand > 1) /* sc->c may still be NULL */
            qsort(sc->c, ncand, sizeof *sc->c, cmp_u32);
        /* The new sorted index goes after the candidates in the scratch. */
        if (cc.n + o->nsorted + ncand + 1u > sc->cap) {
            size_t need = cc.n + o->nsorted + ncand + 1u, ncap = sc->cap ? sc->cap : 1024u;
            uint32_t *nc;
            while (ncap < need)
                ncap *= 2u;
            nc = realloc(sc->c, ncap * sizeof *nc);
            if (nc == NULL) {
                o->oom = 1;
                continue;
            }
            sc->c = nc;
            sc->cap = ncap;
        }
        nsorted = sc->c + ncand;
        i = 0;
        j = 0;
        while (i < ncand || j < o->nsorted) {
            uint32_t cs = WORLD_NONE, es = WORLD_NONE, ei = WORLD_NONE;
            if (i < ncand) {
                cs = sc->c[i];
                if (i + 1u < ncand && sc->c[i + 1u] == cs) { /* duplicate from overlapping queries */
                    i++;
                    continue;
                }
                if (cs == os || !w->phave[cs] || (w->e[cs].flags & WE_DYING)) {
                    i++;
                    continue;
                }
            }
            if (j < o->nsorted) {
                ei = o->sorted[j];
                es = o->v[ei].slot;
            }
            if (es != WORLD_NONE && (cs == WORLD_NONE || es < cs)) {
                /* Seen before, not a candidate now. */
                const world_ent *xe = &w->e[es];
                uint8_t why = V2_UNBIND_OUT_OF_VIEW;
                if ((xe->flags & WE_DYING) || xe->gen != o->v[ei].gen || !(xe->flags & WE_USED))
                    why = xe->leave_reason ? xe->leave_reason : V2_UNBIND_LOGOFF;
                mark_gone(o, ei, why);
                j++;
                continue;
            }
            if (es == cs && o->v[ei].gen != w->e[cs].gen) {
                mark_gone(o, ei, V2_UNBIND_LOGOFF); /* the slot was reused */
                j++;
                continue;
            }
            if (es == cs) {
                world_vis *v = &o->v[ei];
                int tr = vis_tier(w, os, cs, v->tier);
                c->pairs[worker] += k >= w->nolist_prio;
                if (tr < 0) {
                    mark_gone(o, ei, V2_UNBIND_OUT_OF_VIEW);
                } else {
                    if (v->tier == WORLD_TIER_FAR ? tr != WORLD_TIER_FAR : tr < v->tier && tr != WORLD_TIER_FAR)
                        v->flags |= WV_PROMOTED;
                    if (v->tier == WORLD_TIER_FAR && tr != v->tier) {
                        o->promoted = 1;
                        if (o->moved)
                            o->hurry = WORLD_HURRY;
                    }
                    if (tr != v->tier)
                        tier_start(o, tr, c->now); /* the new tier's state goes out now */
                    if (tr == WORLD_TIER_FAR && v->tier == V2_TIER_ATC)
                        world_obs_look(o, ei, c->now); /* what it did last may not have gone out */
                    v->tier = (uint8_t)tr;
                    if (!(v->flags & WV_NEW)) {
                        unsigned due = (v->info_gen != w->e[cs].info_gen ? WV_REBIND : 0u) |
                                       (world_slow_eq(&v->slow, &w->e[cs].slow) ? 0u : WV_SLOW);
                        if (due != 0 && !(v->flags & (WV_REBIND | WV_SLOW)))
                            world_obs_change(o, ei); /* else it is in the list already */
                        v->flags = (uint8_t)(v->flags | due);
                    }
                    nsorted[nn++] = ei;
                }
                i++;
                j++;
                continue;
            }
            /* A new candidate. */
            {
                int tr = vis_tier(w, os, cs, NOT_SEEN);
                uint32_t ni;
                world_vis *v;
                i++;
                c->pairs[worker] += k >= w->nolist_prio;
                if (tr < 0)
                    continue;
                ni = world_obs_alloc(o, c->now);
                if (ni == WORLD_NONE) {
                    o->oom = 1;
                    continue;
                }
                v = &o->v[ni];
                v->slot = cs;
                v->gen = w->e[cs].gen;
                v->tier = (uint8_t)tr;
                v->info_gen = w->e[cs].info_gen;
                v->kind = w->e[cs].info.kind;
                v->session = w->e[cs].session;
                v->flags = WV_USED | WV_NEW;
                v->bind_off = UINT64_MAX;
                tier_start(o, tr, c->now);
                if (o->moved && tr == V2_TIER_ATC) {
                    o->promoted = 1; /* it was seen by nobody till now, perhaps */
                    o->hurry = WORLD_HURRY;
                }
                world_obs_change(o, ni);
                nsorted[nn++] = ni;
            }
        }
        /* Keep the new index and rebuild the tier buckets. */
        if (nn > o->capsorted) {
            uint32_t ncap = o->capsorted ? o->capsorted : 64u, *ns;
            while (ncap < nn)
                ncap *= 2u;
            ns = realloc(o->sorted, ncap * sizeof *ns);
            if (ns == NULL) {
                o->oom = 1;
                continue; /* the old index stays */
            }
            o->sorted = ns;
            o->capsorted = ncap;
        }
        if (nn > 0) /* o->sorted may still be NULL: memcpy wants a pointer even for 0 bytes */
            memcpy(o->sorted, nsorted, nn * sizeof *nsorted);
        o->nsorted = nn;
        o->visible = nn;
        o->moved = 0;
        for (t = 0; t < WORLD_TIERS; t++)
            o->nb[t] = 0;
        for (i = 0; i < nn; i++) {
            uint32_t ei = o->sorted[i];
            unsigned tt = o->v[ei].tier < WORLD_TIERS ? o->v[ei].tier : V2_TIER_E;
            if (o->nb[tt] == o->capb[tt]) {
                uint32_t ncap = o->capb[tt] ? o->capb[tt] * 2u : 32u, *nb = realloc(o->bucket[tt], ncap * sizeof *nb);
                if (nb == NULL) {
                    o->oom = 1;
                    continue;
                }
                o->bucket[tt] = nb;
                o->capb[tt] = ncap;
            }
            o->bucket[tt][o->nb[tt]++] = ei;
        }
        world_obs_redue(w, os);
    }
}

/* ---- the pass -------------------------------------------------------------------------- */

static int push(uint32_t **arr, uint32_t *n, uint32_t *cap, uint32_t v)
{
    if (*n == *cap) {
        uint32_t ncap = *cap ? *cap * 2u : 64u, *na = realloc(*arr, ncap * sizeof *na);
        if (na == NULL)
            return -1;
        *arr = na;
        *cap = ncap;
    }
    (*arr)[(*n)++] = v;
    return 0;
}

void world_prio(world *w, uint32_t slot)
{
    if (slot >= w->used || (w->pflag[slot] & PF_PRIO))
        return;
    if (push(&w->prio, &w->nprio, &w->capprio, slot) == 0)
        w->pflag[slot] |= PF_PRIO;
    /* else: its turn in the round comes anyway */
}

static int cost_fit(uint64_t **p, uint32_t *cap, uint32_t n)
{
    if (*cap < n) {
        uint32_t ncap = *cap ? *cap : 1024u;
        uint64_t *np;
        while (ncap < n)
            ncap *= 2u;
        np = realloc(*p, (size_t)ncap * sizeof *np);
        if (np == NULL)
            return -1;
        *p = np;
        *cap = ncap;
    }
    return 0;
}

/* Prefix sums of the round's cost estimates; without memory, every item
 * costs 1 (dcost/ocost NULL: shares by count). */
static void round_costs(world *w)
{
    uint32_t s, k;
    if (cost_fit(&w->dcost, &w->capdcost, w->used + 1u) != 0 || cost_fit(&w->ocost, &w->capocost, w->nobs + 1u) != 0) {
        free(w->dcost);
        free(w->ocost);
        w->dcost = w->ocost = NULL;
        w->capdcost = w->capocost = 0;
        return;
    }
    w->dcost[0] = 0;
    for (s = 0; s < w->used; s++)
        w->dcost[s + 1u] = w->dcost[s] + 1u + world_grid_eyes(w, s);
    w->ocost[0] = 0;
    for (k = 0; k < w->nobs; k++) {
        uint32_t o = w->obs[k], c = world_grid_pop(w, o), t = w->e[o].obs ? w->e[o].obs->nsorted : 0u;
        w->ocost[k + 1u] = w->ocost[k] + 1u + (c > t ? c : t);
    }
}

static void scopes_index(world *w, uint32_t now)
{
    world_scopes_build(w);
    w->scopes_moved = 0;
    w->scopes_ms = now;
}

/* The start of a round, on the loop thread (positions in parallel): free
 * the slots the last round unbound everywhere, evaluate every position at
 * now, build the grid, the lists of scopes and observers, the scope index.
 * Entities dying now are unbound by the round's observers, which this
 * round all are, so they are freed at the next round's start. */
static void round_begin(world *w, fjpool *pool, uint32_t now)
{
    pass_ctx c;
    uint32_t s;
    memset(&c, 0, sizeof c);
    c.w = w;
    c.now = now;
    w->pass_now = now;
    for (s = 0; s < w->used; s++) {
        world_ent *e = &w->e[s];
        if ((e->flags & WE_RETIRED) && push(&w->free_slots, &w->nfree, &w->free_cap, s) == 0) {
            world_obs_free(e->obs);
            e->obs = NULL;
            e->flags = 0;
            e->in_dirty = 0;
        }
    }
    /* Positions, then the grid. */
    fj_run(pool, eval_task, &c, w->used, 1024);
    world_grid_build(w);
    w->natc = w->nobs = 0;
    for (s = 0; s < w->used; s++) {
        world_ent *e = &w->e[s];
        if (!(e->flags & WE_USED))
            continue;
        if (e->flags & WE_DYING) {
            /* Dying observers still get their tables emptied (unbind
             * reasons); the entity is unbound everywhere this round. */
            if (!(e->flags & WE_RETIRED) && e->obs)
                e->obs->nsorted = 0;
            e->flags |= WE_RETIRED;
            continue;
        }
        if (w->phave[s] && is_scope(e))
            (void)push(&w->atc, &w->natc, &w->atc_cap, s);
        if (e->obs)
            (void)push(&w->obs, &w->nobs, &w->obs_cap, s);
    }
    scopes_index(w, now);
    round_costs(w);
    w->round_on = 1;
    w->round_ever = 1;
    w->round_t0 = now;
    w->dcur = w->ocur = 0;
    w->dtotal = w->used;
    w->pairs_acc = w->step_pairs_max = 0;
    w->round_acc_ms = w->round_max_ms = 0;
}

static int list_add(uint32_t **arr, uint32_t *n, uint32_t *cap, uint32_t need, uint32_t v)
{
    if (*n == *cap) {
        uint32_t ncap = *cap ? *cap : 256u, *na;
        while (ncap < need)
            ncap *= 2u;
        if (ncap <= *n)
            ncap = *n * 2u;
        na = realloc(*arr, ncap * sizeof *na);
        if (na == NULL)
            return -1;
        *arr = na;
        *cap = ncap;
    }
    (*arr)[(*n)++] = v;
    return 0;
}

static void add_demand(world *w, uint32_t s, uint32_t need)
{
    if (s < w->used && !(w->pflag[s] & PF_D) && list_add(&w->dlist, &w->ndlist, &w->capdlist, need, s) == 0)
        w->pflag[s] |= PF_D;
}

static void add_table(world *w, uint32_t s, uint32_t need)
{
    const world_ent *e;
    if (s >= w->used || (w->pflag[s] & PF_O))
        return;
    e = &w->e[s];
    if ((e->flags & (WE_USED | WE_DYING)) != WE_USED || e->obs == NULL)
        return;
    if (list_add(&w->olist, &w->nolist, &w->capolist, need, s) == 0)
        w->pflag[s] |= PF_O;
}

/* What came near a scope in this step's tables: from now on its sender owes
 * that scope's precision and there is a view with it, not when its turn
 * comes. Only this is added to what it owes. The rest is as it was, and to
 * find it anew is a look at everybody around each of them: far too much at
 * once when a scope is moved to a crowded airport. */
static void promoted_demand(world *w, uint32_t now)
{
    uint32_t k, i;
    for (k = 0; k < w->nolist; k++) {
        const world_ent *oe = &w->e[w->olist[k]];
        world_obs *o = oe->obs;
        v2_demand d;
        if (o == NULL || !o->promoted)
            continue;
        o->promoted = 0;
        if (!is_scope(oe))
            continue;
        v2_demand_atc(oe->scope.ceiling_mhz, oe->scope.resolution_cm, oe->scope.sweep_ms, &d);
        for (i = 0; i < o->nb[V2_TIER_ATC]; i++) {
            const world_vis *v = &o->v[o->bucket[V2_TIER_ATC][i]];
            world_ent *e = &w->e[v->slot];
            if (!(v->flags & (WV_PROMOTED | WV_NEW)) || (e->flags & (WE_USED | WE_DYING)) != WE_USED)
                continue;
            if (e->flags & WE_ATC_SEEN)
                world_scope_merge(&e->atc, &d);
            else
                e->atc = d;
            e->flags |= WE_ATC_SEEN;
            e->near_ms = now;
            v2_demand_merge(&e->next, &e->atc);
            e->demand_dirty = (uint8_t)(v2_demand_changed(&e->demand, &e->next) != 0);
            e->view_want |= (uint8_t)(1u << V2_TIER_ATC);
            if (!(e->view_have & (1u << V2_TIER_ATC))) {
                uint64_t f = 0, ch = 0;
                world_forward_one(w, v->slot, now, &f, &ch);
                w->st.forwards += f;
            }
            add_demand(w, v->slot, w->ndlist + 1u); /* world_each_demand_change looks there */
        }
    }
}

/* May the table of a scope that was moved be made out of turn in this step?
 * A few moves count at once, as a zoom or a drag of the map sends them. Whoever
 * sends more waits: the table is then made for the last of them. And all
 * scopes together get so much of a step. *left: what is left of that. */
static int move_now(const world *w, const world_ent *e, uint32_t now, uint32_t *left)
{
    world_obs *o = e->obs;
    uint32_t ahead = o->move_ms - now, cost = (1u + e->nvis) * w->count;
    if (ahead > WORLD_MOVE_BURST * WORLD_MOVE_MS)
        ahead = 0; /* in the past */
    if (ahead > (WORLD_MOVE_BURST - 1u) * WORLD_MOVE_MS || *left == 0)
        return 0;
    o->move_ms = now + ahead + WORLD_MOVE_MS;
    *left = *left > cost ? *left - cost : 0;
    return 1;
}

/* One step: the priority slots (positions evaluated now, so their tables
 * and demand are right at once), then dn entities from the demand cursor
 * and on observers from the table cursor. */
static void step_run(world *w, fjpool *pool, uint32_t now, uint32_t dn, uint32_t on)
{
    pass_ctx c;
    uint32_t k, need, later = 0, left = WORLD_MOVE_WORK;
    unsigned i;
    memset(&c, 0, sizeof c);
    c.w = w;
    c.now = now;
    w->geom_now = now;
    w->ndlist = w->nolist = w->nolist_prio = 0;
    if (w->dres_cap < w->used) {
        world_dres *nd = realloc(w->dres, w->cap * sizeof *nd);
        if (nd == NULL)
            return; /* nothing this step; the cursors stay */
        w->dres = nd;
        w->dres_cap = w->cap;
    }
    need = w->nprio + dn;
    for (k = 0; k < w->nprio; k++) {
        uint32_t s = w->prio[k];
        world_ent *e;
        if (s >= w->used)
            continue;
        w->pflag[s] &= (uint8_t)~PF_PRIO;
        e = &w->e[s];
        if ((e->flags & (WE_USED | WE_DYING | WE_HAS_STATE)) != (WE_USED | WE_HAS_STATE))
            continue;
        if (e->obs != NULL && e->obs->moved && !move_now(w, e, now, &left)) {
            w->pflag[s] |= PF_PRIO;
            w->prio[later++] = s; /* the oldest stays the first */
            continue;
        }
        world_place(w, s, now);
        add_demand(w, s, need);
        add_table(w, s, w->nprio + on);
        w->st.prio++;
    }
    w->nprio = later;
    w->nolist_prio = w->nolist;
    if (w->scopes_moved && now - w->scopes_ms >= WORLD_INDEX_MS)
        scopes_index(w, now); /* the round's has them where they were */
    for (k = 0; k < dn; k++)
        add_demand(w, w->dcur + k, need);
    w->dcur += dn;
    for (k = 0; k < on; k++)
        add_table(w, w->obs[w->ocur + k], need + on);
    w->ocur += on;
    if (w->ndlist) {
        fj_run(pool, demand_task, &c, w->ndlist, 64); /* a step's share is small: spread it */
        demand_apply(w, now);
    }
    if (w->nolist) {
        fj_run(pool, table_task, &c, w->nolist, 8);
        promoted_demand(w, now);
    }
    {
        uint32_t sp = 0;
        for (i = 0; i <= FJ_MAX_HELPERS; i++)
            sp += c.pairs[i];
        w->pairs_acc += sp;
        if (sp > w->step_pairs_max)
            w->step_pairs_max = sp;
    }
    for (k = 0; k < w->ndlist; k++)
        w->pflag[w->dlist[k]] &= (uint8_t)~PF_D;
    for (k = 0; k < w->nolist; k++)
        w->pflag[w->olist[k]] &= (uint8_t)~PF_O;
}

static void round_end(world *w)
{
    w->round_on = 0;
    w->round_done = 1;
    w->st.rounds++;
    w->st.pairs = w->pairs_acc;
    w->st.step_pairs_max = w->step_pairs_max;
    w->st.entities = w->count;
    w->st.observers = w->nobs;
    w->st.pass_ms = w->round_acc_ms;
    w->st.step_ms_max = w->round_max_ms;
}

static void step_time(world *w, long long t0)
{
    double ms = (double)(world_clock_us() - t0) / 1000.0;
    w->st.step_ms = ms;
    w->round_acc_ms += ms;
    if (ms > w->round_max_ms)
        w->round_max_ms = ms;
}

void world_pass(world *w, fjpool *pool, uint32_t now)
{
    long long t0 = world_clock_us();
    w->now = now;
    w->round_done = 0;
    if (w->round_on) /* finish the round in progress: its slots are freed at the next start */
        step_run(w, pool, now, w->dtotal - w->dcur, w->nobs - w->ocur);
    round_begin(w, pool, now);
    {
        /* Everything is done in turn now: nothing is out of turn. */
        uint32_t k;
        for (k = 0; k < w->nprio; k++)
            if (w->prio[k] < w->used)
                w->pflag[w->prio[k]] &= (uint8_t)~PF_PRIO;
        w->nprio = 0;
    }
    step_run(w, pool, now, w->dtotal, w->nobs);
    step_time(w, t0);
    round_end(w);
}

/* Items [done, done + n) for this step: the share of the round's cost the
 * time since its start calls for (all of it by span), at most an eighth of
 * it per step, at least one item while behind. cost: prefix sums over
 * [0, total], or NULL (every item costs 1). */
static uint32_t share(const uint64_t *cost, uint32_t total, uint32_t done, int32_t el, uint32_t span)
{
    uint64_t all = cost ? cost[total] : total, at = cost ? cost[done] : done, target, lim;
    uint32_t lo, hi;
    if (done >= total)
        return 0;
    target = el >= (int32_t)span ? all : (all * (uint64_t)el + span - 1u) / span;
    if (target <= at)
        return 0;
    lim = at + (all / 8u > 64u ? all / 8u : 64u);
    if (target > lim)
        target = lim;
    if (cost == NULL)
        return (uint32_t)(target - at) < total - done ? (uint32_t)(target - at) : total - done;
    /* the last k in (done, total] with cost[k] <= target */
    lo = done + 1u;
    hi = total;
    if (cost[lo] > target)
        return 1;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1u) / 2u;
        if (cost[mid] <= target)
            lo = mid;
        else
            hi = mid - 1u;
    }
    return lo - done;
}

void world_pass_step(world *w, fjpool *pool, uint32_t now, uint32_t period_ms)
{
    long long t0;
    uint32_t span = period_ms * 9u / 10u, dn = 0, on = 0;
    int begin = !w->round_on && (!w->round_ever || v2_time_diff(now, w->round_t0) >= (int32_t)period_ms);
    w->now = now;
    w->round_done = 0;
    if (span == 0)
        span = 1;
    if (w->round_on) {
        int32_t el = v2_time_diff(now, w->round_t0);
        if (el < 0)
            el = 0;
        dn = share(w->dcost, w->dtotal, w->dcur, el, span);
        on = share(w->ocost, w->nobs, w->ocur, el, span);
    }
    if (!begin && dn == 0 && on == 0 && w->nprio == 0) {
        /* Nothing is due: with few aircraft, most steps. */
        w->ndlist = w->nolist = w->nolist_prio = 0;
        return;
    }
    t0 = world_clock_us();
    if (begin)
        round_begin(w, pool, now); /* the first share is due at the next step */
    step_run(w, pool, now, dn, on);
    if (!w->round_on) {
        w->st.step_ms = (double)(world_clock_us() - t0) / 1000.0;
        return;
    }
    step_time(w, t0);
    if (w->dcur >= w->dtotal && w->ocur >= w->nobs)
        round_end(w);
}

int world_round_done(const world *w) { return w->round_done; }

uint32_t world_step_tables(const world *w) { return w->nolist - w->nolist_prio; }

void world_each_change(world *w, world_change_fn fn, void *ud)
{
    uint32_t k;
    for (k = 0; k < w->nolist; k++) {
        uint32_t os = w->olist[k], i, keep = 0, fresh;
        world_obs *o = w->e[os].obs;
        if (o == NULL || o->nchanges == 0)
            continue;
        fresh = o->nfresh;
        for (i = 0; i < o->nchanges; i++) {
            uint32_t idx = o->changes[i];
            world_vis *v = &o->v[idx];
            if (!(v->flags & WV_USED) || !(v->flags & (WV_NEW | WV_GONE | WV_REBIND | WV_SLOW)))
                continue;
            if (v->flags & WV_GONE)
                w->st.unbinds++;
            else if (v->flags & WV_NEW)
                w->st.binds++;
            else if (v->flags & WV_REBIND)
                w->st.rebinds++;
            fn(ud, os, o, idx, v);
        }
        /* Whatever the owner could not send stays for the observer's next
         * turn. */
        for (i = 0; i < o->nchanges; i++) {
            uint32_t idx = o->changes[i];
            if ((o->v[idx].flags & WV_USED) && (o->v[idx].flags & (WV_NEW | WV_GONE | WV_REBIND | WV_SLOW)))
                o->changes[keep++] = idx;
        }
        o->nchanges = keep;
        if (fresh == 0 && o->nfresh > 0) {
            o->next_fresh = w->now + WORLD_FRESH_MS;
            world_obs_redue(w, os);
        }
    }
}

void world_each_demand_change(world *w, world_demand_fn fn, void *ud)
{
    uint32_t k;
    for (k = 0; k < w->ndlist; k++) {
        uint32_t s = w->dlist[k];
        world_ent *e = &w->e[s];
        if (!(e->flags & WE_USED) || (e->flags & WE_DYING) || !e->demand_dirty)
            continue;
        e->next.seq = (uint16_t)(e->demand.seq + 1u);
        e->demand_dirty = 0;
        w->st.demand_changes++;
        fn(ud, s, e);
        e->demand = e->next;
    }
}
