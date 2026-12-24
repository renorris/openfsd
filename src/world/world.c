/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* World store: entities, latest states, per-tier views and forwarding, the
 * spatial grid. Interest passes are in interest.c, snapshot records in
 * build.c. See world.h. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "world/internal.h"

void world_config_default(world_config *c)
{
    c->pilot_range_cm = WORLD_PILOT_RANGE_CM;
    c->max_range_cm = 1500u * V2_NM_CM;
    c->vis_hyst_pct = 10;
}

void world_scope_default(world_scope *sc, uint8_t facility, uint32_t range_cm)
{
    memset(sc, 0, sizeof *sc);
    sc->facility = facility;
    sc->range_cm = range_cm;
    switch (facility) {
    case 2: /* DEL */
    case 3: /* GND */
    case 4: /* TWR: a tower or ground display, about 1 Hz */
        sc->ceiling_mhz = 1000u;
        sc->resolution_cm = 2000u;
        sc->sweep_ms = 1000u;
        break;
    case 5: /* APP: terminal radar, about 5 s sweep */
        sc->ceiling_mhz = 1000u;
        sc->resolution_cm = 10000u;
        sc->sweep_ms = 5000u;
        break;
    default: /* CTR, FSS, OBS: en-route radar, 12 s sweep */
        sc->ceiling_mhz = 200u;
        sc->resolution_cm = 20000u;
        sc->sweep_ms = 12000u;
        break;
    }
}

/* ---- allocation ------------------------------------------------------------- */

static int grow(void **p, size_t elem, uint32_t old, uint32_t ncap)
{
    void *np = realloc(*p, elem * ncap);
    if (np == NULL)
        return -1;
    memset((char *)np + elem * old, 0, elem * (ncap - old));
    *p = np;
    return 0;
}

static int world_grow(world *w)
{
    uint32_t old = w->cap, ncap = old ? old * 2u : 256u;
    if (ncap > WORLD_MAX_SLOTS)
        return -1;
    if (grow((void **)&w->e, sizeof *w->e, old, ncap) || grow((void **)&w->latest, sizeof *w->latest, old, ncap) ||
        grow((void **)&w->view, sizeof *w->view * WORLD_TIERS, old, ncap) ||
        grow((void **)&w->prev, sizeof *w->prev * WORLD_TIERS, old, ncap) ||
        grow((void **)&w->view_ms, sizeof *w->view_ms * WORLD_TIERS, old, ncap) ||
        grow((void **)&w->view_seq, sizeof *w->view_seq * WORLD_TIERS, old, ncap) ||
        grow((void **)&w->prev_have, sizeof *w->prev_have, old, ncap) ||
        grow((void **)&w->plat, sizeof *w->plat, old, ncap) || grow((void **)&w->plon, sizeof *w->plon, old, ncap) ||
        grow((void **)&w->palt, sizeof *w->palt, old, ncap) || grow((void **)&w->pvn, sizeof *w->pvn, old, ncap) ||
        grow((void **)&w->pve, sizeof *w->pve, old, ncap) || grow((void **)&w->pvu, sizeof *w->pvu, old, ncap) ||
        grow((void **)&w->phave, sizeof *w->phave, old, ncap) || grow((void **)&w->gnext, sizeof *w->gnext, old, ncap) ||
        grow((void **)&w->odue, sizeof *w->odue, old, ncap) || grow((void **)&w->odue_on, sizeof *w->odue_on, old, ncap) ||
        grow((void **)&w->ptime, sizeof *w->ptime, old, ncap) || grow((void **)&w->pflag, sizeof *w->pflag, old, ncap))
        return -1;
    w->cap = ncap;
    return 0;
}

world *world_new(const world_config *cfg)
{
    world *w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    if (cfg)
        w->cfg = *cfg;
    else
        world_config_default(&w->cfg);
    w->dirty_head = WORLD_NONE;
    w->cell_start = calloc(WORLD_CELLS + 1u, sizeof *w->cell_start);
    w->scell_start = calloc(WORLD_CELLS + 1u, sizeof *w->scell_start);
    if (w->cell_start == NULL || w->scell_start == NULL || world_grow(w) != 0) {
        world_free(w);
        return NULL;
    }
    return w;
}

void world_obs_free(world_obs *o)
{
    unsigned t;
    if (o == NULL)
        return;
    free(o->v);
    free(o->le);
    free(o->freei);
    free(o->sorted);
    for (t = 0; t < WORLD_TIERS; t++)
        free(o->bucket[t]);
    free(o->changes);
    free(o->ring);
    free(o->hfree);
    free(o->fresh);
    free(o);
}

void world_free(world *w)
{
    uint32_t i;
    if (w == NULL)
        return;
    for (i = 0; i < w->used; i++)
        world_obs_free(w->e[i].obs);
    for (i = 0; i <= FJ_MAX_HELPERS; i++)
        free(w->scratch[i].c);
    free(w->e);
    free(w->latest);
    free(w->view);
    free(w->prev);
    free(w->view_ms);
    free(w->view_seq);
    free(w->prev_have);
    free(w->plat);
    free(w->plon);
    free(w->palt);
    free(w->pvn);
    free(w->pve);
    free(w->pvu);
    free(w->phave);
    free(w->gnext);
    free(w->odue);
    free(w->odue_on);
    free(w->ptime);
    free(w->pflag);
    free(w->prio);
    free(w->dlist);
    free(w->olist);
    free(w->dcost);
    free(w->ocost);
    free(w->duelist);
    free(w->cell_start);
    free(w->scell_start);
    free(w->sitems);
    free(w->gitems);
    free(w->free_slots);
    free(w->atc);
    free(w->obs);
    free(w->list);
    free(w->dres);
    free(w);
}

static world_obs *obs_new(void)
{
    world_obs *o = calloc(1, sizeof *o);
    if (o == NULL)
        return NULL;
    v2_lsr_init(&o->lsr, NULL, 0, NULL, 0); /* the ring comes with the first build */
    o->next_handle = 1;
    o->next_cookie = 1;
    return o;
}

uint32_t world_add(world *w, uint64_t session, unsigned flags, const world_info *info, void *user)
{
    uint32_t s;
    world_ent *e;
    world_obs *o = NULL;
    if (flags & WE_V2) {
        o = obs_new();
        if (o == NULL)
            return WORLD_NONE;
    }
    if (w->nfree) {
        s = w->free_slots[--w->nfree];
    } else {
        if (w->used == w->cap && world_grow(w) != 0) {
            world_obs_free(o);
            return WORLD_NONE;
        }
        s = w->used++;
    }
    e = &w->e[s];
    {
        uint32_t gen = e->gen + 1u;
        memset(e, 0, sizeof *e);
        e->gen = gen;
    }
    e->session = session;
    e->flags = (uint8_t)((flags & (WE_V2 | WE_FSD | WE_REMOTE)) | WE_USED);
    e->ext_tier = V2_TIER_NOBODY;
    if (info)
        e->info = *info;
    e->info_gen = 1;
    e->obs = o;
    e->user = user;
    e->demand_tier = V2_TIER_NOBODY;
    e->nearest_cm = UINT32_MAX;
    v2_demand_default(V2_TIER_A, 0, &e->demand); /* what a sender assumes until told */
    e->next = e->demand;
    e->dirty_next = WORLD_NONE;
    w->phave[s] = 0;
    w->prev_have[s] = 0;
    w->odue_on[s] = 0; /* nothing visible yet */
    w->count++;
    return s;
}

int world_obs_reset(world *w, uint32_t slot)
{
    world_ent *e = world_get(w, slot);
    world_obs *o;
    if (e == NULL || e->obs == NULL)
        return -1;
    o = obs_new();
    if (o == NULL)
        return -1;
    world_obs_free(e->obs);
    e->obs = o;
    w->odue_on[slot] = 0;
    world_prio(w, slot); /* bind what it sees at the next step */
    return 0;
}

void world_remove(world *w, uint32_t slot, uint8_t reason)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL)
        return;
    e->flags |= WE_DYING;
    e->leave_reason = reason;
    w->odue_on[slot] = 0;
    w->count--;
}

world_ent *world_get(world *w, uint32_t slot)
{
    if (slot >= w->used || !(w->e[slot].flags & WE_USED) || (w->e[slot].flags & WE_DYING))
        return NULL;
    return &w->e[slot];
}

const v2_motion *world_latest(const world *w, uint32_t slot)
{
    if (slot >= w->used || !(w->e[slot].flags & WE_HAS_STATE))
        return NULL;
    return &w->latest[slot];
}

uint32_t world_count(const world *w) { return w->count; }
uint32_t world_cap(const world *w) { return w->used; }

void world_set_info(world *w, uint32_t slot, const world_info *info)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL)
        return;
    e->info = *info;
    e->info_gen++;
}

void world_set_slow(world *w, uint32_t slot, const world_slow *s)
{
    world_ent *e = world_get(w, slot);
    if (e != NULL)
        e->slow = *s;
}

void world_set_pdelta(world *w, uint32_t slot, int32_t ft)
{
    world_ent *e = world_get(w, slot);
    if (e != NULL)
        e->slow.pdelta_ft = ft;
}

int world_slow_eq(const world_slow *a, const world_slow *b)
{
    return a->pdelta_ft == b->pdelta_ft && a->ground_known == b->ground_known &&
           (!a->ground_known || a->ground_ft == b->ground_ft);
}

void world_set_direct(world *w, uint32_t slot, const uint32_t *slots, uint8_t n)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL)
        return;
    e->direct = n ? slots : NULL;
    e->ndirect = slots ? n : 0u;
}

void world_set_scope(world *w, uint32_t slot, const world_scope *sc)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL)
        return;
    e->scope = *sc;
    if (e->scope.range_cm > w->cfg.max_range_cm)
        e->scope.range_cm = w->cfg.max_range_cm;
}

void world_set_vis(world *w, uint32_t slot, unsigned index, uint32_t lat, uint32_t lon)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL || index >= WORLD_MAX_VIS)
        return;
    e->vis_lat[index] = lat;
    e->vis_lon[index] = lon;
    if (index >= e->nvis)
        e->nvis = (uint8_t)(index + 1u);
}

/* ---- states and views --------------------------------------------------------- */

void world_update(world *w, uint32_t slot, const v2_motion *m)
{
    world_ent *e = world_get(w, slot);
    if (e == NULL)
        return;
    if (!(e->flags & WE_HAS_STATE)) {
        world_prio(w, slot); /* a newcomer: its table and demand at the next step */
    } else if (w->phave[slot] &&
               world_dist_cm(w->plat[slot], w->plon[slot], 0, m->lat, m->lon, 0) > WORLD_JUMP_CM) {
        world_prio(w, slot); /* far from where the pass has it (a jump, a reconnect) */
    }
    w->latest[slot] = *m;
    e->flags |= WE_HAS_STATE;
    e->updates++;
    if (!e->in_dirty) {
        e->in_dirty = 1;
        e->dirty_next = w->dirty_head;
        w->dirty_head = slot;
        w->ndirty++;
    }
}

const v2_motion *world_find_state(const world *w, uint32_t slot, uint16_t seq)
{
    unsigned t;
    const world_ent *e;
    if (slot >= w->used)
        return NULL;
    e = &w->e[slot];
    if (!(e->flags & WE_HAS_STATE))
        return NULL;
    if (w->latest[slot].seq == seq)
        return &w->latest[slot];
    for (t = 0; t < WORLD_TIERS; t++) {
        size_t k = (size_t)slot * WORLD_TIERS + t;
        if ((e->view_have & (1u << t)) && w->view[k].seq == seq)
            return &w->view[k];
        if ((w->prev_have[slot] & (1u << t)) && w->prev[k].seq == seq)
            return &w->prev[k];
    }
    return NULL;
}

const v2_motion *world_tier_state(const world *w, uint32_t slot, unsigned t)
{
    const world_ent *e;
    if (slot >= w->used || t >= WORLD_TIERS)
        return NULL;
    e = &w->e[slot];
    if (!(e->flags & WE_HAS_STATE))
        return NULL;
    if (e->view_have & (1u << t))
        return &w->view[(size_t)slot * WORLD_TIERS + t];
    return &w->latest[slot];
}

void world_tier_demand(const world *w, uint32_t slot, unsigned t, v2_demand *d)
{
    const world_ent *e = &w->e[slot];
    if (t == V2_TIER_ATC) {
        if (e->flags & WE_ATC_SEEN)
            *d = e->atc;
        else
            v2_demand_atc(1000u, 2000u, 5000u, d);
        return;
    }
    if (t > V2_TIER_E)
        t = V2_TIER_NOBODY;
    /* Tier A's budget follows the nearest observer's distance. */
    v2_demand_default((int)t, t == V2_TIER_A ? (e->nearest_cm == UINT32_MAX ? V2_TIER_EDGE_CM[0] : e->nearest_cm) : 0u,
                      d);
}

/* Bring one entity's views up to date with its latest state. */
void world_forward_one(world *w, uint32_t slot, uint32_t now, uint64_t *forwards, uint64_t *checks)
{
    world_ent *e = &w->e[slot];
    const v2_motion *in = &w->latest[slot];
    unsigned t, changed = 0;
    if (!(e->flags & WE_HAS_STATE) || (e->flags & WE_DYING))
        return;
    for (t = 0; t < WORLD_TIERS; t++) {
        size_t k = (size_t)slot * WORLD_TIERS + t;
        unsigned bit = 1u << t;
        if (!(e->view_want & bit))
            continue;
        if (!(e->view_have & bit)) {
            w->view[k] = *in;
            w->view_ms[k] = now;
            w->view_seq[k] = in->seq;
            e->view_have = (uint8_t)(e->view_have | bit);
            (*forwards)++;
            changed |= bit;
            continue;
        }
        if (w->view_seq[k] == in->seq)
            continue;
        {
            v2_demand d;
            unsigned why;
            world_tier_demand(w, slot, t, &d);
            (*checks)++;
            why = v2_forward_check(&w->view[k], w->view_ms[k], in, &d, now);
            if (why == 0)
                continue;
        }
        w->prev[k] = w->view[k];
        w->prev_have[slot] = (uint8_t)(w->prev_have[slot] | bit);
        w->view[k] = *in;
        w->view_ms[k] = now;
        w->view_seq[k] = in->seq;
        (*forwards)++;
        changed |= bit;
    }
    if (changed && w->fwd_hook)
        w->fwd_hook(w->fwd_ud, slot, changed);
}

void world_set_forward_hook(world *w, world_forward_fn fn, void *ud)
{
    w->fwd_hook = fn;
    w->fwd_ud = ud;
}

void world_set_ext_demand(world *w, uint32_t slot, uint8_t tier, const v2_demand *atc)
{
    world_ent *e;
    if (slot >= w->used || !((e = &w->e[slot])->flags & WE_USED))
        return;
    e->ext_tier = tier <= V2_TIER_E ? tier : (uint8_t)V2_TIER_NOBODY;
    e->ext_atc = atc != NULL;
    if (atc)
        e->ext_atc_d = *atc;
}

int world_list_reserve(world *w, uint32_t n)
{
    if (n > w->list_cap) {
        uint32_t ncap = w->list_cap ? w->list_cap : 256u;
        uint32_t *nl;
        while (ncap < n)
            ncap *= 2u;
        nl = realloc(w->list, ncap * sizeof *nl);
        if (nl == NULL)
            return -1;
        w->list = nl;
        w->list_cap = ncap;
    }
    return 0;
}

void world_forward(world *w, uint32_t now)
{
    uint32_t s;
    long long t0;
    if (w->dirty_head == WORLD_NONE)
        return;
    t0 = world_clock_us();
    for (s = w->dirty_head; s != WORLD_NONE;) {
        uint32_t next = w->e[s].dirty_next;
        world_forward_one(w, s, now, &w->st.forwards, &w->st.forward_checks);
        w->e[s].in_dirty = 0;
        w->e[s].dirty_next = WORLD_NONE;
        s = next;
    }
    w->dirty_head = WORLD_NONE;
    w->ndirty = 0;
    w->st.forward_ms = (double)(world_clock_us() - t0) / 1000.0;
}

void world_get_stats(const world *w, world_stats *st) { *st = w->st; }

/* ---- geometry ------------------------------------------------------------------ */

/* cm per latitude unit, Q32: C / 2^32 = 0.93202 cm. */
#define CM_PER_UNIT_Q32 4003017359ull

/* floor(sqrt(x)), exact: the hardware square root, then corrected by one
 * either way (v2_isqrt's bit loop was a fifth of the interest pass). x is
 * below 3 * 2^62 here, so (r + 1)^2 cannot overflow. */
uint64_t world_isqrt(uint64_t x)
{
    uint64_t r = (uint64_t)sqrt((double)x);
    while (r > 0 && r * r > x)
        r--;
    while ((r + 1u) * (r + 1u) <= x)
        r++;
    return r;
}

int world_delta_cm(uint32_t lat_a, uint32_t lon_a, int32_t alt_a, uint32_t lat_b, uint32_t lon_b, int32_t alt_b,
                   int64_t *dn, int64_t *de, int64_t *du)
{
    int64_t dlat = (int64_t)lat_b - (int64_t)lat_a;
    int64_t dlon = (int64_t)(int32_t)(lon_b - lon_a);
    int64_t c;
    uint32_t mid = (uint32_t)(((uint64_t)lat_a + lat_b) / 2u);
    if (dlat > 0x40000000LL || dlat < -0x40000000LL)
        return -1;
    *dn = (int64_t)((dlat * (int64_t)CM_PER_UNIT_Q32) >> 32);
    c = v2_cos(mid - V2_LAT_EQUATOR); /* Q30 */
    *de = (int64_t)((dlon * (int64_t)CM_PER_UNIT_Q32) >> 32);
    *de = (*de * c) >> 30;
    *du = (int64_t)alt_b - (int64_t)alt_a;
    if (*dn > 0x7fffffffLL || *dn < -0x7fffffffLL || *de > 0x7fffffffLL || *de < -0x7fffffffLL)
        return -1;
    return 0;
}

uint32_t world_dist_cm(uint32_t lat_a, uint32_t lon_a, int32_t alt_a, uint32_t lat_b, uint32_t lon_b,
                       int32_t alt_b)
{
    int64_t dn, de, du;
    uint64_t r;
    if (world_delta_cm(lat_a, lon_a, alt_a, lat_b, lon_b, alt_b, &dn, &de, &du) != 0)
        return UINT32_MAX;
    r = world_isqrt((uint64_t)(dn * dn) + (uint64_t)(de * de) + (uint64_t)(du * du));
    return r > UINT32_MAX ? UINT32_MAX : (uint32_t)r;
}

/* Grid: cells of 2^23 binary-angle units (0.70 degrees, 42 nm of latitude)
 * in both axes, 256 x 512 cells, filled by a counting sort each pass. */
uint32_t world_cell_of(uint32_t lat, uint32_t lon)
{
    uint32_t a = lat >> WORLD_CELL_SHIFT, o = lon >> WORLD_CELL_SHIFT;
    if (a >= WORLD_LAT_CELLS)
        a = WORLD_LAT_CELLS - 1u;
    return a * WORLD_LON_CELLS + o;
}

void world_grid_build(world *w)
{
    uint32_t s, n = 0, k;
    memset(w->cell_start, 0, (WORLD_CELLS + 1u) * sizeof *w->cell_start);
    for (s = 0; s < w->used; s++) {
        if (!w->phave[s])
            continue;
        w->gnext[s] = world_cell_of(w->plat[s], w->plon[s]);
        w->cell_start[w->gnext[s] + 1u]++;
        n++;
    }
    for (k = 0; k < WORLD_CELLS; k++)
        w->cell_start[k + 1u] += w->cell_start[k];
    if (n > w->gitems_cap) {
        uint32_t *ng = realloc(w->gitems, (size_t)n * 2u * sizeof *ng);
        if (ng == NULL) {
            memset(w->cell_start, 0, (WORLD_CELLS + 1u) * sizeof *w->cell_start);
            w->ngitems = 0;
            return;
        }
        w->gitems = ng;
        w->gitems_cap = n * 2u;
    }
    /* Place: walk slots in order, using a moving cursor per cell. The cursor
     * is cell_start[cell] itself; it is restored afterwards. */
    for (s = 0; s < w->used; s++) {
        if (!w->phave[s])
            continue;
        w->gitems[w->cell_start[w->gnext[s]]++] = s;
    }
    for (k = WORLD_CELLS; k > 0; k--)
        w->cell_start[k] = w->cell_start[k - 1u];
    w->cell_start[0] = 0;
    w->ngitems = n;
}

void world_grid_span(uint32_t lat, uint32_t lon, uint32_t radius_cm, world_span *sp)
{
    uint64_t dlat = (uint64_t)radius_cm * ((uint64_t)1 << 32) / (uint64_t)CM_PER_UNIT_Q32 + 1u;
    int64_t lo = (int64_t)lat - (int64_t)dlat, hi = (int64_t)lat + (int64_t)dlat;
    int all_lon;
    if (lo < 0)
        lo = 0;
    if (hi > (int64_t)V2_LAT_MAX)
        hi = (int64_t)V2_LAT_MAX;
    sp->a0 = (uint32_t)lo >> WORLD_CELL_SHIFT;
    sp->a1 = (uint32_t)hi >> WORLD_CELL_SHIFT;
    if (sp->a1 >= WORLD_LAT_CELLS)
        sp->a1 = WORLD_LAT_CELLS - 1u;
    {
        /* The longitude span at the latitude farthest from the equator. */
        uint32_t far = (uint32_t)((lo + hi) / 2 < (int64_t)V2_LAT_EQUATOR ? lo : hi);
        int32_t c = v2_cos(far - V2_LAT_EQUATOR);
        uint64_t dlon;
        all_lon = c < (1 << 30) / 64; /* within ~1 degree of a pole */
        dlon = all_lon ? 0 : dlat * ((uint64_t)1 << 30) / (uint64_t)c;
        if (dlon >= (1ull << 31))
            all_lon = 1;
        sp->dlat = dlat > UINT32_MAX ? UINT32_MAX : (uint32_t)dlat;
        sp->dlon = all_lon ? UINT32_MAX : (uint32_t)dlon;
        sp->all_lon = all_lon;
        sp->o0 = all_lon ? 0 : (uint32_t)(lon - (uint32_t)dlon) >> WORLD_CELL_SHIFT;
        sp->ospan =
            all_lon ? WORLD_LON_CELLS : (((uint32_t)(lon + (uint32_t)dlon) >> WORLD_CELL_SHIFT) - sp->o0) % WORLD_LON_CELLS + 1u;
    }
}

/* Calls fn for every slot in the cells that cover radius_cm around a point. */
size_t world_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                       void (*fn)(void *ud, uint32_t slot), void *ud)
{
    world_span sp;
    uint32_t a, i;
    size_t count = 0;
    if (w->ngitems == 0)
        return 0;
    world_grid_span(lat, lon, radius_cm, &sp);
    for (a = sp.a0; a <= sp.a1; a++) {
        for (i = 0; i < sp.ospan; i++) {
            uint32_t cell = a * WORLD_LON_CELLS + (sp.o0 + i) % WORLD_LON_CELLS, j;
            for (j = w->cell_start[cell]; j < w->cell_start[cell + 1u]; j++) {
                fn(ud, w->gitems[j]);
                count++;
            }
        }
    }
    return count;
}

typedef struct {
    const world *w;
    uint32_t lat, lon, r;
    uint32_t *out;
    size_t cap, n;
} query_ctx;

static void query_one(void *ud, uint32_t s)
{
    query_ctx *q = ud;
    const world *w = q->w;
    if (!(w->e[s].flags & WE_USED) || (w->e[s].flags & WE_DYING))
        return;
    if (world_dist_cm(q->lat, q->lon, 0, w->plat[s], w->plon[s], 0) > q->r)
        return;
    if (q->n < q->cap)
        q->out[q->n] = s;
    q->n++;
}

size_t world_query(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm, uint32_t *out, size_t cap)
{
    query_ctx q;
    q.w = w;
    q.lat = lat;
    q.lon = lon;
    q.r = radius_cm;
    q.out = out;
    q.cap = cap;
    q.n = 0;
    world_grid_each(w, lat, lon, radius_cm, query_one, &q);
    return q.n;
}

int world_pass_pos(const world *w, uint32_t slot, uint32_t *lat, uint32_t *lon, int32_t *alt)
{
    if (slot >= w->used || !w->phave[slot])
        return 0;
    *lat = w->plat[slot];
    *lon = w->plon[slot];
    *alt = w->palt[slot];
    return 1;
}
