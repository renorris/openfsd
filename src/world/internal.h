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
    world_dres *dres;         /* [slot], the pass's per-entity results */
    uint32_t dres_cap;
    uint32_t pass_now;
    world_scratch scratch[FJ_MAX_HELPERS + 1];
    world_stats st;
    world_forward_fn fwd_hook;
    void *fwd_ud;
};

long long world_clock_us(void);
int world_list_reserve(world *w, uint32_t n);
void world_forward_one(world *w, uint32_t slot, uint32_t now, uint64_t *forwards, uint64_t *checks);
void world_grid_build(world *w);
size_t world_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                       void (*fn)(void *ud, uint32_t slot), void *ud);
void world_obs_free(world_obs *o);
/* Observer table helpers (build.c). */
int world_obs_reserve(world_obs *o, uint32_t n);
uint32_t world_obs_alloc(world_obs *o, uint32_t now);
void world_obs_change(world_obs *o, uint32_t idx);
uint32_t world_tier_period_ms(const world_ent *obs, unsigned t);

#endif
