/* Interest pass: positions, the grid, demand per entity (nearest observer
 * and ATC scopes), visible tables per observer. See world.h, "Threading". */
#include <stdlib.h>
#include <string.h>

#include "net/loop.h"
#include "world/internal.h"

#define WE_RETIRED 0x40u /* dying and unbound everywhere: freed at the next pass */

long long world_clock_us(void) { return loop_now_us(); }

/* ---- geometry of a pair ---------------------------------------------------------- */

/* Distance from a to b (3D, cm) and closing speed (cm/s, > 0 approaching). */
static uint32_t pair_geom(const world *w, uint32_t a, uint32_t b, int32_t *closing)
{
    uint32_t d = world_dist_cm(w->plat[a], w->plon[a], w->palt[a], w->plat[b], w->plon[b], w->palt[b]);
    if (closing != NULL) {
        /* Offset b - a on the local plane, velocity b - a: closing is minus
         * the rate of change of the distance. */
        int64_t dn = (int64_t)(((int64_t)w->plat[b] - (int64_t)w->plat[a]) * 4003017359LL >> 32);
        int64_t de = (int64_t)((int64_t)(int32_t)(w->plon[b] - w->plon[a]) * 4003017359LL >> 32);
        int64_t du = (int64_t)w->palt[b] - (int64_t)w->palt[a];
        int64_t vn = (int64_t)w->pvn[b] - w->pvn[a], ve = (int64_t)w->pve[b] - w->pve[a];
        int64_t vu = (int64_t)w->pvu[b] - w->pvu[a];
        int64_t dot;
        de = de * v2_cos(w->plat[a] - V2_LAT_EQUATOR) >> 30;
        if (d == 0 || d == UINT32_MAX || dn > 0x3fffffff || dn < -0x3fffffff || de > 0x3fffffff ||
            de < -0x3fffffff) {
            *closing = 0;
        } else {
            int64_t c;
            dot = dn * vn + de * ve + du * vu;
            c = -dot / (int64_t)d;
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

static uint32_t hyst(const world *w, uint32_t r) { return (uint32_t)((uint64_t)r * (100u + w->cfg.vis_hyst_pct) / 100u); }

/* ---- step 1: positions ------------------------------------------------------------- */

typedef struct {
    world *w;
    uint32_t now;
    uint32_t pairs[FJ_MAX_HELPERS + 1];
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
    size_t s;
    (void)worker;
    for (s = a; s < b; s++) {
        const world_ent *e = &w->e[s];
        world_dres *r = &w->dres[s];
        near_ctx n;
        uint32_t i, cell, ceil = 0, res = UINT32_MAX, sweep = UINT32_MAX;
        int tier;
        r->valid = 0;
        if (!(e->flags & WE_USED) || (e->flags & WE_DYING) || !w->phave[s])
            continue;
        n.w = w;
        n.self = (uint32_t)s;
        n.best = UINT32_MAX;
        n.closing = 0;
        n.range = hyst(w, w->cfg.pilot_range_cm);
        n.direct = e->direct;
        n.ndirect = e->direct ? e->ndirect : 0u;
        n.best_all = UINT32_MAX;
        n.closing_all = 0;
        world_grid_each(w, w->plat[s], w->plon[s], n.range, near_visit, &n);
        /* Scopes that see it: those indexed in its cell. */
        r->atc_seen = 0;
        cell = world_cell_of(w->plat[s], w->plon[s]);
        for (i = w->scell_start[cell]; i < w->scell_start[cell + 1u]; i++) {
            uint32_t at = w->sitems[i];
            const world_ent *ae = &w->e[at];
            if (at == s)
                continue;
            if (scope_dist(w, at, (uint32_t)s) < ae->scope.range_cm) {
                if (ae->scope.ceiling_mhz > ceil)
                    ceil = ae->scope.ceiling_mhz;
                if (ae->scope.resolution_cm < res)
                    res = ae->scope.resolution_cm;
                if (ae->scope.sweep_ms < sweep)
                    sweep = ae->scope.sweep_ms;
                r->atc_seen = 1;
            }
        }
        tier = n.best == UINT32_MAX ? V2_TIER_NOBODY : v2_tier_select(n.best, n.closing, e->demand_tier);
        if (n.ndirect > 0 && n.best_all < n.best && tier > V2_TIER_E)
            tier = V2_TIER_E; /* a floor while peers are direct: the edge can spot-check them and take over */
        r->tier = (uint8_t)tier;
        r->nearest = n.best;
        v2_demand_default(tier, n.best, &r->next);
        r->want = 0;
        if (r->atc_seen) {
            v2_demand_atc(ceil, res, sweep, &r->atc);
            v2_demand_merge(&r->next, &r->atc);
            r->want |= (uint8_t)(1u << V2_TIER_ATC);
        }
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

/* Loop thread, after the join: the results become the entities' state. */
static void demand_apply(world *w, uint32_t now)
{
    uint32_t s;
    for (s = 0; s < w->used; s++) {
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
        } else {
            e->flags &= (uint8_t)~WE_ATC_SEEN;
        }
        e->demand_dirty = (uint8_t)(v2_demand_changed(&e->demand, &e->next) != 0);
        e->view_want = r->want;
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

/* Visibility and tier of entity x for observer o (cur: the entry's tier, or
 * V2_TIER_NOBODY if not visible yet). Returns -1 if not visible. */
static int vis_tier(const world *w, uint32_t o, uint32_t x, int cur)
{
    const world_ent *oe = &w->e[o], *xe = &w->e[x];
    int was = cur != V2_TIER_NOBODY;
    if (is_display(oe)) {
        uint32_t r = oe->scope.range_cm ? oe->scope.range_cm : w->cfg.pilot_range_cm;
        if (scope_dist(w, o, x) < (was ? hyst(w, r) : r))
            return V2_TIER_ATC;
        return -1;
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
        if (is_scope(xe) && scope_dist(w, x, o) < (was ? hyst(w, xe->scope.range_cm) : xe->scope.range_cm))
            return V2_TIER_E; /* a controller whose scope covers this pilot */
        return -1;
    }
}

static void mark_gone(world_obs *o, uint32_t idx, uint8_t reason)
{
    world_vis *v = &o->v[idx];
    if (v->flags & WV_GONE)
        return;
    v->flags = (uint8_t)((v->flags | WV_GONE) & ~(WV_REBIND | WV_PROMOTED));
    v->reason = reason;
    world_obs_change(o, idx);
}

static void table_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    pass_ctx *c = vctx;
    world *w = c->w;
    world_scratch *sc = &w->scratch[worker];
    size_t k;
    for (k = a; k < b; k++) {
        uint32_t os = w->obs[k], i, j, nn = 0, t;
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
            uint32_t r = is_display(oe) && oe->scope.range_cm ? oe->scope.range_cm : w->cfg.pilot_range_cm;
            r = hyst(w, r);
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
                uint32_t cell = world_cell_of(w->plat[os], w->plon[os]);
                for (i = w->scell_start[cell]; i < w->scell_start[cell + 1u]; i++) {
                    uint32_t at = w->sitems[i];
                    if (at != os && scope_dist(w, at, os) < hyst(w, w->e[at].scope.range_cm))
                        collect(&cc, at);
                }
            }
        }
        if (cc.oom)
            o->oom = 1;
        ncand = cc.n;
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
                c->pairs[worker]++;
                if (tr < 0) {
                    mark_gone(o, ei, V2_UNBIND_OUT_OF_VIEW);
                } else {
                    if (tr < v->tier)
                        v->flags |= WV_PROMOTED;
                    if (tr != v->tier)
                        o->next_scan[tr] = c->now; /* the new tier's state goes out now */
                    v->tier = (uint8_t)tr;
                    if (v->info_gen != w->e[cs].info_gen && !(v->flags & (WV_NEW | WV_REBIND))) {
                        v->flags |= WV_REBIND;
                        world_obs_change(o, ei);
                    }
                    nsorted[nn++] = ei;
                }
                i++;
                j++;
                continue;
            }
            /* A new candidate. */
            {
                int tr = vis_tier(w, os, cs, V2_TIER_NOBODY);
                uint32_t ni;
                world_vis *v;
                i++;
                c->pairs[worker]++;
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
                /* Scan times are relative to now: a bucket idle for weeks
                 * (or a new table's zeros) must not look far in the future
                 * once the 32-bit network time has passed 2^31 ms. */
                o->next_scan[tr] = c->now;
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
        memcpy(o->sorted, nsorted, nn * sizeof *nsorted);
        o->nsorted = nn;
        o->visible = nn;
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

/* ---- the scope index -------------------------------------------------------------------- */

/* Calls fn for every cell a scope's range (with hysteresis) reaches around
 * any of its centres (cells may repeat). */
static void scope_cells(world *w, uint32_t at, void (*fn)(world *w, uint32_t cell, uint32_t at))
{
    const world_ent *e = &w->e[at];
    uint32_t r = hyst(w, e->scope.range_cm), k;
    for (k = 0; k <= e->nvis; k++) {
        world_span sp;
        uint32_t a, i;
        world_grid_span(k == 0 ? w->plat[at] : e->vis_lat[k - 1u], k == 0 ? w->plon[at] : e->vis_lon[k - 1u], r, &sp);
        for (a = sp.a0; a <= sp.a1; a++)
            for (i = 0; i < sp.ospan; i++)
                fn(w, a * WORLD_LON_CELLS + (sp.o0 + i) % WORLD_LON_CELLS, at);
    }
}

static void scope_count(world *w, uint32_t cell, uint32_t at)
{
    (void)at;
    w->scell_start[cell + 1u]++;
    w->nsitems++;
}

static void scope_place(world *w, uint32_t cell, uint32_t at) { w->sitems[w->scell_start[cell]++] = at; }

/* Index the scopes of the pass by cell (loop thread, before the builders):
 * an entity then checks only the scopes listed in its own cell instead of
 * every scope on the network. */
static void scope_index_build(world *w)
{
    uint32_t i, k;
    memset(w->scell_start, 0, (WORLD_CELLS + 1u) * sizeof *w->scell_start);
    w->nsitems = 0;
    for (i = 0; i < w->natc; i++)
        scope_cells(w, w->atc[i], scope_count);
    if (w->nsitems > w->sitems_cap) {
        uint32_t *ns = realloc(w->sitems, (size_t)w->nsitems * 2u * sizeof *ns);
        if (ns == NULL) {
            /* No index: no scope sees anything this pass. */
            memset(w->scell_start, 0, (WORLD_CELLS + 1u) * sizeof *w->scell_start);
            w->nsitems = 0;
            return;
        }
        w->sitems = ns;
        w->sitems_cap = w->nsitems * 2u;
    }
    for (k = 0; k < WORLD_CELLS; k++)
        w->scell_start[k + 1u] += w->scell_start[k];
    for (i = 0; i < w->natc; i++)
        scope_cells(w, w->atc[i], scope_place);
    for (k = WORLD_CELLS; k > 0; k--)
        w->scell_start[k] = w->scell_start[k - 1u];
    w->scell_start[0] = 0;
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

void world_pass(world *w, fjpool *pool, uint32_t now)
{
    pass_ctx c;
    uint32_t s;
    unsigned i;
    long long t0 = world_clock_us();
    memset(&c, 0, sizeof c);
    c.w = w;
    c.now = now;
    w->pass_now = now;
    /* Free the slots unbound everywhere at the previous pass. */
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
        const world_ent *e = &w->e[s];
        if (!(e->flags & WE_USED) || (e->flags & WE_DYING))
            continue;
        if (w->phave[s] && is_scope(e))
            (void)push(&w->atc, &w->natc, &w->atc_cap, s);
        if (e->obs)
            (void)push(&w->obs, &w->nobs, &w->obs_cap, s);
    }
    scope_index_build(w);
    /* Dying observers still get their tables emptied (unbind reasons). */
    for (s = 0; s < w->used; s++)
        if ((w->e[s].flags & WE_DYING) && !(w->e[s].flags & WE_RETIRED) && w->e[s].obs)
            w->e[s].obs->nsorted = 0;
    if (w->dres_cap < w->used) {
        world_dres *nd = realloc(w->dres, w->cap * sizeof *nd);
        if (nd != NULL) {
            w->dres = nd;
            w->dres_cap = w->cap;
        }
    }
    if (w->dres_cap >= w->used) {
        fj_run(pool, demand_task, &c, w->used, 512);
        demand_apply(w, now);
    }
    fj_run(pool, table_task, &c, w->nobs, 8);
    w->st.pairs = 0;
    for (i = 0; i <= FJ_MAX_HELPERS; i++)
        w->st.pairs += c.pairs[i];
    /* Dying entities were unbound by this pass. */
    for (s = 0; s < w->used; s++)
        if (w->e[s].flags & WE_DYING)
            w->e[s].flags |= WE_RETIRED;
    w->st.entities = w->count;
    w->st.observers = w->nobs;
    w->st.pass_ms = (double)(world_clock_us() - t0) / 1000.0;
}

void world_each_change(world *w, world_change_fn fn, void *ud)
{
    uint32_t k;
    for (k = 0; k < w->nobs; k++) {
        uint32_t os = w->obs[k], i, keep = 0;
        world_obs *o = w->e[os].obs;
        if (o == NULL || o->nchanges == 0)
            continue;
        for (i = 0; i < o->nchanges; i++) {
            uint32_t idx = o->changes[i];
            world_vis *v = &o->v[idx];
            if (!(v->flags & WV_USED) || !(v->flags & (WV_NEW | WV_GONE | WV_REBIND)))
                continue;
            if (v->flags & WV_GONE)
                w->st.unbinds++;
            else if (v->flags & WV_NEW)
                w->st.binds++;
            else
                w->st.rebinds++;
            fn(ud, os, o, idx, v);
        }
        /* Whatever the owner could not send stays for the next round. */
        for (i = 0; i < o->nchanges; i++) {
            uint32_t idx = o->changes[i];
            if ((o->v[idx].flags & WV_USED) && (o->v[idx].flags & (WV_NEW | WV_GONE | WV_REBIND)))
                o->changes[keep++] = idx;
        }
        o->nchanges = keep;
    }
}

void world_each_demand_change(world *w, world_demand_fn fn, void *ud)
{
    uint32_t s;
    for (s = 0; s < w->used; s++) {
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
