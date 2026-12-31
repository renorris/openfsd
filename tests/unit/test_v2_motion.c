/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 motion model: helpers, the normative model against a floating-point
 * reference of the spec, distances, convergence and the conformance vectors
 * in tests/fixtures/v2/motion/model.tsv (bit for bit). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2_vectors.h"

#include "core/slice.h"
#include "v2/motion.h"
#include "v2/sintab.h"

#define PI_D 3.14159265358979323846
#define CIRC_D 4003017359.0

static unsigned long long g_rng = 0x2545F4914F6CDD1Dull;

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

/* ---- helpers ---------------------------------------------------------------------- */

static void test_arith(void)
{
    T_CASE("v2 time_diff");
    T_EQ_INT(v2_time_diff(5, 3), 2);
    T_EQ_INT(v2_time_diff(3, 5), -2);
    T_EQ_INT(v2_time_diff(2, 0xfffffffeu), 4); /* across the wrap */
    T_EQ_INT(v2_time_diff(0xfffffffeu, 2), -4);
    T_EQ_INT(v2_time_diff(0x80000000u, 0), INT32_MIN);
    T_EQ_INT(v2_time_diff(0x7fffffffu, 0), INT32_MAX);
    T_EQ_INT(v2_time_diff(0, 0), 0);

    T_CASE("v2 seq_diff");
    T_EQ_INT(v2_seq_diff(1, 65535), 2);
    T_EQ_INT(v2_seq_diff(65535, 1), -2);
    T_EQ_INT(v2_seq_diff(0x8000, 0), -32768);
    T_EQ_INT(v2_seq_diff(0x7fff, 0), 32767);
    T_EQ_INT(v2_ang16_diff(10, 65530), 16);
    T_EQ_INT(v2_lon_diff(5, 0xfffffffbu), 10);

    T_CASE("v2 rdiv rounds half away from zero");
    T_EQ_INT(v2_rdiv(5, 2), 3);
    T_EQ_INT(v2_rdiv(-5, 2), -3);
    T_EQ_INT(v2_rdiv(4, 3), 1);
    T_EQ_INT(v2_rdiv(-4, 3), -1);
    T_EQ_INT(v2_rdiv(5, 3), 2);
    T_EQ_INT(v2_rdiv(-5, 3), -2);
    T_EQ_INT(v2_rdiv(0, 7), 0);
    T_EQ_INT(v2_rdiv(INT64_MAX, 1), INT64_MAX);
    T_EQ_INT(v2_rdiv(INT64_MIN + 1, 2), (INT64_MIN + 1) / 2 - 1);
    T_EQ_INT(v2_rdiv(INT64_MAX, INT64_MAX), 1);
    {
        int i;
        for (i = 0; i < 20000; i++) {
            int64_t a = (int64_t)(rnd64() >> 2) - (INT64_C(1) << 61), b = (int64_t)(rnd64() % 100000u) + 1;
            int64_t got = v2_rdiv(a, b), r = a - got * b, r2 = r < 0 ? -2 * r : 2 * r;
            /* nearest; a tie goes away from zero (the remainder opposes a) */
            if (r2 > b || (r2 == b && ((a > 0 && r > 0) || (a < 0 && r < 0))))
                t_fail(__FILE__, __LINE__, "rdiv(%lld, %lld) = %lld", (long long)a, (long long)b, (long long)got);
        }
    }

    T_CASE("v2 isqrt");
    T_EQ_INT(v2_isqrt(0), 0);
    T_EQ_INT(v2_isqrt(1), 1);
    T_EQ_INT(v2_isqrt(3), 1);
    T_EQ_INT(v2_isqrt(4), 2);
    T_ASSERT(v2_isqrt(UINT64_MAX) == 4294967295u);
    T_ASSERT(v2_isqrt((UINT64_C(1) << 62)) == (UINT64_C(1) << 31));
    {
        int i;
        for (i = 0; i < 20000; i++) {
            uint64_t x = rnd64() >> (rnd64() % 64u), r = v2_isqrt(x);
            if (!(r * r <= x && (r + 1u) * (r + 1u) > x))
                t_fail(__FILE__, __LINE__, "isqrt(%llu) = %llu", (unsigned long long)x, (unsigned long long)r);
        }
    }
}

static void test_trig(void)
{
    int i, bad = 0;
    long long sum = 0;
    T_CASE("v2 sine table matches its formula");
    for (i = 0; i <= 1024; i++) {
        double want = sin((double)i * PI_D / 2048.0) * 1073741824.0;
        sum += V2_SIN_Q30[i];
        if (fabs((double)V2_SIN_Q30[i] - want) > 0.5 + 1e-6)
            bad++;
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(sum == 700507575845LL);
    T_EQ_INT(V2_SIN_Q30[0], 0);
    T_EQ_INT(V2_SIN_Q30[1024], 1073741824);

    T_CASE("v2 sin/cos exact points and symmetry");
    T_EQ_INT(v2_sin(0), 0);
    T_EQ_INT(v2_sin(0x40000000u), 1073741824);
    T_EQ_INT(v2_sin(0x80000000u), 0);
    T_EQ_INT(v2_sin(0xC0000000u), -1073741824);
    T_EQ_INT(v2_cos(0), 1073741824);
    T_EQ_INT(v2_cos(0x80000000u), -1073741824);
    for (i = 0; i < 50000; i++) {
        uint32_t a = (uint32_t)rnd64();
        double r = (double)a * 2.0 * PI_D / 4294967296.0;
        int32_t s = v2_sin(a), c = v2_cos(a);
        if (fabs((double)s - sin(r) * 1073741824.0) > 320.0 || fabs((double)c - cos(r) * 1073741824.0) > 320.0)
            t_fail(__FILE__, __LINE__, "sin/cos(%u) = %d/%d", a, s, c);
        if (v2_sin(0u - a) != -s && a != 0x80000000u)
            t_fail(__FILE__, __LINE__, "sin not odd at %u", a);
        if (v2_sin(0x80000000u - a) != s)
            t_fail(__FILE__, __LINE__, "sin(pi - x) at %u", a);
    }
}

/* ---- validity and canonical form --------------------------------------------- */

static void base_state(v2_motion *m)
{
    memset(m, 0, sizeof *m);
    m->t0 = 1000;
    m->kind = V2_MODEL_LINEAR;
    m->lat = 0x5d3ad8f0u; /* about 40.6 N */
    m->lon = 0xcb85ab35u; /* about 73.8 W */
    m->alt = 300000;
    m->hdg = 16384;
    m->vn = 0;
    m->ve = 20000;
}

static void test_valid(void)
{
    v2_motion m, c;
    T_CASE("v2 motion_valid and canon");
    base_state(&m);
    T_ASSERT(v2_motion_valid(&m));
    c = m;
    c.kind = 4;
    T_ASSERT(!v2_motion_valid(&c));
    c = m;
    c.flags = 0x08;
    T_ASSERT(!v2_motion_valid(&c));
    c = m;
    c.flags = V2_MF_PAUSED;
    T_ASSERT(!v2_motion_valid(&c)); /* paused needs STATIC */
    c.kind = V2_MODEL_STATIC;
    T_ASSERT(!v2_motion_valid(&c)); /* STATIC needs zero velocity */
    v2_motion_canon(&c);
    T_ASSERT(v2_motion_valid(&c) && c.ve == 0);
    c = m;
    c.lat = V2_LAT_MAX + 1u;
    T_ASSERT(!v2_motion_valid(&c));
    c.lat = V2_LAT_MAX;
    T_ASSERT(v2_motion_valid(&c));
    c = m;
    c.alt = V2_ALT_MAX + 1;
    T_ASSERT(!v2_motion_valid(&c));
    c.alt = V2_ALT_MIN - 1;
    T_ASSERT(!v2_motion_valid(&c));
    c = m;
    c.vn = V2_VEL_H_MAX + 1;
    T_ASSERT(!v2_motion_valid(&c));
    v2_motion_canon(&c);
    T_EQ_INT(c.vn, V2_VEL_H_MAX);
    c = m;
    c.yaw_rate = 5;
    T_ASSERT(!v2_motion_valid(&c)); /* LINEAR has no yaw */
    c.kind = V2_MODEL_TURN;
    T_ASSERT(v2_motion_valid(&c));
    c.acc_along = 3;
    T_ASSERT(!v2_motion_valid(&c));
    c.kind = V2_MODEL_FULL;
    T_ASSERT(v2_motion_valid(&c));
    c.roll_rate = V2_RATE_MAX + 1;
    T_ASSERT(!v2_motion_valid(&c));
    c = m;
    c.flags = V2_MF_ON_GROUND;
    c.vu = 1;
    T_ASSERT(!v2_motion_valid(&c));
    v2_motion_canon(&c);
    T_ASSERT(c.vu == 0 && v2_motion_valid(&c));
    c = m;
    c.disc.flaps = 101;
    T_ASSERT(!v2_motion_valid(&c));
    c.disc.flaps = 100;
    c.disc.xpdr_code = 07777;
    c.disc.xpdr_mode = V2_XPDR_IDENT;
    c.disc.config = V2_CFG_ALL;
    T_ASSERT(v2_motion_valid(&c));
    c.disc.xpdr_code = 010000;
    T_ASSERT(!v2_motion_valid(&c));
    c.disc.xpdr_code = 0;
    c.disc.xpdr_mode = 3;
    T_ASSERT(!v2_motion_valid(&c));
    c.disc.xpdr_mode = 0;
    c.disc.config = 0x08;
    T_ASSERT(!v2_motion_valid(&c));
    v2_motion_canon(&c);
    T_ASSERT(v2_motion_valid(&c));

    T_CASE("v2 canon makes every state valid");
    {
        int i;
        for (i = 0; i < 5000; i++) {
            unsigned k;
            unsigned char *p = (unsigned char *)&c;
            for (k = 0; k < sizeof c; k++)
                p[k] = (unsigned char)rnd64();
            v2_motion_canon(&c);
            if (!v2_motion_valid(&c))
                t_fail(__FILE__, __LINE__, "canon left an invalid state");
        }
    }
}

/* ---- the model against a real-number reference of the spec --------------- */

typedef struct {
    double lat, lon, alt, hdg, pitch, bank, vn, ve, vu;
} refpose;

static void ref_rot(double n, double e, double a, double *on, double *oe)
{
    *on = n * cos(a) - e * sin(a);
    *oe = n * sin(a) + e * cos(a);
}

/* Displacement (cm) of velocity v turning at w rad/s over t s, by the chord. */
static void ref_turn(double vn, double ve, double w, double t, double *dn, double *de)
{
    double th = w * t, k = fabs(th) < 1e-12 ? t : 2.0 * sin(th / 2.0) / w, rn, re;
    ref_rot(vn, ve, th / 2.0, &rn, &re);
    *dn += k * rn;
    *de += k * re;
}

static void ref_model(const v2_motion *m, uint32_t now, refpose *o)
{
    int kind = m->kind, ground = (m->flags & V2_MF_ON_GROUND) != 0;
    double dt = (double)v2_time_diff(now, m->t0), d1, dy, w, vn = m->vn, ve = m->ve, dn = 0, de = 0;
    double dlat, lat, mid, c;
    if (dt < 0)
        dt = 0;
    if (dt > V2_HORIZON_MS)
        dt = V2_HORIZON_MS;
    dt /= 1000.0;
    o->lat = m->lat;
    o->lon = m->lon;
    o->alt = m->alt;
    o->hdg = m->hdg;
    o->pitch = m->pitch;
    o->bank = m->bank;
    o->vn = o->ve = o->vu = 0;
    if (kind == V2_MODEL_STATIC)
        return;
    d1 = kind == V2_MODEL_FULL ? (dt < 1.0 ? dt : 1.0) : 0;
    dy = kind >= V2_MODEL_TURN ? (dt < 180.0 ? dt : 180.0) : 0;
    w = kind >= V2_MODEL_TURN ? (double)m->yaw_rate * 2.0 * PI_D / 524288.0 : 0;
    if (d1 > 0) {
        double un, ue, h = sqrt(vn * vn + ve * ve), a = m->acc_along, rn, re, th = w * d1;
        if (h >= 100.0) {
            un = vn / h;
            ue = ve / h;
        } else {
            un = cos(m->hdg * 2.0 * PI_D / 65536.0);
            ue = sin(m->hdg * 2.0 * PI_D / 65536.0);
        }
        ref_turn(vn, ve, w, d1, &dn, &de);
        ref_rot(un, ue, th / 2.0, &rn, &re);
        dn += 0.5 * a * d1 * d1 * rn;
        de += 0.5 * a * d1 * d1 * re;
        ref_rot(vn + a * d1 * un, ve + a * d1 * ue, th, &vn, &ve);
    }
    if (dy > d1) {
        ref_turn(vn, ve, w, dy - d1, &dn, &de);
        ref_rot(vn, ve, w * (dy - d1), &vn, &ve);
    }
    {
        double used = dy > d1 ? dy : d1;
        dn += vn * (dt - used);
        de += ve * (dt - used);
    }
    dlat = dn * 4294967296.0 / CIRC_D;
    lat = m->lat + dlat;
    lat = lat < 0 ? 0 : lat > 2147483648.0 ? 2147483648.0 : lat;
    mid = m->lat + dlat / 2.0;
    mid = mid < 0 ? 0 : mid > 2147483648.0 ? 2147483648.0 : mid;
    c = cos((mid - 1073741824.0) * 2.0 * PI_D / 4294967296.0);
    if (c < 1.0 / 1024.0)
        c = 1.0 / 1024.0;
    o->lat = lat;
    o->lon = m->lon + de * 4294967296.0 / (CIRC_D * c);
    o->vn = vn;
    o->ve = ve;
    if (!ground) {
        o->alt = m->alt + m->vu * dt + (kind == V2_MODEL_FULL ? m->acc_vert * (d1 * d1 / 2.0 + d1 * (dt - d1)) : 0);
        o->vu = m->vu + (kind == V2_MODEL_FULL ? m->acc_vert * d1 : 0);
    }
    o->hdg = m->hdg + (kind >= V2_MODEL_TURN ? m->yaw_rate * dy / 8.0 : 0);
    if (kind == V2_MODEL_FULL) {
        o->pitch = m->pitch + m->pitch_rate * d1 / 8.0;
        o->bank = m->bank + m->roll_rate * d1 / 8.0;
    }
}

static double wrapd(double d, double period)
{
    d = fmod(d, period);
    if (d > period / 2)
        d -= period;
    if (d < -period / 2)
        d += period;
    return d;
}

static void random_state(v2_motion *m)
{
    memset(m, 0, sizeof *m);
    m->t0 = (uint32_t)rnd64();
    m->kind = (uint8_t)(rnd64() % 4u);
    m->flags = (uint8_t)(rnd64() % 4u == 0 ? V2_MF_ON_GROUND : 0);
    m->lat = (uint32_t)rnd_range(0x0b000000, 0x75000000); /* +-75 degrees */
    if (rnd64() % 16u == 0)
        m->lat = (uint32_t)rnd_range(0, (int32_t)0x7fffffff) + (uint32_t)(rnd64() % 2u);
    m->lon = (uint32_t)rnd64();
    m->alt = rnd_range(V2_ALT_MIN, V2_ALT_MAX);
    m->hdg = (uint16_t)rnd64();
    m->pitch = (int16_t)rnd_range(-32768, 32767);
    m->bank = (int16_t)rnd_range(-32768, 32767);
    if (rnd64() % 3u == 0) { /* everything at its limits */
        m->vn = rnd64() % 2u ? V2_VEL_H_MAX : -V2_VEL_H_MAX;
        m->ve = rnd64() % 2u ? V2_VEL_H_MAX : -V2_VEL_H_MAX;
        m->vu = rnd64() % 2u ? V2_VEL_V_MAX : -V2_VEL_V_MAX;
        m->yaw_rate = rnd64() % 2u ? V2_RATE_MAX : -V2_RATE_MAX;
        m->acc_along = rnd64() % 2u ? V2_ACC_MAX : -V2_ACC_MAX;
        m->acc_vert = rnd64() % 2u ? V2_ACC_MAX : -V2_ACC_MAX;
    } else {
        int32_t sc = rnd_range(0, 3);
        m->vn = rnd_range(-V2_VEL_H_MAX, V2_VEL_H_MAX) >> sc * 3;
        m->ve = rnd_range(-V2_VEL_H_MAX, V2_VEL_H_MAX) >> sc * 3;
        m->vu = rnd_range(-V2_VEL_V_MAX, V2_VEL_V_MAX) >> sc * 3;
        m->yaw_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX) >> rnd_range(0, 16);
        m->acc_along = rnd_range(-V2_ACC_MAX, V2_ACC_MAX) >> sc * 2;
        m->acc_vert = rnd_range(-V2_ACC_MAX, V2_ACC_MAX) >> sc * 2;
    }
    m->roll_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX);
    m->pitch_rate = rnd_range(-V2_RATE_MAX, V2_RATE_MAX);
    v2_motion_canon(m);
}

static uint32_t random_now(const v2_motion *m)
{
    static const int32_t picks[] = {-5000, -1, 0, 1, 33, 999, 1000, 1001, 179999, 180000, 180001, 299999, 300000,
                                    300001, 2000000000};
    if (rnd64() % 3u == 0)
        return m->t0 + (uint32_t)picks[rnd64() % (sizeof picks / sizeof picks[0])];
    return m->t0 + (uint32_t)rnd_range(0, rnd64() % 2u ? 5000 : 320000);
}

static void test_model_reference(void)
{
    int i, worst_pos = 0;
    double worst = 0;
    T_CASE("v2 model matches the real-number reference");
    for (i = 0; i < 60000; i++) {
        v2_motion m;
        v2_pose p;
        refpose r;
        uint32_t now;
        double cl, dn_cm, de_cm, disp, tol;
        random_state(&m);
        now = random_now(&m);
        v2_model(&m, now, &p);
        ref_model(&m, now, &r);
        cl = cos(((double)p.lat - 1073741824.0) * 2.0 * PI_D / 4294967296.0);
        dn_cm = ((double)p.lat - r.lat) * CIRC_D / 4294967296.0;
        de_cm = wrapd((double)p.lon - r.lon, 4294967296.0) * CIRC_D / 4294967296.0 * cl;
        disp = fabs(r.lat - m.lat) + fabs(wrapd(r.lon - m.lon, 4294967296.0)) * cl;
        tol = 3.0 + disp * 1e-6;
        if (r.lat <= 0 || r.lat >= 2147483648.0)
            dn_cm = 0; /* clamped at a pole */
        if (fabs(dn_cm) > tol || fabs(de_cm) > tol || fabs((double)p.alt - r.alt) > 1.0 ||
            fabs(wrapd(p.hdg - r.hdg, 65536)) > 1.0 || fabs(wrapd(p.pitch - r.pitch, 65536)) > 1.0 ||
            fabs(wrapd(p.bank - r.bank, 65536)) > 1.0 || fabs(p.vn - r.vn) > 2.0 || fabs(p.ve - r.ve) > 2.0 ||
            fabs(p.vu - r.vu) > 1.0) {
            t_fail(__FILE__, __LINE__,
                   "kind %d flags %d dt %d: dn %.2f de %.2f cm (tol %.2f) alt %d/%.1f hdg %u/%.1f v %d,%d/%.1f,%.1f",
                   m.kind, m.flags, v2_time_diff(now, m.t0), dn_cm, de_cm, tol, p.alt, r.alt, p.hdg, r.hdg, p.vn,
                   p.ve, r.vn, r.ve);
            if (++worst_pos > 10)
                break;
        }
        if (fabs(dn_cm) > worst)
            worst = fabs(dn_cm);
    }
}

static void test_model_rules(void)
{
    v2_motion m;
    v2_pose a, b;
    v2_rates r;

    T_CASE("v2 STATIC never moves");
    base_state(&m);
    m.kind = V2_MODEL_STATIC;
    m.vn = m.ve = 0;
    v2_model(&m, m.t0 + 100000u, &a);
    T_ASSERT(a.lat == m.lat && a.lon == m.lon && a.alt == m.alt && a.hdg == m.hdg && a.vn == 0 && a.ve == 0);
    m.vn = 5000; /* not canonical: still ignored */
    v2_model(&m, m.t0 + 100000u, &a);
    T_ASSERT(a.lat == m.lat && a.vn == 0);

    T_CASE("v2 LINEAR: 200 m/s east for 10 s is 2 km");
    base_state(&m);
    v2_model(&m, m.t0 + 10000u, &a);
    v2_pose_of(&m, &b);
    T_ASSERT(a.lat == m.lat);
    T_ASSERT(llabs((long long)v2_dist_cm(&a, &b, 0) - 200000LL) <= 200); /* 0.1% local plane */
    T_EQ_INT(a.ve, 20000);
    T_EQ_INT(a.alt, m.alt);

    T_CASE("v2 before t0 shows t0, after the horizon freezes");
    v2_model(&m, m.t0 - 500u, &a);
    T_ASSERT(a.lat == m.lat && a.lon == m.lon);
    v2_model(&m, m.t0 + V2_HORIZON_MS, &a);
    v2_model(&m, m.t0 + V2_HORIZON_MS + 60000u, &b);
    T_ASSERT(a.lat == b.lat && a.lon == b.lon && a.alt == b.alt);
    v2_model(&m, m.t0 + 0x7fffffffu, &b);
    T_ASSERT(a.lon == b.lon);
    v2_model(&m, m.t0 + 0x80000000u, &b); /* half a wrap ahead counts as "before" */
    T_ASSERT(b.lon == m.lon);

    T_CASE("v2 t0 near the 32-bit wrap");
    m.t0 = 0xfffffc18u; /* 1 s before the wrap */
    v2_model(&m, 1000u, &a); /* 2 s later */
    m.t0 = 0;
    v2_model(&m, 2000u, &b);
    T_ASSERT(a.lat == b.lat && a.lon == b.lon);

    T_CASE("v2 TURN: yaw holds for 3 minutes, then straight");
    base_state(&m);
    m.kind = V2_MODEL_TURN;
    m.yaw_rate = 4096; /* one turn in 128 s (2.8 deg/s) */
    v2_model(&m, m.t0 + 128000u, &a); /* a full circle */
    v2_pose_of(&m, &b);
    T_ASSERT(v2_dist_cm(&a, &b, 1) < 20); /* back where it started */
    T_ASSERT(llabs((long long)v2_ang16_diff(a.hdg, b.hdg)) <= 1);
    T_ASSERT(llabs((long long)a.ve - 20000) <= 2 && llabs((long long)a.vn) <= 2);
    v2_model(&m, m.t0 + 180000u, &a);
    v2_model(&m, m.t0 + 200000u, &b);
    T_ASSERT(a.hdg == b.hdg && a.vn == b.vn && a.ve == b.ve); /* yaw expired */
    v2_model_rates(&m, m.t0 + 179999u, &r);
    T_EQ_INT(r.yaw, 4096);
    v2_model_rates(&m, m.t0 + 180000u, &r);
    T_EQ_INT(r.yaw, 0);

    T_CASE("v2 FULL: higher-order terms act for 1 s only");
    base_state(&m);
    m.kind = V2_MODEL_FULL;
    m.acc_along = 200;  /* 2 m/s^2 */
    m.acc_vert = -100;  /* -1 m/s^2 */
    m.roll_rate = 7282; /* 5 deg/s */
    m.pitch_rate = -1456;
    v2_model(&m, m.t0 + 1000u, &a);
    T_EQ_INT(a.ve, 20200);
    T_EQ_INT(a.vu, -100);
    T_EQ_INT(a.bank, 910);   /* 5 deg = 910.2 units */
    T_EQ_INT(a.pitch, -182);
    T_EQ_INT(a.alt, m.alt - 50);
    v2_model(&m, m.t0 + 3000u, &b);
    T_EQ_INT(b.ve, 20200);
    T_EQ_INT(b.bank, 910);
    T_EQ_INT(b.alt, m.alt - 50 - 200); /* vu -1 m/s held for 2 s */
    v2_model_rates(&m, m.t0 + 999u, &r);
    T_ASSERT(r.roll == 7282 && r.acc_along == 200);
    v2_model_rates(&m, m.t0 + 1000u, &r);
    T_ASSERT(r.roll == 0 && r.acc_along == 0 && r.yaw == 0);

    T_CASE("v2 FULL from a standstill accelerates along the heading");
    base_state(&m);
    m.kind = V2_MODEL_FULL;
    m.flags = V2_MF_ON_GROUND;
    m.vn = m.ve = 0;
    m.hdg = 0; /* north */
    m.acc_along = 300;
    v2_model(&m, m.t0 + 1000u, &a);
    T_EQ_INT(a.vn, 300);
    T_EQ_INT(a.ve, 0);
    v2_pose_of(&m, &b);
    T_ASSERT(a.lat > m.lat && a.lon == m.lon);
    T_ASSERT(llabs((long long)v2_dist_cm(&a, &b, 1) - 150) <= 1);

    T_CASE("v2 on the ground, altitude is held");
    base_state(&m);
    m.flags = V2_MF_ON_GROUND;
    m.vu = 0;
    v2_model(&m, m.t0 + 5000u, &a);
    T_EQ_INT(a.alt, m.alt);
    m.vu = 500; /* not canonical: ignored on the ground */
    v2_model(&m, m.t0 + 5000u, &a);
    T_EQ_INT(a.alt, m.alt);
    T_EQ_INT(a.vu, 0);

    T_CASE("v2 paused evaluates as STATIC");
    base_state(&m);
    m.flags = V2_MF_PAUSED;
    v2_model(&m, m.t0 + 5000u, &a);
    T_ASSERT(a.lon == m.lon && a.ve == 0);

    T_CASE("v2 longitude wraps across the antimeridian");
    base_state(&m);
    m.lat = V2_LAT_EQUATOR;
    m.lon = 0x7fffff00u; /* just west of 180 E */
    v2_model(&m, m.t0 + 1000u, &a);
    T_ASSERT(a.lon > 0x80000000u && a.lon < 0x80010000u);
    m.ve = -20000;
    m.lon = 0x80000010u;
    v2_model(&m, m.t0 + 1000u, &a);
    T_ASSERT(a.lon < 0x80000000u);

    T_CASE("v2 latitude clamps at the poles");
    base_state(&m);
    m.lat = V2_LAT_MAX - 100u;
    m.vn = V2_VEL_H_MAX;
    m.ve = 0;
    v2_model(&m, m.t0 + 100000u, &a);
    T_EQ_INT(a.lat, V2_LAT_MAX);
    m.lat = 100u;
    m.vn = -V2_VEL_H_MAX;
    v2_model(&m, m.t0 + 100000u, &a);
    T_EQ_INT(a.lat, 0);
    m.lat = V2_LAT_MAX;
    m.vn = 0;
    m.ve = V2_VEL_H_MAX;
    v2_model(&m, m.t0 + 100000u, &a); /* at the pole: defined, no crash */
    T_EQ_INT(a.lat, V2_LAT_MAX);

    T_CASE("v2 out-of-range input is clamped, never undefined");
    {
        int i;
        for (i = 0; i < 20000; i++) {
            unsigned k;
            unsigned char *p = (unsigned char *)&m;
            for (k = 0; k < sizeof m; k++)
                p[k] = (unsigned char)rnd64();
            v2_model(&m, (uint32_t)rnd64(), &a);
            v2_model_rates(&m, (uint32_t)rnd64(), &r);
            T_ASSERT(a.lat <= V2_LAT_MAX);
        }
    }
}

/* ---- distances ------------------------------------------------------------------- */

static void test_distance(void)
{
    v2_pose a, b;
    int64_t dn, de, du;
    T_CASE("v2 distances");
    memset(&a, 0, sizeof a);
    a.lat = V2_LAT_EQUATOR;
    b = a;
    b.lat += 11930465u; /* 1 degree north: 111.195 km */
    T_ASSERT(llabs((long long)v2_dist_cm(&a, &b, 0) - 11119493LL) <= 2);
    T_EQ_INT(v2_dist_cm(&a, &a, 0), 0);
    b = a;
    b.lon -= 11930465u; /* 1 degree west at the equator */
    v2_offset_cm(&a, &b, &dn, &de, &du);
    T_ASSERT(dn == 0 && llabs((long long)de + 11119493LL) <= 2 && du == 0);
    b = a;
    b.alt = 30000;
    T_EQ_INT(v2_dist_cm(&a, &b, 0), 30000);
    T_EQ_INT(v2_dist_cm(&a, &b, 1), 0);
    /* 60 N: east-west distances halve */
    a.lat = V2_LAT_EQUATOR + 715827883u;
    b = a;
    b.lon += 11930465u;
    T_ASSERT(llabs((long long)v2_dist_cm(&a, &b, 0) - 5559746LL) <= 3);
    /* saturation far away, symmetry */
    a.lat = 0;
    b = a;
    b.lat = V2_LAT_MAX;
    T_EQ_INT(v2_dist_cm(&a, &b, 1), 1073741824);
    a.lat = 0xffffffffu; /* invalid: clamped, no overflow */
    T_ASSERT(v2_dist_cm(&a, &b, 1) <= 1073741824u);

    T_CASE("v2 attitude error");
    memset(&a, 0, sizeof a);
    b = a;
    b.hdg = 65000;
    T_EQ_INT(v2_att_err(&a, &b, 0), 536);
    b.bank = -32768;
    T_EQ_INT(v2_att_err(&a, &b, 0), 32768);
    T_EQ_INT(v2_att_err(&a, &b, 1), 536);
    b.bank = 0;
    b.pitch = 1000;
    T_EQ_INT(v2_att_err(&a, &b, 0), 1000);

    T_CASE("v2 pose_shift inverts offset_cm");
    {
        int i;
        for (i = 0; i < 5000; i++) {
            v2_pose p, q;
            int64_t n = rnd_range(-1000000, 1000000), e = rnd_range(-1000000, 1000000), u = rnd_range(-50000, 50000);
            memset(&p, 0, sizeof p);
            p.lat = (uint32_t)rnd_range(0x10000000, 0x70000000);
            p.lon = (uint32_t)rnd64();
            q = p;
            v2_pose_shift(&q, n, e, u);
            v2_offset_cm(&p, &q, &dn, &de, &du);
            if (llabs((long long)(dn - n)) > 2 + llabs((long long)n) / 1000 ||
                llabs((long long)(de - e)) > 2 + llabs((long long)e) / 1000 + llabs((long long)n) / 1000 || du != u)
                t_fail(__FILE__, __LINE__, "shift %lld,%lld came back %lld,%lld", (long long)n, (long long)e,
                       (long long)dn, (long long)de);
        }
    }
}

/* ---- convergence ----------------------------------------------------------------- */

static void test_blend(void)
{
    v2_motion m;
    v2_pose shown, p, fresh;
    v2_blend b;
    uint32_t t, step;
    T_CASE("v2 blend converges from what is shown");
    memset(&b, 0, sizeof b);
    base_state(&m);
    v2_model(&m, 2000u, &fresh);
    shown = fresh;
    v2_pose_shift(&shown, 300, -400, 0); /* 5 m off */
    shown.hdg = (uint16_t)(shown.hdg + 100u);
    v2_blend_start(&b, &shown, &m, 2000u, 0, 0);
    T_ASSERT(b.dur_ms >= 119 && b.dur_ms <= 120); /* 5 m: 100 + 200 * 500 / 5000 */
    v2_blend_pose(&b, &m, 2000u, &p);
    T_ASSERT(v2_dist_cm(&p, &shown, 0) <= 2);
    T_EQ_INT(p.hdg, shown.hdg);
    v2_blend_pose(&b, &m, 2000u + b.dur_ms / 2u, &p);
    v2_model(&m, 2000u + b.dur_ms / 2u, &fresh);
    T_ASSERT(llabs((long long)v2_dist_cm(&p, &fresh, 0) - 250) <= 3);
    v2_blend_pose(&b, &m, 2000u + b.dur_ms, &p);
    v2_model(&m, 2000u + b.dur_ms, &fresh);
    T_ASSERT(p.lat == fresh.lat && p.lon == fresh.lon && p.hdg == fresh.hdg);
    v2_blend_pose(&b, &m, 1990u, &p); /* before the start: the full offset */
    v2_model(&m, 1990u, &fresh);
    T_ASSERT(llabs((long long)v2_dist_cm(&p, &fresh, 0) - 500) <= 3);

    T_CASE("v2 blend snaps on teleport and beyond 50 m");
    v2_model(&m, 2000u, &fresh);
    shown = fresh;
    v2_pose_shift(&shown, 4000, 3001, 0);
    v2_blend_start(&b, &shown, &m, 2000u, 0, 0);
    T_EQ_INT(b.dur_ms, 0);
    v2_blend_pose(&b, &m, 2000u, &p);
    T_ASSERT(p.lat == fresh.lat && p.lon == fresh.lon);
    shown = fresh;
    v2_pose_shift(&shown, 100, 0, 0);
    m.flags = V2_MF_TELEPORT;
    v2_blend_start(&b, &shown, &m, 2000u, 0, 0);
    T_EQ_INT(b.dur_ms, 0);
    m.flags = V2_MF_ON_GROUND;
    m.vu = 0;
    shown = fresh;
    v2_pose_shift(&shown, 100, 0, 0);
    shown.alt += 100000; /* vertical ignored on the ground */
    v2_blend_start(&b, &shown, &m, 2000u, 0, 0);
    T_ASSERT(b.dur_ms >= 103 && b.dur_ms <= 104 && b.du == 0);

    T_CASE("v2 blend takes unnoticeable corrections at once");
    m.flags = 0;
    v2_model(&m, 2000u, &fresh);
    shown = fresh;
    v2_pose_shift(&shown, 30, 0, 0);
    shown.bank = (int16_t)(shown.bank + 50);
    v2_blend_start(&b, &shown, &m, 2000u, 40, 60); /* within both */
    T_EQ_INT(b.dur_ms, 0);
    v2_blend_pose(&b, &m, 2000u, &p);
    T_ASSERT(p.lat == fresh.lat && p.bank == fresh.bank);
    v2_blend_start(&b, &shown, &m, 2000u, 20, 60); /* position beyond */
    T_ASSERT(b.dur_ms >= 100);
    v2_blend_start(&b, &shown, &m, 2000u, 40, 40); /* attitude beyond */
    T_ASSERT(b.dur_ms >= 100);
    T_EQ_INT(b.dbank, 50);

    T_CASE("v2 blend: after a time without news it gets there slowly, whatever comes meanwhile");
    v2_model(&m, 2000u, &fresh);
    shown = fresh;
    v2_pose_shift(&shown, 60000, 0, 1000); /* 600 m beside it */
    v2_blend_soft(&b, &shown, &m, 2000u);
    T_ASSERT(b.soft && b.dur_ms >= V2_SOFT_MIN_MS && b.dur_ms <= V2_SOFT_MAX_MS);
    step = b.dur_ms / 40u;
    v2_blend_pose(&b, &m, 2000u, &shown);
    T_ASSERT(llabs((long long)v2_dist_cm(&shown, &fresh, 1) - 60000) <= 60);
    for (t = 2000u + step; t < 2000u + 45u * step; t += step) {
        uint32_t was = v2_dist_cm(&shown, &fresh, 1), is;
        v2_blend_pose(&b, &m, t, &p);
        v2_model(&m, t, &fresh);
        is = v2_dist_cm(&p, &fresh, 1);
        T_ASSERT(is <= was + 5u && was - (is < was ? is : was) <= 60000u / 40u + 60u); /* no jump */
        shown = p;
        v2_blend_start(&b, &shown, &m, t, 50, 30); /* another state of the same flight */
    }
    T_ASSERT(!b.soft && b.dur_ms == 0);
    v2_model(&m, 2000u, &fresh);
    shown = fresh;
    v2_pose_shift(&shown, 600000, 0, 0); /* too far */
    v2_blend_soft(&b, &shown, &m, 2000u);
    T_ASSERT(b.dur_ms == 0 && !b.soft);
    v2_pose_shift(&shown, -590000, 0, 0);
    m.flags = V2_MF_TELEPORT;
    v2_blend_soft(&b, &shown, &m, 2000u);
    T_ASSERT(b.dur_ms == 0 && !b.soft);
    m.flags = 0;
    v2_blend_soft(&b, &shown, &m, 2000u);
    T_ASSERT(b.soft);
    m.flags = V2_MF_TELEPORT; /* it was moved meanwhile */
    v2_blend_start(&b, &shown, &m, 2100u, 0, 0);
    T_ASSERT(b.dur_ms == 0 && !b.soft);
}

/* ---- conformance vectors ---------------------------------------------------------- */

static void test_vectors(void)
{
    char path[] = "tests/fixtures/v2/motion/model.tsv", line[1024];
    FILE *fp = fopen(path, "rb");
    int n = 0;
    T_CASE("v2 model conformance vectors (bit exact)");
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    while (fgets(line, sizeof line, fp) != NULL) {
        v2_motion m;
        v2_pose p;
        int64_t f[64];
        uint32_t now;
        int k;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        k = v2_vec_fields(line, f, 64);
        if (k != V2_VEC_MODEL_COLS) {
            t_fail(__FILE__, __LINE__, "model.tsv line %d: %d columns", n + 1, k);
            continue;
        }
        v2_vec_motion(f, &m);
        now = (uint32_t)f[V2_VEC_MOTION_COLS];
        v2_model(&m, now, &p);
        {
            const int64_t *w = f + V2_VEC_MOTION_COLS + 1;
            if ((int64_t)p.lat != w[0] || (int64_t)p.lon != w[1] || p.alt != w[2] || p.hdg != w[3] ||
                p.pitch != w[4] || p.bank != w[5] || p.vn != w[6] || p.ve != w[7] || p.vu != w[8])
                t_fail(__FILE__, __LINE__, "model.tsv vector %d differs", n + 1);
        }
        n++;
    }
    fclose(fp);
    T_ASSERT(n >= 100);
}

/* ---- body rates --------------------------------------------------------------------- */

/* The attitude matrix (body to north, east, down) of heading, pitch, bank. */
static void att_matrix(double h, double p, double b, double m[3][3])
{
    double ch = cos(h), sh = sin(h), cp = cos(p), sp = sin(p), cb = cos(b), sb = sin(b);
    m[0][0] = cp * ch;
    m[0][1] = sb * sp * ch - cb * sh;
    m[0][2] = cb * sp * ch + sb * sh;
    m[1][0] = cp * sh;
    m[1][1] = sb * sp * sh + cb * ch;
    m[1][2] = cb * sp * sh - sb * ch;
    m[2][0] = -sp;
    m[2][1] = sb * cp;
    m[2][2] = cb * cp;
}

/* Turn the attitude for dt seconds about its own axes (Rodrigues) and read
 * the angles back: a reference that shares no formula with the code. */
static void att_after(double h, double p, double b, const double w[3], double dt, double out[3])
{
    double m[3][3], r[3][3], n[3][3], a = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    double x = a > 0 ? w[0] / a : 0, y = a > 0 ? w[1] / a : 0, z = a > 0 ? w[2] / a : 0;
    double c = cos(a * dt), s = sin(a * dt), v = 1 - c;
    int i, j;
    r[0][0] = c + x * x * v;
    r[0][1] = x * y * v - z * s;
    r[0][2] = x * z * v + y * s;
    r[1][0] = y * x * v + z * s;
    r[1][1] = c + y * y * v;
    r[1][2] = y * z * v - x * s;
    r[2][0] = z * x * v - y * s;
    r[2][1] = z * y * v + x * s;
    r[2][2] = c + z * z * v;
    att_matrix(h, p, b, m);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            n[i][j] = m[i][0] * r[0][j] + m[i][1] * r[1][j] + m[i][2] * r[2][j];
    out[0] = atan2(n[1][0], n[0][0]);
    out[1] = -asin(n[2][0]);
    out[2] = atan2(n[2][1], n[2][2]);
}

static double wrap_pi(double a) { return a > PI_D ? a - 2 * PI_D : a < -PI_D ? a + 2 * PI_D : a; }

static void test_body_rates(void)
{
    static const int16_t edge[] = {-32768, -32767, -16385, -16384, -16383, -14564, -14563, -8192, -1, 0,
                                   1,      8192,   14563,  14564,  16383,  16384,  16385,  32767};
    static const int32_t far[] = {INT32_MIN, -V2_RATE_MAX, -1, 0, 1, V2_RATE_MAX, INT32_MAX};
    const double u = 524288.0 / (2 * PI_D), a16 = 2 * PI_D / 65536.0, dt = 1e-4;
    v2_rates r, q;
    int i, k, bad = 0;
    size_t a, b, c, d, e;

    T_CASE("v2 motion: body rates of a level turn");
    memset(&r, 0, sizeof r);
    r.yaw = 4369; /* 3 deg/s of heading at 25 degrees of bank */
    v2_rates_to_body(0, 4551, &r);
    T_EQ_INT(r.roll, 0);
    T_ASSERT(abs(r.pitch - 1846) <= 1); /* 1.27 deg/s nose up */
    T_ASSERT(abs(r.yaw - 3960) <= 1);   /* 2.72 deg/s nose right */
    v2_rates_from_body(0, 4551, &r);
    T_ASSERT(abs(r.yaw - 4369) <= 1 && abs(r.pitch) <= 1 && r.roll == 0);

    T_CASE("v2 motion: body rates against a rotated attitude, and back");
    for (i = 0; i < 20000 && !bad; i++) {
        int16_t pit = (int16_t)rnd_range(-14563, 14563), ban = (int16_t)rnd_range(-32768, 32767);
        double w[3], lo[3], hi[3], h = 1.0, want[3];
        for (k = 0; k < 3; k++)
            w[k] = (double)rnd_range(-29000, 29000); /* up to 20 deg/s */
        memset(&r, 0, sizeof r);
        r.roll = (int32_t)w[0];
        r.pitch = (int32_t)w[1];
        r.yaw = (int32_t)w[2];
        r.acc_along = 7;
        for (k = 0; k < 3; k++)
            w[k] /= u;
        att_after(h, pit * a16, ban * a16, w, -dt, lo);
        att_after(h, pit * a16, ban * a16, w, dt, hi);
        for (k = 0; k < 3; k++)
            want[k] = wrap_pi(hi[k] - lo[k]) / (2 * dt) * u; /* heading, pitch, bank */
        q = r;
        v2_rates_from_body(pit, ban, &q);
        if (fabs(q.yaw - want[0]) > 3 || fabs(q.pitch - want[1]) > 3 || fabs(q.roll - want[2]) > 3 ||
            q.acc_along != 7) {
            t_fail(__FILE__, __LINE__, "pitch %d bank %d: %d %d %d, want %.1f %.1f %.1f", pit, ban, (int)q.yaw,
                   (int)q.pitch, (int)q.roll, want[0], want[1], want[2]);
            bad = 1;
        }
        v2_rates_to_body(pit, ban, &q);
        if (abs(q.roll - r.roll) > 3 || abs(q.pitch - r.pitch) > 3 || abs(q.yaw - r.yaw) > 3) {
            t_fail(__FILE__, __LINE__, "round trip at pitch %d bank %d differs", pit, ban);
            bad = 1;
        }
    }

    T_CASE("v2 motion: body rates stay bounded at every attitude");
    for (a = 0; a < sizeof edge / sizeof edge[0]; a++)
        for (b = 0; b < sizeof edge / sizeof edge[0]; b++)
            for (c = 0; c < sizeof far / sizeof far[0]; c++)
                for (d = 0; d < sizeof far / sizeof far[0]; d++)
                    for (e = 0; e < sizeof far / sizeof far[0]; e++) {
                        memset(&r, 0, sizeof r);
                        r.roll = far[c];
                        r.pitch = far[d];
                        r.yaw = far[e];
                        q = r;
                        v2_rates_from_body(edge[a], edge[b], &r);
                        v2_rates_to_body(edge[a], edge[b], &q);
                        bad += abs(r.roll) > V2_RATE_MAX || abs(r.pitch) > V2_RATE_MAX || abs(r.yaw) > V2_RATE_MAX;
                        bad += abs(q.roll) > V2_RATE_MAX || abs(q.pitch) > V2_RATE_MAX || abs(q.yaw) > V2_RATE_MAX;
                    }
    T_EQ_INT(bad, 0);
    /* Straight up: no heading rate, and rolling is all bank. */
    memset(&r, 0, sizeof r);
    r.roll = 5000;
    r.yaw = 9000;
    v2_rates_from_body(16384, 0, &r);
    T_EQ_INT(r.yaw, 0);
    T_EQ_INT(r.roll, 5000);
    /* No step where the fade starts. */
    memset(&r, 0, sizeof r);
    r.yaw = 9000;
    q = r;
    v2_rates_from_body(14563, 0, &r);
    v2_rates_from_body(14564, 0, &q);
    T_ASSERT(abs(r.yaw - q.yaw) <= 40);
    T_ASSERT(r.yaw > 51000 && r.yaw < 52500); /* 9000 / cos 80 = 51829 */
}

void suite_v2_motion(void)
{
    test_body_rates();
    test_arith();
    test_trig();
    test_valid();
    test_model_reference();
    test_model_rules();
    test_distance();
    test_blend();
    test_vectors();
}
