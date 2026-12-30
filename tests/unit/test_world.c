/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* World store and interest management (src/world/): geometry and the grid,
 * tiers with hysteresis and closing-speed promotion, ATC scopes, demand
 * changes, per-tier forwarding, visible tables and handles, snapshot records
 * with latest-state reliability, and a parallel pass equal to a serial one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "net/fjpool.h"
#include "world/world.h"

#define NM V2_NM_CM

/* Binary angles from degrees (tests only). */
static uint32_t lat_of(double deg) { return (uint32_t)((deg + 90.0) * 4294967296.0 / 360.0); }

static uint32_t lon_of(double deg)
{
    double v = deg * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

/* A point dist_nm north of (lat, lon). */
static uint32_t north_of(uint32_t lat, double dist_nm)
{
    return lat + (uint32_t)(dist_nm * (double)NM * 4294967296.0 / (double)V2_EARTH_CIRC_CM);
}

static void state_at(v2_motion *m, uint16_t seq, uint32_t t0, uint32_t lat, uint32_t lon, int32_t alt, int32_t vn)
{
    memset(m, 0, sizeof *m);
    m->seq = seq;
    m->t0 = t0;
    m->kind = vn ? V2_MODEL_LINEAR : V2_MODEL_STATIC;
    m->lat = lat;
    m->lon = lon;
    m->alt = alt;
    m->vn = vn;
    m->disc.lights = V2_LIGHT_NAV;
}

static uint32_t add_pilot(world *w, uint64_t id, const char *label, unsigned flags)
{
    world_info in;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    strncpy(in.label, label, V2_LABEL_MAX);
    return world_add(w, id, flags, &in, NULL);
}

/* ---- change and demand bookkeeping ---------------------------------------------------------- */

typedef struct {
    int binds, unbinds, rebinds;
    uint8_t last_reason;
    uint64_t off;
    uint32_t now;
    uint32_t only; /* count only this observer's changes (0: all) */
} changes;

static void on_change(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *v)
{
    changes *c = ud;
    int count = c->only == 0 || c->only == obs_slot + 1u;
    if (v->flags & WV_GONE) {
        c->unbinds += count;
        if (count)
            c->last_reason = v->reason;
        world_obs_unbound(o, idx, c->now);
    } else {
        if (v->flags & WV_NEW)
            c->binds += count;
        else
            c->rebinds += count;
        world_obs_bound(o, idx, c->off);
    }
}

static int demand_calls;
static v2_demand demand_last;
static uint32_t demand_slot;

static void on_demand(void *ud, uint32_t slot, world_ent *e)
{
    (void)ud;
    demand_calls++;
    demand_last = e->next;
    demand_slot = slot;
}

static void pass(world *w, uint32_t now, changes *c)
{
    c->now = now;
    world_pass(w, NULL, now);
    world_each_change(w, on_change, c);
}

/* ---- geometry ------------------------------------------------------------------------------- */

static void test_geometry(void)
{
    uint32_t la = lat_of(51.5), lo = lon_of(-0.1), d;
    T_CASE("world: tangent-plane distances");
    d = world_dist_cm(la, lo, 0, north_of(la, 1.0), lo, 0);
    T_ASSERT(d > NM - NM / 200u && d < NM + NM / 200u);
    /* One degree of longitude at 60N is half of one at the equator. */
    {
        uint32_t eq = world_dist_cm(lat_of(0), lon_of(10), 0, lat_of(0), lon_of(11), 0);
        uint32_t n60 = world_dist_cm(lat_of(60), lon_of(10), 0, lat_of(60), lon_of(11), 0);
        T_ASSERT(eq > 11100000u && eq < 11150000u);
        T_ASSERT(n60 > eq / 2u - eq / 200u && n60 < eq / 2u + eq / 200u);
    }
    /* Across the antimeridian. */
    d = world_dist_cm(lat_of(0), lon_of(179.99), 0, lat_of(0), lon_of(-179.99), 0);
    T_ASSERT(d > 200000u && d < 250000u);
    /* Altitude counts. */
    T_EQ_INT(world_dist_cm(la, lo, 0, la, lo, 300000), 300000);
    T_EQ_INT(world_dist_cm(lat_of(-80), 0, 0, lat_of(80), 0, 0), UINT32_MAX);
}

static void test_grid_query(void)
{
    world *w = world_new(NULL);
    uint32_t i, slots[600], out[600];
    uint64_t seed = 12345;
    int bad = 0, q;
    T_CASE("world: grid range query equals brute force (poles, antimeridian)");
    for (i = 0; i < 600; i++) {
        v2_motion m;
        double la, lo;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        la = (i % 3 == 0) ? 85.0 + (double)(seed >> 40) / 16777216.0 * 4.9 : 48.0 + (double)(seed >> 40) / 16777216.0 * 6.0;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        lo = (i % 5 == 0) ? 178.0 + (double)(seed >> 40) / 16777216.0 * 4.0 : -3.0 + (double)(seed >> 40) / 16777216.0 * 6.0;
        if (lo > 180.0)
            lo -= 360.0;
        slots[i] = add_pilot(w, 1000 + i, "X", 0);
        state_at(&m, 1, 0, lat_of(la), lon_of(lo), 0, 0);
        world_update(w, slots[i], &m);
    }
    world_pass(w, NULL, 0);
    for (q = 0; q < 40; q++) {
        uint32_t c = slots[(unsigned)q * 13u % 600u], la, lo, r = (uint32_t)(q % 8 + 1) * 40u * NM;
        int32_t al;
        size_t n, want = 0, k;
        T_ASSERT(world_pass_pos(w, c, &la, &lo, &al));
        n = world_query(w, la, lo, r, out, 600);
        for (i = 0; i < 600; i++) {
            uint32_t a, b;
            int32_t z;
            (void)world_pass_pos(w, slots[i], &a, &b, &z);
            if (world_dist_cm(la, lo, 0, a, b, 0) <= r) {
                int found = 0;
                want++;
                for (k = 0; k < n && k < 600; k++)
                    found |= out[k] == slots[i];
                bad += !found;
            }
        }
        T_EQ_INT(n, want);
    }
    T_EQ_INT(bad, 0);
    world_free(w);
}

/* ---- tiers, demand, hysteresis ---------------------------------------------------------------- */

static void test_tiers_demand(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t a, b, la = lat_of(40.0), lo = lon_of(-74.0), now = 1000;
    v2_motion m;
    world_vis *v;
    static const double steps[] = {60.0, 40.0, 10.0, 4.0, 1.0, 0.3};
    static const int tiers[] = {-1, V2_TIER_E, V2_TIER_D, V2_TIER_C, V2_TIER_B, V2_TIER_A};
    unsigned i;
    T_CASE("world: tiers, binds and demand as an aircraft approaches and leaves");
    memset(&c, 0, sizeof c);
    a = add_pilot(w, 1, "AAA", WE_V2);
    b = add_pilot(w, 2, "BBB", WE_V2);
    state_at(&m, 1, now, la, lo, 100000, 0);
    world_update(w, a, &m);
    for (i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        state_at(&m, (uint16_t)(i + 1u), now, north_of(la, steps[i]), lo, 100000, 0);
        world_update(w, b, &m);
        demand_calls = 0;
        pass(w, now, &c);
        world_each_demand_change(w, on_demand, NULL);
        v = world_obs_find_slot(world_get(w, a)->obs, b);
        if (tiers[i] < 0) {
            T_ASSERT(v == NULL);
            T_EQ_INT(world_get(w, a)->demand_tier, V2_TIER_NOBODY);
        } else {
            T_ASSERT(v != NULL);
            if (v != NULL)
                T_EQ_INT(v->tier, tiers[i]);
            T_EQ_INT(world_get(w, a)->demand_tier, tiers[i]);
            T_EQ_INT(world_get(w, a)->demand.tier, tiers[i]);
            /* Each tier step changed both senders' demand. */
            T_EQ_INT(demand_calls, 2);
        }
        now += 1000;
    }
    T_EQ_INT(c.binds, 2);
    /* Same positions again: no demand is sent twice. */
    demand_calls = 0;
    pass(w, now, &c);
    world_each_demand_change(w, on_demand, NULL);
    T_EQ_INT(demand_calls, 0);
    /* Hysteresis: 2.1 nm keeps tier B (edge 2 nm + 10%), 2.3 nm is C. */
    state_at(&m, 20, now, north_of(la, 2.1), lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, now, &c);
    T_EQ_INT(world_obs_find_slot(world_get(w, a)->obs, b)->tier, V2_TIER_B);
    state_at(&m, 21, now, north_of(la, 2.3), lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, now, &c);
    T_EQ_INT(world_obs_find_slot(world_get(w, a)->obs, b)->tier, V2_TIER_C);
    /* Visibility hysteresis: 52 nm stays visible, 56 nm is unbound. */
    state_at(&m, 22, now, north_of(la, 52.0), lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, now, &c);
    T_ASSERT(world_obs_find_slot(world_get(w, a)->obs, b) != NULL);
    state_at(&m, 23, now, north_of(la, 56.0), lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, now, &c);
    T_ASSERT(world_obs_find_slot(world_get(w, a)->obs, b) == NULL);
    T_EQ_INT(c.unbinds, 2);
    T_EQ_INT(c.last_reason, V2_UNBIND_OUT_OF_VIEW);
    world_free(w);
}

static void test_promotion(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t a, b, la = lat_of(10.0), lo = lon_of(20.0);
    v2_motion m;
    world_vis *v;
    T_CASE("world: closing speed promotes a pair one tier early");
    memset(&c, 0, sizeof c);
    a = add_pilot(w, 1, "AAA", WE_V2);
    b = add_pilot(w, 2, "BBB", WE_V2);
    state_at(&m, 1, 0, la, lo, 100000, 0);
    world_update(w, a, &m);
    /* 2.6 nm out, not moving: tier C. */
    state_at(&m, 1, 0, north_of(la, 2.6), lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, 0, &c);
    v = world_obs_find_slot(world_get(w, a)->obs, b);
    T_ASSERT(v != NULL && v->tier == V2_TIER_C);
    /* Same place, closing at 250 m/s: 10 s of lead puts it inside 2 nm. */
    state_at(&m, 2, 0, north_of(la, 2.6), lo, 100000, -25000);
    world_update(w, b, &m);
    pass(w, 0, &c);
    v = world_obs_find_slot(world_get(w, a)->obs, b);
    T_ASSERT(v != NULL && v->tier == V2_TIER_B);
    T_ASSERT(v != NULL && (v->flags & WV_PROMOTED));
    T_EQ_INT(world_get(w, b)->demand_tier, V2_TIER_B);
    /* Opening instead: back to C (2.6 nm is beyond the hysteresis band). */
    state_at(&m, 3, 0, north_of(la, 2.6), lo, 100000, 25000);
    world_update(w, b, &m);
    pass(w, 0, &c);
    v = world_obs_find_slot(world_get(w, a)->obs, b);
    T_ASSERT(v != NULL && v->tier == V2_TIER_C);
    world_free(w);
}

/* An aircraft that sends once a second is never exactly a second apart: one
 * millisecond less must not leave a scope with the older state for another. */
static void test_forward_refresh(void)
{
    static const struct {
        uint32_t after;
        int goes;
    } cases[] = {{1000, 1}, {999, 1}, {950, 1}, {949, 0}, {500, 0}};
    uint32_t la = lat_of(50.0), lo = lon_of(8.0), atc, p;
    size_t i;
    T_CASE("world: a state that comes a little before the refresh of a scope is its refresh");
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        world *w = world_new(NULL);
        world_info in;
        world_scope sc;
        v2_motion m;
        changes c;
        const v2_motion *v;
        memset(&c, 0, sizeof c);
        memset(&in, 0, sizeof in);
        in.kind = V2_ROLE_ATC;
        strcpy(in.label, "EDDF_TWR");
        atc = world_add(w, 10, WE_V2, &in, NULL);
        world_scope_default(&sc, 4, 30u * NM); /* one look a second */
        world_set_scope(w, atc, &sc);
        state_at(&m, 1, 0, la, lo, 0, 0);
        world_update(w, atc, &m);
        p = add_pilot(w, 11, "DLH1", WE_V2);
        state_at(&m, 1, 0, north_of(la, 5.0), lo, 0, 0);
        world_update(w, p, &m);
        pass(w, 0, &c);
        world_forward(w, 0);
        v = world_tier_state(w, p, V2_TIER_ATC);
        T_ASSERT(v != NULL && v->seq == 1);
        state_at(&m, 2, cases[i].after, north_of(la, 5.0), lo, 0, 0); /* stands: only the time speaks for it */
        world_update(w, p, &m);
        world_forward(w, cases[i].after);
        v = world_tier_state(w, p, V2_TIER_ATC);
        T_EQ_INT(v != NULL && v->seq == 2, cases[i].goes);
        world_free(w);
    }
}

static void test_atc_scope(void)
{
    world *w = world_new(NULL);
    changes c;
    world_info in;
    world_scope sc;
    uint32_t atc, p, far, la = lat_of(50.0), lo = lon_of(8.0);
    v2_motion m;
    world_vis *v;
    T_CASE("world: ATC scopes see by their range; pilots see the controller; demand merges");
    memset(&c, 0, sizeof c);
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    strcpy(in.label, "EDDF_APP");
    atc = world_add(w, 10, WE_V2, &in, NULL);
    world_scope_default(&sc, 5, 120u * NM);
    world_set_scope(w, atc, &sc);
    state_at(&m, 1, 0, la, lo, 0, 0);
    world_update(w, atc, &m);
    p = add_pilot(w, 11, "DLH1", WE_V2);
    state_at(&m, 1, 0, north_of(la, 100.0), lo, 1000000, 0);
    world_update(w, p, &m);
    far = add_pilot(w, 12, "DLH2", WE_V2);
    state_at(&m, 1, 0, la - (north_of(la, 130.0) - la), lo, 1000000, 0); /* 130 nm south */
    world_update(w, far, &m);
    pass(w, 0, &c);
    v = world_obs_find_slot(world_get(w, atc)->obs, p);
    T_ASSERT(v != NULL && v->tier == V2_TIER_ATC);
    T_ASSERT(world_obs_find_slot(world_get(w, atc)->obs, far) == NULL);
    /* The pilot, 100 nm out, sees the controller whose scope covers it. */
    T_ASSERT(world_obs_find_slot(world_get(w, p)->obs, atc) != NULL);
    T_ASSERT(world_obs_find_slot(world_get(w, far)->obs, atc) == NULL);
    /* Its demand is the scope's (no pilot near), with the ATC view kept. */
    T_ASSERT(world_get(w, p)->flags & WE_ATC_SEEN);
    T_EQ_INT(world_get(w, p)->demand_tier, V2_TIER_NOBODY);
    T_EQ_INT(world_get(w, p)->next.ceiling_mhz, 1000);
    T_ASSERT(world_get(w, p)->view_want & (1u << V2_TIER_ATC));
    /* A second visibility centre extends the scope. */
    world_set_vis(w, atc, 0, la - (north_of(la, 60.0) - la), lo);
    pass(w, 0, &c);
    T_ASSERT(world_obs_find_slot(world_get(w, atc)->obs, far) != NULL);
    world_free(w);
}

/* Scopes found through the cell index equal a brute-force check of every
 * scope: many scopes of mixed ranges (one with a second centre), pilots
 * spread over Europe, the antimeridian and near a pole. */
static void test_atc_index(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t sl[400], nsl = 0, i, j, bad = 0, seen = 0;
    uint64_t seed = 5;
    static const double area[3][2] = {{50.0, 5.0}, {0.0, 179.5}, {88.5, 0.0}};
    T_CASE("world: the ATC scope index finds exactly the scopes in range");
    memset(&c, 0, sizeof c);
    for (i = 0; i < 400; i++) {
        double la, lo;
        const double *ar = area[i % 3];
        v2_motion m;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        la = ar[0] + ((double)(seed >> 40) / 16777216.0 - 0.5) * 6.0;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        lo = ar[1] + ((double)(seed >> 40) / 16777216.0 - 0.5) * 12.0;
        if (la > 89.9)
            la = 89.9;
        if (lo > 180.0)
            lo -= 360.0;
        if (i % 10 == 0) {
            world_info in;
            world_scope sc;
            memset(&in, 0, sizeof in);
            in.kind = V2_ROLE_ATC;
            strcpy(in.label, "X_CTR");
            sl[nsl] = world_add(w, 1000 + i, WE_V2, &in, NULL);
            world_scope_default(&sc, (uint8_t)(4 + i % 3), (uint32_t)(20u + (seed >> 50) % 300u) * NM);
            world_set_scope(w, sl[nsl], &sc);
            if (i % 30 == 0)
                world_set_vis(w, sl[nsl], 0, lat_of(la - 1.0), lon_of(lo + 2.0));
        } else {
            sl[nsl] = add_pilot(w, 1000 + i, "P", WE_V2);
        }
        state_at(&m, 1, 0, lat_of(la), lon_of(lo), 1000000, 0);
        world_update(w, sl[nsl], &m);
        nsl++;
    }
    pass(w, 0, &c);
    for (i = 0; i < nsl; i++) {
        uint32_t pla, plo;
        int32_t pal;
        int want = 0;
        if (!world_pass_pos(w, sl[i], &pla, &plo, &pal))
            continue;
        for (j = 0; j < nsl; j++) {
            world_ent *a = world_get(w, sl[j]);
            uint32_t ala, alo, d;
            int32_t aal;
            unsigned k;
            if (j == i || a->info.kind != V2_ROLE_ATC || !world_pass_pos(w, sl[j], &ala, &alo, &aal))
                continue;
            d = world_dist_cm(ala, alo, 0, pla, plo, 0);
            for (k = 0; k < a->nvis; k++) {
                uint32_t v = world_dist_cm(a->vis_lat[k], a->vis_lon[k], 0, pla, plo, 0);
                if (v < d)
                    d = v;
            }
            if (d < a->scope.range_cm)
                want = 1;
        }
        seen += (uint32_t)want;
        if (want != !!(world_get(w, sl[i])->flags & WE_ATC_SEEN))
            bad++;
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(seen > 50);
    world_free(w);
}

/* Pilots' tables hold exactly the pilots within range (3D, nobody moving),
 * whatever the candidate filtering: mid-latitudes, the antimeridian and
 * close to a pole, with altitudes. */
static void test_pilot_range_exact(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t sl[600], nsl = 0, i, j, bad = 0, seen = 0, edge = V2_TIER_EDGE_CM[4];
    uint64_t seed = 11;
    static const double area[3][2] = {{47.0, 8.0}, {-10.0, 179.8}, {87.0, 40.0}};
    T_CASE("world: pilots see exactly the pilots within range");
    memset(&c, 0, sizeof c);
    for (i = 0; i < 600; i++) {
        double la, lo;
        const double *ar = area[i % 3];
        v2_motion m;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        la = ar[0] + ((double)(seed >> 40) / 16777216.0 - 0.5) * 3.0;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        lo = ar[1] + ((double)(seed >> 40) / 16777216.0 - 0.5) * (i % 3 == 2 ? 60.0 : 4.0);
        if (la > 89.9)
            la = 89.9;
        if (lo > 180.0)
            lo -= 360.0;
        sl[nsl] = add_pilot(w, 5000 + i, "P", WE_V2);
        state_at(&m, 1, 0, lat_of(la), lon_of(lo), (int32_t)(seed % 1200000u), 0);
        world_update(w, sl[nsl], &m);
        nsl++;
    }
    pass(w, 0, &c);
    for (i = 0; i < nsl; i++) {
        world_obs *o = world_get(w, sl[i])->obs;
        uint32_t ala, alo, bla, blo;
        int32_t aal, bal;
        if (!world_pass_pos(w, sl[i], &ala, &alo, &aal))
            continue;
        for (j = 0; j < nsl; j++) {
            uint32_t d;
            int want, have;
            if (j == i || !world_pass_pos(w, sl[j], &bla, &blo, &bal))
                continue;
            d = world_dist_cm(ala, alo, aal, bla, blo, bal);
            want = d < edge;
            have = world_obs_find_slot(o, sl[j]) != NULL;
            /* Within a metre of the edge either answer is fine (rounding). */
            if (want != have && (d > edge + 100u || d + 100u < edge))
                bad++;
            seen += (uint32_t)have;
        }
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(seen > 1000);
    world_free(w);
}

/* ---- forwarding ---------------------------------------------------------------------------------- */

static void test_forwarding(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t a, b, la = lat_of(30.0), lo = lon_of(30.0), bl = north_of(la, 30.0), now = 5000;
    v2_motion m;
    const v2_motion *e;
    T_CASE("world: a tier's view changes only beyond its budget, on discrete change, or on refresh");
    memset(&c, 0, sizeof c);
    a = add_pilot(w, 1, "AAA", WE_V2);
    b = add_pilot(w, 2, "BBB", WE_V2);
    state_at(&m, 1, now, la, lo, 100000, 0);
    world_update(w, a, &m);
    state_at(&m, 1, now, bl, lo, 100000, 0);
    world_update(w, b, &m);
    pass(w, now, &c);
    world_forward(w, now);
    T_EQ_INT(world_get(w, b)->demand_tier, V2_TIER_E);
    e = world_tier_state(w, b, V2_TIER_E);
    T_ASSERT(e != NULL && e->seq == 1);
    /* 50 m: inside tier E's 100 m budget. */
    state_at(&m, 2, now + 1000, bl + 5400, lo, 100000, 0);
    world_update(w, b, &m);
    world_forward(w, now + 1000);
    T_EQ_INT(world_tier_state(w, b, V2_TIER_E)->seq, 1);
    T_EQ_INT(world_latest(w, b)->seq, 2);
    /* 300 m: beyond it. */
    state_at(&m, 3, now + 2000, bl + 32000, lo, 100000, 0);
    world_update(w, b, &m);
    world_forward(w, now + 2000);
    T_EQ_INT(world_tier_state(w, b, V2_TIER_E)->seq, 3);
    /* The replaced view is still a delta base. */
    T_ASSERT(world_find_state(w, b, 1) != NULL);
    /* A discrete change goes at once. */
    state_at(&m, 4, now + 3000, bl + 32000, lo, 100000, 0);
    m.disc.lights |= V2_LIGHT_LANDING;
    world_update(w, b, &m);
    world_forward(w, now + 3000);
    T_EQ_INT(world_tier_state(w, b, V2_TIER_E)->seq, 4);
    /* Refresh: tier E's 60 s. */
    state_at(&m, 5, now + 4000, bl + 32000, lo, 100000, 0);
    m.disc.lights |= V2_LIGHT_LANDING;
    world_update(w, b, &m);
    world_forward(w, now + 4000);
    T_EQ_INT(world_tier_state(w, b, V2_TIER_E)->seq, 4);
    state_at(&m, 6, now + 64000, bl + 32000, lo, 100000, 0);
    m.disc.lights |= V2_LIGHT_LANDING;
    world_update(w, b, &m);
    world_forward(w, now + 64000);
    T_EQ_INT(world_tier_state(w, b, V2_TIER_E)->seq, 6);
    world_free(w);
}

/* ---- snapshot records and LSR ----------------------------------------------------------------------- */

typedef struct {
    uint8_t body[16][WORLD_BODY_MAX];
    size_t len[16];
    uint64_t cookie[16];
    unsigned n;
    uint64_t next_cookie;
    size_t room;
} sink_rec;

static size_t sk_begin(void *ud)
{
    sink_rec *s = ud;
    return s->n < 16 ? s->room : 0;
}

static int sk_commit(void *ud, const uint8_t *body, size_t len, uint64_t *cookie)
{
    sink_rec *s = ud;
    memcpy(s->body[s->n], body, len);
    s->len[s->n] = len;
    s->cookie[s->n] = s->next_cookie;
    *cookie = s->next_cookie++;
    s->n++;
    return 0;
}

/* Decode everything the sink holds: records, how many were deltas, and
 * whether every handle is one of the observer's. */
static unsigned decode_all(sink_rec *s, world_obs *o, unsigned *deltas, int *bad_handle)
{
    unsigned i, total = 0;
    *deltas = 0;
    for (i = 0; i < s->n; i++) {
        v2_state_reader r;
        v2_state_rec rec;
        int k;
        T_EQ_INT(v2_state_open(&r, s->body[i], s->len[i]), 0);
        while ((k = v2_state_next(&r, &rec)) == 1) {
            total++;
            *deltas += rec.delta;
            if (world_obs_find_handle(o, rec.handle) == NULL)
                *bad_handle = 1;
        }
        T_EQ_INT(k, 0);
    }
    return total;
}

static void test_build_lsr(void)
{
    world *w = world_new(NULL);
    changes c;
    sink_rec *s = calloc(1, sizeof *s);
    world_sink sk;
    uint32_t o, x[40], la = lat_of(45.0), lo = lon_of(5.0), now = 100000, i;
    v2_motion m;
    world_obs *ob;
    unsigned recs, deltas;
    int bad = 0;
    T_CASE("world: snapshot records, gated by binds, resent when lost, deltas against acked states");
    memset(&c, 0, sizeof c);
    sk.begin = sk_begin;
    sk.commit = sk_commit;
    sk.ud = s;
    s->room = 400;
    s->next_cookie = 1;
    o = add_pilot(w, 1, "OBS", WE_V2);
    c.only = o + 1u;
    state_at(&m, 1, now, la, lo, 0, 0);
    world_update(w, o, &m);
    for (i = 0; i < 40; i++) {
        x[i] = add_pilot(w, 100 + i, "T", WE_V2);
        state_at(&m, 1, now, north_of(la, 0.1 + 0.01 * i), lo, 0, 0);
        world_update(w, x[i], &m);
    }
    c.off = 500; /* the binds end at stream byte 500 */
    pass(w, now, &c);
    world_forward(w, now);
    ob = world_get(w, o)->obs;
    T_EQ_INT(ob->visible, 40);
    /* Binds not acknowledged yet: nothing flows. */
    T_EQ_INT(world_build_obs(w, o, now, &sk), 0);
    ob->acked_off = 500;
    memset(ob->next_scan, 0, sizeof ob->next_scan);
    recs = world_build_obs(w, o, now, &sk);
    T_EQ_INT(recs, 40);
    T_ASSERT(s->n >= 2); /* 40 full records do not fit one body */
    T_EQ_INT(decode_all(s, ob, &deltas, &bad), 40);
    T_EQ_INT(deltas, 0);
    T_EQ_INT(bad, 0);
    /* In flight: nothing to send. */
    s->n = 0;
    T_EQ_INT(world_build_obs(w, o, now + 100, &sk), 0);
    /* The first body is lost, the rest acked: only its records go again. */
    T_EQ_INT(ob->lsr.len, 40);
    world_obs_lost(ob, 1);
    for (i = 2; i < s->next_cookie; i++)
        world_obs_acked(ob, i);
    s->n = 0;
    recs = world_build_obs(w, o, now + 200, &sk);
    T_ASSERT(recs > 0 && recs < 40);
    /* All acked now: a new state of one aircraft goes as a delta. */
    for (i = 1; i < s->next_cookie; i++)
        world_obs_acked(ob, i);
    s->n = 0;
    state_at(&m, 2, now + 300, north_of(la, 0.1) + 3000, lo, 0, 0);
    world_update(w, x[0], &m);
    world_forward(w, now + 300);
    T_EQ_INT(world_build_obs(w, o, now + 300, &sk), 1);
    T_EQ_INT(decode_all(s, ob, &deltas, &bad), 1);
    T_EQ_INT(deltas, 1);
    /* Remove one: unbound with LOGOFF, its handle quarantined. */
    {
        uint32_t h = world_obs_find_slot(ob, x[1])->handle;
        world_remove(w, x[1], V2_UNBIND_LOGOFF);
        pass(w, now + 400, &c);
        T_EQ_INT(c.unbinds, 1);
        T_EQ_INT(c.last_reason, V2_UNBIND_LOGOFF);
        T_ASSERT(world_obs_find_handle(ob, h) == NULL);
        /* A new aircraft right after does not get that handle. */
        x[1] = add_pilot(w, 999, "NEW", WE_V2);
        state_at(&m, 1, now, north_of(la, 0.2), lo, 0, 0);
        world_update(w, x[1], &m);
        pass(w, now + 500, &c);
        pass(w, now + 600, &c);
        T_ASSERT(world_obs_find_slot(ob, x[1]) != NULL);
        T_ASSERT(world_obs_find_slot(ob, x[1])->handle != h);
    }
    /* Label change: rebind. */
    {
        world_info in = world_get(w, x[2])->info;
        strcpy(in.label, "RENAMED");
        world_set_info(w, x[2], &in);
        c.rebinds = 0;
        pass(w, now + 700, &c);
        T_EQ_INT(c.rebinds, 1);
    }
    free(s);
    world_free(w);
}

/* ---- the due list ------------------------------------------------------------------------------------- */

static void fill_random(world *w, unsigned n, uint64_t seed);
static int fill_moving = 1;

/* world_due lists exactly the observers world_obs_due says are due. */
static int due_matches(world *w, uint32_t now)
{
    const uint32_t *d;
    size_t n = world_due(w, now, &d), k = 0;
    uint32_t s;
    int ok = 1;
    for (s = 0; s < world_cap(w); s++) {
        int in = k < n && d[k] == s;
        if (in)
            k++;
        if (in != (world_get(w, s) != NULL && world_obs_due(w, s, now)))
            ok = 0;
    }
    return ok && k == n;
}

static void test_due(void)
{
    world *w = world_new(NULL);
    changes c;
    sink_rec *sk_rec = calloc(1, sizeof *sk_rec);
    world_sink sk;
    /* Network time past 2^31 ms: new tables must still be due. */
    uint32_t now = 0x90000000u, o, x[3], la = lat_of(45.0), lo = lon_of(5.0), i, t;
    const uint32_t *d;
    v2_motion m;
    int ok = 1;
    T_CASE("world: the due list (each tick) agrees with the observers' buckets, also past 2^31 ms");
    memset(&c, 0, sizeof c);
    sk.begin = sk_begin;
    sk.commit = sk_commit;
    sk.ud = sk_rec;
    sk_rec->room = 400;
    sk_rec->next_cookie = 1;
    o = add_pilot(w, 1, "OBS", WE_V2);
    state_at(&m, 1, now, la, lo, 0, 0);
    world_update(w, o, &m);
    for (i = 0; i < 3; i++) {
        x[i] = add_pilot(w, 10 + i, "T", WE_FSD); /* seen, not observers */
        state_at(&m, 1, now, north_of(la, 0.1 + 0.05 * i), lo, 0, 0);
        world_update(w, x[i], &m);
    }
    T_EQ_INT(world_due(w, now, &d), 0); /* nothing visible yet */
    pass(w, now, &c);
    world_forward(w, now);
    T_EQ_INT(world_due(w, now, &d), 1);
    T_EQ_INT(d[0], o);
    T_ASSERT(due_matches(w, now));
    world_get(w, o)->obs->acked_off = UINT64_MAX;
    T_EQ_INT(world_build_obs(w, o, now, &sk), 3);
    /* Scanned: due again a tier-A period later, not before. */
    T_EQ_INT(world_due(w, now + 1, &d), 0);
    T_ASSERT(due_matches(w, now + 1));
    T_EQ_INT(world_due(w, now + 40, &d), 1);
    T_ASSERT(due_matches(w, now + 40));
    world_remove(w, o, V2_UNBIND_LOGOFF);
    T_EQ_INT(world_due(w, now + 40, &d), 0);
    world_free(w);

    /* Many observers, some built at different times: the list stays exact. */
    w = world_new(NULL);
    fill_random(w, 600, 7);
    now = 0xfffff000u; /* and across the wrap */
    pass(w, now, &c);
    world_forward(w, now);
    for (t = 0; t < 4000; t += 37) {
        for (i = 0; i < world_cap(w); i += 3) {
            world_ent *e = world_get(w, i);
            if (e != NULL && e->obs != NULL && (i + t) % 5 == 0) {
                sk_rec->n = 0;
                e->obs->acked_off = UINT64_MAX;
                (void)world_build_obs(w, i, now + t, &sk);
            }
        }
        if (!due_matches(w, now + t))
            ok = 0;
        if (t % 999 == 0)
            pass(w, now + t, &c);
    }
    T_ASSERT(ok);
    free(sk_rec);
    world_free(w);
}

/* A bind's first state goes out as soon as the receiver has the bind: only
 * that one, not a scan of the tier. */
static void test_fresh(void)
{
    world *w = world_new(NULL);
    changes c;
    sink_rec *r = calloc(1, sizeof *r);
    world_sink sk;
    uint32_t now = 0xfffffff0u, o, a, b, la = lat_of(45.0), lo = lon_of(5.0);
    const uint32_t *d;
    world_obs *ob;
    v2_motion m;
    T_CASE("world: the first state follows the acknowledged bind, not the next scan");
    memset(&c, 0, sizeof c);
    sk.begin = sk_begin;
    sk.commit = sk_commit;
    sk.ud = r;
    r->room = 400;
    r->next_cookie = 1;
    o = add_pilot(w, 1, "OBS", WE_V2);
    a = add_pilot(w, 2, "A", WE_FSD);
    state_at(&m, 1, now, la, lo, 0, 0);
    world_update(w, o, &m);
    state_at(&m, 1, now, north_of(la, 25.0), lo, 0, 0); /* a tier scanned every few seconds */
    world_update(w, a, &m);
    c.off = 100;
    pass(w, now, &c);
    world_forward(w, now);
    ob = world_get(w, o)->obs;
    T_EQ_INT(world_build_obs(w, o, now, &sk), 0); /* the scan comes too early */
    T_EQ_INT(world_due(w, now + 49, &d), 0);
    T_EQ_INT(world_due(w, now + 50, &d), 1);
    ob->acked_off = 99;
    T_EQ_INT(world_build_obs(w, o, now + 50, &sk), 0);
    T_ASSERT(due_matches(w, now + 60));
    ob->acked_off = 100;
    T_EQ_INT(world_build_obs(w, o, now + 100, &sk), 1);
    T_EQ_INT(world_due(w, now + 200, &d), 0); /* nothing to look for any more */
    T_EQ_INT((int)ob->nfresh, 0);

    /* A second one; the first has news that is not due yet. */
    b = add_pilot(w, 3, "B", WE_FSD);
    state_at(&m, 2, now + 110, north_of(la, 25.1), lo, 0, 0);
    world_update(w, b, &m);
    state_at(&m, 2, now + 110, north_of(la, 25.0), lo, 0, 0);
    world_update(w, a, &m);
    c.off = 200;
    pass(w, now + 110, &c);
    world_forward(w, now + 110);
    (void)world_build_obs(w, o, now + 110, &sk); /* a new one makes its tier due once */
    ob->acked_off = 200;
    T_EQ_INT(world_build_obs(w, o, now + 170, &sk), 1);
    T_ASSERT(due_matches(w, now + 170));

    /* Gone, and its entry reused, before the receiver knew it. */
    world_remove(w, b, V2_UNBIND_LOGOFF);
    c.off = 300;
    pass(w, now + 1200, &c);
    b = add_pilot(w, 4, "C", WE_FSD);
    state_at(&m, 1, now + 1200, north_of(la, 25.1), lo, 0, 0);
    world_update(w, b, &m);
    c.off = 400;
    pass(w, now + 1201, &c);
    world_remove(w, b, V2_UNBIND_LOGOFF);
    c.off = 500;
    pass(w, now + 1202, &c);
    ob->acked_off = 500;
    (void)world_build_obs(w, o, now + 1300, &sk);
    T_EQ_INT((int)ob->nfresh, 0);
    free(r);
    world_free(w);
}

/* ---- parallel pass ------------------------------------------------------------------------------------ */

static void fill_random(world *w, unsigned n, uint64_t seed)
{
    unsigned i;
    for (i = 0; i < n; i++) {
        v2_motion m;
        uint32_t s;
        double la, lo;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        la = 50.0 + (double)(seed >> 40) / 16777216.0 * 3.0;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        lo = 0.0 + (double)(seed >> 40) / 16777216.0 * 4.0;
        s = add_pilot(w, 1 + i, "P", i % 4 ? WE_V2 : WE_FSD);
        state_at(&m, 1, 0, lat_of(la), lon_of(lo), (int32_t)(seed % 1000000u),
                 fill_moving ? (int32_t)(seed % 50000u) - 25000 : 0);
        world_update(w, s, &m);
    }
}

static void test_parallel_pass(void)
{
    world *a = world_new(NULL), *b = world_new(NULL);
    fjpool *pool = fj_start(3);
    changes ca, cb;
    uint32_t s, diff = 0, pairs = 0;
    world_stats sa, sb;
    T_CASE("world: a pass on four threads equals the serial pass");
    fj_fill(pool);
    memset(&ca, 0, sizeof ca);
    memset(&cb, 0, sizeof cb);
    fill_random(a, 1500, 99);
    fill_random(b, 1500, 99);
    world_pass(a, NULL, 1000);
    world_pass(b, pool, 1000);
    world_forward(a, 1000);
    world_forward(b, 1000);
    world_each_change(a, on_change, &ca);
    world_each_change(b, on_change, &cb);
    T_EQ_INT(ca.binds, cb.binds);
    for (s = 0; s < world_cap(a); s++) {
        world_ent *ea = world_get(a, s), *eb = world_get(b, s);
        uint32_t i;
        if (ea->demand_tier != eb->demand_tier || ea->demand.tier != eb->demand.tier)
            diff++;
        if (ea->obs == NULL)
            continue;
        if (ea->obs->visible != eb->obs->visible)
            diff++;
        for (i = 0; i < ea->obs->nsorted; i++) {
            world_vis *va = &ea->obs->v[ea->obs->sorted[i]], *vb = world_obs_find_slot(eb->obs, va->slot);
            pairs++;
            if (vb == NULL || vb->tier != va->tier)
                diff++;
        }
    }
    T_EQ_INT(diff, 0);
    T_ASSERT(pairs > 10000);
    world_get_stats(a, &sa);
    world_get_stats(b, &sb);
    T_EQ_INT(sa.pairs, sb.pairs);
    fj_stop(pool);
    world_free(a);
    world_free(b);
}

/* ---- the pass in steps -------------------------------------------------------------------------- */

/* Steps every 33 ms from now until a round is done; returns the time. */
static uint32_t steps_round(world *w, fjpool *pool, uint32_t now, changes *c)
{
    int guard = 0;
    do {
        world_forward(w, now);
        world_pass_step(w, pool, now, 1000);
        c->now = now;
        world_each_change(w, on_change, c);
        world_each_demand_change(w, on_demand, NULL);
        now += 33;
    } while (!world_round_done(w) && ++guard < 1000);
    return now;
}

static uint32_t tables_differ(world *a, world *b, uint32_t *pairs)
{
    uint32_t s, diff = 0;
    *pairs = 0;
    for (s = 0; s < world_cap(a); s++) {
        world_ent *ea = world_get(a, s), *eb = world_get(b, s);
        uint32_t i;
        if (ea == NULL || eb == NULL) {
            diff += ea != eb;
            continue;
        }
        if (ea->demand_tier != eb->demand_tier || ea->demand.tier != eb->demand.tier)
            diff++;
        if (ea->obs == NULL)
            continue;
        if (ea->obs->visible != eb->obs->visible)
            diff++;
        for (i = 0; i < ea->obs->nsorted; i++) {
            world_vis *va = &ea->obs->v[ea->obs->sorted[i]], *vb = world_obs_find_slot(eb->obs, va->slot);
            (*pairs)++;
            if (vb == NULL || vb->tier != va->tier)
                diff++;
        }
    }
    return diff;
}

/* A round of steps finds what one whole pass finds, a share per step. */
static void test_steps_equal_pass(void)
{
    world *a = world_new(NULL), *b = world_new(NULL);
    fjpool *pool = fj_start(3);
    changes ca, cb;
    uint32_t pairs = 0, now, nsteps = 1;
    world_stats sa, sb;
    T_CASE("world: a pass in steps equals a whole pass, an eighth of the work per step at most");
    fj_fill(pool);
    memset(&ca, 0, sizeof ca);
    memset(&cb, 0, sizeof cb);
    fill_moving = 0;
    fill_random(a, 1500, 99);
    fill_random(b, 1500, 99);
    fill_moving = 1;
    world_pass(a, pool, 1000);
    world_each_change(a, on_change, &ca);
    world_each_demand_change(a, on_demand, NULL);
    /* The newcomers' first states put them all out of turn into the first
     * step (which also starts a round); then the round in steps. */
    world_pass_step(b, pool, 1000, 1000);
    world_each_change(b, on_change, &cb);
    world_each_demand_change(b, on_demand, NULL);
    T_EQ_INT(tables_differ(a, b, &pairs), 0);
    for (now = 1033; nsteps < 200; now += 33) {
        if (nsteps % 6 == 3) /* threads come and go between the steps */
            fj_rest(pool);
        else if (nsteps % 6 == 0)
            fj_fill(pool);
        world_pass_step(b, pool, now, 1000);
        world_each_change(b, on_change, &cb);
        world_each_demand_change(b, on_demand, NULL);
        nsteps++;
        T_ASSERT(world_step_tables(b) <= 1500u * 3u / 4u / 8u + 1u); /* an eighth of the observers at most */
        if (world_round_done(b))
            break;
    }
    T_ASSERT(world_round_done(b));
    T_ASSERT(nsteps >= 20 && nsteps <= 32); /* about 0.9 s of 33 ms ticks */
    T_EQ_INT(tables_differ(a, b, &pairs), 0);
    T_ASSERT(pairs > 10000);
    world_get_stats(a, &sa);
    world_get_stats(b, &sb);
    T_EQ_INT(sa.pairs, sb.pairs);
    T_ASSERT(sb.rounds == 1 && sb.prio == 1500);
    T_EQ_INT(ca.binds, cb.binds);
    fj_stop(pool);
    world_free(a);
    world_free(b);
}

/* A crowd (300 observers at one spot, each seeing all the others) after
 * 2,000 observers alone: the steps share the round by cost, so the crowd's
 * tables are spread over it instead of filling the last steps (by count,
 * one step would take some 85 crowd tables, a quarter of the pairs). */
static void test_steps_crowd(void)
{
    world *w = world_new(NULL);
    fjpool *pool = fj_start(3);
    uint32_t i, now;
    v2_motion m;
    world_stats st;
    changes c;
    T_CASE("world: in steps, a crowd's tables are spread over the round by cost");
    fj_fill(pool);
    memset(&c, 0, sizeof c);
    for (i = 0; i < 2000; i++) { /* alone: 60 nm apart */
        uint32_t s = add_pilot(w, 100 + i, "X", WE_V2);
        state_at(&m, 1, 0, lat_of(-40.0 + (double)(i % 40)), lon_of(-30.0 + (double)(i / 40) * 1.5), 0, 0);
        world_update(w, s, &m);
    }
    for (i = 0; i < 300; i++) { /* the crowd: within 1.5 nm */
        uint32_t s = add_pilot(w, 5000 + i, "C", WE_V2);
        state_at(&m, 1, 0, north_of(lat_of(51.0), (double)(i % 20) * 0.05), lon_of(0.01 * (double)(i / 20) / 15.0), 0, 0);
        world_update(w, s, &m);
    }
    for (now = 1000; now < 3100; now += 33) {
        world_pass_step(w, pool, now, 1000);
        c.now = now;
        world_each_change(w, on_change, &c);
        world_each_demand_change(w, on_demand, NULL);
    }
    world_get_stats(w, &st);
    T_ASSERT(st.rounds >= 2);
    T_ASSERT(st.pairs >= 300u * 299u);
    T_ASSERT(st.step_pairs_max <= st.pairs / 16u);
    fj_stop(pool);
    world_free(w);
}

/* The true tier of a distance (no hysteresis, no lead). */
static int true_tier(uint32_t d)
{
    int t;
    for (t = 0; t < 5; t++)
        if (d < V2_TIER_EDGE_CM[t])
            return t;
    return V2_TIER_NOBODY;
}

/* Two aircraft closing at 1,200 kt, observed at every 33 ms tick while the
 * pass runs in steps behind 2,000 other observers (so each pair is looked at
 * once a second, late in the round, from positions evaluated when the round
 * began): the tier the observer gets the other at, and the Demand of the
 * sender, are never farther than the true distance calls for, and the bind
 * comes when the true distance (with the 10 s closing lead) says so, not up
 * to 0.3 nm later as it would from the round's positions. Ten runs, each
 * starting 0.11 s of closing further out, so the round's phase varies. */
typedef struct {
    int ticks, seen, bad_tier, bad_demand;
    uint32_t first_seen; /* distance at the first tick it was visible */
} closing_res;

static void run_closing(int trial, closing_res *r)
{
    world *w = world_new(NULL);
    fjpool *pool = fj_start(3);
    changes c;
    uint32_t a, b, i, la = lat_of(30.0), lo = lon_of(40.0), now, start_b;
    int32_t v = 30866; /* 600 kt each, in cm/s */
    double start_nm = 70.0 + (double)trial * 0.037;
    v2_motion m;
    fj_fill(pool);
    memset(r, 0, sizeof *r);
    memset(&c, 0, sizeof c);
    for (i = 0; i < 2000; i++) { /* busy elsewhere: 2,000 observers 300 nm away and 60 nm apart */
        uint32_t s = add_pilot(w, 100 + i, "X", WE_V2);
        state_at(&m, 1, 0, lat_of(35.0 + (double)(i % 40)), lon_of(40.0 + (double)(i / 40) * 1.5), 100000, 0);
        world_update(w, s, &m);
    }
    a = add_pilot(w, 1, "AAA", WE_V2);
    b = add_pilot(w, 2, "BBB", WE_V2);
    start_b = north_of(la, start_nm);
    for (now = 0; now < 130000; now += 33) {
        uint32_t d;
        world_vis *vis;
        int tt;
        if (now % 1000 < 33) { /* fresh states once a second, as a sender would on a straight line */
            uint32_t dl = (uint32_t)((double)v * now / 1000.0 * 4294967296.0 / (double)V2_EARTH_CIRC_CM);
            state_at(&m, (uint16_t)(1 + now / 1000), now, la + dl, lo, 300000, v);
            world_update(w, a, &m);
            state_at(&m, (uint16_t)(1 + now / 1000), now, start_b - dl, lo, 300000, -v);
            world_update(w, b, &m);
        }
        world_forward(w, now);
        world_pass_step(w, pool, now, 1000);
        c.now = now;
        world_each_change(w, on_change, &c);
        world_each_demand_change(w, on_demand, NULL);
        {
            double sep = start_nm * NM - 2.0 * v * now / 1000.0;
            if (sep < 0)
                break; /* passed */
            d = (uint32_t)sep;
        }
        tt = true_tier(d);
        vis = world_obs_find_slot(world_get(w, a)->obs, b);
        r->ticks++;
        if (vis != NULL && !(vis->flags & WV_GONE)) {
            if (!r->seen)
                r->first_seen = d;
            r->seen++;
            if (vis->tier > tt)
                r->bad_tier++;
        }
        if (world_get(w, b)->demand_tier > tt)
            r->bad_demand++;
    }
    fj_stop(pool);
    world_free(w);
}

static void test_steps_closing(void)
{
    int trial, bad_tier = 0, bad_demand = 0, late = 0;
    /* Visible once within range + 10 s of closing, looked at within 1.1 s. */
    uint32_t bind_by = 50u * NM + 2u * 30866u * 10u - 2u * 30866u * 11u / 10u, worst = UINT32_MAX;
    T_CASE("world: closing at 1,200 kt with the pass in steps, binds, tiers and Demand never lag the distance");
    for (trial = 0; trial < 10; trial++) {
        closing_res r;
        run_closing(trial, &r);
        T_ASSERT(r.ticks > 3000 && r.seen > 1000);
        bad_tier += r.bad_tier;
        bad_demand += r.bad_demand;
        late += r.first_seen < bind_by;
        if (r.first_seen < worst)
            worst = r.first_seen;
    }
    T_EQ_INT(bad_tier, 0);
    T_EQ_INT(bad_demand, 0);
    T_EQ_INT(late, 0);
    T_ASSERT(worst >= bind_by);
}

/* A newcomer sees its neighbours at the next step, mid-round; a removed
 * entity is unbound everywhere within a round and its slot is reused only
 * after that. */
static void test_steps_join_leave(void)
{
    world *w = world_new(NULL);
    changes c;
    uint32_t i, s[40], n, x, now = 0, la = lat_of(45.0), lo = lon_of(7.0);
    v2_motion m;
    world_ent *e;
    T_CASE("world: in steps, a newcomer is bound at the next step and a leaver unbound within a round");
    memset(&c, 0, sizeof c);
    for (i = 0; i < 40; i++) {
        s[i] = add_pilot(w, 10 + i, "P", WE_V2);
        state_at(&m, 1, 0, north_of(la, (double)i * 0.3), lo, 100000, 0);
        world_update(w, s[i], &m);
    }
    now = steps_round(w, NULL, now, &c);
    now = steps_round(w, NULL, now + 1000, &c); /* settled: everyone sees everyone */
    T_EQ_INT(world_get(w, s[0])->obs->visible, 39);
    /* Mid-round: a newcomer. */
    world_pass_step(w, NULL, now + 1000, 1000); /* a round starts */
    world_pass_step(w, NULL, now + 1100, 1000);
    T_ASSERT(!world_round_done(w));
    x = add_pilot(w, 99, "NEW", WE_V2);
    state_at(&m, 1, now + 1100, north_of(la, 3.0), lo, 100000, 0);
    world_update(w, x, &m);
    c.only = x + 1u;
    c.binds = 0;
    world_pass_step(w, NULL, now + 1133, 1000);
    c.now = now + 1133;
    world_each_change(w, on_change, &c);
    T_EQ_INT(c.binds, 40);
    e = world_get(w, x);
    T_EQ_INT(e->obs->visible, 40);
    T_ASSERT(e->demand_tier == V2_TIER_B || e->demand_tier == V2_TIER_A); /* 0.3 nm from the nearest */
    c.only = 0;
    /* A leaver mid-round: unbound by all 40 within the next round, its slot
     * free only after. */
    c.unbinds = 0;
    world_remove(w, s[5], V2_UNBIND_LOGOFF);
    now = steps_round(w, NULL, now + 1166, &c);   /* the rest of this round */
    now = steps_round(w, NULL, now + 1000, &c);   /* the next round: everyone unbinds */
    T_EQ_INT(c.unbinds, 40);
    T_EQ_INT(c.last_reason, V2_UNBIND_LOGOFF);
    n = add_pilot(w, 98, "REUSE", WE_V2);
    T_ASSERT(n != s[5]); /* not yet: freed when the round after starts */
    now = steps_round(w, NULL, now + 1000, &c);
    T_EQ_INT(add_pilot(w, 97, "REUSE2", WE_V2), s[5]);
    world_free(w);
}

/* With few aircraft most steps have no share to do. They do nothing, but
 * for what is out of turn, which never waits. */
static void test_steps_few(void)
{
    world *w = world_new(NULL);
    changes c;
    world_stats st;
    uint32_t i, now, s[4], la = lat_of(53.42), lo = lon_of(-6.27), jumps = 4, idle = 0;
    int late = 0;
    v2_motion m;
    T_CASE("world: in steps with few aircraft, a jump is seen to at once though nothing is due");
    memset(&c, 0, sizeof c);
    for (i = 0; i < 4; i++) {
        s[i] = add_pilot(w, 1 + i, "F", WE_V2);
        state_at(&m, 1, 0, north_of(la, (double)i), lo, 100000, 0);
        world_update(w, s[i], &m);
    }
    for (now = 1000, i = 0; now < 5000; now += 33, i++) {
        int jump = i > 0 && i % 3 == 0;
        if (jump) { /* 40 nm away or back: it stays in view of the others */
            jumps++;
            state_at(&m, (uint16_t)(i + 1), now, north_of(la, i % 2 ? 40.0 : 0.0), lo, 100000, 0);
            world_update(w, s[0], &m);
        }
        world_pass_step(w, NULL, now, 1000);
        world_get_stats(w, &st);
        late += st.prio != jumps;
        idle += !jump && world_step_tables(w) == 0;
        c.now = now;
        world_each_change(w, on_change, &c);
        world_each_demand_change(w, on_demand, NULL);
        late += world_get(w, s[0])->obs->visible != 3;
    }
    T_EQ_INT(late, 0);
    T_ASSERT(idle > 40);
    T_ASSERT(st.rounds >= 4);
    world_free(w);
}

void suite_world(void)
{
    test_geometry();
    test_grid_query();
    test_tiers_demand();
    test_promotion();
    test_forward_refresh();
    test_atc_scope();
    test_atc_index();
    test_pilot_range_exact();
    test_forwarding();
    test_build_lsr();
    test_due();
    test_fresh();
    test_parallel_pass();
    test_steps_equal_pass();
    test_steps_closing();
    test_steps_crowd();
    test_steps_join_leave();
    test_steps_few();
}
