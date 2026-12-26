/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HF propagation (radio/hf.h): against the ITU's own software on 144
 * circuits (tests/fixtures/radio/hf.tsv), what every operator knows of the
 * bands by day and night, and that nothing breaks it: any place, any time,
 * the same both ways, no steps along a flight. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "radio/hf.h"

#define FIXTURE "tests/fixtures/radio/hf.tsv"
#define PI_D 3.14159265358979323846
#define DAY 86400

static unsigned long long g_rng = 0x9E3779B97F4A7C15ull;

static unsigned long long rnd64(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}

static double rnd(double lo, double hi) { return lo + (hi - lo) * (double)(rnd64() >> 11) / 9007199254740992.0; }

/* The 15th of a month in 2026. */
static int64_t moment(int month, double utc)
{
    static const int before[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    return ((int64_t)20454 + before[month - 1] + 14) * DAY + (int64_t)(utc * 3600.0);
}

static radio_pos at(double lat, double lon, double km, int ground)
{
    radio_pos p;
    lon = lon < 0.0 ? lon + 360.0 : lon;
    p.lat = (uint32_t)((lat + 90.0) / 360.0 * 4294967296.0);
    p.lon = (uint32_t)(uint64_t)(lon / 360.0 * 4294967296.0);
    p.alt_cm = (int32_t)(km * 1e5);
    p.ground = (uint8_t)ground;
    return p;
}

static double km_between(const radio_pos *a, const radio_pos *b)
{
    double u = 2.0 * PI_D / 4294967296.0, la = a->lat * u - PI_D / 2.0, lb = b->lat * u - PI_D / 2.0;
    double dl = ((double)a->lon - (double)b->lon) * u, x, y;
    x = sin(0.5 * (la - lb)), y = sin(0.5 * dl);
    x = x * x + cos(la) * cos(lb) * y * y;
    return 2.0 * 6371.0 * asin(sqrt(x < 1.0 ? x : 1.0));
}

/* d km from a, on a bearing. */
static radio_pos away(double lat, double lon, double bearing, double d, double km)
{
    double la = lat * PI_D / 180.0, t = d / 6371.0, b = bearing * PI_D / 180.0;
    double l2 = asin(sin(la) * cos(t) + cos(la) * sin(t) * cos(b));
    double lo = lon + 180.0 / PI_D * atan2(sin(b) * sin(t) * cos(la), cos(t) - sin(la) * sin(l2));
    return at(l2 * 180.0 / PI_D, fmod(lo + 720.0, 360.0), km, 0);
}

static hf_result over(float sea, int month, double utc, float ssn, radio_pos a, radio_pos b, float mhz)
{
    radio_env env;
    hf_result r;
    env.unix_s = moment(month, utc), env.ssn = ssn;
    hf_path(&env, &a, &b, km_between(&a, &b), sea, mhz, &r);
    return r;
}

static hf_result path(int month, double utc, float ssn, radio_pos a, radio_pos b, float mhz)
{
    return over(1.0f, month, utc, ssn, a, b, mhz);
}

/* ---- the ITU's software ---------------------------------------------------------------- */

static void test_reference(void)
{
    char line[512];
    double loss2 = 0.0, noise2 = 0.0, muf2 = 0.0, loss1 = 0.0;
    int rows = 0, strong = 0;
    FILE *f = fopen(FIXTURE, "rb");
    T_CASE("hf against the ITU's P.533");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    while (fgets(line, sizeof line, f) != NULL) {
        double v[13];
        char *p = line;
        radio_pos a, b;
        hf_result r;
        int i;
        if (line[0] == '#')
            continue;
        for (i = 0; i < 13; i++)
            v[i] = strtod(p, &p);
        a = at(v[3], v[4], 0.0, 1), b = at(v[5], v[6], 0.0, 1);
        T_ASSERT(fabs(km_between(&a, &b) - v[8]) < 5.0);
        r = path((int)v[0], v[1], (float)v[2], a, b, (float)v[7]);
        rows++;
        if (v[11] < 175.0) { /* a stronger one than that is ever heard of */
            strong++;
            loss1 += (double)r.loss_db - v[11];
            loss2 += ((double)r.loss_db - v[11]) * ((double)r.loss_db - v[11]);
            T_ASSERT(fabs((double)r.loss_db - v[11]) < 20.0);
        } else {
            T_ASSERT(r.loss_db > 160.0f);
        }
        T_ASSERT(fabs((double)r.noise_fa_db - v[12]) < 10.0);
        noise2 += ((double)r.noise_fa_db - v[12]) * ((double)r.noise_fa_db - v[12]);
        muf2 += ((double)r.muf_mhz / v[10] - 1.0) * ((double)r.muf_mhz / v[10] - 1.0);
    }
    fclose(f);
    T_EQ_INT(rows, 144);
    T_ASSERT(strong > 90);
    T_ASSERT(fabs(loss1 / strong) < 2.0);
    T_ASSERT(sqrt(loss2 / strong) < 5.0);
    T_ASSERT(sqrt(noise2 / rows) < 2.5);
    T_ASSERT(sqrt(muf2 / rows) < 0.12);
}

/* ---- the bands ------------------------------------------------------------------------- */

static void test_day_and_night(void)
{
    /* Shannon to an aircraft at 30 and 50 west: the low families by night,
     * the high ones by day, as the North Atlantic has worked for decades. */
    radio_pos shannon = at(52.7, -8.9, 0.03, 1), west = at(53.0, -30.0, 10.7, 0), far = at(53.0, -50.0, 10.7, 0);
    static const int months[3] = {3, 6, 12};
    int i;
    T_CASE("hf by day and by night");
    for (i = 0; i < 3; i++) {
        float low_night = path(months[i], 2.0, 70, shannon, far, 4.7f).loss_db;
        float low_day = path(months[i], 14.0, 70, shannon, far, 4.7f).loss_db;
        float high_night = path(months[i], 3.0, 70, shannon, west, 13.3f).loss_db;
        float high_day = path(months[i], 14.0, 70, shannon, west, 13.3f).loss_db;
        T_ASSERT(low_night < 138.0f);
        T_ASSERT(low_day > low_night + 20.0f);
        T_ASSERT(high_day < 142.0f);
        T_ASSERT(high_night > high_day + 10.0f);
    }
    /* What stops them. */
    T_EQ_INT(path(6, 14.0, 70, shannon, far, 3.5f).why, RADIO_ABSORBED);
    T_EQ_INT(path(12, 5.0, 70, shannon, far, 17.9f).why, RADIO_SKIP);
    T_EQ_INT(path(12, 2.0, 70, shannon, far, 4.7f).why, RADIO_HEARD);
    /* More spots, higher frequencies; and more absorption. */
    T_ASSERT(path(3, 14.0, 150, shannon, far, 17.9f).muf_mhz > 1.2f * path(3, 14.0, 10, shannon, far, 17.9f).muf_mhz);
    T_ASSERT(path(3, 14.0, 150, shannon, far, 5.6f).absorption_db >
             1.3f * path(3, 14.0, 10, shannon, far, 5.6f).absorption_db);
    /* The winter anomaly: a denser F2 layer at noon in December than in June. */
    T_ASSERT(path(12, 13.0, 100, shannon, west, 8.9f).muf_mhz > path(6, 13.0, 100, shannon, west, 8.9f).muf_mhz);
}

/* The MUF of a path of no length is the critical frequency itself. Over land:
 * at sea the ground wave fills part of the zone. */
static void test_skip_zone(void)
{
    static const double hours[3] = {0.0, 6.0, 13.0};
    int i, d;
    T_CASE("hf skip zone");
    for (i = 0; i < 3; i++) {
        radio_pos here = at(45.0, -30.0, 0.0, 0), near = away(45.0, -30.0, 90.0, 5.0, 0.0);
        float critical = path(3, hours[i], 70, here, near, 5.0f).muf_mhz, f = 1.6f * critical;
        float least = 999.0f, inside;
        int best = 0;
        hf_result r;
        for (d = 100; d <= 4000; d += 50) {
            r = over(0.0f, 3, hours[i], 70, here, away(45.0, -30.0, 90.0, d, 0.0), f);
            if (r.hops > 0 && r.loss_db < least)
                least = r.loss_db, best = d;
        }
        /* Above it the sky wave comes down far away and not close by; below it, everywhere. */
        T_ASSERT(best > 900);
        r = over(0.0f, 3, hours[i], 70, here, away(45.0, -30.0, 90.0, 400.0, 0.0), f);
        inside = r.loss_db;
        T_ASSERT(inside > least + 8.0f);
        T_EQ_INT(r.why, RADIO_SKIP);
        r = over(0.0f, 3, hours[i], 70, here, away(45.0, -30.0, 90.0, 400.0, 0.0), 0.8f * critical);
        T_ASSERT(r.why != RADIO_SKIP);
        T_ASSERT(r.muf_mhz > critical);
    }
}

static void test_hops(void)
{
    radio_pos here = at(20.0, -40.0, 0.0, 0);
    hf_result one, two, three;
    T_CASE("hf hops");
    one = path(3, 23.0, 100, here, away(20.0, -40.0, 60.0, 2800.0, 0.0), 14.0f);
    two = path(3, 23.0, 100, here, away(20.0, -40.0, 60.0, 5600.0, 0.0), 14.0f);
    three = path(3, 23.0, 100, here, away(20.0, -40.0, 60.0, 8800.0, 0.0), 14.0f);
    T_EQ_INT(one.hops, 1);
    T_ASSERT(two.hops >= 2);
    T_ASSERT(three.hops >= 3);
    T_ASSERT(one.loss_db + 6.0f < two.loss_db);
    T_ASSERT(two.loss_db < three.loss_db);
    /* No single hop reaches further than the layer can be seen. */
    T_ASSERT(path(12, 0.0, 100, here, away(20.0, -40.0, 60.0, 4600.0, 0.0), 5.0f).hops >= 2);
}

static void test_ground_wave(void)
{
    radio_pos ship = at(50.0, -20.0, 0.0, 0), near = away(50.0, -20.0, 270.0, 100.0, 0.0);
    radio_env env;
    hf_result sea, land, mixed, high;
    double d = km_between(&ship, &near);
    int i;
    T_CASE("hf ground wave");
    env.unix_s = moment(6, 13.0), env.ssn = 100.0f;
    hf_path(&env, &ship, &near, d, 1.0f, 3.0f, &sea);
    hf_path(&env, &ship, &near, d, 0.0f, 3.0f, &land);
    hf_path(&env, &ship, &near, d, 0.5f, 3.0f, &mixed);
    T_EQ_INT(sea.hops, 0);
    /* P.368: 5 S/m and 3 mS/m at 3 MHz, 100 km: some 83 and 125 dB. */
    T_ASSERT(sea.loss_db > 79.0f && sea.loss_db < 89.0f);
    T_ASSERT(land.loss_db > sea.loss_db + 25.0f);
    T_ASSERT(mixed.loss_db > sea.loss_db && mixed.loss_db < land.loss_db);
    /* An aircraft overhead has free space. */
    near.alt_cm = 1100000;
    hf_path(&env, &ship, &near, d, 1.0f, 11.3f, &high);
    T_ASSERT(fabs((double)high.loss_db - 32.45 - 20.0 * log10(11.3 * sqrt(d * d + 121.0))) < 1.5);
    /* It is less with every km. */
    for (i = 1; i < 60; i++) {
        radio_pos p = away(50.0, -20.0, 270.0, 10.0 * i, 0.0), q = away(50.0, -20.0, 270.0, 10.0 * i + 10.0, 0.0);
        hf_path(&env, &ship, &p, 10.0 * i, 1.0f, 3.0f, &sea);
        hf_path(&env, &ship, &q, 10.0 * i + 10.0, 1.0f, 3.0f, &land);
        if (sea.hops == 0 && land.hops == 0)
            T_ASSERT(land.loss_db > sea.loss_db);
    }
}

static void test_noise(void)
{
    radio_pos tx = at(10.0, 0.0, 0.0, 1), congo = at(0.0, 20.0, 0.0, 1), arctic = at(75.0, -30.0, 0.0, 1);
    radio_pos quiet = arctic;
    float evening, morning;
    T_CASE("hf noise");
    quiet.ground = 0;
    /* Thunderstorms: the tropics, the evening, low frequencies. */
    evening = path(3, 20.0, 70, tx, congo, 4.7f).noise_fa_db, morning = path(3, 8.0, 70, tx, congo, 4.7f).noise_fa_db;
    T_ASSERT(evening > morning + 8.0f);
    T_ASSERT(evening > path(3, 20.0, 70, tx, arctic, 4.7f).noise_fa_db + 5.0f);
    T_ASSERT(evening > path(3, 20.0, 70, tx, congo, 13.3f).noise_fa_db + 10.0f);
    /* Machines around a ground station. */
    T_ASSERT(path(6, 12.0, 70, tx, arctic, 5.6f).noise_fa_db > path(6, 12.0, 70, tx, quiet, 5.6f).noise_fa_db + 5.0f);
    /* The galaxy, where the F2 layer lets it in: P.372 has 52 - 23 log f. */
    T_ASSERT(path(12, 4.0, 10, tx, quiet, 21.0f).noise_fa_db > 19.0f);
    T_ASSERT(path(12, 4.0, 10, tx, quiet, 21.0f).noise_fa_db < 28.0f);
}

/* ---- nothing breaks it ------------------------------------------------------------------- */

static int sound(const hf_result *r)
{
    return r->loss_db >= 0.0f && r->loss_db <= 999.0f && r->noise_fa_db > 0.0f && r->noise_fa_db < 130.0f &&
           r->muf_mhz >= 0.0f && r->muf_mhz < 100.0f && r->absorption_db >= 0.0f && r->absorption_db < 1e4f &&
           r->hops <= 8 && (r->why == RADIO_HEARD || r->why == RADIO_SKIP || r->why == RADIO_ABSORBED);
}

static uint32_t corner(int lat)
{
    static const uint32_t c[8] = {0, 1, 0x40000000u, 0x80000000u, 0x7FFFFFFFu, 0xC0000000u, 0xFFFFFFFFu, 0x40000001u};
    if ((rnd64() >> 60) < 3)
        return c[rnd64() >> 61];
    return (uint32_t)(rnd64() >> (lat ? 33 : 32));
}

static void test_anywhere(void)
{
    int i, bad = 0, uneven = 0;
    T_CASE("hf anywhere, any time");
    for (i = 0; i < 60000; i++) {
        radio_env env;
        radio_pos a, b;
        hf_result r, back;
        double d;
        float sea = (float)rnd(0.0, 1.0), f = (float)rnd(2.0, 30.0);
        env.unix_s = (int64_t)rnd(0.0, 8e9), env.ssn = (float)rnd(0.0, 300.0);
        a.lat = corner(1), a.lon = corner(0), b.lat = corner(1), b.lon = corner(0);
        a.alt_cm = (int32_t)rnd(-50000.0, 1500000.0), b.alt_cm = (int32_t)rnd(-50000.0, 1500000.0);
        a.ground = (uint8_t)(i & 1), b.ground = (uint8_t)((i >> 1) & 1);
        if (i % 7 == 0)
            b.lat = a.lat, b.lon = a.lon; /* one place */
        if (i % 7 == 1)
            a.lat &= 0x7FFFFFFFu, b.lat = 0x80000000u - a.lat, b.lon = a.lon + 0x80000000u; /* antipodes */
        d = km_between(&a, &b);
        hf_path(&env, &a, &b, d, sea, f, &r);
        hf_path(&env, &b, &a, d, sea, f, &back);
        bad += !sound(&r) || !sound(&back);
        uneven += memcmp(&r.loss_db, &back.loss_db, sizeof r.loss_db) != 0;
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(uneven, 0);
}

static void test_nonsense(void)
{
    static const double d[6] = {-1.0, 1e300, 0.0, 20015.1, 12.0, 0.0};
    static const float x[6] = {-1e30f, 1e30f, 0.0f, 300.0f, -0.0f, 1e-30f};
    static const int64_t t[4] = {INT64_MIN, INT64_MAX, 0, -1};
    const float nan = NAN;
    int i, j, k, bad = 0;
    T_CASE("hf nonsense");
    for (i = 0; i < 6; i++)
        for (j = 0; j < 6; j++)
            for (k = 0; k < 4; k++) {
                radio_env env;
                radio_pos a, b;
                hf_result r;
                env.unix_s = t[k], env.ssn = j == 4 ? nan : x[j];
                a.lat = 0xFFFFFFFFu, a.lon = 5u, a.alt_cm = INT32_MIN, a.ground = 0;
                b.lat = 0x90000000u, b.lon = 0u, b.alt_cm = INT32_MAX, b.ground = 200;
                hf_path(k == 3 ? NULL : &env, &a, &b, i == 5 ? (double)nan : d[i], i == 4 ? nan : x[i],
                        j == 5 ? nan : x[j], &r);
                bad += !sound(&r);
            }
    T_EQ_INT(bad, 0);
}

/* An aircraft that flies on, a minute that passes: no jumps where a signal could be heard. */
static void test_smooth(void)
{
    radio_pos shannon = at(52.7, -8.9, 0.03, 1);
    int bearing, i, jumps = 0;
    T_CASE("hf has no steps");
    for (bearing = 0; bearing < 360; bearing += 45) {
        float last = 0.0f;
        for (i = 1; i < 1900; i++) {
            float f = 5.0f + (float)(bearing % 4) * 3.0f;
            radio_pos p = away(52.7, -8.9, bearing, 10.0 * i, 10.7);
            float now = path(3, 3.0 + bearing / 20.0, 70, shannon, p, f).loss_db;
            jumps += i > 1 && last < 180.0f && fabsf(now - last) > 4.0f;
            last = now;
        }
        for (i = 0; i < 1440; i += 2) {
            float now = path(9, i / 60.0, 70, shannon, away(52.7, -8.9, bearing, 2500.0, 10.7), 8.9f).loss_db;
            jumps += i > 0 && last < 180.0f && fabsf(now - last) > 4.0f;
            last = now;
        }
    }
    T_EQ_INT(jumps, 0);
}

/* The parts and the whole are one. */
static void test_shared(void)
{
    hf_sky sky;
    hf_end end[8];
    radio_pos pos[8];
    radio_env env;
    int i, j, other = 0;
    T_CASE("hf shared parts");
    env.unix_s = moment(10, 17.0), env.ssn = 120.0f;
    hf_sky_at(&env, &sky);
    for (i = 0; i < 8; i++) {
        pos[i] = at(rnd(-80.0, 80.0), rnd(0.0, 360.0), 10.0, i & 1);
        hf_end_at(&sky, &pos[i], 1, &end[i]);
    }
    for (i = 0; i < 8; i++)
        for (j = 0; j < 8; j++) {
            double d = km_between(&pos[i], &pos[j]);
            hf_result a, b;
            hf_between(&sky, &end[i], &end[j], d, 0.3f, 6.6f, &a);
            hf_path(&env, &pos[i], &pos[j], d, 0.3f, 6.6f, &b);
            other += a.loss_db != b.loss_db || a.noise_fa_db != b.noise_fa_db || a.hops != b.hops || a.why != b.why;
        }
    T_EQ_INT(other, 0);
}

void suite_hf(void)
{
    test_reference();
    test_day_and_night();
    test_skip_zone();
    test_hops();
    test_ground_wave();
    test_noise();
    test_anywhere();
    test_nonsense();
    test_smooth();
    test_shared();
}
