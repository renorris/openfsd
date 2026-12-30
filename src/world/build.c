/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Observer tables: entries, handles, LSR, and the STATE records of a
 * snapshot. See world.h. */
#include <stdlib.h>
#include <string.h>

#include "world/internal.h"

/* ---- table storage ---------------------------------------------------------------- */

int world_obs_reserve(world_obs *o, uint32_t n)
{
    uint32_t ncap;
    world_vis *nv;
    v2_lsr_entry *nl;
    uint32_t *nf;
    if (n <= o->cap)
        return 0;
    ncap = o->cap ? o->cap * 2u : 32u;
    while (ncap < n)
        ncap *= 2u;
    nv = realloc(o->v, ncap * sizeof *nv);
    if (nv == NULL)
        return -1;
    o->v = nv;
    nl = realloc(o->le, ncap * sizeof *nl);
    if (nl == NULL)
        return -1;
    o->le = nl;
    nf = realloc(o->freei, ncap * sizeof *nf);
    if (nf == NULL)
        return -1;
    o->freei = nf;
    memset(o->v + o->cap, 0, (ncap - o->cap) * sizeof *nv);
    memset(o->le + o->cap, 0, (ncap - o->cap) * sizeof *nl);
    o->cap = ncap;
    o->lsr.ent = o->le;
    o->lsr.nent = ncap;
    return 0;
}

static uint32_t handle_alloc(world_obs *o, uint32_t now)
{
    if (o->nhfree > 0) {
        world_handle_free *f = &o->hfree[o->hfree_head];
        /* A freed handle is reused only once its unbind has surely been
         * acknowledged (the stream is ordered; this is far beyond a round
         * trip), or when there is no other handle left. */
        if (v2_time_diff(now, f->freed_ms) >= (int32_t)WORLD_HANDLE_QUARANTINE_MS || o->next_handle > V2_HANDLE_MAX) {
            uint32_t h = f->handle;
            o->hfree_head = (o->hfree_head + 1u) % o->caphfree;
            o->nhfree--;
            return h;
        }
    }
    if (o->next_handle > V2_HANDLE_MAX)
        return 0;
    return o->next_handle++;
}

static void handle_free(world_obs *o, uint32_t h, uint32_t now)
{
    if (o->nhfree == o->caphfree) {
        uint32_t ncap = o->caphfree ? o->caphfree * 2u : 32u, i;
        world_handle_free *nf = malloc(ncap * sizeof *nf);
        if (nf == NULL)
            return; /* the handle is simply never reused */
        for (i = 0; i < o->nhfree; i++)
            nf[i] = o->hfree[(o->hfree_head + i) % o->caphfree];
        free(o->hfree);
        o->hfree = nf;
        o->caphfree = ncap;
        o->hfree_head = 0;
    }
    o->hfree[(o->hfree_head + o->nhfree) % o->caphfree].handle = h;
    o->hfree[(o->hfree_head + o->nhfree) % o->caphfree].freed_ms = now;
    o->nhfree++;
}

uint32_t world_obs_alloc(world_obs *o, uint32_t now)
{
    uint32_t idx, h;
    if (o->nfree == 0 && world_obs_reserve(o, o->n + 1u) != 0)
        return WORLD_NONE;
    h = handle_alloc(o, now);
    if (h == 0)
        return WORLD_NONE;
    idx = o->nfree ? o->freei[--o->nfree] : o->n++;
    memset(&o->v[idx], 0, sizeof o->v[idx]);
    v2_lsr_clear(&o->lsr, idx);
    o->v[idx].handle = h;
    return idx;
}

void world_obs_change(world_obs *o, uint32_t idx)
{
    if (o->nchanges == o->capchanges) {
        uint32_t ncap = o->capchanges ? o->capchanges * 2u : 32u, *nc = realloc(o->changes, ncap * sizeof *nc);
        if (nc == NULL) {
            o->oom = 1;
            return;
        }
        o->changes = nc;
        o->capchanges = ncap;
    }
    o->changes[o->nchanges++] = idx;
}

/* Remember a bind until the receiver has it. Without memory its state goes
 * out with the tier's next scan. (world_obs_look puts binds in that have
 * long arrived: those wait for the ones before them.) */
static void fresh_add(world_obs *o, uint32_t idx, uint64_t off)
{
    world_fresh *f;
    if (o->nfresh == o->capfresh) {
        uint32_t ncap = o->capfresh ? o->capfresh * 2u : 16u, i;
        world_fresh *nf = malloc(ncap * sizeof *nf);
        if (nf == NULL)
            return;
        for (i = 0; i < o->nfresh; i++)
            nf[i] = o->fresh[(o->fresh_head + i) % o->capfresh];
        free(o->fresh);
        o->fresh = nf;
        o->capfresh = ncap;
        o->fresh_head = 0;
    }
    f = &o->fresh[(o->fresh_head + o->nfresh++) % o->capfresh];
    f->idx = idx;
    f->off = off;
}

void world_obs_look(world_obs *o, uint32_t idx, uint32_t now)
{
    if (o->v[idx].flags & WV_NEW)
        return; /* the first state goes out when its bind has arrived */
    if (o->nfresh >= o->cap) { /* somebody moves a scope and acknowledges nothing */
        o->far_all = 1;
        return;
    }
    if (o->nfresh == 0)
        o->next_fresh = now;
    fresh_add(o, idx, o->v[idx].bind_off);
}

void world_obs_bound(world_obs *o, uint32_t idx, uint64_t off)
{
    world_vis *v;
    if (idx >= o->n)
        return;
    v = &o->v[idx];
    if (v->flags & WV_NEW) {
        /* A first bind: whatever this entry knew is void. */
        v2_lsr_clear(&o->lsr, idx);
        v->bind_off = off;
        if (off != UINT64_MAX)
            fresh_add(o, idx, off);
    }
    v->flags = (uint8_t)(v->flags & ~(WV_NEW | WV_REBIND));
}

void world_obs_told_slow(world_obs *o, uint32_t idx, const world_slow *s)
{
    if (idx >= o->n)
        return;
    o->v[idx].slow = *s;
    o->v[idx].flags = (uint8_t)(o->v[idx].flags & ~WV_SLOW);
}

void world_obs_unbound(world_obs *o, uint32_t idx, uint32_t now)
{
    world_vis *v;
    if (idx >= o->n || !(o->v[idx].flags & WV_USED))
        return;
    v = &o->v[idx];
    handle_free(o, v->handle, now);
    v2_lsr_clear(&o->lsr, idx);
    memset(v, 0, sizeof *v);
    o->freei[o->nfree++] = idx;
}

world_vis *world_obs_find_handle(world_obs *o, uint32_t h)
{
    uint32_t i;
    for (i = 0; i < o->n; i++)
        if ((o->v[i].flags & WV_USED) && !(o->v[i].flags & WV_GONE) && o->v[i].handle == h)
            return &o->v[i];
    return NULL;
}

world_vis *world_obs_find_slot(world_obs *o, uint32_t slot)
{
    uint32_t lo = 0, hi = o->nsorted;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t s = o->v[o->sorted[mid]].slot;
        if (s < slot)
            lo = mid + 1u;
        else if (s > slot)
            hi = mid;
        else
            return &o->v[o->sorted[mid]];
    }
    return NULL;
}

void world_obs_acked(world_obs *o, uint64_t cookie) { v2_lsr_acked(&o->lsr, cookie); }

void world_obs_lost(world_obs *o, uint64_t cookie)
{
    v2_lsr_lost(&o->lsr, cookie);
    o->far_all = 1; /* it may have been of the outer ring */
}

/* ---- scan schedule -------------------------------------------------------------------- */

uint32_t world_tier_period_ms(const world_ent *obs, unsigned t)
{
    uint32_t mhz;
    if (t == V2_TIER_ATC || t == WORLD_TIER_FAR) {
        mhz = obs->info.kind != V2_ROLE_PILOT && obs->scope.ceiling_mhz ? obs->scope.ceiling_mhz : 1000u;
    } else {
        v2_demand d;
        v2_demand_default((int)(t <= V2_TIER_E ? t : V2_TIER_E), 0, &d);
        mhz = d.ceiling_mhz;
    }
    if (mhz == 0)
        mhz = 1;
    return (1000000u + mhz - 1u) / mhz;
}

void world_obs_redue(const world *w, uint32_t slot)
{
    const world_obs *o = w->e[slot].obs;
    uint32_t due = 0;
    unsigned t;
    uint8_t on = 0;
    if (o != NULL && !(w->e[slot].flags & WE_DYING)) {
        for (t = 0; t < WORLD_TIERS; t++) {
            if (o->nb[t] == 0)
                continue;
            if (!on || v2_time_diff(o->next_scan[t], due) < 0)
                due = o->next_scan[t];
            on = 1;
        }
        if (o->nfresh > 0 && (!on || v2_time_diff(o->next_fresh, due) < 0)) {
            due = o->next_fresh;
            on = 1;
        }
    }
    w->odue[slot] = due;
    w->odue_on[slot] = on;
}

size_t world_due(world *w, uint32_t now, const uint32_t **slots)
{
    uint32_t s, n = 0;
    if (w->duelist_cap < w->used) {
        uint32_t *nl = realloc(w->duelist, w->cap * sizeof *nl);
        if (nl == NULL) {
            *slots = w->duelist;
            return 0;
        }
        w->duelist = nl;
        w->duelist_cap = w->cap;
    }
    for (s = 0; s < w->used; s++)
        if (w->odue_on[s] && v2_time_diff(now, w->odue[s]) >= 0)
            w->duelist[n++] = s;
    *slots = w->duelist;
    return n;
}

int world_obs_due(const world *w, uint32_t obs_slot, uint32_t now)
{
    const world_obs *o;
    unsigned t;
    if (obs_slot >= w->used || (o = w->e[obs_slot].obs) == NULL)
        return 0;
    for (t = 0; t < WORLD_TIERS; t++)
        if (o->nb[t] && v2_time_diff(now, o->next_scan[t]) >= 0)
            return 1;
    return o->nfresh > 0 && v2_time_diff(now, o->next_fresh) >= 0;
}

/* Keep the LSR ring large enough for the records outstanding plus what one
 * build may add (a record per visible entity), so a build never pushes out
 * a record still in flight; give memory back once far fewer are needed. */
static void ring_fit(world_obs *o)
{
    v2_lsr *l = &o->lsr;
    size_t want = l->len + (size_t)o->visible + 16u, ncap, i;
    v2_lsr_rec *nr;
    if (want > WORLD_RING_MAX)
        want = WORLD_RING_MAX;
    if (l->cap >= want && (l->cap <= WORLD_RING_MIN || l->cap < want * 4u))
        return;
    ncap = WORLD_RING_MIN;
    while (ncap < want)
        ncap *= 2u;
    if (l->cap >= want && ncap * 2u <= WORLD_RING_MAX)
        ncap *= 2u; /* shrinking: keep room to grow again */
    if (ncap == l->cap)
        return;
    nr = malloc(ncap * sizeof *nr);
    if (nr == NULL)
        return;
    for (i = 0; i < l->len; i++)
        nr[i] = l->ring[(l->head + i) % l->cap];
    free(o->ring);
    o->ring = nr;
    l->ring = nr;
    l->cap = ncap;
    l->head = 0;
}

/* ---- the build ------------------------------------------------------------------------- */

typedef struct {
    const world_sink *sink;
    v2_state_writer wr;
    uint8_t body[WORLD_BODY_MAX];
    uint32_t idx[V2_STATE_MAX_RECORDS];
    unsigned nrec;
    int open, stop;
    uint32_t now;
    unsigned written;
} build_ctx;

static int body_open(build_ctx *b)
{
    size_t cap;
    if (b->open)
        return 0;
    if (b->stop)
        return -1;
    cap = b->sink->begin(b->sink->ud);
    if (cap > sizeof b->body)
        cap = sizeof b->body;
    if (cap < V2_STATE_HEADER + V2_STATE_RECORD_MAX) {
        b->stop = 1;
        return -1;
    }
    v2_state_begin(&b->wr, b->body, cap, b->now);
    b->nrec = 0;
    b->open = 1;
    return 0;
}

static void body_commit(world_obs *o, build_ctx *b)
{
    size_t len;
    uint64_t cookie;
    unsigned i;
    if (!b->open)
        return;
    b->open = 0;
    len = v2_state_end(&b->wr);
    if (len == 0 || b->nrec == 0)
        return;
    if (b->sink->commit(b->sink->ud, b->body, len, &cookie) != 0) {
        b->stop = 1;
        return;
    }
    for (i = 0; i < b->nrec; i++)
        (void)v2_lsr_sent(&o->lsr, b->idx[i], cookie);
    o->records += b->nrec;
    o->bytes += len;
    b->written += b->nrec;
}

/* Append one record for entry idx. 0 written, -1 stop. */
static int put_record(const world *w, world_obs *o, build_ctx *b, uint32_t idx, const world_vis *v,
                      const v2_motion *m)
{
    int attempt;
    for (attempt = 0; attempt < 2; attempt++) {
        uint16_t acked;
        const v2_motion *base = NULL;
        int r = -2;
        if (body_open(b) != 0)
            return -1;
        if (v2_lsr_acked_seq(&o->lsr, idx, &acked)) {
            int32_t back = v2_seq_diff(m->seq, acked);
            if (back >= 1 && back <= 255)
                base = world_find_state(w, v->slot, acked);
        }
        if (base != NULL)
            r = v2_state_put_delta(&b->wr, v->handle, m, base, 0);
        if (r == -2)
            r = v2_state_put_full(&b->wr, v->handle, m, 1);
        if (r == 0) {
            b->idx[b->nrec++] = idx;
            if (b->nrec == V2_STATE_MAX_RECORDS)
                body_commit(o, b);
            return 0;
        }
        if (b->wr.count == 0)
            return 0; /* an invalid state: skip it rather than stall */
        body_commit(o, b); /* full: send it and try once more in a new body */
    }
    return -1;
}

/* What the receiver is owed of entry idx, by tier t's view. */
static void build_entry(const world *w, world_obs *o, build_ctx *b, uint32_t idx, unsigned t)
{
    world_vis *v = &o->v[idx];
    const world_ent *xe;
    const v2_motion *m;
    const v2_lsr_entry *le = &o->le[idx];
    if ((v->flags & (WV_USED | WV_NEW | WV_GONE)) != WV_USED || v->bind_off > o->acked_off)
        return;
    xe = &w->e[v->slot];
    if (xe->gen != v->gen || (xe->flags & (WE_USED | WE_DYING)) != WE_USED)
        return;
    /* What came near a scope gets all that is known, not only what another
     * scope's view of it holds. */
    m = t == V2_TIER_ATC && (v->flags & WV_PROMOTED) ? world_latest(w, v->slot) : world_tier_state(w, v->slot, t);
    if (m == NULL)
        return;
    if (!(le->flags & V2_LSR_HAVE_NEWEST) || v2_seq_diff(m->seq, le->newest) > 0)
        (void)v2_lsr_new_state(&o->lsr, idx, m->seq);
    v->flags = (uint8_t)(v->flags & ~WV_PROMOTED);
    if (!v2_lsr_needs_send(&o->lsr, idx))
        return;
    if (le->newest != m->seq) {
        /* The newest this receiver is owed is newer than the tier's view (it
         * came from a closer tier): send that one, or if it is gone the
         * latest. */
        m = world_find_state(w, v->slot, le->newest);
        if (m == NULL)
            m = world_latest(w, v->slot);
        if (m->seq != le->newest && v2_lsr_new_state(&o->lsr, idx, m->seq) != 0)
            return; /* older: the sender began again */
    }
    (void)put_record(w, o, b, idx, v, m);
}

/* A look at a scope's outer ring, at the scope's pace: what changed since the
 * last one, so that a transponder code or a climb is not shown later than
 * near the centre. All of it every WORLD_FAR_SCAN_MS, for what was only
 * refreshed, or when o->far_all says so. */
static void build_far(const world *w, world_obs *o, build_ctx *b)
{
    uint32_t i;
    if (o->far_all || v2_time_diff(b->now, o->far_scan) >= 0 || w->news_n - o->news_at > w->news_cap) {
        for (i = 0; i < o->nb[WORLD_TIER_FAR] && !b->stop; i++)
            build_entry(w, o, b, o->bucket[WORLD_TIER_FAR][i], WORLD_TIER_FAR);
        o->far_scan = b->now + WORLD_FAR_SCAN_MS;
    } else {
        for (i = o->news_at; i != w->news_n && !b->stop; i++) {
            const world_vis *v = world_obs_find_slot(o, w->news[i & (w->news_cap - 1u)]);
            if (v != NULL && v->tier == WORLD_TIER_FAR)
                build_entry(w, o, b, (uint32_t)(v - o->v), WORLD_TIER_FAR);
        }
    }
    o->news_at = w->news_n;
    o->far_all = (uint8_t)b->stop;
}

/* The entries whose binds the receiver has acknowledged by now: their first
 * state, instead of up to a whole period later. The ring is in the order of
 * the stream, so looking costs one comparison while the oldest is on its
 * way. */
static void build_fresh(const world *w, world_obs *o, build_ctx *b)
{
    while (o->nfresh > 0 && !b->stop) {
        const world_fresh *f = &o->fresh[o->fresh_head];
        const world_vis *v = &o->v[f->idx];
        if (f->off > o->acked_off)
            break;
        if (v->bind_off == f->off) { /* else the entry is someone else's by now */
            build_entry(w, o, b, f->idx, v->tier < WORLD_TIERS ? v->tier : V2_TIER_E);
            if (b->stop)
                break; /* no room in this tick: the next time */
        }
        o->fresh_head = (o->fresh_head + 1u) % o->capfresh;
        o->nfresh--;
    }
    o->next_fresh = b->now + WORLD_FRESH_MS;
}

unsigned world_build_obs(const world *w, uint32_t obs_slot, uint32_t now, const world_sink *sink)
{
    const world_ent *oe;
    world_obs *o;
    build_ctx b;
    unsigned t, k, due = 0;
    int fresh;
    if (obs_slot >= w->used)
        return 0;
    oe = &w->e[obs_slot];
    o = oe->obs;
    if (o == NULL || (oe->flags & WE_DYING))
        return 0;
    for (t = 0; t < WORLD_TIERS; t++) {
        if (o->nb[t] && v2_time_diff(now, o->next_scan[t]) >= 0) {
            uint32_t period = world_tier_period_ms(oe, t);
            due |= 1u << t;
            /* A quarter period early, so a tick rate just under the tier's
             * rate does not halve it. */
            o->next_scan[t] = now + period - period / 4u;
            if (t == V2_TIER_ATC && o->hurry > 0) {
                o->hurry--;
                o->next_scan[t] = now + WORLD_FRESH_MS;
            }
        }
    }
    fresh = o->nfresh > 0 && v2_time_diff(now, o->next_fresh) >= 0;
    if (due == 0 && (!fresh || o->fresh[o->fresh_head].off > o->acked_off)) {
        if (fresh)
            o->next_fresh = now + WORLD_FRESH_MS;
        world_obs_redue(w, obs_slot);
        return 0;
    }
    ring_fit(o);
    b.sink = sink;
    b.open = b.stop = 0;
    b.now = now;
    b.written = 0;
    b.nrec = 0;
    for (k = 0; k < WORLD_TIERS && !b.stop; k++) {
        static const uint8_t order[WORLD_TIERS] = {V2_TIER_A, V2_TIER_B, V2_TIER_C, V2_TIER_D, V2_TIER_E,
                                                   V2_TIER_ATC, WORLD_TIER_FAR}; /* the nearest first */
        uint32_t i;
        t = order[k];
        if (!(due & (1u << t)))
            continue;
        if (t == WORLD_TIER_FAR)
            build_far(w, o, &b);
        else
            for (i = 0; i < o->nb[t] && !b.stop; i++)
                build_entry(w, o, &b, o->bucket[t][i], t);
    }
    body_commit(o, &b); /* what the scan has sent is not owed any more */
    if (b.stop) {
        /* A scope's period is seconds: the rest of it with the next ticks. */
        o->far_all |= (due >> WORLD_TIER_FAR) & 1u;
        for (t = 0; t < WORLD_TIERS; t++)
            if ((t == V2_TIER_ATC || t == WORLD_TIER_FAR) && (due & (1u << t)))
                o->next_scan[t] = now + 1u;
    }
    if (o->nfresh > 0) {
        build_fresh(w, o, &b);
        body_commit(o, &b);
    }
    world_obs_redue(w, obs_slot);
    return b.written;
}
