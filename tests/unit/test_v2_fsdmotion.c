/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The FSD position <-> motion seam (src/v2/fsdmotion.c). */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "proto/fsd.h"
#include "v2/filter.h"
#include "v2/fsdmotion.h"

static uint32_t pbh(double pitch, double bank, double hdg, int ground)
{
    fsd_pbh a;
    a.pitch = pitch;
    a.bank = bank;
    a.heading = hdg;
    a.on_ground = ground;
    return fsd_pbh_pack(&a);
}

static int32_t iabs(int32_t v) { return v < 0 ? -v : v; }

static void fast(v2_fsd_position *p)
{
    memset(p, 0, sizeof *p);
    p->kind = V2_POS_FAST;
    p->lat_e7 = 375000000;   /* 37.5 N */
    p->lon_e7 = -1220000000; /* 122 W */
    p->alt_ft_e2 = 350000;   /* 3,500 ft */
    p->pbh = pbh(5.0, -10.0, 90.0, 0);
    p->vel_e4[0] = 1000000; /* 100 m/s east */
    p->vel_e4[1] = -50000;  /* -5 m/s */
    p->vel_e4[2] = 0;
    p->rot_e4[0] = 500;   /* 0.05 rad/s, nose down */
    p->rot_e4[1] = 524;   /* 0.0524 rad/s = 3 deg/s, nose right */
    p->rot_e4[2] = -1000; /* -0.1 rad/s: rolling right */
}

static void test_from_fsd(void)
{
    v2_fsd_position p;
    v2_motion m, keep;

    T_CASE("v2 fsd seam: fast position");
    fast(&p);
    memset(&m, 0, sizeof m);
    m.disc.lights = V2_LIGHT_NAV;
    T_EQ_INT(v2_motion_from_fsd(&p, 12345, &m), 0);
    T_EQ_INT(m.t0, 12345);
    T_EQ_INT(m.kind, V2_MODEL_FULL);
    T_EQ_INT(m.flags, 0);
    T_EQ_INT(m.lat, 1521134251u);
    T_EQ_INT(m.lon, 2839450601u);
    T_EQ_INT(m.alt, 106680);
    T_EQ_INT(m.hdg, 16384);
    T_ASSERT(iabs(m.pitch - 910) <= 64);
    T_ASSERT(iabs(m.bank + 1820) <= 64);
    T_EQ_INT(m.ve, 10000);
    T_EQ_INT(m.vu, -500);
    T_EQ_INT(m.vn, 0);
    /* Body rates 4372 right, 4172 down, 8344 right at 5 up, 10 left (as PBH
     * rounds them): the change of heading, pitch and bank. */
    T_ASSERT(iabs(m.yaw_rate - 5040) <= 30);
    T_ASSERT(iabs(m.pitch_rate + 3363) <= 45);
    T_ASSERT(iabs(m.roll_rate - 8777) <= 30);
    T_EQ_INT(m.disc.lights, V2_LIGHT_NAV); /* kept */
    T_ASSERT(v2_motion_valid(&m));

    T_CASE("v2 fsd seam: on ground, stopped, slow");
    p.pbh = pbh(0.0, 0.0, 270.0, 1);
    p.kind = V2_POS_STOPPED;
    T_EQ_INT(v2_motion_from_fsd(&p, 1, &m), 0);
    T_EQ_INT(m.flags, V2_MF_ON_GROUND);
    T_ASSERT(m.vn == 0 && m.ve == 0 && m.vu == 0 && m.yaw_rate == 0 && m.roll_rate == 0);
    T_EQ_INT(m.hdg, 49152);
    p.kind = V2_POS_SLOW;
    T_EQ_INT(v2_motion_from_fsd(&p, 2, &m), 0);
    T_EQ_INT(m.ve, 10000);
    T_EQ_INT(m.vu, 0); /* on the ground: vertical dropped */

    T_CASE("v2 fsd seam: pilot position");
    memset(&p, 0, sizeof p);
    p.kind = V2_POS_PILOT;
    p.lat_e7 = -337000000;
    p.lon_e7 = 1510000000;
    p.alt_ft_e2 = 3700000;
    p.pbh = pbh(0.0, 0.0, 90.0, 0);
    p.groundspeed_kt = 250;
    p.squawk = 01200;
    p.xpdr_mode = 'N';
    T_EQ_INT(v2_motion_from_fsd(&p, 3, &m), 0);
    T_EQ_INT(m.ve, 12861);
    T_ASSERT(iabs(m.vn) <= 1);
    T_EQ_INT(m.vu, 0);
    T_EQ_INT(m.disc.xpdr_code, 01200);
    T_EQ_INT(m.disc.xpdr_mode, V2_XPDR_MODE_C);
    p.xpdr_mode = 'Y';
    v2_motion_from_fsd(&p, 3, &m);
    T_EQ_INT(m.disc.xpdr_mode, V2_XPDR_IDENT);
    p.xpdr_mode = 'S';
    p.squawk = 0xffff;
    v2_motion_from_fsd(&p, 3, &m);
    T_EQ_INT(m.disc.xpdr_mode, V2_XPDR_STANDBY);
    T_EQ_INT(m.disc.xpdr_code, 07777);
    T_EQ_INT(m.disc.lights, V2_LIGHT_NAV);

    T_CASE("v2 fsd seam: ATC position");
    memset(&p, 0, sizeof p);
    p.kind = V2_POS_ATC;
    p.lat_e7 = 900000000;
    p.lon_e7 = 1800000000;
    T_EQ_INT(v2_motion_from_fsd(&p, 4, &m), 0);
    T_EQ_INT(m.kind, V2_MODEL_STATIC);
    T_EQ_INT(m.flags, V2_MF_ON_GROUND);
    T_EQ_INT(m.lat, V2_LAT_MAX);
    T_EQ_INT(m.lon, 0x80000000u);
    T_ASSERT(v2_motion_valid(&m));

    T_CASE("v2 fsd seam: invalid and extreme input");
    keep = m;
    p.kind = 0;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), -1);
    p.kind = 6;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), -1);
    p.kind = V2_POS_FAST;
    p.lat_e7 = 900000001;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), -1);
    p.lat_e7 = -900000001;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), -1);
    T_EQ_INT(m.t0, keep.t0);
    p.lat_e7 = -900000000;
    p.lon_e7 = INT32_MIN;
    p.alt_ft_e2 = INT32_MAX;
    p.vel_e4[0] = INT32_MAX;
    p.vel_e4[1] = INT32_MIN;
    p.vel_e4[2] = INT32_MIN;
    p.rot_e4[0] = INT32_MIN;
    p.rot_e4[1] = INT32_MAX;
    p.rot_e4[2] = INT32_MAX;
    p.pbh = 0xffffffffu;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), 0);
    T_EQ_INT(m.lat, 0);
    T_EQ_INT(m.alt, V2_ALT_MAX);
    T_EQ_INT(m.ve, V2_VEL_H_MAX);
    T_EQ_INT(m.yaw_rate, V2_RATE_MAX);
    T_ASSERT(m.pitch_rate > V2_RATE_MAX - 8192 && m.pitch_rate <= V2_RATE_MAX); /* this PBH has 0.35 deg of bank */
    T_ASSERT(v2_motion_valid(&m));
    p.kind = V2_POS_PILOT;
    p.groundspeed_kt = INT32_MAX;
    p.alt_ft_e2 = INT32_MIN;
    T_EQ_INT(v2_motion_from_fsd(&p, 5, &m), 0);
    T_EQ_INT(m.alt, V2_ALT_MIN);
    T_ASSERT(v2_motion_valid(&m));

    T_CASE("v2 fsd seam: 5 Hz fast positions drive the filter");
    {
        v2_filter f;
        int k, sends = 0;
        v2_filter_init(&f, NULL);
        fast(&p);
        p.rot_e4[0] = p.rot_e4[1] = p.rot_e4[2] = 0;
        p.pbh = pbh(0.0, 0.0, 90.0, 0);
        p.vel_e4[1] = 0;
        memset(&m, 0, sizeof m);
        for (k = 0; k < 150; k++) { /* 30 s straight east at 100 m/s */
            v2_motion out;
            p.lon_e7 = -1220000000 + (int32_t)(k * 20 * 1000000000LL / (111195LL * 79335 / 100000) / 100);
            v2_motion_from_fsd(&p, (uint32_t)k * 200u, &m);
            if (v2_filter_step(&f, &m, &out)) {
                out.seq = (uint16_t)(sends + 1);
                v2_filter_commit(&f, &out);
                sends++;
            }
        }
        T_ASSERT(sends >= 1 && sends <= 20);
    }
}

static void test_to_fsd(void)
{
    v2_motion m, back;
    v2_fsd_position p;
    int i;
    T_CASE("v2 fsd seam: rendering a state");
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_TURN;
    m.t0 = 1000;
    m.lat = 1521134251u;
    m.lon = 2839450601u;
    m.alt = 106680;
    m.hdg = 16384;
    m.pitch = 910;
    m.bank = -1820;
    m.ve = 10000;
    m.vu = -500;
    m.yaw_rate = 4372;
    m.disc.xpdr_code = 07700;
    m.disc.xpdr_mode = V2_XPDR_IDENT;
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, V2_POS_FAST, &p), 0);
    T_EQ_INT(p.kind, V2_POS_FAST);
    T_EQ_INT(p.lat_e7, 375000000);
    T_EQ_INT(p.lon_e7, -1220000000);
    T_EQ_INT(p.alt_ft_e2, 350000);
    T_EQ_INT(p.vel_e4[0], 1000000);
    T_EQ_INT(p.vel_e4[1], -50000);
    /* 3 deg/s of heading at 5 up, 10 left: nose right, nose down, rolling left. */
    T_ASSERT(iabs(p.rot_e4[1] - 514) <= 1);
    T_ASSERT(iabs(p.rot_e4[0] - 91) <= 1);
    T_ASSERT(iabs(p.rot_e4[2] - 46) <= 1);
    {
        fsd_pbh a;
        fsd_pbh_unpack(p.pbh, &a);
        T_ASSERT(a.heading > 89.6 && a.heading < 90.4);
        T_ASSERT(a.pitch > 4.6 && a.pitch < 5.4);
        T_ASSERT(a.bank > -10.4 && a.bank < -9.6);
        T_EQ_INT(a.on_ground, 0);
    }
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, V2_POS_PILOT, &p), 0);
    T_EQ_INT(p.groundspeed_kt, 194);
    T_EQ_INT(p.squawk, 07700);
    T_EQ_INT(p.xpdr_mode, 'Y');
    T_EQ_INT(p.vel_e4[0], 0);
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, V2_POS_ATC, &p), -1);
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, 0, &p), -1);
    m.flags = V2_MF_ON_GROUND;
    m.vu = 0;
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, V2_POS_STOPPED, &p), 0);
    T_EQ_INT(p.pbh & 2u, 2u);
    m.disc.xpdr_mode = V2_XPDR_STANDBY;
    v2_fsd_from_motion(&m, 1000, V2_POS_PILOT, &p);
    T_EQ_INT(p.xpdr_mode, 'S');
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    v2_fsd_from_motion(&m, 1000, V2_POS_PILOT, &p);
    T_EQ_INT(p.xpdr_mode, 'N');

    T_CASE("v2 fsd seam: round trips");
    for (i = 0; i < 5000; i++) {
        uint32_t r1 = (uint32_t)i * 2654435761u, r2 = r1 * 2246822519u + 3266489917u;
        v2_pose want;
        memset(&m, 0, sizeof m);
        m.kind = V2_MODEL_LINEAR;
        m.t0 = r1;
        m.lat = r2 % (V2_LAT_MAX + 1u);
        m.lon = r1 ^ r2;
        m.alt = (int32_t)(r2 % 1000000u) - 100000;
        m.hdg = (uint16_t)r1;
        m.pitch = (int16_t)((int32_t)(r2 & 0x3fffu) - 0x2000);
        m.bank = (int16_t)(uint16_t)(r2 >> 7);
        m.vn = (int32_t)(r1 % 50000u) - 25000;
        m.ve = (int32_t)(r2 % 50000u) - 25000;
        m.vu = (int32_t)(r1 % 4000u) - 2000;
        v2_motion_canon(&m);
        v2_pose_of(&m, &want);
        v2_fsd_from_motion(&m, m.t0, V2_POS_FAST, &p);
        memset(&back, 0, sizeof back);
        T_EQ_INT(v2_motion_from_fsd(&p, m.t0, &back), 0);
        if (back.lat + 1u < want.lat || back.lat > want.lat + 1u || (uint32_t)(back.lon - want.lon + 1u) > 2u ||
            iabs(back.alt - want.alt) > 1 || iabs(v2_ang16_diff(back.hdg, want.hdg)) > 64 ||
            iabs(v2_ang16_diff((uint16_t)back.pitch, (uint16_t)want.pitch)) > 64 ||
            iabs(v2_ang16_diff((uint16_t)back.bank, (uint16_t)want.bank)) > 64 || back.vn != want.vn ||
            back.ve != want.ve || back.vu != want.vu) {
            t_fail(__FILE__, __LINE__, "round trip %d differs", i);
            break;
        }
    }
}

/* The wire's rotation rates must move the attitude the way the next PBH shows
 * it: pitch and bank rates are negated there like the angles. */
static void test_rate_signs(void)
{
    v2_fsd_position p, later;
    v2_motion m;
    v2_pose now;
    fsd_pbh a, b;

    T_CASE("v2 fsd seam: rotation rates agree with the attitude");
    fast(&p);
    p.pbh = pbh(2.0, 10.0, 90.0, 0);
    p.vel_e4[1] = 0;
    p.rot_e4[0] = -779;  /* pitch rising 4 deg/s, */
    p.rot_e4[1] = 395;   /* heading turning right 3 deg/s, */
    p.rot_e4[2] = -1727; /* bank rolling right 10 deg/s, as body rates */
    memset(&m, 0, sizeof m);
    T_EQ_INT(v2_motion_from_fsd(&p, 1000, &m), 0);
    v2_model(&m, 1500, &now); /* half a second on: 4 up, 15 right, 91.5 */
    T_ASSERT(iabs(now.pitch - 728) <= 72);
    T_ASSERT(iabs(now.bank - 2731) <= 72);
    T_ASSERT(iabs(v2_ang16_diff(now.hdg, 16657)) <= 72);

    T_EQ_INT(v2_fsd_from_motion(&m, 1000, V2_POS_FAST, &p), 0);
    T_ASSERT(iabs(p.rot_e4[0] + 779) <= 1);
    T_ASSERT(iabs(p.rot_e4[1] - 395) <= 1);
    T_ASSERT(iabs(p.rot_e4[2] + 1727) <= 1);
    T_EQ_INT(v2_fsd_from_motion(&m, 1500, V2_POS_FAST, &later), 0);
    fsd_pbh_unpack(p.pbh, &a);
    fsd_pbh_unpack(later.pbh, &b);
    T_ASSERT(b.pitch - a.pitch > 1.2 && b.pitch - a.pitch < 2.8);
    T_ASSERT(b.bank - a.bank > 4.2 && b.bank - a.bank < 5.8);
    T_ASSERT(b.heading > a.heading);
}

/* A level 3 deg/s turn at 25 degrees of bank. FSD gives it as body rates,
 * with 1.27 deg/s about the lateral axis; pitch and bank must stand still
 * until the next update, in both directions. */
static void test_level_turn(void)
{
    v2_fsd_position p;
    v2_motion m, out;
    v2_pose a, b;
    v2_filter f;
    uint32_t t;

    T_CASE("v2 fsd seam: a level turn keeps pitch and bank");
    fast(&p);
    p.pbh = pbh(3.0, 25.0, 90.0, 0);
    p.vel_e4[1] = 0;
    p.rot_e4[0] = -221; /* 3 sin 25 deg/s: nose up */
    p.rot_e4[1] = 474;  /* 3 cos 25 deg/s: nose right */
    p.rot_e4[2] = 27;   /* -3 sin 3 deg/s of roll */
    memset(&m, 0, sizeof m);
    T_EQ_INT(v2_motion_from_fsd(&p, 1000, &m), 0);
    T_ASSERT(iabs(m.yaw_rate - 4369) <= 40);
    T_ASSERT(iabs(m.pitch_rate) <= 40); /* 0.03 deg/s: the steps of PBH and of the rates */
    T_ASSERT(iabs(m.roll_rate) <= 40);
    v2_model(&m, 1000, &a);
    for (t = 1100; t <= 3000; t += 100) {
        v2_model(&m, t, &b);
        T_ASSERT(iabs(b.pitch - a.pitch) <= 6 && iabs(b.bank - a.bank) <= 6);
    }
    T_ASSERT(iabs(v2_ang16_diff(b.hdg, a.hdg) - 1092) <= 10); /* 6 degrees in 2 s */
    /* What the filter sends needs no pitch or roll rate: a TURN. */
    v2_filter_init(&f, NULL);
    T_ASSERT(v2_filter_step(&f, &m, &out) != 0);
    T_EQ_INT(out.kind, V2_MODEL_TURN);

    /* And out again: the same body rates, for clients that turn the
     * aircraft about its own axes. */
    T_EQ_INT(v2_fsd_from_motion(&out, 1000, V2_POS_FAST, &p), 0);
    T_ASSERT(iabs(p.rot_e4[0] + 221) <= 5);
    T_ASSERT(iabs(p.rot_e4[1] - 474) <= 5);
    T_ASSERT(iabs(p.rot_e4[2] - 27) <= 5);
}

/* The height above ground of the lines a pilot client gets: 0 on the ground
 * and never near the ground in the air, whatever the altitude is. */
static int32_t agl(double alt_ft, uint8_t flags, int kind)
{
    v2_motion m;
    v2_fsd_position p;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_LINEAR;
    m.t0 = 1000;
    m.lat = 1521134251u;
    m.alt = (int32_t)(alt_ft * 30.48);
    m.ve = 7000;
    m.flags = flags;
    p.agl_ft_e2 = -1;
    T_EQ_INT(v2_fsd_from_motion(&m, 1000, kind, &p), 0);
    return p.agl_ft_e2;
}

static void test_agl(void)
{
    static const int kinds[] = {V2_POS_FAST, V2_POS_SLOW, V2_POS_STOPPED};
    v2_motion m;
    v2_fsd_position p;
    size_t i;
    T_CASE("v2 fsd seam: height above ground");
    for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        T_ASSERT(iabs(agl(35000.0, 0, kinds[i]) - 3500000) <= 4);
        T_EQ_INT(agl(35000.0, V2_MF_ON_GROUND, kinds[i]), 0);
        /* a field at 242 ft: the flag alone decides, before and after */
        T_EQ_INT(agl(242.0, V2_MF_ON_GROUND, kinds[i]), 0);
        T_ASSERT(iabs(agl(242.0, 0, kinds[i]) - 24200) <= 4);
        T_EQ_INT(agl(199.0, 0, kinds[i]), 20000);
        T_EQ_INT(agl(0.0, 0, kinds[i]), 20000);
        /* a field below sea level */
        T_EQ_INT(agl(-1200.0, V2_MF_ON_GROUND, kinds[i]), 0);
        T_EQ_INT(agl(-1200.0, 0, kinds[i]), 20000);
    }
    T_EQ_INT(agl(5000.0, 0, V2_POS_PILOT), 0); /* @ has no such field */
    /* the altitude shown now counts, not the one the state began with */
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_LINEAR;
    m.t0 = 1000;
    m.lat = 1521134251u;
    m.alt = 30480; /* 1000 ft */
    m.vu = 1000;
    T_EQ_INT(v2_fsd_from_motion(&m, 2000, V2_POS_FAST, &p), 0);
    T_EQ_INT(p.agl_ft_e2, p.alt_ft_e2);
    T_ASSERT(p.agl_ft_e2 > 100000);
}

/* The height above ground of a ^ line of an aircraft at alt_ft (x 100),
 * once the terrain below it is known. */
static int32_t agl_over(int32_t alt_ft_e2, int32_t ground_ft, int kind)
{
    v2_fsd_position p;
    memset(&p, 0, sizeof p);
    p.kind = (uint8_t)kind;
    p.alt_ft_e2 = alt_ft_e2;
    p.agl_ft_e2 = 77777; /* what it was without */
    v2_fsd_set_ground(&p, ground_ft);
    return p.agl_ft_e2;
}

/* The terrain a line says: its feet, NO_GROUND, or NOT_SAID. */
#define NO_GROUND 99999
#define NOT_SAID 99998
static int32_t ground_of(int kind, int32_t alt_ft_e2, int32_t agl_ft_e2, int on_ground)
{
    v2_fsd_position p;
    int32_t ft = 12345;
    int r;
    memset(&p, 0, sizeof p);
    p.kind = (uint8_t)kind;
    p.alt_ft_e2 = alt_ft_e2;
    p.agl_ft_e2 = agl_ft_e2;
    p.pbh = on_ground ? 2u : 0u;
    r = v2_fsd_ground(&p, &ft);
    return r == 1 ? ft : r == 0 ? NO_GROUND : NOT_SAID;
}

static void test_ground(void)
{
    static const int kinds[] = {V2_POS_FAST, V2_POS_SLOW, V2_POS_STOPPED};
    size_t i;
    T_CASE("v2 fsd seam: the terrain below, both ways");
    T_EQ_INT(ground_of(V2_POS_PILOT, 25081, 810, 1), NOT_SAID);
    T_EQ_INT(ground_of(V2_POS_ATC, 0, 0, 1), NOT_SAID);
    T_EQ_INT(agl_over(25000, 242, V2_POS_PILOT), 77777); /* @ has no such field */
    for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        int k = kinds[i];
        T_EQ_INT(ground_of(k, 25081, 810, 1), 243); /* the example in docs/protocol.md, parked */
        T_EQ_INT(ground_of(k, 64200, 40000, 0), 242);
        T_EQ_INT(ground_of(k, 74100, 49999, 0), 241);
        T_EQ_INT(ground_of(k, 74200, 50000, 0), NO_GROUND); /* not low */
        T_EQ_INT(ground_of(k, 800, 800, 0), 0);             /* the sea is a terrain */
        T_EQ_INT(ground_of(k, 0, 1100, 0), -11);
        T_EQ_INT(ground_of(k, 24200, 0, 1), 242);
        T_EQ_INT(ground_of(k, 24200, -3, 1), 242);
        T_EQ_INT(ground_of(k, 24200, -6000, 1), NO_GROUND);
        T_EQ_INT(ground_of(k, 24200, 0, 0), NO_GROUND);  /* in the air at no height: never filled in */
        T_EQ_INT(ground_of(k, 24200, -3, 0), NO_GROUND);
        T_EQ_INT(ground_of(k, 3100000, 1000, 0), NO_GROUND); /* no such mountain */
        T_EQ_INT(ground_of(k, INT32_MIN, 1000, 0), NO_GROUND);
        T_EQ_INT(agl_over(25000, 242, k), 800);
        T_EQ_INT(agl_over(24000, 242, k), 0);           /* a little below it: on it */
        T_EQ_INT(agl_over(500, -11, k), 1600);
        T_EQ_INT(agl_over(124100, 242, k), 99900);      /* climbing away */
        T_EQ_INT(agl_over(124200, 242, k), 77777);      /* they do not go together */
        T_EQ_INT(agl_over(10000, 242, k), 77777);
        T_EQ_INT(agl_over(INT32_MAX, -30000, k), 77777);
        T_EQ_INT(agl_over(INT32_MIN, 30000, k), 77777);
    }
}

void suite_v2_fsdmotion(void)
{
    test_ground();
    test_agl();
    test_level_turn();
    test_from_fsd();
    test_rate_signs();
    test_to_fsd();
}
