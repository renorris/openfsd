/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* World store and interest management for the v2 server (network v2,
 * phase 4): the latest motion model of every aircraft and ATC position,
 * the model last forwarded to each distance tier, tiered interest (who sees
 * whom, at which tier), the Demand each sender owes, per-observer visible
 * tables bucketed by tier with per-receiver handles, latest-state
 * reliability per receiver, and the STATE records of each receiver's
 * snapshot.
 *
 * No I/O: the owner (src/v2srv/) moves messages and datagrams. Time is
 * network time in ms (v2/motion.h), passed in.
 *
 * Threading. A world belongs to the loop thread. Two steps are snapshot
 * builders (AGENTS.md: fork-join, like socket writes) and may be split over
 * the fork-join pool (net/fjpool.h); between them everything is loop-thread
 * state, mutated freely:
 *   - the interest pass (world_pass, or world_pass_step each tick with a
 *     round about once a second) splits its range queries itself: builders
 *     read the world store and write only their own scratch, per-entity
 *     result slots and their own observers' visible tables; the loop thread
 *     applies the per-entity results (demand, views wanted) between the
 *     phases and after the join;
 *   - world_build_obs (each tick) is called by the owner per observer on the
 *     pool: it reads the store and writes only that observer's snapshot
 *     state (scan times, LSR) and the caller's per-worker sink.
 * world_forward runs on the loop thread: its work is proportional to the
 * updates received.
 *
 * Model of the plan (§3.4, §4.5.5, §4.5.8, §6.1, §9.1):
 *   - entity: one session's aircraft or ATC position (v2 session or a
 *     plaintext FSD client), in a stable slot with a generation;
 *   - latest: the newest accepted state; views[t]: the state forwarded to
 *     tier t (A..E, ATC), updated only when the latest departs from it by
 *     more than tier t's budgets, on discrete change, or on tier t's refresh
 *     (v2_forward_check), and kept with the view it replaced (delta bases);
 *   - observer: a v2 session's table of the entities it sees, each with the
 *     handle it knows it by, its tier, and LSR bookkeeping; tier buckets
 *     are scanned at that tier's rate, so a 30 Hz tick touches only tier A;
 *   - demand: the nearest observer's tier (pilots and plaintext clients
 *     count, with hysteresis and closing-speed promotion) merged with the
 *     scopes of the ATC positions that see the entity;
 *   - scopes have two rings by the distance from their nearest centre: near
 *     it (world_scope.near_cm) an entity has the facility's precision
 *     (V2_TIER_ATC), beyond it that of WORLD_TIER_FAR, the same for every
 *     facility: a tight position budget but a long refresh, so an aircraft in
 *     cruise costs little and one that climbs or turns is still shown right.
 */
#ifndef OPENFSD_WORLD_WORLD_H
#define OPENFSD_WORLD_WORLD_H

#include <stddef.h>
#include <stdint.h>

#include "net/fjpool.h"
#include "v2/filter.h"
#include "v2/msg.h"
#include "v2/motion.h"
#include "v2/state.h"

/* Forwarding tiers: V2_TIER_A..V2_TIER_E (0..4), then V2_TIER_ATC: what a
 * scope sees near its centre. Nobody is in the NOBODY tier, so its place
 * among the views and buckets is that of a scope's outer ring. */
#define WORLD_TIERS 7
#define WORLD_TIER_FAR V2_TIER_NOBODY
/* The outer ring's precision. The refresh is what saves: a smaller ceiling
 * would save next to nothing and show climbs late, so the scope's own stays.
 * With 50 m the altitude is no further off than in a centre's near ring,
 * which has 100 m but is refreshed every 12 s. */
#define WORLD_FAR_RES_CM 10000u     /* display resolution: the budget is half of it */
#define WORLD_FAR_SWEEP_MS 60000u
#define WORLD_FAR_SCAN_MS 10000u    /* all of the ring; what changed goes out at the scope's own pace */
/* What a scope gave up is kept this long: the demand of what was near it,
 * and the binds of what was in its range before it shrank. So zooming and
 * panning do not send everything again. */
#define WORLD_HOLD_MS 5000u
#define WORLD_NONE UINT32_MAX
#define WORLD_MAX_VIS 4u           /* extra ATC visibility centres */
#define WORLD_PILOT_RANGE_CM (50u * V2_NM_CM)
#define WORLD_HANDLE_QUARANTINE_MS 10000u
#define WORLD_BODY_MAX 1200u         /* a STATE body never exceeds this; sinks may offer less */

/* world_ent.flags */
#define WE_USED 0x01u     /* slot in use */
#define WE_V2 0x02u       /* a v2 session: has an observer table */
#define WE_FSD 0x04u      /* a plaintext FSD client (observes for demand, no table) */
#define WE_HAS_STATE 0x08u
#define WE_DYING 0x10u    /* removed; unbound everywhere at the next pass, then freed */
#define WE_ATC_SEEN 0x20u /* inside some ATC scope at the last pass */
#define WE_REMOTE 0x80u   /* its state comes from another edge (src/ctl): observed, never an observer */

/* Bind information a receiver needs (HANDLE_BIND fields). */
typedef struct {
    uint8_t kind;  /* V2_ROLE_* */
    uint8_t flags; /* V2_BIND_* */
    char label[V2_LABEL_MAX + 1];
    uint32_t cid;
    uint8_t rating;
    uint32_t sim_type;
    char aircraft[17];
    char real_name[65];
} world_info;

/* What changes slowly and goes to receivers as messages, not in STATE. All
 * zero: nothing known. */
typedef struct {
    int32_t pdelta_ft;     /* pressure altitude minus altitude (PRESSURE_DELTA), 0: not known */
    int32_t ground_ft;     /* the terrain below it (GROUND), if ground_known */
    uint8_t ground_known;
} world_slow;

/* ATC scope of an observer (or of a plaintext ATC client). */
typedef struct {
    uint8_t facility;      /* 0..6 */
    uint32_t range_cm;     /* visibility range */
    uint32_t near_cm;      /* beyond this from its centres: WORLD_TIER_FAR (0: all of the range is near) */
    uint32_t ceiling_mhz;  /* scan rate of its entries */
    uint32_t resolution_cm;/* display resolution */
    uint32_t sweep_ms;     /* refresh */
} world_scope;

typedef struct world_obs world_obs;

typedef struct {
    uint64_t session;
    uint32_t gen;          /* bumps whenever the slot is reused */
    uint8_t flags;         /* WE_* */
    uint8_t leave_reason;  /* V2_UNBIND_* once dying */
    uint8_t demand_tier;   /* nearest-observer tier in force (v2_tier) */
    uint8_t view_have;     /* bit t: views[t] holds a state */
    uint8_t view_want;     /* bit t: tier t's view is maintained */
    uint8_t demand_dirty;  /* next differs from demand (set by the pass) */
    uint32_t info_gen;     /* bumps when info changes: receivers rebind */
    world_slow slow;
    world_info info;
    world_scope scope;     /* ATC (info.kind == V2_ROLE_ATC) */
    uint8_t nvis;
    uint32_t vis_lat[WORLD_MAX_VIS], vis_lon[WORLD_MAX_VIS];
    v2_demand demand;      /* in force: what the sender was last told */
    v2_demand next;        /* computed by the last pass */
    v2_demand atc;         /* tightest scope that sees it (WE_ATC_SEEN); world_demand_far: only from far */
    uint32_t near_ms;      /* when a scope last had it near (while atc is not far) */
    uint32_t nearest_cm;   /* nearest observer at the last pass, UINT32_MAX none */
    uint32_t updates;      /* accepted states */
    /* What other edges need of this entity (src/ctl, world_set_ext_demand):
     * merged into its demand and kept as views like a local observer's. */
    uint8_t ext_tier;      /* tightest tier, V2_TIER_NOBODY for none */
    uint8_t ext_atc;       /* a scope elsewhere sees it: ext_atc_d applies */
    uint8_t ext_far;       /* some of those only from far: that view is kept too */
    v2_demand ext_atc_d;
    world_obs *obs;        /* WE_V2 only */
    void *user;            /* the owner's (v2srv session or FSD peer) */
    /* Observers that receive this entity's state peer to peer (slots, an
     * array the owner keeps; see world_set_direct). */
    const uint32_t *direct;
    uint8_t ndirect;
    uint32_t dirty_next;   /* forward list link */
    uint8_t in_dirty;
} world_ent;

/* ---- observer tables ------------------------------------------------------- */

/* world_vis.flags */
#define WV_USED 0x01u
#define WV_NEW 0x02u     /* needs HANDLE_BIND */
#define WV_GONE 0x04u    /* needs HANDLE_UNBIND, then the entry is freed */
#define WV_REBIND 0x08u  /* info changed: HANDLE_BIND again, same handle */
#define WV_PROMOTED 0x10u
#define WV_SLOW 0x20u    /* a slow value changed: PRESSURE_DELTA, GROUND */

typedef struct {
    uint64_t session;      /* the entity's, for HANDLE_UNBIND */
    uint32_t slot, gen;    /* the entity */
    uint32_t handle;
    uint32_t info_gen;     /* entity info_gen when last bound */
    world_slow slow;       /* the entity's as the receiver was last told (none with a bind) */
    uint64_t bind_off;     /* stream offset after its HANDLE_BIND: state flows once acknowledged */
    uint8_t tier;          /* v2_tier; for scopes V2_TIER_ATC or WORLD_TIER_FAR */
    uint8_t flags;         /* WV_* */
    uint8_t reason;        /* V2_UNBIND_* for WV_GONE */
    uint8_t kind;          /* entity kind when bound */
} world_vis;

typedef struct {
    uint32_t handle;
    uint32_t freed_ms;
} world_handle_free;

/* A bind the receiver may not know yet: once it has acknowledged the stream
 * up to off, that entry's state goes out at once. */
typedef struct {
    uint64_t off;
    uint32_t idx;
} world_fresh;

struct world_obs {
    world_vis *v;          /* entries; an index is also the LSR slot */
    v2_lsr_entry *le;
    uint32_t n, cap;       /* high-water mark, capacity */
    uint32_t *freei;       /* free entry indices */
    uint32_t nfree;
    uint32_t *sorted;      /* used entry indices by slot (merge order) */
    uint32_t nsorted, capsorted;
    uint32_t *bucket[WORLD_TIERS];
    uint32_t nb[WORLD_TIERS], capb[WORLD_TIERS];
    uint32_t *changes;     /* entries with WV_NEW / WV_GONE / WV_REBIND / WV_SLOW since the last apply */
    uint32_t nchanges, capchanges;
    v2_lsr lsr;
    v2_lsr_rec *ring;
    uint32_t next_scan[WORLD_TIERS]; /* network ms; a tier is scanned when due */
    uint32_t far_scan;     /* network ms: all of WORLD_TIER_FAR again; till then only what is in world.news */
    uint32_t news_at;      /* seen of it */
    uint8_t far_all;       /* all of it at the next look (a loss, the first one in it, no room the last time) */
    uint8_t promoted;      /* entries came near in this step: their senders owe more (world_pass_step) */
    uint8_t moved;         /* the scope was zoomed or moved since its last turn */
    uint32_t move_ms;      /* its moves count at once till this is too far ahead (network ms) */
    uint8_t hurry;         /* so many more scans of V2_TIER_ATC in quick succession */
    uint32_t keep_cm, keep_ms; /* the range before the scope shrank, and until when it counts */
    uint64_t acked_off;    /* owner: reliable stream bytes acknowledged */
    world_fresh *fresh;    /* ring of the binds on their way, oldest (lowest off) first */
    uint32_t fresh_head, nfresh, capfresh;
    uint32_t next_fresh;   /* network ms: look at the oldest again */
    uint64_t next_cookie;  /* owner-assigned datagram cookies (rising) */
    uint32_t next_handle;
    world_handle_free *hfree;
    uint32_t nhfree, caphfree, hfree_head;
    uint32_t visible;      /* used entries */
    int oom;               /* a table could not grow (entities left out) */
    uint64_t records, bytes; /* STATE records and body bytes built */
};

/* ---- the world -------------------------------------------------------------- */

typedef struct world world;

typedef struct {
    uint32_t pilot_range_cm;   /* how far pilots see (50 nm) */
    uint32_t max_range_cm;     /* ATC scope ranges are clamped to this */
    uint32_t vis_hyst_pct;     /* a visible entity stays until this % beyond range (10) */
} world_config;

void world_config_default(world_config *c);

world *world_new(const world_config *cfg);
void world_free(world *w);

/* Entities. world_add returns the slot or WORLD_NONE (out of memory). A v2
 * session (WE_V2) gets an observer table. */
uint32_t world_add(world *w, uint64_t session, unsigned flags, const world_info *info, void *user);
/* Removed entities stop being forwarded at once and are unbound with
 * `reason` (V2_UNBIND_*) at the next pass, which frees the slot. */
void world_remove(world *w, uint32_t slot, uint8_t reason);
world_ent *world_get(world *w, uint32_t slot);          /* NULL if not in use (or dying) */
/* Forget everything an observer was told (its client reconnected): the
 * next pass binds what it sees again. 0 or -1. */
int world_obs_reset(world *w, uint32_t slot);
const v2_motion *world_latest(const world *w, uint32_t slot); /* NULL before the first state */
uint32_t world_count(const world *w);                   /* entities in use, dying excluded */
uint32_t world_cap(const world *w);                     /* slots (iterate 0..cap, world_get) */
/* Change bind information (label, flags...): receivers get HANDLE_BIND again. */
void world_set_info(world *w, uint32_t slot, const world_info *info);
/* The slow values: whoever sees the entity is told at the next pass
 * (WV_SLOW), whoever comes later with the bind. The caller limits how often
 * they change. */
void world_set_slow(world *w, uint32_t slot, const world_slow *s);
void world_set_pdelta(world *w, uint32_t slot, int32_t ft); /* only this one */
int world_slow_eq(const world_slow *a, const world_slow *b);
/* Peer to peer: the observers in slots[0..n) receive slot's state directly,
 * so they do not count as its nearest observer for its Demand (the sender
 * then owes the edge only what everyone else needs). They still see it, at
 * their tier, from whatever it sends. The array stays the owner's and must
 * stay valid (and name live slots) until the next call; NULL, 0 clears. */
void world_set_direct(world *w, uint32_t slot, const uint32_t *slots, uint8_t n);
void world_set_scope(world *w, uint32_t slot, const world_scope *sc);
void world_set_vis(world *w, uint32_t slot, unsigned index, uint32_t lat, uint32_t lon);
/* Default scope of a facility (OBS, FSS, DEL, GND, TWR, APP, CTR) and range:
 * its rates and precision, and how far its near ring reaches. */
void world_scope_default(world_scope *sc, uint8_t facility, uint32_t range_cm);

/* An accepted state (already validated by the caller): it becomes the latest
 * and the entity is queued for world_forward. */
void world_update(world *w, uint32_t slot, const v2_motion *m);
/* The state with sequence `seq` this entity still holds (latest, a view or a
 * replaced view): delta baselines. NULL if gone. */
const v2_motion *world_find_state(const world *w, uint32_t slot, uint16_t seq);
/* The state tier t's receivers should hold: the view, or the latest if the
 * tier has none yet. */
const v2_motion *world_tier_state(const world *w, uint32_t slot, unsigned t);

/* Is this the demand of scopes that all see the entity from far away
 * (WORLD_TIER_FAR)? */
int world_demand_far(const v2_demand *d);
/* The demand of two scopes, into *a. One that has the entity near decides
 * alone what precision it gets (it is enough for the other, as it was before
 * there were rings); of one far away only the ceiling counts then. */
void world_scope_merge(v2_demand *a, const v2_demand *b);
/* Demand other edges have for an entity (src/ctl): their tightest tier
 * (V2_TIER_NOBODY: none) and the merged demand of their scopes that see it
 * (NULL: none; some_far: some of them see it from far away only). The next pass
 * merges it into the entity's demand, so the sender owes that precision, and
 * keeps the views of those tiers. */
void world_set_ext_demand(world *w, uint32_t slot, uint8_t tier, const v2_demand *atc, int some_far);
/* Called (loop thread) whenever views of an entity were updated, with the
 * mask of tiers (bit t: views[t]): by world_forward, and by the pass when a
 * tier's view starts. The edge data plane forwards those states to other
 * edges (src/ctl). NULL: no hook. */
typedef void (*world_forward_fn)(void *ud, uint32_t slot, unsigned tiers);
void world_set_forward_hook(world *w, world_forward_fn fn, void *ud);

/* Forwarding demand of tier t for this entity (tier A uses the entity's own
 * distance-based budget when its nearest observer is in tier A). */
void world_tier_demand(const world *w, uint32_t slot, unsigned t, v2_demand *d);

/* ---- the per-tick steps (see Threading) ------------------------------------ */

typedef struct {
    uint32_t entities, observers, pairs;  /* last pass (round) */
    uint32_t step_pairs_max;              /* the most pairs one step of it looked at */
    uint32_t binds, unbinds, rebinds, promotions, demand_changes;
    double pass_ms;        /* loop time of the last pass: a round's steps together */
    double step_ms_max;    /* the longest step of the last round (what held the loop) */
    double step_ms;        /* the last step */
    uint64_t rounds;       /* rounds completed */
    uint64_t prio;         /* entities done out of turn (first state, reset, jump) */
    double forward_ms;
    uint64_t forwards;     /* view updates */
    uint64_t forward_checks;
} world_stats;

/* Interest pass at network time now: positions, grid, ATC scopes, demand per
 * entity, visible tables per observer (binds, unbinds, rebinds, promotions
 * queued in each observer's `changes`), then frees dying slots. pool may be
 * NULL. */
void world_pass(world *w, fjpool *pool, uint32_t now);
/* The same pass spread over the ticks of period_ms (call every tick): a
 * round evaluates the positions at its start, then each step does the share
 * of the entities' demand and of the observers' tables that the time since
 * the round started calls for, by estimated cost (how crowded each one's
 * cell is), so a crowd is spread over the round (all of it by 90% of the
 * period; at most an eighth per step, so a late tick does not make a long
 * step), with
 * the pair geometry extrapolated from the positions to the step's time. A
 * new round starts once the last one is done and period_ms has passed since
 * it started. Entities that got their first state, had their table reset
 * (world_obs_reset) or jumped are done at the next step, out of turn.
 * world_each_change and world_each_demand_change then see what the step
 * did; world_round_done says whether it finished a round. */
void world_pass_step(world *w, fjpool *pool, uint32_t now, uint32_t period_ms);
int world_round_done(const world *w);
/* Observer tables the last step rebuilt in turn (priority ones not counted). */
uint32_t world_step_tables(const world *w);
/* Forward every entity updated since the last call to its tiers' views
 * (loop thread). */
void world_forward(world *w, uint32_t now);

/* The apply step after a pass, on the loop thread: for each observer with
 * changes, the owner sends HANDLE_BIND / HANDLE_UNBIND and calls
 * world_obs_bound / world_obs_unbound. Iterate with world_obs_changes. */
typedef void (*world_change_fn)(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *v);
void world_each_change(world *w, world_change_fn fn, void *ud);
/* The bind was written to the stream ending at byte offset off. */
void world_obs_bound(world_obs *o, uint32_t idx, uint64_t off);
/* The receiver was told (or needs not be) that the slow values are s. */
void world_obs_told_slow(world_obs *o, uint32_t idx, const world_slow *s);
/* The unbind was written: the entry is freed and its handle quarantined. */
void world_obs_unbound(world_obs *o, uint32_t idx, uint32_t now);

/* Entities whose demand changed at the last pass: fn for each, after which
 * demand = next. */
typedef void (*world_demand_fn)(void *ud, uint32_t slot, world_ent *e);
void world_each_demand_change(world *w, world_demand_fn fn, void *ud);

/* Snapshot build for one observer: the owner runs it per observer on the
 * fork-join pool (each worker with its own sink), or directly. The owner provides the datagram sink:
 *   begin: room for the next STATE body (0: stop, congestion control or the
 *          per-tick cap says no);
 *   commit: the body is complete; returns 0 and the datagram's cookie, or -1
 *          (not sent: the records stay pending). */
typedef struct {
    size_t (*begin)(void *ud);
    int (*commit)(void *ud, const uint8_t *body, size_t len, uint64_t *cookie);
    void *ud;
} world_sink;

/* Build what observer obs_slot owes at now: due tier buckets, new views,
 * LSR resends, promotions. Returns records written. Thread-safe for
 * distinct observers between world_forward calls. */
unsigned world_build_obs(const world *w, uint32_t obs_slot, uint32_t now, const world_sink *sink);
/* 1 if observer obs_slot has a tier bucket due at now (cheap). */
int world_obs_due(const world *w, uint32_t obs_slot, uint32_t now);
/* Every observer with a tier bucket due at now, in slot order: what the
 * owner builds this tick. A scan of one word per slot (each observer's next
 * due time is kept as its table and scans change), so the loop thread's
 * share of a tick does not touch the observers that are not due. *slots is
 * valid until the next call. Loop thread, outside the builders. */
size_t world_due(world *w, uint32_t now, const uint32_t **slots);

/* Datagram outcome for an observer (loop thread, from the transport's
 * DGRAM_ACKED / DGRAM_LOST events). */
void world_obs_acked(world_obs *o, uint64_t cookie);
void world_obs_lost(world_obs *o, uint64_t cookie);
/* Entry of handle h (linear; tests and diagnostics), or NULL. */
world_vis *world_obs_find_handle(world_obs *o, uint32_t h);
/* Entry of entity slot (binary search of the sorted index), or NULL. */
world_vis *world_obs_find_slot(world_obs *o, uint32_t slot);

void world_get_stats(const world *w, world_stats *st);

/* ---- geometry ----------------------------------------------------------------- */

/* 3D distance in cm between two poses on the local tangent plane (fast;
 * within 0.5% up to a few hundred km), saturating at UINT32_MAX. */
uint32_t world_dist_cm(uint32_t lat_a, uint32_t lon_a, int32_t alt_a, uint32_t lat_b, uint32_t lon_b,
                       int32_t alt_b);
/* Entities within radius_cm (2D) of a point, appended to out (at most cap);
 * returns how many matched (may exceed cap). Uses the grid of the last pass. */
size_t world_query(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm, uint32_t *out, size_t cap);
/* The pose an entity had at the last pass (lat, lon, alt), 0 if none. */
int world_pass_pos(const world *w, uint32_t slot, uint32_t *lat, uint32_t *lon, int32_t *alt);

#endif
