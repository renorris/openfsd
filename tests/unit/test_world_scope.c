/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a scope sees near its centre and far from it (src/world/): the two
 * rings, what comes from one into the other when the aircraft flies or the
 * scope is moved and zoomed, and what each costs. Aircraft with real sender
 * filters fly, the server's steps run in simulated time, and a receiver
 * decodes what its scope is sent, all with a delay on the way. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "harness.h"
#include "suites.h"
#include "world/internal.h"

#define NM V2_NM_CM
#define PI 3.14159265358979323846
#define LAT0 53.42 /* the centre */
#define LON0 (-6.27)
#define MAX_AC 700u
#define MAX_PK 16u    /* datagrams a tick (src/v2srv/snap.c) */
#define BODY_CAP 1100u

/* ---- aircraft ---------------------------------------------------------------------------------- */

enum { PARKED, TAXIING, CLIMBING, CRUISING };

typedef struct {
    int phase;
    double lat, lon, alt, hdg, v, vs, bank;       /* deg, m, m/s */
    double to_hdg, to_v, to_alt, climb;           /* what it is flown to */
    double next_hdg, next_v, next_alt;            /* s: something else then */
    double gust, yaw;                             /* m/s, deg/s */
    v2_discrete disc;
    v2_filter f;
    uint16_t seq;
    uint32_t slot;
    /* on the way: its last state to the server, the last demand to it */
    v2_motion up, now;
    v2_demand down;
    uint32_t up_at, down_at;
    int has_up, has_down;
    /* what the scope's user has of it */
    v2_motion rx, rx_next;
    uint32_t rx_at;
    int has_rx, has_next;
    uint32_t binds, unbinds, demands, sends, records, record_bytes;
} aircraft;

typedef struct {
    world *w;
    aircraft ac[MAX_AC];
    uint32_t n, obs, now, tick, delay; /* ms: a step, one way */
    uint16_t obs_seq;
    uint64_t seed;
    aircraft *by_slot[MAX_AC + 8u];
    uint32_t handle[4096]; /* its slot */
    double loss;           /* of the datagrams to the scope */
    unsigned packets, most; /* of this tick, and how many it may have */
    size_t room;            /* in each */
    uint32_t bodies, body_bytes, lost;
    struct {
        uint64_t cookie;
        uint32_t at;
        int lost;
    } out[4096];
    uint32_t nout;
} bench;

static double unif(bench *b)
{
    b->seed = b->seed * 6364136223846793005ull + 1442695040888963407ull;
    return (double)(b->seed >> 11) / 9007199254740992.0;
}

static double after(bench *b, double mean) { return (double)b->now / 1000.0 - mean * log(1.0 - unif(b)); }

static double lim(double x, double by) { return x > by ? by : x < -by ? -by : x; }

static double turn_to(double d)
{
    while (d > 180.0)
        d -= 360.0;
    while (d < -180.0)
        d += 360.0;
    return d;
}

static uint32_t lat_of(double d) { return (uint32_t)((d + 90.0) * (4294967296.0 / 360.0)); }

static uint32_t lon_of(double d) { return (uint32_t)(int64_t)floor(d * (4294967296.0 / 360.0)); }

/* A place dist nm from (lat, lon), at a bearing in degrees. */
static void away(double lat, double lon, double dist, double brg, double *la, double *lo)
{
    *la = lat + dist / 60.0 * cos(brg * PI / 180.0);
    *lo = lon + dist / 60.0 * sin(brg * PI / 180.0) / cos((lat + *la) / 2.0 * PI / 180.0);
}

/* As traffic is: gates and taxiways, climbs in steps with turns, cruise with
 * a new heading now and then. */
static void fly(bench *b, aircraft *a)
{
    double dt = (double)b->tick / 1000.0, t = (double)b->now / 1000.0, g, d;
    if (a->phase == PARKED)
        return;
    if (t > a->next_hdg) {
        a->next_hdg = after(b, a->phase == TAXIING ? 30.0 : a->phase == CLIMBING ? 90.0 : 350.0);
        d = a->phase == TAXIING ? 90.0 : 5.0 + unif(b) * (a->phase == CLIMBING ? 85.0 : 35.0);
        a->to_hdg = a->hdg + (unif(b) < 0.5 ? -d : d);
    }
    if (t > a->next_v) {
        a->next_v = after(b, a->phase == TAXIING ? 60.0 : a->phase == CLIMBING ? 120.0 : 600.0);
        a->to_v = a->phase == TAXIING ? (a->to_v > 0.0 ? 0.0 : 8.0) : a->v + (unif(b) - 0.5) * (a->phase == CLIMBING ? 40.0 : 12.0);
        if (a->phase > TAXIING)
            a->to_v = a->to_v < 75.0 ? 75.0 : a->to_v > 260.0 ? 260.0 : a->to_v;
    }
    if (a->phase > TAXIING && t > a->next_alt) {
        a->next_alt = after(b, a->phase == CLIMBING ? 200.0 : 1200.0);
        a->to_alt = a->phase == CLIMBING ? 1000.0 + 10000.0 * unif(b) : a->alt + (unif(b) < 0.5 ? -600.0 : 600.0);
        a->climb = a->phase == CLIMBING ? 6.0 + unif(b) * 9.0 : 5.0;
    }
    a->v += lim(a->to_v - a->v, (a->phase == TAXIING ? 1.0 : 0.5) * dt);
    d = turn_to(a->to_hdg - a->hdg);
    if (a->phase == TAXIING) {
        a->yaw = a->v < 1.0 ? 0.0 : lim(d, 12.0 * dt) / dt;
    } else {
        a->gust += -a->gust / 60.0 * dt + 0.25 * sqrt(dt) * (unif(b) - 0.5);
        a->vs += lim(lim((a->to_alt - a->alt) / 6.0, a->climb) - a->vs, 0.8 * dt);
        a->alt += a->vs * dt;
        a->bank += lim((fabs(d) < 0.05 ? 0.0 : lim(d * 2.5, 25.0)) - a->bank, 4.0 * dt);
        a->yaw = 9.81 * tan(a->bank * PI / 180.0) / a->v * 180.0 / PI;
    }
    a->hdg += a->yaw * dt;
    g = a->v + a->gust;
    away(a->lat, a->lon, g * dt * 100.0 / (double)NM, a->hdg, &a->lat, &a->lon);
}

static void truth(const bench *b, const aircraft *a, v2_motion *m)
{
    double g = a->v + a->gust, h = a->hdg * PI / 180.0;
    memset(m, 0, sizeof *m);
    m->t0 = b->now;
    m->kind = V2_MODEL_FULL;
    m->lat = lat_of(a->lat);
    m->lon = lon_of(a->lon);
    m->alt = (int32_t)(a->alt * 100.0);
    m->hdg = (uint16_t)(int64_t)floor(a->hdg * 65536.0 / 360.0);
    m->bank = (int16_t)(a->bank * 65536.0 / 360.0);
    if (a->phase != PARKED) {
        m->vn = (int32_t)(g * cos(h) * 100.0);
        m->ve = (int32_t)(g * sin(h) * 100.0);
        m->yaw_rate = (int32_t)(a->yaw * 524288.0 / 360.0);
    }
    if (a->phase <= TAXIING)
        m->flags = V2_MF_ON_GROUND;
    else
        m->vu = (int32_t)(a->vs * 100.0);
    m->disc = a->disc;
}

/* n more, within radius nm of a place dist nm from the centre. As seen by the
 * server they are no observers: only the scope says what they owe. */
static void add_aircraft(bench *b, uint32_t n, double dist, double brg, double inner, double radius)
{
    world_info in;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    while (n-- > 0) {
        aircraft *a = &b->ac[b->n++];
        double la, lo, x = unif(b);
        a->phase = x < 0.05 ? PARKED : x < 0.1 ? TAXIING : x < 0.45 ? CLIMBING : CRUISING;
        away(LAT0, LON0, dist, brg, &la, &lo);
        away(la, lo, sqrt(inner * inner + (radius * radius - inner * inner) * unif(b)), unif(b) * 360.0, &a->lat, &a->lon);
        a->hdg = a->to_hdg = unif(b) * 360.0;
        a->alt = a->to_alt = a->phase < CLIMBING ? 50.0 : a->phase == CLIMBING ? 1000.0 + unif(b) * 8000.0 : 10000.0;
        a->v = a->to_v = a->phase == PARKED ? 0.0 : a->phase == TAXIING ? 8.0 : 110.0 + a->alt / 80.0;
        a->next_hdg = after(b, 20.0);
        a->next_v = after(b, 20.0);
        a->next_alt = after(b, 20.0);
        a->disc.lights = V2_LIGHT_NAV;
        v2_filter_init(&a->f, NULL);
        a->slot = world_add(b->w, 100u + b->n, 0, &in, NULL);
        b->by_slot[a->slot] = a;
    }
}

/* ---- the server and the scope's user --------------------------------------------------------------- */

static void centre_at(bench *b, double lat, double lon)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.seq = ++b->obs_seq;
    m.t0 = b->now;
    m.kind = V2_MODEL_STATIC;
    m.lat = lat_of(lat);
    m.lon = lon_of(lon);
    m.flags = V2_MF_ON_GROUND;
    world_update(b->w, b->obs, &m);
}

static void zoom(bench *b, uint8_t facility, uint32_t range_nm)
{
    world_scope sc;
    world_scope_default(&sc, facility, range_nm * NM);
    world_set_scope(b->w, b->obs, &sc);
}

static bench *bench_new(uint64_t seed, uint8_t facility, uint32_t range_nm, uint32_t tick, uint32_t delay)
{
    bench *b = calloc(1, sizeof *b);
    world_info in;
    if (b == NULL)
        abort();
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    b->w = world_new(NULL);
    b->seed = seed;
    b->tick = tick;
    b->delay = delay;
    b->most = MAX_PK;
    b->room = BODY_CAP;
    b->now = 0xffff0000u; /* the time wraps on the way */
    b->obs = world_add(b->w, 1, WE_V2, &in, NULL);
    zoom(b, facility, range_nm);
    centre_at(b, LAT0, LON0);
    return b;
}

static void bench_free(bench *b)
{
    world_free(b->w);
    free(b);
}

static world_obs *table(bench *b) { return world_get(b->w, b->obs)->obs; }

static size_t sink_begin(void *ud)
{
    const bench *b = ud;
    return b->packets < b->most ? b->room : 0;
}

static int sink_commit(void *ud, const uint8_t *body, size_t len, uint64_t *cookie)
{
    bench *b = ud;
    v2_state_reader r;
    v2_state_rec rec;
    size_t at = V2_STATE_HEADER;
    int k, lost = unif(b) < b->loss;
    b->packets++;
    b->bodies++;
    b->body_bytes += (uint32_t)len;
    b->lost += (uint32_t)lost;
    *cookie = table(b)->next_cookie++;
    if (b->nout < 4096u) {
        b->out[b->nout].cookie = *cookie;
        b->out[b->nout].at = b->now + 2u * b->delay;
        b->out[b->nout++].lost = lost;
    }
    T_EQ_INT(v2_state_open(&r, body, len), 0);
    while ((k = v2_state_next(&r, &rec)) == 1) {
        aircraft *a = b->by_slot[b->handle[rec.handle % 4096u]];
        const v2_motion *base = NULL;
        v2_motion m;
        if (rec.delta) /* what the user has acknowledged, the server has too */
            base = world_find_state(b->w, a->slot, rec.base_seq);
        T_EQ_INT(v2_state_resolve(&rec, base, &a->disc, &m), 0);
        if (!lost) {
            a->rx_next = m;
            a->has_next = 1;
            a->rx_at = b->now + b->delay;
        }
        a->records++;
        a->record_bytes += (uint32_t)(r.pos - at);
        at = r.pos;
    }
    T_EQ_INT(k, 0);
    return 0;
}

static void quiet_change(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *v)
{
    (void)obs_slot;
    if (v->flags & WV_GONE)
        world_obs_unbound(o, idx, *(uint32_t *)ud);
    else
        world_obs_bound(o, idx, 0);
}

static void on_change(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *v)
{
    bench *b = ud;
    aircraft *a = b->by_slot[v->slot];
    if (obs_slot != b->obs) { /* some other scope's */
        quiet_change(&b->now, obs_slot, o, idx, v);
        return;
    }
    if (v->flags & WV_GONE) {
        a->unbinds++;
        world_obs_unbound(o, idx, b->now);
    } else {
        a->binds += (v->flags & WV_NEW) != 0;
        b->handle[v->handle % 4096u] = v->slot;
        world_obs_bound(o, idx, 0);
    }
}

static void on_demand(void *ud, uint32_t slot, world_ent *e)
{
    bench *b = ud;
    aircraft *a = b->by_slot[slot];
    if (a == NULL)
        return;
    a->demands++;
    a->down = e->next;
    a->down_at = b->now + b->delay;
    a->has_down = 1;
}

static void step(bench *b)
{
    world_sink sk;
    uint32_t i, k;
    b->now += b->tick;
    b->packets = 0;
    for (i = 0; i < b->n; i++) {
        aircraft *a = &b->ac[i];
        v2_motion out;
        if (a->has_next && v2_time_diff(b->now, a->rx_at) >= 0) {
            a->rx = a->rx_next;
            a->has_rx = 1;
            a->has_next = 0;
        }
        if (a->has_up && v2_time_diff(b->now, a->up_at) >= 0) {
            world_update(b->w, a->slot, &a->up);
            a->has_up = 0;
        }
        if (a->has_down && v2_time_diff(b->now, a->down_at) >= 0) {
            v2_filter_set_demand(&a->f, &a->down);
            a->has_down = 0;
        }
        fly(b, a);
        truth(b, a, &a->now);
        if (!a->has_up && v2_filter_step(&a->f, &a->now, &out) != 0) {
            out.seq = ++a->seq;
            v2_filter_commit(&a->f, &out);
            a->up = out;
            a->up_at = b->now + b->delay;
            a->has_up = 1;
            a->sends++;
        }
    }
    for (i = k = 0; i < b->nout; i++) {
        if (v2_time_diff(b->now, b->out[i].at) < 0)
            b->out[k++] = b->out[i];
        else if (b->out[i].lost)
            world_obs_lost(table(b), b->out[i].cookie);
        else
            world_obs_acked(table(b), b->out[i].cookie);
    }
    b->nout = k;
    world_forward(b->w, b->now);
    world_pass_step(b->w, NULL, b->now, 1000);
    world_each_change(b->w, on_change, b);
    world_each_demand_change(b->w, on_demand, b);
    sk.begin = sink_begin;
    sk.commit = sink_commit;
    sk.ud = b;
    if (world_obs_due(b->w, b->obs, b->now))
        world_build_obs(b->w, b->obs, b->now, &sk);
}

static void run(bench *b, uint32_t ms)
{
    uint32_t end = b->now + ms;
    while (v2_time_diff(end, b->now) > 0)
        step(b);
}

static void count_anew(bench *b)
{
    uint32_t i;
    b->bodies = b->body_bytes = b->lost = 0;
    for (i = 0; i < b->n; i++) {
        aircraft *a = &b->ac[i];
        a->binds = a->unbinds = a->demands = a->sends = a->records = a->record_bytes = 0;
    }
}

/* How far off a is shown, in m, and its altitude, in ft. */
static double error(const bench *b, const aircraft *a, double *ft)
{
    v2_pose shown, real;
    v2_model(&a->rx, b->now, &shown);
    v2_pose_of(&a->now, &real);
    if (ft != NULL)
        *ft = fabs((double)shown.alt - (double)real.alt) / 30.48;
    return v2_dist_cm(&shown, &real, a->phase <= TAXIING) / 100.0;
}

static int tier_of(bench *b, uint32_t i)
{
    const world_vis *v = world_obs_find_slot(table(b), b->ac[i].slot);
    return v == NULL ? -1 : v->tier;
}

/* ---- the rings ---------------------------------------------------------------------------------------- */

/* One aircraft that is put somewhere, without a filter. */
static void put(world *w, uint32_t slot, uint16_t seq, uint32_t now, double dist, double brg, int32_t vn)
{
    v2_motion m;
    double la, lo;
    away(LAT0, LON0, dist, brg, &la, &lo);
    memset(&m, 0, sizeof m);
    m.seq = seq;
    m.t0 = now;
    m.kind = vn ? V2_MODEL_LINEAR : V2_MODEL_STATIC;
    m.lat = lat_of(la);
    m.lon = lon_of(lo);
    m.alt = 1000000;
    m.vn = vn;
    world_update(w, slot, &m);
}

static void whole_pass(world *w, uint32_t now)
{
    world_pass(w, NULL, now);
    world_each_change(w, quiet_change, &now);
}

static void test_rings(void)
{
    static const uint32_t near_nm[7] = {100, 400, 50, 50, 50, 150, 400}, refresh[7] = {12, 12, 1, 1, 1, 5, 12};
    unsigned f;
    T_CASE("world scope: near its centre the facility's precision, beyond it the outer ring's, with hysteresis");
    for (f = 0; f < 7; f++) {
        world *w = world_new(NULL);
        world_info in;
        world_scope sc;
        uint32_t atc, p, now = 1000;
        double edge = (double)near_nm[f];
        const world_ent *e;
        const world_obs *o;
        const world_vis *v;
        memset(&in, 0, sizeof in);
        in.kind = V2_ROLE_ATC;
        atc = world_add(w, 1, WE_V2, &in, NULL);
        in.kind = V2_ROLE_PILOT;
        p = world_add(w, 2, 0, &in, NULL);
        world_scope_default(&sc, (uint8_t)f, 1500u * NM);
        T_EQ_INT(sc.near_cm, near_nm[f] * NM);
        world_set_scope(w, atc, &sc);
        put(w, atc, 1, now, 0, 0, 0);
        put(w, p, 1, now, edge * 1.03, 90, 0);
        whole_pass(w, now);
        e = world_get(w, p);
        o = world_get(w, atc)->obs;
        v = world_obs_find_slot(world_get(w, atc)->obs, p);
        /* New just beyond the edge: in the outer ring. What it owes is of the
         * near one, as somebody else might still have it there. */
        T_ASSERT(v != NULL && v->tier == WORLD_TIER_FAR);
        T_EQ_INT(e->view_want, (1u << WORLD_TIER_FAR) | (1u << V2_TIER_ATC));
        /* Inside: the near ring, and nothing kept for the other. */
        put(w, p, 2, now += 1000, edge * 0.97, 90, 0);
        whole_pass(w, now);
        T_ASSERT(v->tier == V2_TIER_ATC && (v->flags & WV_PROMOTED));
        T_EQ_INT(e->view_want, 1u << V2_TIER_ATC);
        T_EQ_INT(e->next.refresh_ms, refresh[f] * 1000u);
        T_EQ_INT(e->next.pos_cm, f >= 2 && f <= 4 ? 1000 : f == 5 ? 5000 : 10000);
        T_EQ_INT(o->nb[V2_TIER_ATC], 1);
        /* It leaves that only 10% beyond the edge. */
        put(w, p, 3, now += 1000, edge * 1.06, 90, 0);
        whole_pass(w, now);
        T_EQ_INT(v->tier, V2_TIER_ATC);
        put(w, p, 4, now += 1000, edge * 1.13, 90, 0);
        whole_pass(w, now);
        T_EQ_INT(v->tier, WORLD_TIER_FAR);
        T_EQ_INT(o->nb[WORLD_TIER_FAR], 1);
        /* A moment later its sender owes the outer ring's precision, at the
         * scope's own ceiling. */
        T_EQ_INT(e->next.refresh_ms, refresh[f] * 1000u);
        whole_pass(w, now += WORLD_HOLD_MS);
        T_EQ_INT(e->next.refresh_ms, WORLD_FAR_SWEEP_MS);
        T_EQ_INT(e->next.pos_cm, WORLD_FAR_RES_CM / 2u);
        T_EQ_INT(e->next.ceiling_mhz, sc.ceiling_mhz);
        T_EQ_INT(e->view_want, 1u << WORLD_TIER_FAR);
        T_ASSERT((e->flags & WE_ATC_SEEN) && world_demand_far(&e->atc));
        /* A second centre has a near ring of its own. */
        world_set_vis(w, atc, 0, w->latest[p].lat, w->latest[p].lon);
        whole_pass(w, now += 1000);
        T_EQ_INT(v->tier, V2_TIER_ATC);
        T_EQ_INT(e->next.refresh_ms, refresh[f] * 1000u);
        /* One that is set before those with a smaller index is all there is. */
        world_set_vis(w, atc, 2, w->latest[p].lat, w->latest[p].lon);
        T_ASSERT(world_get(w, atc)->nvis == 3 && world_get(w, atc)->vis_lat[1] == w->latest[p].lat);
        /* A scope no wider than its near ring has no other. */
        world_scope_default(&sc, (uint8_t)f, near_nm[f] * NM);
        world_set_scope(w, atc, &sc);
        put(w, p, 5, now += 1000, edge * 0.97, 270, 0);
        whole_pass(w, now);
        T_EQ_INT(o->nb[WORLD_TIER_FAR], 0);
        T_EQ_INT(e->view_want & (1u << WORLD_TIER_FAR), 0);
        world_free(w);
    }
}

/* What a scope has in its table is kept up to date as long as it is there,
 * so also between the end of its range and the 10% beyond it. */
static void test_edge_of_range(void)
{
    world *w = world_new(NULL);
    world_info in;
    world_scope sc;
    uint32_t atc, p, now = 1000, range;
    T_CASE("world scope: an aircraft that leaves the range is kept up to date until it is gone");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    atc = world_add(w, 1, WE_V2, &in, NULL);
    in.kind = V2_ROLE_PILOT;
    p = world_add(w, 2, 0, &in, NULL);
    put(w, atc, 1, now, 0, 0, 0);
    for (range = 100; range <= 1000; range += 900) { /* in the near ring, in the outer one */
        const world_vis *v;
        const v2_motion *m;
        world_scope_default(&sc, 5, range * NM);
        world_set_scope(w, atc, &sc);
        put(w, p, (uint16_t)(range + 1u), now += 1000, range * 0.98, 0, 0);
        whole_pass(w, now);
        put(w, p, (uint16_t)(range + 2u), now += 1000, range * 1.05, 0, 0);
        world_forward(w, now);
        whole_pass(w, now);
        v = world_obs_find_slot(world_get(w, atc)->obs, p);
        T_ASSERT(v != NULL);
        put(w, p, (uint16_t)(range + 3u), now += 2u * WORLD_HOLD_MS, range * 1.06, 0, 0);
        whole_pass(w, now);
        world_forward(w, now);
        m = v != NULL ? world_tier_state(w, p, v->tier) : NULL;
        T_ASSERT(m != NULL && m->seq == range + 3u);
        T_ASSERT((world_get(w, p)->flags & WE_ATC_SEEN) && (world_get(w, p)->view_want & (1u << v->tier)));
        T_EQ_INT(world_get(w, p)->next.refresh_ms, range == 100 ? 5000u : WORLD_FAR_SWEEP_MS);
        put(w, p, (uint16_t)(range + 4u), now += WORLD_HOLD_MS, range * 1.12, 0, 0);
        whole_pass(w, now);
        T_ASSERT(world_obs_find_slot(world_get(w, atc)->obs, p) == NULL);
        whole_pass(w, now += WORLD_HOLD_MS);
        T_EQ_INT(world_get(w, p)->view_want, 0);
    }
    world_free(w);
}

/* Several scopes that see the same aircraft: near for one of them is near. */
static void test_several_scopes(void)
{
    world *w = world_new(NULL);
    world_info in;
    world_scope sc;
    uint32_t twr, ctr, p, now = 1000;
    const world_ent *e;
    v2_demand d;
    T_CASE("world scope: near one scope and far from another, each gets its own, and other edges' scopes count");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    twr = world_add(w, 1, WE_V2, &in, NULL);
    ctr = world_add(w, 2, WE_V2, &in, NULL);
    in.kind = V2_ROLE_PILOT;
    p = world_add(w, 3, 0, &in, NULL);
    world_scope_default(&sc, 4, 1500u * NM);
    world_set_scope(w, twr, &sc);
    world_scope_default(&sc, 6, 1500u * NM);
    world_set_scope(w, ctr, &sc);
    put(w, twr, 1, now, 0, 0, 0);
    put(w, ctr, 1, now, 300, 0, 0);
    put(w, p, 1, now, 300, 90, 0);
    whole_pass(w, now);
    e = world_get(w, p);
    /* 300 nm from the tower and 424 from the centre: the hysteresis' width
     * keeps the centre's near demand. The tower's ceiling, so that a new
     * transponder code gets to it as fast as ever; not the outer ring's
     * budget, which is tighter than the centre's. */
    T_EQ_INT(world_obs_find_slot(world_get(w, twr)->obs, p)->tier, WORLD_TIER_FAR);
    T_EQ_INT(world_obs_find_slot(world_get(w, ctr)->obs, p)->tier, WORLD_TIER_FAR);
    put(w, p, 2, now += 1000, 200, 90, 0);
    whole_pass(w, now);
    T_EQ_INT(world_obs_find_slot(world_get(w, ctr)->obs, p)->tier, V2_TIER_ATC);
    T_EQ_INT(e->next.ceiling_mhz, 1000);
    T_EQ_INT(e->next.pos_cm, 10000);
    T_EQ_INT(e->next.refresh_ms, 12000);
    T_EQ_INT(e->view_want, (1u << V2_TIER_ATC) | (1u << WORLD_TIER_FAR));
    /* A scope on another edge, far away: both views, the demand stays. */
    put(w, p, 3, now += 1000, 1000, 180, 0); /* 1,000 nm from the one, 1,300 from the other */
    whole_pass(w, now);
    whole_pass(w, now += WORLD_HOLD_MS);
    T_EQ_INT(e->view_want, 1u << WORLD_TIER_FAR);
    v2_demand_atc(200, WORLD_FAR_RES_CM, WORLD_FAR_SWEEP_MS, &d);
    T_ASSERT(world_demand_far(&d));
    world_set_ext_demand(w, p, V2_TIER_NOBODY, &d, 1);
    whole_pass(w, now += 1000);
    T_EQ_INT(e->view_want, 1u << WORLD_TIER_FAR);
    T_EQ_INT(e->next.refresh_ms, WORLD_FAR_SWEEP_MS);
    /* One that has it near, and an edge of a version without rings says that
     * of all it sees. */
    v2_demand_atc(1000, 10000, 5000, &d);
    T_ASSERT(!world_demand_far(&d));
    world_set_ext_demand(w, p, V2_TIER_NOBODY, &d, 0);
    whole_pass(w, now += 1000);
    T_EQ_INT(e->view_want, (1u << V2_TIER_ATC) | (1u << WORLD_TIER_FAR));
    T_EQ_INT(e->next.refresh_ms, 5000);
    /* Nobody here, one far away over there: its view is kept for that edge. */
    world_remove(w, twr, V2_UNBIND_LOGOFF);
    world_remove(w, ctr, V2_UNBIND_LOGOFF);
    v2_demand_atc(200, WORLD_FAR_RES_CM, WORLD_FAR_SWEEP_MS, &d);
    world_set_ext_demand(w, p, V2_TIER_NOBODY, &d, 1);
    whole_pass(w, now += 1000);
    whole_pass(w, now += WORLD_HOLD_MS);
    T_EQ_INT(e->view_want, 1u << WORLD_TIER_FAR);
    T_EQ_INT(e->next.pos_cm, WORLD_FAR_RES_CM / 2u);
    world_free(w);
}

/* What another scope has near it may be off by that ring's budget, and its
 * view older than what the far one had: who has it come near gets what is
 * known now. */
static void test_shared_view(void)
{
    bench *b = bench_new(65, 4, 1500, 33, 30);
    world_info in;
    world_scope sc;
    uint32_t other, pilot, i, older = 0, behind = 0;
    double la, lo;
    T_CASE("world scope: what comes near gets the latest state though another scope's view is older");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    other = world_add(b->w, 2, 0, &in, NULL);
    b->by_slot[other] = &b->ac[MAX_AC - 1u]; /* the scope sees it too */
    b->ac[MAX_AC - 1u].slot = other;
    world_scope_default(&sc, 6, 300u * NM);
    world_set_scope(b->w, other, &sc);
    put(b->w, other, 1, b->now, 300, 90, 0);
    away(LAT0, LON0, 300, 90, &la, &lo);
    /* A pilot among them, for whom they send more than for either scope. */
    in.kind = V2_ROLE_PILOT;
    pilot = world_add(b->w, 3, WE_FSD, &in, NULL);
    b->by_slot[pilot] = &b->ac[MAX_AC - 2u];
    b->ac[MAX_AC - 2u].slot = pilot;
    put(b->w, pilot, 1, b->now, 300, 90, 0);
    add_aircraft(b, 200, 300, 90, 0, 20);
    run(b, 60000);
    for (i = 0; i < b->n; i++)
        older += world_tier_state(b->w, b->ac[i].slot, V2_TIER_ATC)->seq != world_latest(b->w, b->ac[i].slot)->seq;
    T_ASSERT(older > 10);
    centre_at(b, la, lo);
    step(b);
    for (i = 0; i < b->n; i++) {
        const aircraft *a = &b->ac[i];
        behind += tier_of(b, i) != V2_TIER_ATC ||
                  (a->has_next ? a->rx_next.seq : a->rx.seq) != world_latest(b->w, a->slot)->seq;
    }
    T_EQ_INT(behind, 0);
    bench_free(b);
}

/* A view that nobody read for a while is not what the next one gets. */
static void test_view_again(void)
{
    world *w = world_new(NULL);
    world_info in;
    world_scope sc;
    uint32_t atc, p, now = 1000, range;
    T_CASE("world scope: a view that is read again starts from the latest state");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    atc = world_add(w, 1, WE_V2, &in, NULL);
    in.kind = V2_ROLE_PILOT;
    p = world_add(w, 2, 0, &in, NULL);
    for (range = 100; range <= 1000; range += 900) { /* the near view, the far one */
        const unsigned t = range == 100 ? (unsigned)V2_TIER_ATC : (unsigned)WORLD_TIER_FAR;
        const v2_motion *m;
        world_scope_default(&sc, 5, range * NM);
        world_set_scope(w, atc, &sc);
        put(w, atc, (uint16_t)range, now += 1000, 0, 0, 0);
        put(w, p, (uint16_t)(range + 1u), now, range * 0.5, 0, 0);
        whole_pass(w, now);
        world_forward(w, now);
        m = world_tier_state(w, p, t);
        T_ASSERT(m != NULL && m->seq == range + 1u);
        put(w, atc, (uint16_t)(range + 1u), now += 1000, 2500, 180, 0); /* away */
        whole_pass(w, now);
        whole_pass(w, now += WORLD_HOLD_MS);
        T_EQ_INT(world_get(w, p)->view_want, 0);
        put(w, p, (uint16_t)(range + 2u), now += 1000, range * 0.52, 0, 0);
        world_forward(w, now);
        put(w, atc, (uint16_t)(range + 2u), now += 1000, 0, 0, 0); /* and back */
        whole_pass(w, now);
        m = world_tier_state(w, p, t);
        T_ASSERT(m != NULL && m->seq == range + 2u);
        T_ASSERT(world_find_state(w, p, (uint16_t)(range + 1u)) != NULL); /* who has the old one gets a delta */
    }
    world_free(w);
}

/* A scope that is moved to where nobody saw anybody: their senders hear of
 * it in the same step, also when that is where the round's index does not
 * have the scope. */
static void test_to_new_places(void)
{
    bench *b = bench_new(66, 0, 60, 33, 30);
    double la, lo;
    uint32_t i, told = 0, bound = 0;
    T_CASE("world scope: whom a moved scope sees for the first time is told at once");
    away(LAT0, LON0, 900, 60, &la, &lo);
    add_aircraft(b, 200, 900, 60, 0, 20);
    run(b, 20000);
    count_anew(b);
    centre_at(b, la, lo);
    step(b);
    for (i = 0; i < b->n; i++) {
        told += b->ac[i].demands == 1 && b->ac[i].down.refresh_ms == 12000u;
        bound += b->ac[i].binds;
    }
    T_EQ_INT(bound, b->n);
    T_EQ_INT(told, b->n);
    bench_free(b);
}

/* ---- the scope moves ------------------------------------------------------------------------------------- */

/* A busy place 300 nm away, seen from far for a while; then the map's user
 * turns the wheel over it. */
static void test_into_a_cluster(void)
{
    static const uint8_t facility[] = {0, 4, 5, 0, 4, 0, 4};
    unsigned k;
    T_CASE("world scope: a cluster that comes near because the scope is moved is current at once, and soon precise");
    for (k = 0; k < 7; k++) {
        bench *b = bench_new(70 + k, facility[k], 1500, 33, 30);
        world_scope sc;
        const double budget = facility[k] == 4 ? 10.0 : facility[k] == 5 ? 50.0 : 100.0; /* m, of the near ring */
        double la, lo, worst_far = 0, worst_wait = 0, worst_near = 0;
        uint32_t i, t, old = 0, told = 0, late = 0, answered = 0, last = 0, moved;
        uint16_t seq[200];
        world_scope_default(&sc, facility[k], 0);
        away(LAT0, LON0, 300, 40, &la, &lo);
        add_aircraft(b, 200, 300, 40, 0, 20);
        run(b, 100000);
        for (i = 0; i < b->n; i++) {
            double e = error(b, &b->ac[i], NULL);
            T_EQ_INT(tier_of(b, i), WORLD_TIER_FAR);
            worst_far = e > worst_far ? e : worst_far;
            old += b->now - world_latest(b->w, b->ac[i].slot)->t0 > sc.sweep_ms;
        }
        T_ASSERT(old > 60); /* else there is nothing to show */
        count_anew(b);
        /* The radius first, the centre some time later: with a small radius
         * the cluster is out of range till then, and the server may have
         * begun a new round in which the scope does not reach it. */
        if (k < 5) {
            zoom(b, facility[k], 400);
            run(b, 200);
            zoom(b, facility[k], 60);
            run(b, k < 3 ? 100 : 1500);
            centre_at(b, la, lo);
        } else { /* a visibility centre, and the wide range stays for now: the rings go by the distance alone */
            world_set_vis(b->w, b->obs, 0, lat_of(la), lon_of(lo));
        }
        for (i = 0; i < b->n; i++)
            b->ac[i].demands = b->ac[i].records = 0;
        moved = b->now;
        step(b);
        T_ASSERT(b->packets > 0 && b->packets < MAX_PK);
        for (i = 0; i < b->n; i++) {
            const aircraft *a = &b->ac[i];
            const v2_motion *m = a->has_next ? &a->rx_next : &a->rx;
            T_EQ_INT(tier_of(b, i), V2_TIER_ATC);
            late += m->seq != world_latest(b->w, a->slot)->seq; /* all the server knows, in this build */
            told += a->demands == 1;
            seq[i] = m->seq;
        }
        T_EQ_INT(late, 0);
        T_EQ_INT(told, b->n);
        /* The answers to that demand. */
        for (t = 1; t <= 60; t++) {
            step(b);
            for (i = 0; i < b->n; i++) {
                const aircraft *a = &b->ac[i];
                double e = error(b, a, NULL);
                if (seq[i] != 0 && a->has_rx && a->rx.seq != seq[i] && v2_time_diff(a->rx.t0, moved) > 0) {
                    seq[i] = 0;
                    answered++;
                    if (t <= 8)
                        last = t;
                }
                if (t <= 8)
                    worst_wait = e > worst_wait ? e : worst_wait;
                else
                    worst_near = e > worst_near ? e : worst_near;
            }
        }
        /* Two ways of 30 ms, a step for each side: within 8 ticks (264 ms) of
         * the move all who were off by more than the near ring allows are
         * right again. Till then nobody is further off than the outer ring
         * was allowed to be. */
        T_ASSERT(last > 0 && last <= 8);
        T_ASSERT(worst_far < 75.0 && worst_wait < 75.0);
        T_ASSERT(worst_near < budget * 1.2); /* the way of a state is on top */
        if (facility[k] == 4)
            T_ASSERT(answered > 150);
        /* Nobody was taken off the scope on the way. */
        for (i = 0; i < b->n; i++)
            T_EQ_INT(b->ac[i].unbinds + b->ac[i].binds, 0);
        bench_free(b);
    }
}

/* The same with little room in each tick: the rest goes with the next ones,
 * not a period later. */
static void test_no_room(void)
{
    bench *b = bench_new(80, 6, 1500, 33, 30);
    double la, lo;
    uint32_t i, t, full = 0, behind;
    T_CASE("world scope: what has no room in a tick goes with the next one, in both rings");
    away(LAT0, LON0, 700, 40, &la, &lo);
    add_aircraft(b, 200, 700, 40, 0, 20);
    run(b, 100000);
    for (i = 0; i < b->n; i++)
        b->ac[i].disc.xpdr_code = 0123;
    run(b, 700); /* the server has that of most, the scope not yet */
    centre_at(b, la, lo);
    b->most = 1;
    b->room = 200;
    for (t = 0; t < 40; t++) {
        step(b);
        full += b->packets == 1;
        for (i = 0, behind = 0; i < b->n; i++) {
            const aircraft *a = &b->ac[i];
            behind += (a->has_next ? a->rx_next.seq : a->rx.seq) != world_latest(b->w, a->slot)->seq;
        }
        if (behind == 0)
            break;
    }
    T_ASSERT(full >= 5 && behind == 0 && t < 39);
    /* The outer ring: everybody's transponder changes in the same second. */
    b->most = MAX_PK;
    centre_at(b, LAT0, LON0);
    run(b, 20000);
    T_EQ_INT(tier_of(b, 0), WORLD_TIER_FAR);
    b->most = 1;
    for (i = 0; i < b->n; i++)
        b->ac[i].disc.xpdr_code = 01234;
    run(b, 11000);
    for (i = 0, behind = 0; i < b->n; i++)
        behind += b->ac[i].rx.disc.xpdr_code != 01234;
    T_EQ_INT(behind, 0);
    bench_free(b);
}

/* ---- zooming to and fro -------------------------------------------------------------------------------------- */

typedef struct {
    uint32_t binds, unbinds, demands, records, bytes; /* of the cluster at the centre */
    uint32_t other_binds, other_unbinds, other_demands, other_records; /* of those farther out */
    uint32_t body_bytes;                              /* of all */
} cost;

/* 200 aircraft near the centre and 400 elsewhere, for 9 s: the user looks at
 * the cluster (how 0), or in the first three zooms out and in ten times (1),
 * or goes far away and comes back ten times (2). */
static void zooming(int how, cost *c)
{
    bench *b = bench_new(90, 0, 1500, 33, 30);
    uint32_t i, k;
    add_aircraft(b, 200, 0, 0, 0, 40);
    add_aircraft(b, 400, 0, 0, 400, 1400);
    run(b, 60000);
    zoom(b, 0, how == 2 ? 1500 : 60);
    run(b, 12000);
    count_anew(b);
    for (k = 0; k < 20; k++) {
        if (how == 1)
            zoom(b, 0, k % 2 ? 60 : 1500);
        else if (how == 2)
            centre_at(b, LAT0 + (k % 2 ? 0.0 : 6.0), LON0);
        run(b, 150);
    }
    run(b, 6000);
    memset(c, 0, sizeof *c);
    for (i = 0; i < b->n; i++) {
        const aircraft *a = &b->ac[i];
        if (i < 200) {
            c->binds += a->binds;
            c->unbinds += a->unbinds;
            c->demands += a->demands;
            c->records += a->records;
            c->bytes += a->record_bytes;
        } else {
            c->other_binds += a->binds;
            c->other_unbinds += a->unbinds;
            c->other_demands += a->demands;
            c->other_records += a->records;
        }
    }
    c->body_bytes = b->body_bytes;
    bench_free(b);
}

static void test_to_and_fro(void)
{
    cost still, zoomed, moved;
    T_CASE("world scope: zooming out and in ten times in three seconds costs what staying does");
    zooming(0, &still);
    zooming(1, &zoomed);
    zooming(2, &moved);
    T_ASSERT(still.records > 50 && still.binds == 0 && still.unbinds == 0);
    /* Who stays in range stays bound and gets no more than if nothing had
     * happened; who does not is bound once, not ten times. */
    T_EQ_INT(zoomed.binds + zoomed.unbinds, 0);
    T_ASSERT(zoomed.records <= still.records + still.records / 20u && zoomed.bytes <= still.bytes + still.bytes / 20u);
    T_ASSERT(zoomed.demands <= still.demands + 5u);
    T_ASSERT(zoomed.other_binds > 350 && zoomed.other_binds <= 400);
    T_ASSERT(zoomed.other_unbinds <= zoomed.other_binds);
    T_ASSERT(zoomed.other_demands <= 2u * 400u + 40u); /* that somebody sees them, that nobody does */
    /* From the near ring into the outer one and back: the same, and the
     * senders hear nothing of it. */
    T_EQ_INT(moved.binds + moved.unbinds, 0);
    T_ASSERT(moved.demands <= still.demands + 5u);
    T_ASSERT(moved.records <= still.records + still.records / 5u);
}

/* ---- a scope that moves without end ------------------------------------------------------------------------- */

/* Priority slots since the last call: here, tables made out of turn. */
static uint32_t out_of_turn(const bench *b, uint64_t *before)
{
    world_stats st;
    uint64_t n;
    world_get_stats(b->w, &st);
    n = st.prio - *before;
    *before = st.prio;
    return (uint32_t)n;
}

/* A client may send 20 changes of its scope a second, and there may be many
 * such clients. */
static void test_moves(void)
{
    bench *b = bench_new(130, 0, 1500, 33, 30);
    world_info in;
    world_scope sc;
    double la, lo;
    uint32_t i, k, slot[60], most = 0, left, indexes = 0, index, there;
    uint64_t prio = 0;
    T_CASE("world scope: scopes that move all the time cost a bounded part of a step, and end where they were put last");
    away(LAT0, LON0, 540, 0, &la, &lo);
    add_aircraft(b, 300, 540, 0, 0, 20);
    run(b, 20000);
    (void)out_of_turn(b, &prio);
    index = b->w->scopes_ms;
    for (k = 0; k < 300; k++) { /* 9.9 s */
        world_set_vis(b->w, b->obs, 0, lat_of(k % 2 ? LAT0 : la), lon_of(k % 2 ? LON0 : lo));
        step(b);
        indexes += b->w->scopes_ms != index;
        index = b->w->scopes_ms;
    }
    k = out_of_turn(b, &prio);
    T_ASSERT(k >= 20 && k <= 25); /* 4 at once, 2 a second */
    T_ASSERT(indexes >= 30 && indexes <= 50); /* 4 a second, and each round's */
    world_set_vis(b->w, b->obs, 0, lat_of(la), lon_of(lo));
    for (k = 1; k < 100; k++) {
        step(b);
        for (i = there = 0; i < b->n; i++)
            there += tier_of(b, i) == V2_TIER_ATC;
        if (there == b->n)
            break;
    }
    T_ASSERT(k * 33u <= WORLD_MOVE_MS + 33u);
    /* After a rest a few count at once again: a radius and a centre, twice. */
    run(b, 5000);
    (void)out_of_turn(b, &prio);
    for (k = 0; k < 4; k++) {
        if (k % 2)
            zoom(b, 0, 1000 + k);
        else
            world_set_vis(b->w, b->obs, 0, lat_of(LAT0 + k), lon_of(LON0));
        step(b);
        T_EQ_INT(out_of_turn(b, &prio), 1);
    }
    /* Sixty of them in the same moment: some in each step, all soon. */
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    world_scope_default(&sc, 0, 1500u * NM);
    for (i = 0; i < 60; i++) {
        slot[i] = world_add(b->w, 1000u + i, WE_V2, &in, NULL);
        b->by_slot[slot[i]] = &b->ac[MAX_AC - 1u]; /* the first scope sees them too */
        world_set_scope(b->w, slot[i], &sc);
        put(b->w, slot[i], 1, b->now, 0, 0, 0);
    }
    run(b, 5000);
    (void)out_of_turn(b, &prio);
    for (i = 0; i < 60; i++)
        world_set_vis(b->w, slot[i], 0, lat_of(la), lon_of(lo));
    for (k = 0, left = 60; left > 0 && k < 100; k++) {
        uint32_t n;
        step(b);
        n = out_of_turn(b, &prio);
        most = n > most ? n : most;
        for (i = left = 0; i < 60; i++)
            left += world_get(b->w, slot[i])->obs->moved;
    }
    T_ASSERT(most >= 1 && most <= WORLD_MOVE_WORK / (2u * world_count(b->w)) + 1u);
    T_ASSERT(k <= 60u / most + 2u);
    bench_free(b);
}

/* To move a scope to a crowded airport costs as much as to look at one table,
 * not at everybody around each aircraft there; and all are told at once. */
static void test_move_to_a_crowd(void)
{
    enum { CROWD = 1500 };
    world *w = world_new(NULL);
    world_info in;
    world_scope sc;
    uint32_t atc, i, k, now = 1000, near_it = 0, told = 0;
    double la, lo;
    clock_t t0, whole = 0, moves = 0;
    T_CASE("world scope: a move to a crowded airport is a small part of a step");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    atc = world_add(w, 1, WE_V2, &in, NULL);
    world_scope_default(&sc, 0, 1500u * NM);
    world_set_scope(w, atc, &sc);
    put(w, atc, 1, now, 0, 0, 0);
    in.kind = V2_ROLE_PILOT;
    for (i = 0; i < CROWD; i++)
        put(w, world_add(w, 10u + i, WE_FSD, &in, NULL), 1, now, 700.0 + (double)(i % 40u) / 8.0, 90, 0);
    whole_pass(w, now);
    away(LAT0, LON0, 702, 90, &la, &lo);
    for (k = 0; k < 5; k++) {
        const world_ent *e = world_get(w, atc);
        world_set_vis(w, atc, 0, w->latest[atc].lat, w->latest[atc].lon);
        now += 2u * WORLD_HOLD_MS;
        t0 = clock();
        whole_pass(w, now);
        whole += clock() - t0;
        whole_pass(w, now += WORLD_HOLD_MS);
        for (i = 0; i < world_cap(w); i++) /* the senders have heard that */
            if (world_get(w, i) != NULL)
                w->e[i].demand = w->e[i].next;
        world_set_vis(w, atc, 0, lat_of(la), lon_of(lo));
        now += 33;
        t0 = clock();
        world_pass_step(w, NULL, now, 100000000);
        moves += clock() - t0;
        near_it += e->obs->nb[V2_TIER_ATC];
        for (i = 0; i < world_cap(w); i++) {
            const world_ent *x = world_get(w, i);
            told += x != NULL && (x->view_have & (1u << V2_TIER_ATC)) && x->atc.refresh_ms == 12000u;
        }
        now += 1000;
    }
    T_EQ_INT(near_it, 5 * CROWD);
    T_EQ_INT(told, 5 * CROWD);
    T_ASSERT(moves < whole / 4);
    world_free(w);
}

/* What a map shows, and the circle its client has asked for. */
typedef struct {
    double lat, lon, r; /* the view, nm */
    uint32_t nm;        /* the scope's range */
    int how;            /* the centre: a visibility centre, the own position, both */
    int in[MAX_AC];     /* views in a row that have it inside */
    uint32_t missing[MAX_AC], waited; /* ms that one inside was not there; the longest */
    uint32_t lost;      /* taken away while it was inside */
} map_view;

/* A step, or none, as the messages arrive. */
static void view_step(bench *b, map_view *v, int look)
{
    uint32_t i, before[MAX_AC];
    for (i = 0; i < b->n; i++)
        before[i] = b->ac[i].unbinds;
    step(b);
    for (i = 0; i < b->n; i++) {
        v2_pose p;
        int is_in;
        v2_pose_of(&b->ac[i].now, &p);
        is_in = world_dist_cm(lat_of(v->lat), lon_of(v->lon), 0, p.lat, p.lon, 0) < (uint32_t)(v->r * NM);
        v->in[i] = !is_in ? 0 : look ? v->in[i] + 1 : v->in[i];
        /* The own position counts from the next round on if it did not jump:
         * up to a second later, so ten views. */
        v->lost += b->ac[i].unbinds != before[i] && v->in[i] >= (v->how == 1 ? 12 : 2);
        v->missing[i] = is_in && tier_of(b, i) < 0 ? v->missing[i] + b->tick : 0;
        if (v->missing[i] > v->waited)
            v->waited = v->missing[i];
    }
}

/* The client's order (src/gui/scope.c): a larger radius, the centre, a
 * smaller radius. So after each of the messages the circle holds what was
 * shown before and what is shown now, or both. A step may come between any
 * two of them. */
static void view_to(bench *b, map_view *v, double lat, double lon, double r)
{
    uint32_t nm = (uint32_t)ceil(r * 1.1);
    v->lat = lat;
    v->lon = lon;
    v->r = r;
    if (nm > v->nm) {
        zoom(b, 0, v->nm = nm);
        if (unif(b) < 0.4)
            view_step(b, v, 0);
    }
    if (v->how != 1)
        world_set_vis(b->w, b->obs, 0, lat_of(lat), lon_of(lon));
    if (v->how != 0)
        centre_at(b, lat, lon);
    if (nm < v->nm) {
        if (unif(b) < 0.4)
            view_step(b, v, 0);
        zoom(b, 0, v->nm = nm);
    }
    view_step(b, v, 1);
    view_step(b, v, 0);
    view_step(b, v, 0);
}

static void test_map_order(void)
{
    static map_view v;
    uint32_t k, i, seed, passes, changes;
    T_CASE("world scope: no aircraft inside the map is taken away while it is zoomed and dragged");
    for (seed = 0; seed < 24; seed++) {
        bench *b = bench_new(140 + seed, 0, 44, 33, 30);
        double r = 40, lat = LAT0, lon = LON0, brg = 0;
        memset(&v, 0, sizeof v);
        v.how = (int)(seed % 3u);
        add_aircraft(b, 60, 0, 0, 0, 25); /* the cluster */
        add_aircraft(b, 200, 0, 0, 25, 700);
        view_to(b, &v, lat, lon, r);
        run(b, 8000 + 137u * seed); /* the server's rounds begin anywhere in what follows */
        memset(v.missing, 0, sizeof v.missing);
        v.waited = 0;
        count_anew(b);
        /* The wheel, 100 ms a step, over the cluster: out to 1,360 nm and in
         * again, three times. The point under the pointer stays, so the
         * centre moves too. */
        for (k = 0; k < 60; k++) {
            r = k / 10u % 2u ? r / 1.42 : r * 1.42;
            away(LAT0, LON0, (r - 40.0) * 0.3, 60, &lat, &lon);
            view_to(b, &v, lat, lon, r);
        }
        for (i = changes = 0; i < 60; i++)
            changes += b->ac[i].binds + b->ac[i].unbinds;
        T_EQ_INT(changes, 0); /* the cluster was on the map all the time */
        /* Dragged, 30 nm in 100 ms, with a turn now and then and with the
         * wheel in between. */
        r = 240;
        for (k = passes = 0; k < 150; k++) {
            if (k % 12 == 0)
                brg = unif(b) * 360.0;
            if (k % 5 == 4)
                r = r > 100.0 ? 60 : 240;
            if (world_dist_cm(lat_of(LAT0), lon_of(LON0), 0, lat_of(lat), lon_of(lon), 0) > 500u * NM)
                brg = lat > LAT0 ? 180 : 0;
            away(lat, lon, seed % 6u < 3 ? 30 : 6, brg, &lat, &lon);
            view_to(b, &v, lat, lon, r);
            for (i = 0; i < b->n; i++)
                passes += v.in[i] == 1;
        }
        T_ASSERT(passes > 50);
        T_EQ_INT(v.lost, 0);
        /* What comes into view is bound with the next table that may be made
         * out of turn, or in its turn. */
        T_ASSERT(v.waited <= (v.how == 1 && seed % 6u >= 3 ? 1500u : WORLD_MOVE_MS + 100u));
        bench_free(b);
    }
}

/* ---- the outer ring ------------------------------------------------------------------------------------------- */

/* One that says what is needed, not what a filter finds: dist nm north and
 * east_m m east of the centre. */
static void say(bench *b, aircraft *a, double dist, double east_m, uint16_t code)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.seq = ++a->seq;
    m.t0 = b->now;
    m.kind = V2_MODEL_LINEAR;
    m.lat = lat_of(LAT0 + dist / 60.0);
    m.lon = lon_of(LON0 + east_m / 1852.0 / 60.0 / 0.59);
    m.alt = 1000000;
    m.disc.xpdr_code = code;
    world_update(b->w, a->slot, &m);
}

static aircraft *add_one(bench *b, uint64_t session)
{
    aircraft *a = &b->ac[session];
    world_info in;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    a->slot = world_add(b->w, session, 0, &in, NULL);
    b->by_slot[a->slot] = a;
    return a;
}

/* The steps until the scope is shown that code, after which it is not again
 * looked for: ms. */
static uint32_t until_code(bench *b, const aircraft *a, uint16_t code)
{
    uint32_t t0 = b->now;
    while (a->rx_next.disc.xpdr_code != code && b->now - t0 < 100000u)
        step(b);
    return b->now - t0;
}

/* What an aircraft did last in the near ring goes out when it has left it,
 * though the outer ring's view and its news are older than that. */
static void test_leaves(void)
{
    uint32_t t, worst = 0;
    T_CASE("world scope: a change just before an aircraft leaves the near ring is not left behind");
    for (t = 0; t < 40; t++) {
        bench *b = bench_new(150 + t, 4, 1500, 33, 30);
        aircraft *a = add_one(b, 10), *o = add_one(b, 11);
        uint32_t i, ms;
        const world_vis *v;
        say(b, o, 700, 0, 1); /* there is always one in the outer ring */
        say(b, a, 45, 0, 1);
        run(b, 3000);
        say(b, a, 54, 0, 1); /* near: not 10% beyond the edge of 50 nm */
        run(b, 9000 + 33u * t);
        v = world_obs_find_slot(table(b), a->slot);
        T_ASSERT(v != NULL && v->tier == V2_TIER_ATC && a->rx_next.disc.xpdr_code == 1);
        say(b, a, 54.9, 0, 2);
        for (i = 0; i < t % 8u; i++)
            step(b);
        say(b, a, 56, 0, 2);
        for (i = 0; i < 60 && v->tier == V2_TIER_ATC; i++)
            step(b);
        T_EQ_INT(v->tier, WORLD_TIER_FAR);
        ms = until_code(b, a, 2);
        worst = ms > worst ? ms : worst;
        bench_free(b);
    }
    T_ASSERT(worst <= 100);
}

/* A lost state that no view has any more: the pilot's next ones took its
 * place in the near ring's, and the outer ring's never had it. */
static void test_lost_and_gone(void)
{
    bench *b = bench_new(160, 4, 1500, 33, 700);
    aircraft *a = add_one(b, 10);
    world_info in;
    world_scope sc;
    uint32_t other, i;
    uint16_t lost;
    T_CASE("world scope: when a lost state is in no view any more, the latest goes out");
    /* Another scope has it far away, so that view is kept all the time. */
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_ATC;
    other = world_add(b->w, 2, 0, &in, NULL);
    b->by_slot[other] = &b->ac[MAX_AC - 1u];
    world_scope_default(&sc, 4, 1500u * NM);
    world_set_scope(b->w, other, &sc);
    put(b->w, other, 1, b->now, 600, 0, 0);
    centre_at(b, LAT0 - 4.0, LON0);
    world_set_vis(b->w, b->obs, 0, lat_of(LAT0), lon_of(LON0));
    say(b, a, 40, 0, 1);
    run(b, 9000);
    T_ASSERT(a->rx_next.disc.xpdr_code == 1 && tier_of(b, 10) == V2_TIER_ATC);
    /* Its new code comes with 11 and at once a correction of 15 m, which only
     * the near view takes: the scope is sent that one, and it is lost. */
    say(b, a, 40, 0, 2);
    world_forward(b->w, b->now);
    say(b, a, 40, 15, 2);
    lost = a->seq;
    b->loss = 1;
    for (i = 0; i < 60 && b->lost == 0; i++)
        step(b);
    b->loss = 0;
    T_EQ_INT(b->lost, 1);
    /* The scope is moved away, and it flies on, before anybody knows. */
    world_set_vis(b->w, b->obs, 0, lat_of(LAT0 - 1.0), lon_of(LON0));
    run(b, 300);
    say(b, a, 40, 30, 2);
    run(b, 300);
    say(b, a, 40, 45, 2);
    run(b, 300);
    T_ASSERT(tier_of(b, 10) == WORLD_TIER_FAR && world_find_state(b->w, a->slot, lost) == NULL);
    T_ASSERT(v2_seq_diff(world_tier_state(b->w, a->slot, WORLD_TIER_FAR)->seq, lost) < 0);
    T_ASSERT(a->rx_next.disc.xpdr_code == 1);
    T_ASSERT(until_code(b, a, 2) <= 2000); /* 500 ms until it is known, a look of the tower's */
    bench_free(b);
}

/* The pilot's refresh comes once a minute, a little sooner or later for the
 * way it took. Each of them counts. */
static void test_refreshes(void)
{
    bench *b = bench_new(170, 6, 1500, 100, 0);
    aircraft *a[2];
    uint32_t t, k, next[2], oldest[2] = {0, 0}, had[2];
    static const uint32_t every[2] = {WORLD_FAR_SWEEP_MS, 12000};
    T_CASE("world scope: a refresh that comes a little early is not left for the next one");
    a[0] = add_one(b, 10);
    a[1] = add_one(b, 11);
    for (k = 0; k < 2; k++) {
        say(b, a[k], k ? 100 : 700, 0, 1);
        next[k] = b->now + every[k];
    }
    for (t = 0; t < 12000; t++) { /* 20 min */
        for (k = 0; k < 2; k++) {
            if (v2_time_diff(b->now, next[k]) >= 0) {
                say(b, a[k], k ? 100 : 700, 0, 1);
                next[k] += every[k] - 200u + (uint32_t)(unif(b) * 4.0) * 100u;
            }
        }
        step(b);
        for (k = 0; k < 2; k++) {
            had[k] = b->now - world_tier_state(b->w, a[k]->slot, k ? V2_TIER_ATC : WORLD_TIER_FAR)->t0;
            oldest[k] = had[k] > oldest[k] ? had[k] : oldest[k];
        }
    }
    T_ASSERT(oldest[0] <= every[0] + 500u && oldest[1] <= every[1] + 500u);
    bench_free(b);
}

/* A new transponder code is with the scope as fast as from near the centre,
 * whatever else is lost: within its pace, and a second one if it is lost. */
static void test_prompt(void)
{
    static const uint8_t facility[] = {4, 6};
    unsigned k;
    T_CASE("world scope: from the outer ring too, a new transponder code comes at the scope's pace");
    for (k = 0; k < 2; k++) {
        bench *b = bench_new(100 + k, facility[k], 1500, 100, 100);
        uint32_t pace = facility[k] == 4 ? 1000u : 5000u, i, t, took[2][8] = {{0}}, looks = 0;
        add_aircraft(b, 40, 0, 0, 0, 20);
        add_aircraft(b, 300, 0, 0, 600, 1300);
        run(b, 60000);
        b->loss = 0.05;
        for (t = 0; t < 300; t++) {
            /* a few at a time, and again when it is there */
            for (i = 0; i < b->n; i++) {
                aircraft *a = &b->ac[i];
                if (t % 100 == i % 100)
                    a->disc.xpdr_code = (uint16_t)(1u + t);
            }
            looks += t % 100 == 99;
            step(b);
        }
        b->loss = 0;
        for (i = 0; i < b->n; i++)
            b->ac[i].disc.xpdr_code = 07000;
        for (t = 0; t < 8u * pace / 1000u; t++) {
            run(b, 1000);
            for (i = 0; i < b->n; i++)
                took[i >= 40][t * 1000u / pace] += b->ac[i].rx.disc.xpdr_code != 07000;
        }
        /* The sender's token, the way, the scope's next look, the way: all
         * within two of the scope's periods. */
        T_ASSERT(took[1][0] > 0 && took[1][3] == 0 && took[0][3] == 0);
        T_EQ_INT(looks, 3);
        bench_free(b);
    }
}

/* Everything that was lost is made good, and after all is quiet the scope
 * has what the server has of everybody. */
static void test_loss(void)
{
    bench *b = bench_new(110, 5, 1500, 100, 100);
    uint32_t i, behind = 0, lost;
    T_CASE("world scope: what is lost of the outer ring goes again at the next look");
    add_aircraft(b, 300, 0, 0, 300, 1300);
    run(b, 30000);
    b->loss = 0.3;
    count_anew(b);
    run(b, 60000);
    lost = b->lost;
    b->loss = 0;
    run(b, 2500); /* news of the last loss, and two looks */
    for (i = 0; i < b->n; i++) {
        const aircraft *a = &b->ac[i];
        const v2_motion *m = world_tier_state(b->w, a->slot, WORLD_TIER_FAR);
        behind += tier_of(b, i) != WORLD_TIER_FAR || (a->rx.seq != m->seq && b->now - m->t0 > 2500u);
    }
    T_ASSERT(lost > 5);
    T_EQ_INT(behind, 0);
    bench_free(b);
}

/* The list of what changed has as many places as there are slots. When more
 * than that comes between two looks, or slots are added, all of the ring is
 * looked at. */
static void test_news(void)
{
    bench *b = bench_new(115, 4, 1500, 1000, 0);
    world *w = b->w;
    world_sink sk;
    world_info in;
    uint32_t i, k, n = 0, bad = 0;
    T_CASE("world scope: the list of changes in the outer ring goes round and grows");
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    sk.begin = sink_begin;
    sk.commit = sink_commit;
    sk.ud = b;
    T_ASSERT(w->news == NULL); /* nothing for it before it is needed */
    for (k = 1; k < 60; k++) {
        const uint32_t more = k == 1 ? 6u : k == 35 ? 40u : n, rounds = k % 3 == 0 ? 30u : 1u;
        b->now += 1000;
        for (i = 0; i < more * rounds; i++) {
            uint32_t at = i % more;
            if (at >= n) { /* the others have changed by now */
                b->ac[at].slot = world_add(w, 10u + at, 0, &in, NULL);
                b->by_slot[b->ac[at].slot] = &b->ac[at];
                n++;
            }
            if ((k % 4 == 1 && at % 2 && k != 1 && k != 35) || (i >= more && at >= 3))
                continue; /* not all of them; and some so often that the others' places are taken */
            put(w, b->ac[at].slot, (uint16_t)(k * 32u + i / more), b->now,
                700.0 + (double)(k % 7u) + (double)at + 0.5 * (double)(i / more % 2u), 90, 0);
            world_forward(w, b->now);
        }
        world_pass(w, NULL, b->now);
        world_each_change(w, on_change, b);
        b->packets = 0;
        world_build_obs(w, b->obs, b->now, &sk);
        for (i = 0; i < b->nout; i++)
            world_obs_acked(table(b), b->out[i].cookie);
        b->nout = 0;
        for (i = 0; i < n; i++) /* it has the newest of everybody */
            bad += !b->ac[i].has_next || b->ac[i].rx_next.seq != world_tier_state(w, b->ac[i].slot, WORLD_TIER_FAR)->seq;
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(n == 40 && w->news_cap == w->cap);
    bench_free(b);
}

/* ---- what it costs ---------------------------------------------------------------------------------------------- */

static void test_cost(void)
{
    /* per facility: how many times cheaper than near the centre at least */
    static const struct {
        uint8_t facility;
        double bytes, sends;
    } want[] = {{4, 15, 25}, {5, 5, 6}, {6, 2.5, 3}, {0, 2.5, 3}};
    unsigned k;
    T_CASE("world scope: far aircraft cost a fraction of near ones, and their altitude is no worse than a centre's");
    for (k = 0; k < 4; k++) {
        bench *b = bench_new(120 + k, want[k].facility, 1500, 100, 100);
        double worst = 0, sum = 0, ft, secs = 150;
        uint32_t i, t, ring[2][4] = {{0}}, seen = 0, off = 0;
        add_aircraft(b, 60, 0, 0, 0, 25);
        add_aircraft(b, 240, 0, 0, 500, 1400);
        run(b, 90000);
        for (i = 0; i < 60; i++) /* those near stay near: they turn back in time */
            b->ac[i].to_hdg = b->ac[i].hdg + 170.0;
        count_anew(b);
        for (t = 0; t < (uint32_t)(secs * 10.0); t++) {
            step(b);
            for (i = 60; i < b->n; i++) {
                if (b->ac[i].phase <= TAXIING)
                    continue;
                (void)error(b, &b->ac[i], &ft);
                sum += ft;
                seen++;
                worst = ft > worst ? ft : worst;
                off += ft > 200.0;
            }
        }
        for (i = 0; i < b->n; i++) {
            int outer = tier_of(b, i) == WORLD_TIER_FAR;
            if (i < 60 && outer)
                continue; /* went out on the way */
            ring[outer][0]++;
            ring[outer][1] += b->ac[i].record_bytes;
            ring[outer][2] += b->ac[i].sends;
        }
        T_ASSERT(ring[0][0] >= 20 && ring[1][0] >= 230);
        T_ASSERT((double)ring[0][1] / ring[0][0] >= want[k].bytes * ring[1][1] / ring[1][0]);
        T_ASSERT((double)ring[0][2] / ring[0][0] >= want[k].sends * ring[1][2] / ring[1][0]);
        /* A centre without rings had 390 ft at worst, and was more than
         * 200 ft off for 0.2% of the time. */
        T_ASSERT(worst < 390.0 && off <= seen / 500u && sum / seen < 20.0);
        bench_free(b);
    }
}

void suite_world_scope(void)
{
    test_rings();
    test_edge_of_range();
    test_several_scopes();
    test_shared_view();
    test_view_again();
    test_to_new_places();
    test_into_a_cluster();
    test_no_room();
    test_to_and_fro();
    test_moves();
    test_move_to_a_crowd();
    test_map_order();
    test_leaves();
    test_lost_and_gone();
    test_refreshes();
    test_prompt();
    test_loss();
    test_news();
    test_cost();
}
