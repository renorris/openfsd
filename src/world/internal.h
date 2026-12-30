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

/* 64 cells side by side in a row of the grid. */
typedef struct {
    uint64_t used;  /* bit o % 64: somebody is in the cell of column o */
    uint32_t first; /* cells in use before these */
} world_word;

typedef struct {
    uint32_t *c;
    size_t cap;
} world_scratch;

/* Grid cells covering radius_cm around a point: rows a0..a1, columns
 * o0..o0+ospan-1 (mod WORLD_LON_CELLS); and the box around the point that
 * holds the circle. */
typedef struct {
    uint32_t a0, a1, o0, ospan;
    uint32_t dlat, dlon; /* the box: half extents in binary-angle units (dlon only if !all_lon) */
    int all_lon;
} world_span;

/* The cells a scope's range (with hysteresis) reaches around one of its
 * centres. */
typedef struct {
    uint32_t at;
    world_span sp;
} world_sspan;

/* What a builder found for one entity during a pass; the loop thread applies
 * it to the entity after the join. */
typedef struct {
    v2_demand next, atc;
    uint32_t nearest;
    uint8_t tier, atc_seen, atc_near, want, valid;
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
    /* positions at the last pass */
    uint32_t *plat, *plon;
    int32_t *palt, *pvn, *pve, *pvu;
    uint8_t *phave;
    /* grid (grid.c): the slots of cell number k are
     * gitems[cell_start[k] .. cell_start[k + 1]), in order */
    world_word *cells;        /* the whole grid, from the first aircraft on */
    uint32_t row0, row_end;   /* rows of it with anybody in them: row0 up to, not including, row_end */
    uint32_t ncells;          /* cells in use, numbered in the grid's order */
    uint32_t *gcell;          /* [slot] number of its cell */
    uint32_t *cell_start;     /* [ncells + 1] */
    uint32_t *gitems;
    uint32_t cell_cap, ngitems, gitems_cap;
    /* those of them who can be an entity's nearest observer (WE_V2, WE_FSD),
     * the same way: eyes[eye_start[k] .. eye_start[k + 1]) */
    uint32_t *eye_start;      /* [ncells + 1] */
    uint32_t *eyes;
    uint32_t eye_cap, neyes, eyes_cap;
    /* scopes and observers at the last pass */
    uint32_t *atc;
    uint32_t natc, atc_cap;
    uint32_t *obs;
    uint32_t nobs, obs_cap;
    /* ATC scopes by cell in use (like the grid): every scope whose range
     * (with hysteresis) around any of its centres reaches into the cell. A
     * scope may be listed twice in a cell. */
    world_sspan *sspans;
    uint32_t nsspans, sspans_cap;
    uint32_t *scell_start;    /* [ncells + 1] */
    uint32_t *sitems;
    uint32_t scell_cap, nsitems, sitems_cap;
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
    /* Entities whose far view changed in a way that shows, newest last: a
     * ring that scopes read at their own pace between two scans of their
     * outer ring. From the first far view on, as large as there are slots.
     * Written by the loop thread, never while the builders run. */
    uint32_t *news;
    uint32_t news_cap, news_n; /* news_n: ever written, wraps */
    uint8_t scopes_moved;      /* a scope reaches where the index does not have it */
    uint32_t scopes_ms;        /* when the index was made */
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

/* A view's refresh may come this part of its time early. */
#define WORLD_EARLY 20u

/* Moves of scopes, out of turn: of each so many at once, then one in this
 * time (its turn in the round comes besides). Together in one step so many
 * pairs, but at least one scope. And the index of all scopes not more often
 * than this. */
#define WORLD_MOVE_BURST 4u
#define WORLD_MOVE_MS 500u
#define WORLD_MOVE_WORK 16384u
#define WORLD_INDEX_MS 250u

/* Queue a slot for the next step (loop thread). */
void world_prio(world *w, uint32_t slot);
/* Is a hold that ends at `until` in force? Not one from before the world's
 * clock stood still for weeks. */
static inline int world_held(uint32_t until, uint32_t now) { return until - now - 1u < WORLD_HOLD_MS; }
/* Offset b - a in cm on the local tangent plane at the mean latitude
 * (north, east, up); -1 when too far apart for it (then the distance is
 * UINT32_MAX). */
int world_delta_cm(uint32_t lat_a, uint32_t lon_a, int32_t alt_a, uint32_t lat_b, uint32_t lon_b, int32_t alt_b,
                   int64_t *dn, int64_t *de, int64_t *du);
uint64_t world_isqrt(uint64_t x);

long long world_clock_us(void);
/* The position of an entity with a state, at now. */
void world_place(world *w, uint32_t slot, uint32_t now);
void world_forward_one(world *w, uint32_t slot, uint32_t now, uint64_t *forwards, uint64_t *checks);
/* A visible entity stays visible until this far, and near until this far
 * beyond the near ring. */
uint32_t world_hyst(const world *w, uint32_t range_cm);
/* The same for what e sees of its range: one that has just shrunk counts as
 * it was for a while. */
uint32_t world_reach(const world *w, const world_ent *e, uint32_t range_cm);
void world_grid_span(uint32_t lat, uint32_t lon, uint32_t radius_cm, world_span *sp);
uint32_t world_cell_of(uint32_t lat, uint32_t lon);
/* The grid of the round (grid.c). */
void world_grid_build(world *w);
uint32_t world_grid_pop(const world *w, uint32_t slot); /* entities in a slot's cell */
uint32_t world_grid_eyes(const world *w, uint32_t slot); /* observers in it */
size_t world_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                       void (*fn)(void *ud, uint32_t slot), void *ud);
/* The same, only for observers. Simulated aircraft, those of other servers and
 * demo traffic see nobody, and there can be hundreds of them at one airport. */
size_t world_grid_each_eye(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                           void (*fn)(void *ud, uint32_t slot), void *ud);
/* The scopes that reach into a cell, as they were when the round began:
 * world_scopes_at, then one for each world_scopes_next, WORLD_NONE after
 * the last. */
typedef struct {
    const uint32_t *list; /* NULL: look through the spans */
    uint32_t cell, i, n;
} world_scopes;
void world_scopes_build(world *w);
void world_scopes_at(const world *w, uint32_t cell, world_scopes *it);
uint32_t world_scopes_search(const world *w, world_scopes *it);
static inline uint32_t world_scopes_next(const world *w, world_scopes *it)
{
    if (it->list == NULL)
        return world_scopes_search(w, it);
    return it->i < it->n ? it->list[it->i++] : WORLD_NONE;
}
void world_obs_free(world_obs *o);
/* Observer table helpers (build.c). */
#define WORLD_FRESH_MS 50u /* how often to look whether a bind has arrived */
#define WORLD_HURRY 40u    /* scans WORLD_FRESH_MS apart after a moved scope has more near it: the senders' answers */
int world_obs_reserve(world_obs *o, uint32_t n);
uint32_t world_obs_alloc(world_obs *o, uint32_t now);
void world_obs_change(world_obs *o, uint32_t idx);
/* The next build looks at this entry, whatever its tier's next scan is. */
void world_obs_look(world_obs *o, uint32_t idx, uint32_t now);
uint32_t world_tier_period_ms(const world_ent *obs, unsigned t);
/* Recompute odue[slot] from the observer's buckets (its owner thread). */
void world_obs_redue(const world *w, uint32_t slot);

#endif
