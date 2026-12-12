/* World internals shared by world.c, interest.c and build.c. */
#ifndef OPENFSD_WORLD_INTERNAL_H
#define OPENFSD_WORLD_INTERNAL_H

#include "world/world.h"

#define WORLD_MAX_SLOTS (1u << 24)
#define WORLD_RING_MIN 256u
#define WORLD_RING_MAX 16384u
#define WORLD_CELL_SHIFT 23u
#define WORLD_LAT_CELLS 256u
#define WORLD_LON_CELLS 512u
#define WORLD_CELLS (WORLD_LAT_CELLS * WORLD_LON_CELLS)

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
};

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
int world_obs_reserve(world_obs *o, uint32_t n);
uint32_t world_obs_alloc(world_obs *o, uint32_t now);
void world_obs_change(world_obs *o, uint32_t idx);
uint32_t world_tier_period_ms(const world_ent *obs, unsigned t);
/* Recompute odue[slot] from the observer's buckets (its owner thread). */
void world_obs_redue(const world *w, uint32_t slot);

#endif
