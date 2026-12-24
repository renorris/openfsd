/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* World internals shared by world.c, interest.c and build.c. */
#ifndef OPENFSD_WORLD_INTERNAL_H
#define OPENFSD_WORLD_INTERNAL_H

#include "world/world.h"

#define WORLD_MAX_SLOTS (1u << 24)
/* LSR ring of an observer: allocated by its first build, sized to what is
 * outstanding plus what one build may add. */
#define WORLD_RING_MIN 32u
#define WORLD_RING_MAX 16384u
#define WORLD_CELL_SHIFT 23u
#define WORLD_LAT_CELLS 256u
#define WORLD_LON_CELLS 512u
#define WORLD_CELLS (WORLD_LAT_CELLS * WORLD_LON_CELLS)
#define WORLD_JUMP_CM (10u * V2_NM_CM) /* a state this far from the pass's position: done out of turn */

typedef struct {
    uint32_t *c;
    size_t cap;
} world_scratch;

/* What a builder found for one entity during a pass; the loop thread applies
 * it to the entity after the join. */
typedef struct {
    v2_demand next, atc;
    uint32_t nearest;
    uint8_t tier, atc_seen, want, valid;
} world_dres;

struct world {
    world_config cfg;
    world_ent *e;
    v2_motion *latest;
    v2_motion *view, *prev;   /* [slot * WORLD_TIERS + t] */
    uint32_t *view_ms;
    uint16_t *view_seq;
    uint8_t *prev_have;
    uint32_t cap, used, count;
    uint32_t *free_slots;
    uint32_t nfree, free_cap;
    uint32_t dirty_head, ndirty;
    uint32_t *list;           /* scratch: dirty slots, observers */
    uint32_t list_cap;
    /* positions at the last pass */
    uint32_t *plat, *plon;
    int32_t *palt, *pvn, *pve, *pvu;
    uint8_t *phave;
    /* grid */
    uint32_t *gnext;          /* cell of each slot */
    uint32_t *cell_start;     /* WORLD_CELLS + 1 */
    uint32_t *gitems;
    uint32_t ngitems, gitems_cap;
    /* scopes and observers at the last pass */
    uint32_t *atc;
    uint32_t natc, atc_cap;
    uint32_t *obs;
    uint32_t nobs, obs_cap;
    /* ATC scopes by grid cell (CSR, like the grid): every scope whose range
     * (with hysteresis) around any of its centres reaches into the cell. A
     * scope may be listed twice in a cell. */
    uint32_t *scell_start;    /* WORLD_CELLS + 1 */
    uint32_t *sitems;
    uint32_t nsitems, sitems_cap;
    world_dres *dres;         /* [slot], the pass's per-entity results */
    uint32_t dres_cap;
    uint32_t pass_now;
    /* When each observer next has a tier bucket due (world_due): a scan of
     * these per tick instead of every observer's buckets. Builders update
     * their own observers' entries. */
    uint32_t *odue;           /* network ms */
    uint8_t *odue_on;         /* 0: no bucket in use (or no observer) */
    uint32_t *duelist;
    uint32_t duelist_cap;
    world_scratch scratch[FJ_MAX_HELPERS + 1];
    world_stats st;
    world_forward_fn fwd_hook;
    void *fwd_ud;
    /* Incremental pass (world_pass_step). A round evaluates the positions
     * and builds the grid and the scope index once, then works through the
     * entities' demand (slots 0..dtotal) and the observers' tables (obs[])
     * a share per step; pair geometry extrapolates each position from its
     * time (ptime) to the step's. Priority slots (first state, reset
     * tables, a jump) are done at the next step, out of turn. */
    uint32_t *ptime;          /* [slot] network ms of plat/plon/palt */
    uint8_t *pflag;           /* [slot] PF_* */
    uint32_t *prio;
    uint32_t nprio, capprio;
    uint32_t *dlist, *olist;  /* the last step's entities (demand) and observers (tables) */
    uint32_t ndlist, nolist, capdlist, capolist;
    uint32_t nolist_prio;     /* olist[0..nolist_prio) were priority entries */
    int round_on, round_done, round_ever;
    uint32_t now;          /* of the last step */
    uint32_t round_t0, dcur, dtotal, ocur;
    /* What the round's work costs up to each item, by how crowded its cell
     * is (and how large an observer's table was): the steps take equal
     * shares of cost, not of items, so a crowd is spread over the round. */
    uint64_t *dcost, *ocost;  /* [dtotal + 1], [nobs + 1]: prefix sums */
    uint32_t capdcost, capocost;
    uint32_t geom_now;        /* the step's time (pair geometry) */
    uint32_t pairs_acc, step_pairs_max;
    double round_acc_ms, round_max_ms;
};

/* world.pflag */
#define PF_PRIO 0x01u /* queued in prio */
#define PF_D 0x02u    /* in this step's dlist */
#define PF_O 0x04u    /* in this step's olist */

/* Queue a slot for the next step (loop thread). */
void world_prio(world *w, uint32_t slot);
/* Offset b - a in cm on the local tangent plane at the mean latitude
 * (north, east, up); -1 when too far apart for it (then the distance is
 * UINT32_MAX). */
int world_delta_cm(uint32_t lat_a, uint32_t lon_a, int32_t alt_a, uint32_t lat_b, uint32_t lon_b, int32_t alt_b,
                   int64_t *dn, int64_t *de, int64_t *du);
uint64_t world_isqrt(uint64_t x);

long long world_clock_us(void);
int world_list_reserve(world *w, uint32_t n);
void world_forward_one(world *w, uint32_t slot, uint32_t now, uint64_t *forwards, uint64_t *checks);
void world_grid_build(world *w);
/* Grid cells covering radius_cm around a point: rows a0..a1, columns
 * o0..o0+ospan-1 (mod WORLD_LON_CELLS); and the box around the point that
 * holds the circle. */
typedef struct {
    uint32_t a0, a1, o0, ospan;
    uint32_t dlat, dlon; /* the box: half extents in binary-angle units (dlon only if !all_lon) */
    int all_lon;
} world_span;
void world_grid_span(uint32_t lat, uint32_t lon, uint32_t radius_cm, world_span *sp);
uint32_t world_cell_of(uint32_t lat, uint32_t lon);
size_t world_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                       void (*fn)(void *ud, uint32_t slot), void *ud);
void world_obs_free(world_obs *o);
/* Observer table helpers (build.c). */
#define WORLD_FRESH_MS 50u /* how often to look whether a bind has arrived */
int world_obs_reserve(world_obs *o, uint32_t n);
uint32_t world_obs_alloc(world_obs *o, uint32_t now);
void world_obs_change(world_obs *o, uint32_t idx);
uint32_t world_tier_period_ms(const world_ent *obs, unsigned t);
/* Recompute odue[slot] from the observer's buckets (its owner thread). */
void world_obs_redue(const world *w, uint32_t slot);

#endif
