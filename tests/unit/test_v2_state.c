/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 STATE and DEMAND bodies: golden fixtures (tests/fixtures/v2/state/),
 * round trips, malformed input; delta baselines; latest-state reliability. */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "v2/filter.h"
#include "v2/motion.h"
#include "v2/state.h"

#define TREF 1000000u
#define LAT0 1564137712u
#define LON0 3414534965u

static unsigned long long g_rng = 0xD1B54A32D192ED03ull;

static unsigned long long rnd64(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}

static int32_t rnd_range(int32_t lo, int32_t hi)
{
    return (int32_t)((int64_t)lo + (int64_t)(rnd64() % (unsigned long long)((int64_t)hi - lo + 1)));
}

/* Every field, the discrete block included. */
static int same(const v2_motion *a, const v2_motion *b)
{
    return a->t0 == b->t0 && a->seq == b->seq && a->kind == b->kind && a->flags == b->flags && a->lat == b->lat &&
           a->lon == b->lon && a->alt == b->alt && a->hdg == b->hdg && a->pitch == b->pitch && a->bank == b->bank &&
           a->vn == b->vn && a->ve == b->ve && a->vu == b->vu && a->yaw_rate == b->yaw_rate &&
           a->acc_along == b->acc_along && a->acc_vert == b->acc_vert && a->roll_rate == b->roll_rate &&
           a->pitch_rate == b->pitch_rate && v2_discrete_eq(&a->disc, &b->disc);
}

static int same_demand(const v2_demand *a, const v2_demand *b)
{
    return a->tier == b->tier && a->flags == b->flags && a->seq == b->seq && a->ceiling_mhz == b->ceiling_mhz &&
           a->pos_cm == b->pos_cm && a->att == b->att && a->onset_rate == b->onset_rate &&
           a->onset_acc == b->onset_acc && a->refresh_ms == b->refresh_ms;
}

/* ---- the golden states ------------------------------------------------------------- */

static void st(v2_motion *m, int kind, uint16_t seq, uint32_t t0, int32_t alt, uint16_t hdg, int16_t pitch,
               int16_t bank, uint8_t flags)
{
    memset(m, 0, sizeof *m);
    m->kind = (uint8_t)kind;
    m->seq = seq;
    m->t0 = t0;
    m->lat = LAT0;
    m->lon = LON0;
    m->alt = alt;
    m->hdg = hdg;
    m->pitch = pitch;
    m->bank = bank;
    m->flags = flags;
}

static void disc(v2_motion *m, uint8_t lights, uint8_t config, uint8_t flaps, uint8_t engines, uint16_t code,
                 uint8_t mode)
{
    m->disc.lights = lights;
    m->disc.config = config;
    m->disc.flaps = flaps;
    m->disc.engines = engines;
    m->disc.xpdr_code = code;
    m->disc.xpdr_mode = mode;
}

static void parked(v2_motion *m) { st(m, V2_MODEL_STATIC, 1, TREF - 20, 1200, 16384, 0, 0, V2_MF_ON_GROUND); }

static void cruise(v2_motion *m)
{
    st(m, V2_MODEL_LINEAR, 1000, TREF - 50, 1097280, 45000, 455, -10, 0);
    m->vn = 15000;
    m->ve = -20000;
}

static void maneuver(v2_motion *m)
{
    st(m, V2_MODEL_FULL, 65535, TREF - 100, 150000, 12000, 1500, -4000, 0);
    m->vn = 8000;
    m->ve = 6000;
    m->vu = 500;
    m->yaw_rate = -2500;
    m->acc_along = 150;
    m->acc_vert = -80;
    m->roll_rate = -14563;
    m->pitch_rate = 2000;
}

typedef struct {
    uint32_t handle;
    v2_motion m;
    int delta, with_disc;
    v2_motion base; /* delta: the baseline */
} g_rec;

/* The records of a named fixture; returns how many. */
static int golden(const char *name, g_rec *r)
{
    memset(r, 0, sizeof *r);
    if (strcmp(name, "parked-full") == 0) {
        r[0].handle = 1;
        parked(&r[0].m);
        return 1;
    }
    if (strcmp(name, "parked-full-discrete") == 0) {
        r[0].handle = 1;
        parked(&r[0].m);
        disc(&r[0].m, V2_LIGHT_NAV | V2_LIGHT_BEACON, V2_CFG_GEAR_DOWN, 0, 0, 01200, V2_XPDR_STANDBY);
        r[0].with_disc = 1;
        return 1;
    }
    if (strcmp(name, "parked-delta") == 0) {
        r[0].handle = 1;
        r[0].delta = 1;
        parked(&r[0].base);
        r[0].m = r[0].base;
        r[0].m.seq = 2;
        r[0].m.t0 = TREF;
        return 1;
    }
    if (strcmp(name, "taxi-full") == 0) {
        r[0].handle = 300;
        st(&r[0].m, V2_MODEL_TURN, 7, TREF - 33, 1200, 30000, -50, 20, V2_MF_ON_GROUND);
        r[0].m.vn = 500;
        r[0].m.ve = -300;
        r[0].m.yaw_rate = 2913;
        disc(&r[0].m, V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_TAXI, V2_CFG_GEAR_DOWN, 20, 3, 04521,
             V2_XPDR_MODE_C);
        r[0].with_disc = 1;
        return 1;
    }
    if (strcmp(name, "cruise-full") == 0) {
        r[0].handle = 2;
        cruise(&r[0].m);
        return 1;
    }
    if (strcmp(name, "maneuver-full") == 0) {
        r[0].handle = 3;
        maneuver(&r[0].m);
        return 1;
    }
    if (strcmp(name, "cruise-delta") == 0) {
        r[0].handle = 2;
        r[0].delta = 1;
        cruise(&r[0].base);
        r[0].m = r[0].base;
        r[0].m.seq = 1003;
        r[0].m.lat += 7;
        r[0].m.lon -= 3;
        r[0].m.hdg = (uint16_t)(r[0].m.hdg + 12);
        r[0].m.vn -= 40;
        return 1;
    }
    if (strcmp(name, "maneuver-delta") == 0) {
        r[0].handle = 3;
        r[0].delta = 1;
        maneuver(&r[0].base);
        r[0].m = r[0].base;
        r[0].m.seq = 2;
        r[0].m.bank = (int16_t)(r[0].m.bank + 900);
        r[0].m.roll_rate += 7281;
        return 1;
    }
    if (strcmp(name, "teleport-full") == 0) {
        r[0].handle = 4;
        st(&r[0].m, V2_MODEL_LINEAR, 10, TREF, 50000, 0, 0, 0, V2_MF_TELEPORT);
        r[0].m.vn = -5000;
        r[0].m.vu = -300;
        return 1;
    }
    if (strcmp(name, "paused-full") == 0) {
        r[0].handle = 5;
        st(&r[0].m, V2_MODEL_STATIC, 11, TREF - 2, 250000, 65535, -32768, 32767, V2_MF_PAUSED);
        return 1;
    }
    if (strcmp(name, "three-records") == 0) {
        golden("parked-delta", &r[0]);
        golden("cruise-delta", &r[1]);
        golden("maneuver-full", &r[2]);
        return 3;
    }
    return 0;
}

static void golden_demand(const char *name, uint32_t *h, v2_demand *d, int *n)
{
    *n = 0;
    if (strcmp(name, "demand-tier-a") == 0) {
        h[0] = 1;
        v2_demand_default(V2_TIER_A, 20000, &d[0]);
        d[0].seq = 1;
        *n = 1;
    } else if (strcmp(name, "demand-two") == 0) {
        h[0] = 1;
        v2_demand_default(V2_TIER_D, 0, &d[0]);
        d[0].seq = 2;
        h[1] = 300;
        v2_demand_atc(1000, 2000, 5000, &d[1]);
        d[1].seq = 9;
        *n = 2;
    }
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static size_t unhex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (hexval(s[0]) >= 0 && hexval(s[1]) >= 0 && n < cap) {
        out[n++] = (uint8_t)(hexval(s[0]) * 16 + hexval(s[1]));
        s += 2;
    }
    return n;
}

static void check_golden_state(const char *name, const uint8_t *want, size_t wn)
{
    g_rec r[3];
    int n = golden(name, r), i, rc;
    uint8_t out[512];
    v2_state_writer w;
    v2_state_reader rd;
    v2_state_rec rec;
    T_ASSERT(n > 0);
    if (n == 0) {
        t_fail(__FILE__, __LINE__, "unknown fixture %s", name);
        return;
    }
    /* encode */
    v2_state_begin(&w, out, sizeof out, TREF);
    for (i = 0; i < n; i++) {
        T_ASSERT(v2_motion_valid(&r[i].m));
        if (r[i].delta)
            rc = v2_state_put_delta(&w, r[i].handle, &r[i].m, &r[i].base, 0);
        else
            rc = v2_state_put_full(&w, r[i].handle, &r[i].m, r[i].with_disc);
        T_EQ_INT(rc, 0);
    }
    T_EQ_INT(v2_state_end(&w), wn);
    if (v2_state_end(&w) != wn || memcmp(out, want, wn) != 0)
        t_fail(__FILE__, __LINE__, "%s: encoder output differs from the fixture", name);
    /* decode */
    T_EQ_INT(v2_state_open(&rd, want, wn), 0);
    T_EQ_INT(rd.tref, TREF);
    for (i = 0; i < n; i++) {
        v2_motion got;
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(rec.handle, r[i].handle);
        T_EQ_INT(rec.delta, r[i].delta);
        if (r[i].delta) {
            T_EQ_INT(rec.base_seq, r[i].base.seq);
            T_EQ_INT(v2_state_resolve(&rec, &r[i].base, NULL, &got), 0);
        } else {
            T_EQ_INT(rec.has_disc, r[i].with_disc);
            T_EQ_INT(v2_state_resolve(&rec, NULL, NULL, &got), 0);
        }
        if (!same(&got, &r[i].m))
            t_fail(__FILE__, __LINE__, "%s record %d: decoded state differs", name, i);
    }
    T_EQ_INT(v2_state_next(&rd, &rec), 0);
}

static void check_golden_demand(const char *name, const uint8_t *want, size_t wn)
{
    uint32_t h[2], gh;
    v2_demand d[2], gd;
    int n, i;
    uint8_t out[128];
    v2_demand_writer w;
    v2_demand_reader rd;
    golden_demand(name, h, d, &n);
    T_ASSERT(n > 0);
    v2_demand_begin(&w, out, sizeof out);
    for (i = 0; i < n; i++)
        T_EQ_INT(v2_demand_put(&w, h[i], &d[i]), 0);
    T_EQ_INT(v2_demand_end(&w), wn);
    if (v2_demand_end(&w) != wn || memcmp(out, want, wn) != 0)
        t_fail(__FILE__, __LINE__, "%s: encoder output differs from the fixture", name);
    T_EQ_INT(v2_demand_open(&rd, want, wn), 0);
    for (i = 0; i < n; i++) {
        T_EQ_INT(v2_demand_next(&rd, &gh, &gd), 1);
        T_EQ_INT(gh, h[i]);
        T_ASSERT(same_demand(&gd, &d[i]));
    }
    T_EQ_INT(v2_demand_next(&rd, &gh, &gd), 0);
}

static void test_golden(void)
{
    char line[2048];
    FILE *fp = fopen("tests/fixtures/v2/state/bodies.tsv", "rb");
    int states = 0, demands = 0;
    T_CASE("v2 STATE/DEMAND golden fixtures");
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    while (fgets(line, sizeof line, fp) != NULL) {
        char *t1, *t2;
        uint8_t body[1024];
        size_t n;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        t1 = strchr(line, '\t');
        t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        T_ASSERT(t2 != NULL);
        if (t2 == NULL)
            continue;
        *t1 = '\0';
        *t2 = '\0';
        n = unhex(t2 + 1, body, sizeof body);
        if (strcmp(t1 + 1, "state") == 0) {
            check_golden_state(line, body, n);
            states++;
        } else {
            T_ASSERT(strcmp(t1 + 1, "demand") == 0);
            check_golden_demand(line, body, n);
            demands++;
        }
    }
    fclose(fp);
    T_EQ_INT(states, 11);
    T_EQ_INT(demands, 2);

    T_CASE("v2 STATE record sizes (targets)");
    {
        g_rec r[3];
        uint8_t out[256];
        v2_state_writer w;
        static const struct {
            const char *name;
            size_t rec;
        } SZ[] = {{"parked-full", 20},  {"parked-delta", 7},  {"cruise-full", 28},
                  {"maneuver-full", 40}, {"cruise-delta", 11}, {"maneuver-delta", 13}};
        size_t i;
        for (i = 0; i < sizeof SZ / sizeof SZ[0]; i++) {
            golden(SZ[i].name, r);
            v2_state_begin(&w, out, sizeof out, TREF);
            if (r[0].delta)
                v2_state_put_delta(&w, r[0].handle, &r[0].m, &r[0].base, 0);
            else
                v2_state_put_full(&w, r[0].handle, &r[0].m, 0);
            T_EQ_INT(v2_state_end(&w) - V2_STATE_HEADER, SZ[i].rec);
        }
    }
}

/* ---- random round trips ------------------------------------------------------------ */

static void rand_disc(v2_discrete *d)
{
    d->lights = (uint8_t)rnd64();
    d->config = (uint8_t)(rnd64() & V2_CFG_ALL);
    d->flaps = (uint8_t)rnd_range(0, V2_FLAPS_MAX);
    d->engines = (uint8_t)rnd64();
    d->xpdr_code = (uint16_t)rnd_range(0, V2_XPDR_CODE_MAX);
    d->xpdr_mode = (uint8_t)rnd_range(0, V2_XPDR_MODE_MAX);
}

/* A random valid state; shift picks small or extreme magnitudes. */
static void rand_state(v2_motion *m)
{
    int sh = rnd_range(0, 4) * 4;
    memset(m, 0, sizeof *m);
    m->t0 = (uint32_t)rnd64();
    m->seq = (uint16_t)rnd64();
    m->kind = (uint8_t)rnd_range(0, 3);
    m->flags = (uint8_t)(rnd64() & V2_MF_ALL);
    m->lat = (uint32_t)(rnd64() % ((uint64_t)V2_LAT_MAX + 1u));
    m->lon = (uint32_t)rnd64();
    m->alt = rnd_range(V2_ALT_MIN, V2_ALT_MAX);
    m->hdg = (uint16_t)rnd64();
    m->pitch = (int16_t)rnd64();
    m->bank = (int16_t)rnd64();
    m->vn = rnd_range(-V2_VEL_H_MAX, V2_VEL_H_MAX) >> sh;
    m->ve = rnd_range(-V2_VEL_H_MAX, V2_VEL_H_MAX) >> sh;
    m->vu = rnd_range(-V2_VEL_V_MAX, V2_VEL_V_MAX) >> sh;
    m->yaw_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX) >> sh;
    m->acc_along = rnd_range(-V2_ACC_MAX, V2_ACC_MAX) >> sh;
    m->acc_vert = rnd_range(-V2_ACC_MAX, V2_ACC_MAX) >> sh;
    m->roll_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX) >> sh;
    m->pitch_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX) >> sh;
    rand_disc(&m->disc);
    v2_motion_canon(m);
}

/* m near base: what a sender's next update looks like. */
static void rand_next(const v2_motion *base, v2_motion *m)
{
    v2_pose p;
    *m = *base;
    m->seq = (uint16_t)(base->seq + (uint16_t)rnd_range(1, 255));
    m->t0 = base->t0 + (uint32_t)rnd_range(0, 400000);
    v2_model(base, m->t0, &p);
    m->lat = p.lat;
    m->lon = p.lon;
    m->alt = p.alt;
    m->hdg = p.hdg;
    m->pitch = p.pitch;
    m->bank = p.bank;
    m->vn = p.vn;
    m->ve = p.ve;
    m->vu = p.vu;
    if (rnd_range(0, 3) == 0)
        m->kind = (uint8_t)rnd_range(0, 3);
    if (rnd_range(0, 5) == 0)
        m->flags = (uint8_t)(rnd64() & V2_MF_ALL);
    m->lat = (uint32_t)((int64_t)m->lat + rnd_range(-50, 50));
    m->lon += (uint32_t)rnd_range(-50, 50);
    m->alt += rnd_range(-50, 50);
    m->hdg = (uint16_t)(m->hdg + rnd_range(-100, 100));
    m->bank = (int16_t)(m->bank + rnd_range(-100, 100));
    m->vn += rnd_range(-100, 100);
    m->yaw_rate += rnd_range(-3000, 3000);
    m->roll_rate += rnd_range(-3000, 3000);
    if (rnd_range(0, 7) == 0)
        rand_disc(&m->disc);
    if (rnd_range(0, 15) == 0)
        rand_state(m), m->seq = (uint16_t)(base->seq + 1u);
    v2_motion_canon(m);
}

static void test_roundtrip(void)
{
    int i, sent_delta = 0, must_full = 0;
    T_CASE("v2 STATE full records round trip");
    for (i = 0; i < 20000; i++) {
        v2_motion m, got;
        v2_discrete prev;
        uint8_t out[V2_STATE_HEADER + V2_STATE_RECORD_MAX];
        v2_state_writer w;
        v2_state_reader rd;
        v2_state_rec rec;
        int with = rnd_range(0, 1);
        uint32_t handle = (uint32_t)rnd_range(0, (int32_t)V2_HANDLE_MAX);
        uint32_t tref = rnd_range(0, 1) ? (uint32_t)rnd64() : 0;
        rand_state(&m);
        if (tref == 0)
            tref = m.t0 + (uint32_t)rnd_range(-2000, 2000);
        v2_state_begin(&w, out, sizeof out, tref);
        T_EQ_INT(v2_state_put_full(&w, handle, &m, with), 0);
        T_ASSERT(w.len - V2_STATE_HEADER <= V2_STATE_RECORD_MAX);
        T_EQ_INT(v2_state_open(&rd, out, v2_state_end(&w)), 0);
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(rec.handle, handle);
        rand_disc(&prev);
        T_EQ_INT(v2_state_resolve(&rec, NULL, &prev, &got), 0);
        if (!with)
            m.disc = prev;
        if (!same(&got, &m)) {
            t_fail(__FILE__, __LINE__, "full round trip %d differs", i);
            break;
        }
        T_EQ_INT(v2_state_next(&rd, &rec), 0);
    }

    T_CASE("v2 STATE delta records round trip");
    for (i = 0; i < 20000; i++) {
        v2_motion base, m, got;
        uint8_t out[V2_STATE_HEADER + V2_STATE_RECORD_MAX];
        v2_state_writer w;
        v2_state_reader rd;
        v2_state_rec rec;
        int rc, force = rnd_range(0, 1);
        rand_state(&base);
        rand_next(&base, &m);
        v2_state_begin(&w, out, sizeof out, m.t0 - (uint32_t)rnd_range(-100, 3000));
        rc = v2_state_put_delta(&w, 7, &m, &base, force);
        if (rc == -2) {
            must_full++;
            continue;
        }
        T_EQ_INT(rc, 0);
        sent_delta++;
        T_ASSERT(w.len - V2_STATE_HEADER <= V2_STATE_RECORD_MAX);
        T_EQ_INT(v2_state_open(&rd, out, v2_state_end(&w)), 0);
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(rec.delta, 1);
        T_EQ_INT(rec.base_seq, base.seq);
        T_EQ_INT(rec.has_disc, force || !v2_discrete_eq(&m.disc, &base.disc));
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), 0);
        if (!same(&got, &m)) {
            t_fail(__FILE__, __LINE__, "delta round trip %d differs", i);
            break;
        }
    }
    T_ASSERT(sent_delta > 18000);
    T_ASSERT(must_full < 200);

    T_CASE("v2 STATE delta: unused terms and ground");
    {
        v2_motion base, m;
        uint8_t out[64];
        v2_state_writer w;
        v2_state_reader rd;
        v2_state_rec rec;
        cruise(&base);
        m = base;
        m.seq = (uint16_t)(base.seq + 1);
        m.kind = V2_MODEL_STATIC; /* stopping: velocity is not coded */
        m.vn = m.ve = 0;
        m.flags = V2_MF_ON_GROUND;
        v2_state_begin(&w, out, sizeof out, TREF);
        T_EQ_INT(v2_state_put_delta(&w, 2, &m, &base, 0), 0);
        T_EQ_INT(v2_state_open(&rd, out, v2_state_end(&w)), 0);
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(rec.mask, 0);
        {
            v2_motion got;
            T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), 0);
            T_ASSERT(same(&got, &m));
        }
    }
}

/* ---- writer limits ---------------------------------------------------------------- */

static void test_writer(void)
{
    uint8_t out[512];
    v2_state_writer w;
    v2_motion m, b;
    size_t need;
    int i;

    T_CASE("v2 STATE writer limits");
    v2_state_begin(&w, out, 4, TREF);
    T_ASSERT(w.err);
    parked(&m);
    T_EQ_INT(v2_state_put_full(&w, 1, &m, 0), -1);
    T_EQ_INT(v2_state_end(&w), 0);
    v2_state_begin(&w, out, 5, TREF);
    T_EQ_INT(v2_state_end(&w), 0); /* no records */
    need = V2_STATE_HEADER + 20u;
    v2_state_begin(&w, out, need - 1u, TREF);
    T_EQ_INT(v2_state_put_full(&w, 1, &m, 0), -1);
    T_EQ_INT(w.len, V2_STATE_HEADER); /* nothing appended */
    T_EQ_INT(out[4], 0);
    v2_state_begin(&w, out, need, TREF);
    T_EQ_INT(v2_state_put_full(&w, 1, &m, 0), 0);
    T_EQ_INT(v2_state_end(&w), need);
    T_EQ_INT(v2_state_put_full(&w, 1, &m, 0), -1); /* full */
    T_EQ_INT(v2_state_end(&w), need);
    v2_state_begin(&w, out, sizeof out, TREF);
    T_EQ_INT(v2_state_put_full(&w, V2_HANDLE_MAX + 1u, &m, 0), -1);
    T_EQ_INT(v2_state_put_full(&w, V2_HANDLE_MAX, &m, 0), 0);
    m.kind = V2_MODEL_LINEAR; /* LINEAR with nothing else is valid... */
    m.yaw_rate = 1;           /* ...but not with a yaw rate */
    T_EQ_INT(v2_state_put_full(&w, 1, &m, 0), -1);
    T_EQ_INT(w.count, 1);

    T_CASE("v2 STATE writer: at most 255 records");
    {
        static uint8_t big[255u * 8u + 64u];
        parked(&b);
        m = b;
        m.seq = 2;
        m.t0 = TREF;
        v2_state_begin(&w, big, sizeof big, TREF);
        for (i = 0; i < 255; i++)
            T_EQ_INT(v2_state_put_delta(&w, (uint32_t)i, &m, &b, 0), 0);
        T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -1);
        T_EQ_INT(big[4], 255);
    }

    T_CASE("v2 STATE writer: delta needs 1..255 back");
    parked(&b);
    m = b;
    v2_state_begin(&w, out, sizeof out, TREF);
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -2); /* same seq */
    m.seq = (uint16_t)(b.seq + 256u);
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -2);
    m.seq = (uint16_t)(b.seq - 1u);
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -2);
    m.seq = (uint16_t)(b.seq + 255u);
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), 0);
    b.kind = 9;
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -1);
    /* a latitude residual that does not fit 32 bits */
    parked(&b);
    b.lat = 0;
    m = b;
    m.seq = 2;
    m.lat = V2_LAT_MAX;
    T_EQ_INT(v2_state_put_delta(&w, 1, &m, &b, 0), -2);
}

/* ---- malformed input -------------------------------------------------------------- */

/* Decode a whole body: 1 if every record decodes, else 0. */
static int decodes(const uint8_t *p, size_t n)
{
    v2_state_reader rd;
    v2_state_rec rec;
    int r;
    if (v2_state_open(&rd, p, n) != 0)
        return 0;
    while ((r = v2_state_next(&rd, &rec)) == 1) {
    }
    return r == 0;
}

static size_t body_of(const char *name, uint8_t *out, size_t cap)
{
    g_rec r[3];
    v2_state_writer w;
    int n = golden(name, r), i;
    v2_state_begin(&w, out, cap, TREF);
    for (i = 0; i < n; i++) {
        if (r[i].delta)
            v2_state_put_delta(&w, r[i].handle, &r[i].m, &r[i].base, 0);
        else
            v2_state_put_full(&w, r[i].handle, &r[i].m, r[i].with_disc);
    }
    return v2_state_end(&w);
}

static void test_malformed(void)
{
    uint8_t b[256], c[256];
    size_t n, k;
    v2_state_reader rd;
    v2_state_rec rec;

    T_CASE("v2 STATE: header");
    memset(b, 0, sizeof b);
    T_EQ_INT(v2_state_open(&rd, b, 0), -1);
    T_EQ_INT(v2_state_open(&rd, b, 4), -1);
    T_EQ_INT(v2_state_open(&rd, b, 5), -1); /* no records */

    T_CASE("v2 STATE: every truncation is rejected");
    {
        static const char *const names[] = {"parked-full", "parked-full-discrete", "parked-delta", "taxi-full",
                                            "cruise-full", "maneuver-full",        "cruise-delta", "maneuver-delta",
                                            "teleport-full", "paused-full",        "three-records"};
        size_t i;
        for (i = 0; i < sizeof names / sizeof names[0]; i++) {
            n = body_of(names[i], b, sizeof b);
            T_ASSERT(n > 0 && decodes(b, n));
            for (k = 0; k < n; k++)
                if (decodes(b, k))
                    t_fail(__FILE__, __LINE__, "%s truncated to %lu decodes", names[i], (unsigned long)k);
            b[n] = 0;
            T_ASSERT(!decodes(b, n + 1)); /* trailing byte */
            memcpy(c, b, n);
            c[4] = (uint8_t)(c[4] + 1); /* one record more than present */
            T_ASSERT(!decodes(c, n));
        }
    }

    T_CASE("v2 STATE: header byte");
    n = body_of("parked-full", b, sizeof b); /* handle at 5, hdr at 6 */
    memcpy(c, b, n);
    c[6] |= 0x80;
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[6] = (uint8_t)((c[6] & ~3u) | V2_MODEL_LINEAR | V2_REC_PAUSED); /* paused but moving */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[6] |= V2_REC_PAUSED; /* paused STATIC on the ground: fine */
    T_ASSERT(decodes(c, n));

    T_CASE("v2 STATE: varints are minimal and bounded");
    memcpy(c, b, 5);
    c[5] = 0x81; /* handle 1 as two bytes */
    c[6] = 0x00;
    memcpy(c + 7, b + 6, n - 6);
    T_ASSERT(!decodes(c, n + 1));
    c[5] = 0x80; /* handle 0x200000: 4 bytes, over the limit */
    c[6] = 0x80;
    {
        uint8_t d[300];
        memcpy(d, b, 5);
        d[5] = 0x80;
        d[6] = 0x80;
        d[7] = 0x80;
        d[8] = 0x01;
        memcpy(d + 9, b + 6, n - 6);
        T_ASSERT(!decodes(d, n + 3));
        d[8] = 0x00; /* non-minimal */
        T_ASSERT(!decodes(d, n + 3));
        /* 0x1fffff in 3 bytes is fine */
        memcpy(d, b, 5);
        d[5] = 0xff;
        d[6] = 0xff;
        d[7] = 0x7f;
        memcpy(d + 8, b + 6, n - 6);
        T_ASSERT(decodes(d, n + 2));
    }

    T_CASE("v2 STATE: full record values");
    /* parked-full: t0 at 9, lat 10..13, lon 14..17, alt 18..20, hdg 21..22, pitch 23, bank 24 */
    memcpy(c, b, n);
    c[13] = 0x80; /* lat > 2^31 */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[18] = 0x00;
    c[19] = 0x00;
    c[20] = 0x80; /* altitude -2^23 < -1500 m */
    T_ASSERT(!decodes(c, n));
    {
        uint8_t d[300];
        memcpy(d, b, 23);
        d[23] = 0x80; /* pitch zz 65536 = 32768: over int16 */
        d[24] = 0x80;
        d[25] = 0x04;
        d[26] = 0x00;
        T_ASSERT(!decodes(d, 27));
        d[24] = 0xfe; /* zz 65535 = -32768: fine */
        d[25] = 0x03;
        d[23] = 0xff;
        T_ASSERT(decodes(d, 27));
    }
    n = body_of("cruise-full", b, sizeof b);
    /* cruise-full: pitch at 23..24, bank 25, vn 26..28 (zz 30000) */
    T_EQ_INT(b[26], 0xb0);
    memcpy(c, b, n);
    c[26] = 0x80; /* vn 120000: the limit */
    c[27] = 0xd3;
    c[28] = 0x0e;
    T_ASSERT(decodes(c, n));
    c[26] = 0x82; /* vn 120001 */
    T_ASSERT(!decodes(c, n));

    T_CASE("v2 STATE: discrete block");
    n = body_of("parked-full-discrete", b, sizeof b); /* block in the last 6 bytes */
    memcpy(c, b, n);
    c[n - 1] |= 0x40; /* xpdr bit 14 */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[n - 1] = (uint8_t)((c[n - 1] & 0x0f) | 0x30); /* mode 3 */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[n - 5] = 0x08; /* unknown config bit */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[n - 4] = 101; /* flaps > 100 */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[n - 4] = 100;
    c[n - 6] = 0xff; /* every light */
    c[n - 3] = 0xff; /* every engine */
    T_ASSERT(decodes(c, n));

    T_CASE("v2 STATE: delta records");
    n = body_of("cruise-delta", b, sizeof b); /* handle 5, hdr 6, seq 7-8, back 9, t0 10, mask 11, res 12.. */
    T_EQ_INT(b[9], 3);
    memcpy(c, b, n);
    c[9] = 0; /* back 0 */
    T_ASSERT(!decodes(c, n));
    memcpy(c, b, n);
    c[12] = 0x00; /* zero residual (lat) */
    T_ASSERT(!decodes(c, n));
    {
        uint8_t d[64];
        size_t dn = 0;
        memcpy(d, b, 11);
        dn = 11;
        d[dn++] = 0x80 | 0x01; /* mask = lat | yaw (bit 9) */
        d[dn++] = 0x04;
        d[dn++] = 0x0e; /* lat +7 */
        d[dn++] = 0x02; /* yaw +1 */
        T_ASSERT(!decodes(d, dn));
        d[6] = (uint8_t)((d[6] & ~3u) | V2_MODEL_TURN); /* a TURN record may */
        T_ASSERT(decodes(d, dn));
    }
    {
        /* vu on the ground is not coded */
        uint8_t d[64];
        size_t dn;
        memcpy(d, b, 11);
        d[6] |= V2_REC_ON_GROUND;
        dn = 11;
        d[dn++] = 0x80; /* mask = vu (bit 8) */
        d[dn++] = 0x02;
        d[dn++] = 0x02;
        T_ASSERT(!decodes(d, dn));
        d[6] = (uint8_t)(d[6] & ~V2_REC_ON_GROUND);
        T_ASSERT(decodes(d, dn));
        /* angle residuals must be wrapped into 16 bits */
        dn = 11;
        d[dn++] = 0x08; /* mask = hdg */
        d[dn++] = 0x80; /* zz 65536 = +32768 */
        d[dn++] = 0x80;
        d[dn++] = 0x04;
        T_ASSERT(!decodes(d, dn));
        dn = 11;
        d[dn++] = 0x08;
        d[dn++] = 0xff; /* zz 65535 = -32768 */
        d[dn++] = 0xff;
        d[dn++] = 0x03;
        T_ASSERT(decodes(d, dn));
    }

    T_CASE("v2 STATE resolve: baselines and results");
    {
        g_rec r[3];
        v2_motion got, base;
        golden("cruise-delta", r);
        n = body_of("cruise-delta", b, sizeof b);
        v2_state_open(&rd, b, n);
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(v2_state_resolve(&rec, NULL, NULL, &got), -1);
        base = r[0].base;
        base.seq++;
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), -1);
        base = r[0].base;
        base.kind = 7;
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), -1);
        base = r[0].base;
        base.lat = V2_LAT_MAX - 3; /* +7 would pass the pole */
        base.vn = 0;
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), -1);
        base = r[0].base;
        base.vn = V2_VEL_H_MAX; /* - 40 is fine */
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), 0);
        base.vn = -V2_VEL_H_MAX; /* - 40 is out of range */
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), -1);
        base = r[0].base;
        base.alt = V2_ALT_MAX;
        T_EQ_INT(v2_state_resolve(&rec, &base, NULL, &got), 0);
        T_EQ_INT(got.alt, V2_ALT_MAX);
        {
            /* an altitude residual past the limit */
            uint8_t d[32];
            v2_state_reader r2;
            v2_state_rec rec2;
            memcpy(d, b, 11);
            d[11] = 0x04; /* mask = alt */
            d[12] = 0x02; /* +1 */
            T_EQ_INT(v2_state_open(&r2, d, 13), 0);
            T_EQ_INT(v2_state_next(&r2, &rec2), 1);
            T_EQ_INT(v2_state_resolve(&rec2, &base, NULL, &got), -1);
            base.alt = V2_ALT_MAX - 1;
            T_EQ_INT(v2_state_resolve(&rec2, &base, NULL, &got), 0);
            T_EQ_INT(got.alt, V2_ALT_MAX);
        }
    }
    {
        /* full record without discrete: previous or zero */
        v2_motion got;
        v2_discrete prev;
        n = body_of("cruise-full", b, sizeof b);
        v2_state_open(&rd, b, n);
        T_EQ_INT(v2_state_next(&rd, &rec), 1);
        T_EQ_INT(rec.has_disc, 0);
        memset(&prev, 0, sizeof prev);
        prev.flaps = 30;
        T_EQ_INT(v2_state_resolve(&rec, NULL, &prev, &got), 0);
        T_EQ_INT(got.disc.flaps, 30);
        T_EQ_INT(v2_state_resolve(&rec, NULL, NULL, &got), 0);
        T_EQ_INT(got.disc.flaps, 0);
    }
}

/* ---- DEMAND ---------------------------------------------------------------------- */

static void test_demand_body(void)
{
    uint8_t out[512], c[64];
    v2_demand_writer w;
    v2_demand_reader rd;
    v2_demand d, g;
    uint32_t h;
    size_t n, k;
    int i;

    T_CASE("v2 DEMAND round trips");
    for (i = 0; i < 5000; i++) {
        uint32_t hh = (uint32_t)rnd_range(0, (int32_t)V2_HANDLE_MAX);
        v2_demand_default(rnd_range(0, 5), (uint32_t)rnd64(), &d);
        if (rnd_range(0, 3) == 0)
            v2_demand_atc((uint32_t)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64(), &d);
        d.seq = (uint16_t)rnd64();
        if (rnd_range(0, 1)) {
            d.ceiling_mhz = (uint32_t)rnd_range(1, (int32_t)V2_CEILING_MAX_MHZ);
            d.pos_cm = (uint32_t)rnd_range(1, (int32_t)V2_POS_BUDGET_MAX_CM);
            d.att = (uint32_t)rnd_range(0, 32768);
            d.refresh_ms = (uint32_t)rnd_range((int32_t)V2_REFRESH_MIN_MS, (int32_t)V2_REFRESH_MAX_MS);
            d.tier = (uint8_t)rnd_range(0, V2_TIER_COUNT - 1);
        }
        v2_demand_begin(&w, out, sizeof out);
        T_EQ_INT(v2_demand_put(&w, hh, &d), 0);
        n = v2_demand_end(&w);
        T_EQ_INT(v2_demand_open(&rd, out, n), 0);
        T_EQ_INT(v2_demand_next(&rd, &h, &g), 1);
        T_EQ_INT(h, hh);
        T_ASSERT(same_demand(&d, &g));
        T_EQ_INT(v2_demand_next(&rd, &h, &g), 0);
        if (i < 200)
            for (k = 1; k < n; k++) {
                int r = 0;
                if (v2_demand_open(&rd, out, k) == 0)
                    while ((r = v2_demand_next(&rd, &h, &g)) == 1) {
                    }
                T_ASSERT(r != 0 || v2_demand_open(&rd, out, k) != 0);
            }
    }

    T_CASE("v2 DEMAND writer limits and invalid demands");
    v2_demand_begin(&w, out, 0);
    T_ASSERT(w.err);
    T_EQ_INT(v2_demand_end(&w), 0);
    v2_demand_begin(&w, out, sizeof out);
    T_EQ_INT(v2_demand_end(&w), 0);
    v2_demand_default(V2_TIER_A, 0, &d);
    d.ceiling_mhz = 0;
    T_EQ_INT(v2_demand_put(&w, 1, &d), -1);
    v2_demand_default(V2_TIER_A, 0, &d);
    T_EQ_INT(v2_demand_put(&w, V2_HANDLE_MAX + 1u, &d), -1);
    T_EQ_INT(v2_demand_put(&w, 1, &d), 0);
    n = v2_demand_end(&w);
    v2_demand_begin(&w, out, n - 1u);
    T_EQ_INT(v2_demand_put(&w, 1, &d), -1);
    T_EQ_INT(w.len, 1);
    {
        static uint8_t big[255u * 24u];
        v2_demand_begin(&w, big, sizeof big);
        for (i = 0; i < 255; i++)
            T_EQ_INT(v2_demand_put(&w, 1, &d), 0);
        T_EQ_INT(v2_demand_put(&w, 1, &d), -1);
    }

    T_CASE("v2 DEMAND malformed");
    T_EQ_INT(v2_demand_open(&rd, out, 0), -1);
    c[0] = 0;
    T_EQ_INT(v2_demand_open(&rd, c, 1), -1);
    v2_demand_begin(&w, out, sizeof out);
    v2_demand_default(V2_TIER_B, 0, &d);
    v2_demand_put(&w, 1, &d); /* handle 1, seq 2 bytes, tier at 4, flags at 5, ceiling from 6 */
    n = v2_demand_end(&w);
    memcpy(c, out, n);
    c[4] = V2_TIER_COUNT;
    v2_demand_open(&rd, c, n);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), -1);
    memcpy(c, out, n);
    c[5] = 0x02;
    v2_demand_open(&rd, c, n);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), -1);
    memcpy(c, out, n);
    c[n] = 0; /* trailing byte */
    v2_demand_open(&rd, c, n + 1u);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), 1);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), -1);
    memcpy(c, out, n);
    c[0] = 2; /* claims two */
    v2_demand_open(&rd, c, n);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), 1);
    T_EQ_INT(v2_demand_next(&rd, &h, &g), -1);
}

/* ---- baselines ------------------------------------------------------------------- */

static void test_hist(void)
{
    v2_hist h;
    v2_motion m;
    int i;
    T_CASE("v2 hist keeps the last 8");
    v2_hist_init(&h);
    T_ASSERT(v2_hist_newest(&h) == NULL);
    T_ASSERT(v2_hist_find(&h, 0) == NULL);
    parked(&m);
    for (i = 1; i <= 12; i++) {
        m.seq = (uint16_t)(65530 + i); /* crosses the seq wrap */
        m.alt = i;
        v2_hist_put(&h, &m);
        T_EQ_INT(v2_hist_newest(&h)->seq, m.seq);
    }
    T_EQ_INT(h.n, 8);
    for (i = 1; i <= 12; i++) {
        const v2_motion *f = v2_hist_find(&h, (uint16_t)(65530 + i));
        if (i <= 4)
            T_ASSERT(f == NULL);
        else
            T_ASSERT(f != NULL && f->alt == i);
    }
    m.seq = (uint16_t)(65530 + 7); /* replace in place */
    m.alt = 700;
    v2_hist_put(&h, &m);
    T_EQ_INT(h.n, 8);
    T_EQ_INT(v2_hist_find(&h, m.seq)->alt, 700);
    T_EQ_INT(v2_hist_newest(&h)->seq, (uint16_t)(65530 + 12));
    T_ASSERT(v2_hist_find(&h, (uint16_t)(65530 + 5)) != NULL);
}

/* ---- latest-state reliability ------------------------------------------------------ */

/* A naive reference: every record kept forever. */
#define REF_MAX 4096
typedef struct {
    uint64_t pkt;
    int slot, seq, live;
} ref_rec;
typedef struct {
    int newest, have_newest, acked, have_acked, in_flight, needs;
    uint64_t pkt;
} ref_ent;

static void test_lsr(void)
{
    v2_lsr l;
    v2_lsr_entry ent[4];
    v2_lsr_rec ring[8];
    uint16_t seq;

    T_CASE("v2 lsr: send, ack");
    v2_lsr_init(&l, ent, 4, ring, 8);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 0);
    T_EQ_INT(v2_lsr_acked_seq(&l, 0, &seq), 0);
    T_EQ_INT(v2_lsr_sent(&l, 0, 1), -1); /* nothing to send */
    T_EQ_INT(v2_lsr_new_state(&l, 0, 10), 0);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 1);
    T_EQ_INT(v2_lsr_sent(&l, 0, 1), 0);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 0);
    v2_lsr_acked(&l, 1);
    T_EQ_INT(v2_lsr_acked_seq(&l, 0, &seq), 1);
    T_EQ_INT(seq, 10);
    T_EQ_INT(l.len, 0);

    T_CASE("v2 lsr: loss of the newest resends it; of an older one does not");
    T_EQ_INT(v2_lsr_new_state(&l, 0, 11), 0);
    T_EQ_INT(v2_lsr_sent(&l, 0, 2), 0);
    v2_lsr_lost(&l, 2);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 1);
    T_EQ_INT(v2_lsr_sent(&l, 0, 3), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 12), 0); /* superseded while in flight */
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 1);
    T_EQ_INT(v2_lsr_sent(&l, 0, 4), 0);
    v2_lsr_lost(&l, 3); /* carried 11: older than the newest, never resent */
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 0);
    v2_lsr_acked(&l, 4);
    T_EQ_INT(v2_lsr_acked_seq(&l, 0, &seq), 1);
    T_EQ_INT(seq, 12);
    T_EQ_INT(l.len, 0);

    T_CASE("v2 lsr: a late ack of an older packet");
    T_EQ_INT(v2_lsr_new_state(&l, 1, 5), 0);
    T_EQ_INT(v2_lsr_sent(&l, 1, 5), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 1, 6), 0);
    T_EQ_INT(v2_lsr_sent(&l, 1, 6), 0);
    v2_lsr_acked(&l, 5);
    T_EQ_INT(v2_lsr_acked_seq(&l, 1, &seq), 1);
    T_EQ_INT(seq, 5);
    T_EQ_INT(v2_lsr_needs_send(&l, 1), 0); /* 6 is still in flight */
    v2_lsr_lost(&l, 6);
    T_EQ_INT(v2_lsr_needs_send(&l, 1), 1);
    T_EQ_INT(v2_lsr_sent(&l, 1, 7), 0);
    v2_lsr_acked(&l, 7);
    T_EQ_INT(v2_lsr_acked_seq(&l, 1, &seq), 1);
    T_EQ_INT(seq, 6);
    v2_lsr_acked(&l, 7); /* duplicate: no effect */
    v2_lsr_lost(&l, 99); /* unknown: no effect */
    T_EQ_INT(v2_lsr_needs_send(&l, 1), 0);

    T_CASE("v2 lsr: several slots in one packet, packet order");
    T_EQ_INT(v2_lsr_new_state(&l, 2, 1), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 3, 1), 0);
    T_EQ_INT(v2_lsr_sent(&l, 2, 10), 0);
    T_EQ_INT(v2_lsr_sent(&l, 3, 10), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 13), 0);
    T_EQ_INT(v2_lsr_sent(&l, 0, 9), -1); /* packet numbers only rise */
    T_EQ_INT(v2_lsr_sent(&l, 0, 11), 0);
    v2_lsr_lost(&l, 10);
    T_EQ_INT(v2_lsr_needs_send(&l, 2), 1);
    T_EQ_INT(v2_lsr_needs_send(&l, 3), 1);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 0);

    T_CASE("v2 lsr: bad slots, old seqs, clear");
    T_EQ_INT(v2_lsr_new_state(&l, 4, 1), -1);
    T_EQ_INT(v2_lsr_sent(&l, 4, 100), -1);
    T_EQ_INT(v2_lsr_needs_send(&l, 4), 0);
    T_EQ_INT(v2_lsr_acked_seq(&l, 4, &seq), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 13), -1);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 12), -1);
    v2_lsr_clear(&l, 4); /* no-op */
    v2_lsr_clear(&l, 0);
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 0);
    T_EQ_INT(v2_lsr_acked_seq(&l, 0, &seq), 0);
    v2_lsr_acked(&l, 11); /* its record was dropped by clear */
    T_EQ_INT(v2_lsr_acked_seq(&l, 0, &seq), 0);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 1), 0); /* a fresh aircraft */

    T_CASE("v2 lsr: ring overflow counts as loss");
    v2_lsr_init(&l, ent, 4, ring, 2);
    v2_lsr_new_state(&l, 0, 1);
    v2_lsr_sent(&l, 0, 1);
    v2_lsr_new_state(&l, 1, 1);
    v2_lsr_sent(&l, 1, 2);
    v2_lsr_new_state(&l, 2, 1);
    v2_lsr_sent(&l, 2, 3); /* evicts packet 1 */
    T_EQ_INT(v2_lsr_needs_send(&l, 0), 1);
    T_EQ_INT(l.len, 2);
    v2_lsr_init(&l, ent, 4, ring, 0);
    v2_lsr_new_state(&l, 0, 1);
    T_EQ_INT(v2_lsr_sent(&l, 0, 1), -1);
    v2_lsr_init(&l, NULL, 0, ring, 8);
    T_EQ_INT(v2_lsr_new_state(&l, 0, 1), -1);

    T_CASE("v2 lsr against a naive reference");
    {
        static ref_rec rr[REF_MAX];
        ref_ent re[4];
        v2_lsr_rec big[REF_MAX];
        int nr = 0, op, s, bad = 0;
        uint64_t pkt = 100;
        uint16_t nseq[4] = {0, 0, 0, 0};
        v2_lsr_init(&l, ent, 4, big, REF_MAX);
        memset(re, 0, sizeof re);
        for (op = 0; op < 3000 && nr < REF_MAX - 8; op++) {
            int what = rnd_range(0, 9);
            s = rnd_range(0, 3);
            if (what <= 2) {
                nseq[s] = (uint16_t)(nseq[s] + 1);
                T_EQ_INT(v2_lsr_new_state(&l, (size_t)s, nseq[s]), 0);
                re[s].newest = nseq[s];
                re[s].have_newest = 1;
                re[s].needs = 1;
                re[s].in_flight = 0;
            } else if (what <= 5) {
                int k, any = 0;
                pkt++;
                for (k = 0; k < 4; k++) {
                    if (!re[k].have_newest || (!re[k].needs && rnd_range(0, 3) != 0))
                        continue;
                    T_EQ_INT(v2_lsr_sent(&l, (size_t)k, pkt), 0);
                    rr[nr].pkt = pkt;
                    rr[nr].slot = k;
                    rr[nr].seq = re[k].newest;
                    rr[nr].live = 1;
                    nr++;
                    re[k].in_flight = 1;
                    re[k].needs = 0;
                    re[k].pkt = pkt;
                    any = 1;
                }
                (void)any;
            } else if (nr > 0) {
                /* resolve a random earlier packet */
                uint64_t p = rr[rnd_range(0, nr - 1)].pkt;
                int k, ack = what <= 7;
                if (ack)
                    v2_lsr_acked(&l, p);
                else
                    v2_lsr_lost(&l, p);
                for (k = 0; k < nr; k++) {
                    ref_ent *e;
                    if (!rr[k].live || rr[k].pkt != p)
                        continue;
                    rr[k].live = 0;
                    e = &re[rr[k].slot];
                    if (ack) {
                        if (!e->have_acked || (int16_t)(uint16_t)(rr[k].seq - e->acked) > 0) {
                            e->acked = rr[k].seq;
                            e->have_acked = 1;
                        }
                        if (e->newest == rr[k].seq) {
                            e->in_flight = 0;
                            e->needs = 0;
                        }
                    } else if (e->in_flight && e->newest == rr[k].seq && e->pkt == p) {
                        e->in_flight = 0;
                        e->needs = 1;
                    }
                }
            }
            for (s = 0; s < 4; s++) {
                int has = v2_lsr_acked_seq(&l, (size_t)s, &seq);
                if (v2_lsr_needs_send(&l, (size_t)s) != re[s].needs || has != re[s].have_acked ||
                    (has && seq != re[s].acked))
                    bad++;
            }
        }
        T_EQ_INT(bad, 0);
    }
}

void suite_v2_state(void)
{
    test_golden();
    test_roundtrip();
    test_writer();
    test_malformed();
    test_demand_body();
    test_hist();
    test_lsr();
}
