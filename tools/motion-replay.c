/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* motion-replay: tune and check the v2 motion contract.
 *
 * Generates a seeded synthetic flight corpus (30 Hz truth with simulator
 * noise), runs each flight through the sender filter (src/v2/filter.c) at
 * every tier's default demand, sends the chosen states over a simulated lossy
 * link encoded as real STATE records (src/v2/state.c) with latest-state
 * reliability, decodes them in a simulated receiver that converges to each
 * new model, and measures what the receiver shows against the truth.
 *
 *   motion-replay [options]
 *     --check          exit 1 unless every tier meets the acceptance rule
 *     --seed N         corpus and link seed (default 1)
 *     --loss PCT       packet loss each way, percent (default 2)
 *     --latency MS     one-way latency (default 40) --jitter MS (default 20)
 *     --pct N          divergence trigger at N% of the budget (default: filter default)
 *     --flight NAME    one flight only
 *     --verbose        one line per flight and tier
 *     --vectors DIR    write DIR/model.tsv and DIR/filter.tsv (conformance vectors)
 *
 * Acceptance (docs/protocol-v2-motion.md): for every tier, across the corpus
 * at 2% loss, the receiver's error is within the tier's budgets for at least
 * 99% of the time and never exceeds 3x the budget.
 *
 * Real recordings are not in the repository yet; this corpus is synthetic
 * (kinematic models with scripted controls, turbulence and sensor noise).
 *
 * Built with libm (the truth generator uses floating point); the code under
 * test is integer only. tests/unit/test_v2_replay.c includes this file with
 * MOTION_REPLAY_NO_MAIN: `make test` runs the acceptance check (the whole
 * corpus takes about a second) and regenerates the conformance vectors to
 * compare them with tests/fixtures/v2/motion/.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "v2/filter.h"
#include "v2/motion.h"
#include "v2/state.h"

#define MR_PI 3.14159265358979323846
#define MR_R 6371000.0
#define MR_G 9.80665
#define MR_FPS 30
#define MR_SUB 8 /* integration steps per frame */

/* ---- PRNG ---------------------------------------------------------------------- */

typedef struct {
    unsigned long long s;
} mr_rng;

static unsigned long long mr_next(mr_rng *r)
{
    r->s ^= r->s >> 12;
    r->s ^= r->s << 25;
    r->s ^= r->s >> 27;
    return r->s * 2685821657736338717ull;
}

static double mr_unif(mr_rng *r) { return (double)(mr_next(r) >> 11) / 9007199254740992.0; }

static double mr_gauss(mr_rng *r)
{
    double u = mr_unif(r), v = mr_unif(r);
    if (u < 1e-300)
        u = 1e-300;
    return sqrt(-2.0 * log(u)) * cos(2.0 * MR_PI * v);
}

/* ---- truth simulator ------------------------------------------------------------ */

enum { MODE_GROUND, MODE_AIR, MODE_AERO };

typedef struct {
    int mode;
    double lat, lon, alt;      /* deg, deg, m */
    double hdg, bank, pitch;   /* deg */
    double spd;                /* m/s: air: horizontal TAS; ground: along heading (signed); aero: along path */
    double vs;                 /* m/s (air) */
    double wind_n, wind_e;     /* m/s */
    /* rates (deg/s) and accelerations (m/s^2) as integrated */
    double roll_rate, pitch_rate, turn_rate, acc, vacc;
    /* controls */
    double c_bank, c_roll_max, c_roll_acc;
    double c_roll_cmd;                 /* commanded roll rate (deg/s) for rolls; NAN = hold c_bank */
    double c_spd, c_acc_max, c_jerk;
    double c_vs, c_vacc_max;
    double c_turn, c_turn_acc;         /* ground turn rate target (deg/s), its rate of change */
    double c_pitch, c_pitch_rate_max;  /* aero / scripted pitch target (deg); NAN = automatic */
    double aoa;                        /* deg added to the path angle in automatic pitch */
    double terrain;                    /* m, ground mode altitude */
    /* turbulence: OU processes, scale 0 = calm */
    double turb, tb, tv, ts, tp;
    v2_discrete disc;
    int paused, teleport;
} mr_sim;

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static double wrap360(double d)
{
    d = fmod(d, 360.0);
    return d < 0 ? d + 360.0 : d;
}

static double wrap180(double d)
{
    d = wrap360(d + 180.0) - 180.0;
    return d;
}

/* Move toward target at a limited rate of change. */
static double slew(double v, double target, double max_step)
{
    double d = target - v;
    return v + clampd(d, -max_step, max_step);
}

/* Ground velocity (north, east, up) in m/s. */
static void sim_vel(const mr_sim *s, double *vn, double *ve, double *vu)
{
    double h = s->hdg * MR_PI / 180.0;
    if (s->mode == MODE_GROUND) {
        *vn = s->spd * cos(h);
        *ve = s->spd * sin(h);
        *vu = 0;
    } else if (s->mode == MODE_AERO) {
        double p = s->pitch * MR_PI / 180.0;
        *vn = s->spd * cos(p) * cos(h) + s->wind_n;
        *ve = s->spd * cos(p) * sin(h) + s->wind_e;
        *vu = s->spd * sin(p);
    } else {
        *vn = s->spd * cos(h) + s->wind_n;
        *ve = s->spd * sin(h) + s->wind_e;
        *vu = s->vs;
    }
}

static void sim_step(mr_sim *s, double dt, mr_rng *rng)
{
    double vn, ve, vu, want, tgt_pitch, lat_r;
    if (s->paused)
        return;
    /* turbulence (Ornstein-Uhlenbeck, time constant ~1.5 s) */
    if (s->turb > 0) {
        double k = dt / 1.5, q = sqrt(2.0 * k);
        s->tb += -k * s->tb + q * mr_gauss(rng);
        s->tv += -k * s->tv + q * mr_gauss(rng);
        s->ts += -k * s->ts + q * mr_gauss(rng);
        s->tp += -k * s->tp + q * mr_gauss(rng);
    }
    /* roll: rate toward the bank target with a roll-acceleration limit */
    if (isnan(s->c_roll_cmd))
        want = clampd(2.5 * wrap180(s->c_bank + s->turb * 3.0 * s->tb - s->bank), -s->c_roll_max, s->c_roll_max);
    else
        want = s->c_roll_cmd;
    s->roll_rate = slew(s->roll_rate, want, s->c_roll_acc * dt);
    s->bank = wrap180(s->bank + s->roll_rate * dt);
    /* speed: acceleration toward the target with a jerk limit */
    want = clampd(0.5 * (s->c_spd + s->turb * 1.0 * s->ts - s->spd), -s->c_acc_max, s->c_acc_max);
    s->acc = slew(s->acc, want, s->c_jerk * dt);
    s->spd += s->acc * dt;
    if (s->mode == MODE_GROUND) {
        s->turn_rate = slew(s->turn_rate, s->c_turn, s->c_turn_acc * dt);
        s->vs = 0;
        s->vacc = 0;
        s->alt = s->terrain;
        tgt_pitch = isnan(s->c_pitch) ? 0.0 : s->c_pitch;
    } else {
        if (s->mode == MODE_AIR) {
            want = clampd(1.0 * (s->c_vs + s->turb * 1.5 * s->tv - s->vs), -s->c_vacc_max, s->c_vacc_max);
            s->vacc = slew(s->vacc, want, 4.0 * dt);
            s->vs += s->vacc * dt;
        }
        s->turn_rate = fabs(s->bank) < 80.0 && s->spd > 5.0
                           ? MR_G * tan(s->bank * MR_PI / 180.0) / s->spd * 180.0 / MR_PI
                           : 0.0;
        if (s->mode == MODE_AIR)
            tgt_pitch = atan2(s->vs, s->spd) * 180.0 / MR_PI + s->aoa + s->turb * 1.0 * s->tp;
        else
            tgt_pitch = s->c_pitch;
        if (!isnan(s->c_pitch) && s->mode == MODE_AIR)
            tgt_pitch = s->c_pitch;
    }
    want = clampd(3.0 * wrap180(tgt_pitch - s->pitch), -s->c_pitch_rate_max, s->c_pitch_rate_max);
    s->pitch_rate = slew(s->pitch_rate, want, 4.0 * s->c_pitch_rate_max * dt);
    s->pitch += s->pitch_rate * dt;
    if (s->mode != MODE_AERO)
        s->pitch = clampd(s->pitch, -89.0, 89.0);
    else
        s->pitch = wrap180(s->pitch);
    s->hdg = wrap360(s->hdg + s->turn_rate * dt);
    sim_vel(s, &vn, &ve, &vu);
    lat_r = s->lat * MR_PI / 180.0;
    s->lat += vn * dt / MR_R * 180.0 / MR_PI;
    s->lon += ve * dt / (MR_R * cos(lat_r)) * 180.0 / MR_PI;
    if (s->lon > 180.0)
        s->lon -= 360.0;
    if (s->lon < -180.0)
        s->lon += 360.0;
    if (s->mode != MODE_GROUND)
        s->alt += vu * dt;
}

/* Frame k is stamped at a whole millisecond and the simulator state is
 * exactly that instant's, as a simulator stamping its frames would do. */
static uint32_t frame_ms(long k) { return (uint32_t)((k * 1000 + MR_FPS / 2) / MR_FPS); }

/* Advance from frame k to frame k + 1. */
static void sim_frame(mr_sim *s, long k, mr_rng *rng)
{
    double dt = (double)(frame_ms(k + 1) - frame_ms(k)) / 1000.0 / MR_SUB;
    int i;
    for (i = 0; i < MR_SUB; i++)
        sim_step(s, dt, rng);
}

static int32_t q32(double v, double lo, double hi)
{
    v = clampd(v, lo, hi);
    return (int32_t)floor(v + 0.5);
}

static uint16_t qang16(double deg) { return (uint16_t)(q32(wrap360(deg) * 65536.0 / 360.0, 0, 65536.0) & 0xffff); }

static int16_t qang16s(double deg)
{
    int32_t v = q32(wrap180(deg) * 65536.0 / 360.0, -32768.0, 32767.0);
    return (int16_t)v;
}

static int32_t qrate(double dps) { return q32(dps * 524288.0 / 360.0, -V2_RATE_MAX, V2_RATE_MAX); }

/* Quantize the simulator's state as the sender would (with sensor noise). */
static void sim_truth(const mr_sim *s, uint32_t t_ms, mr_rng *rng, double noise, v2_motion *m)
{
    double vn, ve, vu, gs, along, h = s->hdg * MR_PI / 180.0;
    double an, ae;
    memset(m, 0, sizeof *m);
    sim_vel(s, &vn, &ve, &vu);
    m->t0 = t_ms;
    m->kind = V2_MODEL_FULL;
    m->flags = (uint8_t)((s->mode == MODE_GROUND ? V2_MF_ON_GROUND : 0u) | (s->paused ? V2_MF_PAUSED : 0u) |
                         (s->teleport ? V2_MF_TELEPORT : 0u));
    m->lat = (uint32_t)q32((s->lat + 90.0) * 4294967296.0 / 360.0 + noise * 0.3 * mr_gauss(rng), 0, 2147483648.0);
    m->lon = (uint32_t)(uint64_t)(int64_t)floor(s->lon * 4294967296.0 / 360.0 + 0.5 + noise * 0.3 * mr_gauss(rng));
    m->alt = q32(s->alt * 100.0 + noise * 0.5 * mr_gauss(rng), V2_ALT_MIN, V2_ALT_MAX);
    m->hdg = qang16(s->hdg + noise * 0.01 * mr_gauss(rng));
    m->pitch = qang16s(s->pitch + noise * 0.01 * mr_gauss(rng));
    m->bank = qang16s(s->bank + noise * 0.01 * mr_gauss(rng));
    if (s->paused) {
        m->disc = s->disc;
        return;
    }
    m->vn = q32(vn * 100.0 + noise * 2.0 * mr_gauss(rng), -V2_VEL_H_MAX, V2_VEL_H_MAX);
    m->ve = q32(ve * 100.0 + noise * 2.0 * mr_gauss(rng), -V2_VEL_H_MAX, V2_VEL_H_MAX);
    m->vu = s->mode == MODE_GROUND ? 0 : q32(vu * 100.0 + noise * 2.0 * mr_gauss(rng), -V2_VEL_V_MAX, V2_VEL_V_MAX);
    /* measured rates: heading (yaw), bank (roll), pitch rates; acceleration
     * along the ground velocity (or the heading when slow) and vertical */
    m->yaw_rate = qrate(s->turn_rate + noise * 0.1 * mr_gauss(rng));
    m->roll_rate = qrate(s->roll_rate + noise * 0.1 * mr_gauss(rng));
    m->pitch_rate = qrate(s->pitch_rate + noise * 0.1 * mr_gauss(rng));
    gs = sqrt(vn * vn + ve * ve);
    if (s->mode == MODE_AERO) {
        double p = s->pitch * MR_PI / 180.0, w = s->turn_rate * MR_PI / 180.0, q = s->pitch_rate * MR_PI / 180.0;
        double hs = s->spd * cos(p);
        /* d/dt of the horizontal velocity, then its along-track part */
        an = (s->acc * cos(p) - s->spd * sin(p) * q) * cos(h) - hs * sin(h) * w;
        ae = (s->acc * cos(p) - s->spd * sin(p) * q) * sin(h) + hs * cos(h) * w;
        m->acc_vert = q32((s->acc * sin(p) + s->spd * cos(p) * q) * 100.0 + noise * 5.0 * mr_gauss(rng), -V2_ACC_MAX,
                          V2_ACC_MAX);
    } else {
        double w = s->turn_rate * MR_PI / 180.0;
        an = s->acc * cos(h) - s->spd * sin(h) * w;
        ae = s->acc * sin(h) + s->spd * cos(h) * w;
        m->acc_vert = s->mode == MODE_GROUND ? 0 : q32(s->vacc * 100.0 + noise * 5.0 * mr_gauss(rng), -V2_ACC_MAX, V2_ACC_MAX);
    }
    along = gs >= 1.0 ? (an * vn + ae * ve) / gs : an * cos(h) + ae * sin(h);
    m->acc_along = q32(along * 100.0 + noise * 5.0 * mr_gauss(rng), -V2_ACC_MAX, V2_ACC_MAX);
    m->disc = s->disc;
}

/* ---- flights -------------------------------------------------------------------- */

typedef struct {
    const char *name;
    double secs;
    double observer_m; /* tier A nearest observer (sets tier A's budget) */
    void (*init)(mr_sim *s);
    void (*script)(mr_sim *s, double t);
} mr_flight;

static void base_air(mr_sim *s, double spd, double alt)
{
    memset(s, 0, sizeof *s);
    s->mode = MODE_AIR;
    s->lat = 40.64;
    s->lon = -73.78;
    s->alt = alt;
    s->spd = spd;
    s->c_spd = spd;
    s->c_roll_max = 5.0;
    s->c_roll_acc = 10.0;
    s->c_acc_max = 1.0;
    s->c_jerk = 0.5;
    s->c_vacc_max = 1.5;
    s->c_turn_acc = 10.0;
    s->c_pitch = NAN;
    s->c_roll_cmd = NAN;
    s->c_pitch_rate_max = 3.0;
    s->aoa = 2.5;
    s->pitch = 2.5;
    s->wind_n = -8.0;
    s->wind_e = 12.0;
    s->disc.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_STROBE;
    s->disc.engines = 0x03;
    s->disc.xpdr_code = 02351;
    s->disc.xpdr_mode = V2_XPDR_MODE_C;
}

static void base_ground(mr_sim *s)
{
    base_air(s, 0, 4.0);
    s->mode = MODE_GROUND;
    s->terrain = 4.0;
    s->wind_n = s->wind_e = 0;
    s->c_acc_max = 1.0;
    s->c_jerk = 1.0;
    s->pitch = 0;
    s->disc.config = V2_CFG_GEAR_DOWN;
    s->disc.lights = V2_LIGHT_NAV;
    s->disc.engines = 0;
    s->disc.xpdr_mode = V2_XPDR_STANDBY;
}

/* parked: still, beacon and engines come on, the sim pauses for 20 s */
static void init_parked(mr_sim *s) { base_ground(s); s->hdg = 312.0; }

static void script_parked(mr_sim *s, double t)
{
    if (t > 60)
        s->disc.lights |= V2_LIGHT_BEACON;
    if (t > 90)
        s->disc.engines = 0x01;
    if (t > 120)
        s->disc.engines = 0x03;
    s->paused = t > 150 && t < 170;
}

/* pushback: 20 s parked, push back with a turn, stop, engine start */
static void init_pushback(mr_sim *s)
{
    base_ground(s);
    s->hdg = 40.0;
    s->disc.lights |= V2_LIGHT_BEACON;
    s->c_acc_max = 0.3;
    s->c_jerk = 0.3;
    s->c_turn_acc = 2.0;
}

static void script_pushback(mr_sim *s, double t)
{
    s->c_spd = t > 20 && t < 85 ? -1.6 : 0.0;
    s->c_turn = t > 35 && t < 65 ? -3.0 : 0.0;
    if (t > 95)
        s->disc.engines = 0x02;
    if (t > 110)
        s->disc.engines = 0x03;
}

/* taxi: accelerate, straights, 90 degree turns, a queue with stops */
static void init_taxi(mr_sim *s)
{
    base_ground(s);
    s->hdg = 130.0;
    s->disc.lights |= V2_LIGHT_BEACON | V2_LIGHT_TAXI;
    s->disc.engines = 0x03;
    s->c_turn_acc = 8.0;
}

static void script_taxi(mr_sim *s, double t)
{
    double cyc = fmod(t, 75.0);
    s->c_spd = t < 5 ? 0 : (cyc > 40 && cyc < 50) ? 4.0 : 9.0;
    s->c_turn = (cyc > 40 && cyc < 58) ? 5.0 : 0.0; /* 90 degrees at 4-9 m/s */
    if (t > 190 && t < 260) { /* queue: creep and stop */
        double q = fmod(t - 190, 20.0);
        s->c_spd = q < 6 ? 2.5 : 0.0;
        s->c_turn = 0;
    }
}

/* takeoff: line up, roll, rotate, lift off, initial climb, gear up */
static void init_takeoff(mr_sim *s)
{
    base_ground(s);
    s->hdg = 44.0;
    s->disc.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_STROBE | V2_LIGHT_LANDING;
    s->disc.engines = 0x03;
    s->disc.flaps = 15;
    s->disc.xpdr_mode = V2_XPDR_MODE_C;
    s->c_acc_max = 2.2;
    s->c_jerk = 1.5;
    s->c_pitch_rate_max = 3.0;
}

static void script_takeoff(mr_sim *s, double t)
{
    if (t < 10) {
        s->c_spd = 0;
        return;
    }
    if (s->mode == MODE_GROUND) {
        s->c_spd = 90.0;
        if (s->spd > 72.0)
            s->c_pitch = 9.0; /* rotate */
        if (s->spd > 78.0) {
            s->mode = MODE_AIR;
            s->vs = 0.5;
            s->c_vs = 9.0;
            s->c_spd = 85.0;
            s->c_pitch = NAN;
            s->aoa = 7.0;
            s->wind_n = s->wind_e = 0;
        }
    } else {
        if (s->alt > 60)
            s->disc.config &= (uint8_t)~V2_CFG_GEAR_DOWN;
        if (s->alt > 300) {
            s->disc.flaps = 0;
            s->c_spd = 110;
        }
    }
}

/* climb: 150 m/s at 10 m/s up, gentle turns, speed increase */
static void init_climb(mr_sim *s) { base_air(s, 150.0, 2000.0); s->vs = 10.0; s->c_vs = 10.0; s->hdg = 80; }

static void script_climb(mr_sim *s, double t)
{
    s->c_bank = (t > 60 && t < 90) ? 20.0 : (t > 150 && t < 170) ? -15.0 : 0.0;
    s->c_spd = t > 100 ? 170.0 : 150.0;
    s->c_vs = t > 200 ? 6.0 : 10.0;
}

/* cruise: 240 m/s level, crosswind; one heading change */
static void init_cruise(mr_sim *s) { base_air(s, 240.0, 11000.0); s->hdg = 265; s->wind_n = 20; s->wind_e = -30; }

static void script_cruise(mr_sim *s, double t) { s->c_bank = (t > 300 && t < 315) ? 10.0 : 0.0; }

/* hold: racetrack, standard-rate turns with roll in and out */
static void init_hold(mr_sim *s) { base_air(s, 110.0, 3000.0); s->hdg = 180; }

static void script_hold(mr_sim *s, double t)
{
    double cyc = fmod(t, 240.0);
    /* 3 deg/s at 110 m/s needs about 30 degrees of bank: 60 s per 180 */
    s->c_bank = (cyc > 60 && cyc < 120) || (cyc > 180) ? 30.3 : 0.0;
}

/* approach: intercept turn, 3 degree glide slope, speed and config changes */
static void init_approach(mr_sim *s) { base_air(s, 90.0, 900.0); s->hdg = 300; s->disc.flaps = 5; }

static void script_approach(mr_sim *s, double t)
{
    s->c_bank = (t > 20 && t < 45) ? 25.0 : 0.0;
    s->c_vs = t > 60 ? -3.8 : 0.0;
    s->c_spd = t > 100 ? 72.0 : 85.0;
    if (t > 80) {
        s->disc.config |= V2_CFG_GEAR_DOWN;
        s->disc.flaps = 15;
    }
    if (t > 120) {
        s->disc.flaps = 30;
        s->disc.lights |= V2_LIGHT_LANDING;
    }
    if (t > 180)
        s->disc.flaps = 40;
}

/* landing: short final, flare, touchdown, braking to taxi speed, turn off */
static void init_landing(mr_sim *s)
{
    base_air(s, 72.0, 190.0);
    s->vs = -3.8;
    s->c_vs = -3.8;
    s->hdg = 44;
    s->wind_n = s->wind_e = 0;
    s->disc.config = V2_CFG_GEAR_DOWN;
    s->disc.flaps = 40;
    s->disc.lights |= V2_LIGHT_LANDING;
    s->c_acc_max = 2.5;
    s->c_jerk = 2.0;
}

static void script_landing(mr_sim *s, double t)
{
    (void)t;
    if (s->mode == MODE_AIR) {
        double h = s->alt - 4.0;
        s->c_spd = 70;
        if (h < 15) { /* flare */
            s->c_vs = -0.6;
            s->c_vacc_max = 1.0;
            s->aoa = 6.0;
            s->c_spd = 64;
        }
        if (h <= 0.0) {
            s->mode = MODE_GROUND;
            s->terrain = 4.0;
            s->c_pitch = 0;
            s->disc.config |= V2_CFG_SPOILERS | V2_CFG_REVERSERS;
        }
    } else {
        s->c_spd = 12.0;
        if (s->spd < 30)
            s->disc.config &= (uint8_t)~(V2_CFG_SPOILERS | V2_CFG_REVERSERS);
        if (s->spd < 13)
            s->c_turn = fmod(t, 60) < 15 ? 4.0 : 0.0;
    }
}

/* formation: the wingman of a pair 20 m from its lead (the observer) */
static void init_formation(mr_sim *s) { base_air(s, 120.0, 1500.0); s->c_roll_max = 15; s->c_roll_acc = 30; s->turb = 0.15; }

static void script_formation(mr_sim *s, double t)
{
    double cyc = fmod(t, 90.0);
    s->c_bank = cyc > 20 && cyc < 45 ? 45.0 : cyc > 60 && cyc < 75 ? -30.0 : 0.0;
    s->c_vs = cyc > 45 && cyc < 60 ? 8.0 : cyc > 75 ? -8.0 : 0.0;
}

/* aerobatics: loops, aileron rolls, a steep turn */
static void init_aero(mr_sim *s)
{
    base_air(s, 80.0, 1500.0);
    s->mode = MODE_AERO;
    s->c_pitch = 0;
    s->pitch = 0;
    s->c_roll_max = 180;
    s->c_roll_acc = 600;
    s->c_pitch_rate_max = 40;
    s->c_acc_max = 8;
    s->c_jerk = 10;
}

static void script_aero(mr_sim *s, double t)
{
    double cyc = fmod(t, 60.0);
    if (cyc < 12) { /* loop: pitch rate ~30 deg/s */
        s->c_pitch = wrap180(cyc * 30.0);
        s->c_spd = 80 - 20 * sin(cyc / 12.0 * MR_PI);
    } else if (cyc < 30) {
        s->c_pitch = 0;
        s->c_spd = 80;
        /* an aileron roll: 180 deg/s for 2 s, then level */
        s->c_roll_cmd = cyc > 16 && cyc < 18 ? 180.0 : NAN;
        s->c_bank = 0;
    } else if (cyc < 45) {
        s->c_pitch = 0;
        s->c_bank = 60;
    } else {
        s->c_bank = 0;
        s->c_pitch = 0;
    }
}

/* turbulence: approach-speed level flight in moderate turbulence */
static void init_turb(mr_sim *s) { base_air(s, 110.0, 1800.0); s->turb = 1.0; s->c_roll_max = 10; s->c_roll_acc = 25; }

static void script_turb(mr_sim *s, double t) { s->c_bank = (t > 100 && t < 140) ? 20.0 : 0.0; }

static const mr_flight FLIGHTS[] = {
    {"parked", 240, 50, init_parked, script_parked},
    {"pushback", 150, 50, init_pushback, script_pushback},
    {"taxi", 300, 50, init_taxi, script_taxi},
    {"takeoff", 120, 200, init_takeoff, script_takeoff},
    {"climb", 240, 200, init_climb, script_climb},
    {"cruise", 600, 200, init_cruise, script_cruise},
    {"hold", 480, 200, init_hold, script_hold},
    {"approach", 300, 200, init_approach, script_approach},
    {"landing", 150, 200, init_landing, script_landing},
    {"formation", 300, 20, init_formation, script_formation},
    {"aerobatics", 180, 200, init_aero, script_aero},
    {"turbulence", 300, 200, init_turb, script_turb},
};
#define N_FLIGHTS (sizeof FLIGHTS / sizeof FLIGHTS[0])

/* ---- tiers as replayed ------------------------------------------------------------ */

#define N_TIERS 7
static const char *const TIER_NAMES[N_TIERS] = {"A", "B", "C", "D", "E", "nobody", "ATC"};

static void tier_demand(int tier, double observer_m, v2_demand *d)
{
    if (tier == V2_TIER_ATC)
        v2_demand_atc(1000u, 2000u, 5000u, d); /* tower: 1 Hz, 20 m resolution, 5 s */
    else
        v2_demand_default(tier, (uint32_t)(observer_m * 100.0), d);
}

/* ---- link and receiver ---------------------------------------------------------------- */

typedef struct {
    double loss;          /* fraction */
    uint32_t latency_ms, jitter_ms;
} mr_link;

#define MR_MAXQ 256

typedef struct {
    uint32_t at;
    uint64_t pkt;
    size_t len;
    uint8_t body[64 + V2_STATE_RECORD_MAX];
} mr_packet;

typedef struct {
    uint32_t at;
    uint64_t pkt;
} mr_ack;

typedef struct {
    uint64_t pkt;
    uint32_t sent;
    int done;
} mr_flight_pkt;

typedef struct {
    /* totals */
    double frames, within, sends, resends, bytes, full_bytes, fulls;
    double max_pos_ratio, max_att_ratio;
    unsigned long decode_fail;
    double why[7];     /* sends by trigger bit */
    double kind_n[4], kind_delta_b[4], kind_delta_n[4]; /* sends by model kind; delta bytes by kind */
    /* error histogram of pos error / budget, 0.01 steps up to 10 */
    unsigned long hist[1001];
} mr_stats;

static void stats_add(mr_stats *a, const mr_stats *b)
{
    size_t i;
    a->frames += b->frames;
    a->within += b->within;
    a->sends += b->sends;
    a->resends += b->resends;
    a->bytes += b->bytes;
    a->full_bytes += b->full_bytes;
    a->fulls += b->fulls;
    a->decode_fail += b->decode_fail;
    for (i = 0; i < 7; i++)
        a->why[i] += b->why[i];
    for (i = 0; i < 4; i++) {
        a->kind_n[i] += b->kind_n[i];
        a->kind_delta_b[i] += b->kind_delta_b[i];
        a->kind_delta_n[i] += b->kind_delta_n[i];
    }
    if (b->max_pos_ratio > a->max_pos_ratio)
        a->max_pos_ratio = b->max_pos_ratio;
    if (b->max_att_ratio > a->max_att_ratio)
        a->max_att_ratio = b->max_att_ratio;
    for (i = 0; i < 1001; i++)
        a->hist[i] += b->hist[i];
}

static double stats_pct(const mr_stats *s, double q)
{
    unsigned long total = 0, acc = 0;
    size_t i;
    for (i = 0; i < 1001; i++)
        total += s->hist[i];
    for (i = 0; i < 1001; i++) {
        acc += s->hist[i];
        if ((double)acc >= q * (double)total)
            return (double)i / 100.0;
    }
    return 10.0;
}

typedef struct {
    double secs_scale; /* 1 = full flights */
    unsigned long long seed;
    mr_link link;
    int pct;           /* trigger percent; 0 = filter default */
    const char *only;
    int verbose;
} mr_opts;

/* Encode the newest state for the receiver: a delta against its acknowledged
 * baseline when the sender still holds it, else a full record. */
static size_t encode_for(const v2_hist *hist, const v2_lsr *lsr, const v2_motion *m, uint32_t now, uint8_t *out,
                         size_t cap, int *full)
{
    v2_state_writer w;
    uint16_t aseq;
    const v2_motion *base = NULL;
    v2_state_begin(&w, out, cap, now);
    if (v2_lsr_acked_seq(lsr, 0, &aseq))
        base = v2_hist_find(hist, aseq);
    *full = 1;
    if (base != NULL && base->seq != m->seq) {
        int r = v2_state_put_delta(&w, 7u, m, base, 0);
        if (r == 0) {
            *full = 0;
            return v2_state_end(&w);
        }
    }
    if (v2_state_put_full(&w, 7u, m, 1) != 0)
        return 0;
    return v2_state_end(&w);
}

static int run_one(const mr_flight *fl, int tier, const mr_opts *o, mr_stats *st)
{
    mr_sim sim;
    mr_rng rng, net;
    v2_filter f;
    v2_filter_params fp;
    v2_demand d;
    v2_hist shist, rhist;
    v2_lsr lsr;
    v2_lsr_entry lent[1];
    v2_lsr_rec lring[64];
    static mr_packet q[MR_MAXQ];
    static mr_ack aq[MR_MAXQ];
    static mr_flight_pkt inflight[MR_MAXQ];
    size_t nq = 0, naq = 0, nin = 0;
    v2_motion rmodel, newest;
    v2_blend rblend;
    int have_r = 0, have_newest = 0;
    uint64_t pkt = 0;
    uint16_t seq = 1;
    uint32_t rto = 2u * (o->link.latency_ms + o->link.jitter_ms) + 20u;
    long frames = (long)(fl->secs * o->secs_scale * MR_FPS), k;
    int head;

    memset(st, 0, sizeof *st);
    memset(&rblend, 0, sizeof rblend);
    rng.s = o->seed * 0x9E3779B97F4A7C15ull + (unsigned long long)(fl - FLIGHTS) * 7919u + 1u;
    net.s = o->seed * 0xD1B54A32D192ED03ull + (unsigned long long)tier * 104729u + (unsigned long long)(fl - FLIGHTS) + 3u;
    fl->init(&sim);
    v2_filter_params_default(&fp);
    if (o->pct > 0)
        fp.trigger_pct = (uint32_t)o->pct;
    v2_filter_init(&f, &fp);
    tier_demand(tier, fl->observer_m, &d);
    v2_filter_set_demand(&f, &d);
    v2_hist_init(&shist);
    v2_hist_init(&rhist);
    v2_lsr_init(&lsr, lent, 1, lring, 64);
    head = (d.flags & V2_DF_HEADING_ONLY) != 0;

    for (k = 0; k < frames; k++) {
        uint32_t now = frame_ms(k) + 100000u;
        double t = (double)frame_ms(k) / 1000.0;
        v2_motion truth, out;
        unsigned why;
        int i, send_newest = 0;
        size_t j;

        fl->script(&sim, t);
        sim_truth(&sim, now, &rng, 1.0, &truth);
        sim_frame(&sim, k, &rng);

        /* sender: acks that arrived, losses detected by timeout */
        for (j = 0; j < naq;) {
            if (v2_time_diff(now, aq[j].at) >= 0) {
                size_t x;
                v2_lsr_acked(&lsr, aq[j].pkt);
                for (x = 0; x < nin; x++)
                    if (inflight[x].pkt == aq[j].pkt)
                        inflight[x].done = 1;
                aq[j] = aq[--naq];
            } else {
                j++;
            }
        }
        for (j = 0; j < nin;) {
            if (!inflight[j].done && v2_time_diff(now, inflight[j].sent) >= (int32_t)rto) {
                v2_lsr_lost(&lsr, inflight[j].pkt);
                inflight[j].done = 1;
            }
            if (inflight[j].done)
                inflight[j] = inflight[--nin];
            else
                j++;
        }

        why = v2_filter_step(&f, &truth, &out);
        if (why) {
            out.seq = seq++;
            v2_filter_commit(&f, &out);
            v2_hist_put(&shist, &out);
            (void)v2_lsr_new_state(&lsr, 0, out.seq);
            newest = out;
            have_newest = 1;
            send_newest = 1;
            st->sends += 1;
            st->kind_n[out.kind & 3u] += 1;
            for (i = 0; i < 7; i++)
                if (why & (1u << i))
                    st->why[i] += 1;
        } else if (have_newest && v2_lsr_needs_send(&lsr, 0)) {
            send_newest = 1;
            st->resends += 1;
        }
        if (send_newest && nq < MR_MAXQ && nin < MR_MAXQ) {
            mr_packet *p = &q[nq];
            int full;
            p->len = encode_for(&shist, &lsr, &newest, now, p->body, sizeof p->body, &full);
            if (p->len == 0)
                return -1;
            st->bytes += (double)p->len - V2_STATE_HEADER;
            if (full) {
                st->fulls += 1;
                st->full_bytes += (double)p->len - V2_STATE_HEADER;
            } else {
                st->kind_delta_b[newest.kind & 3u] += (double)p->len - V2_STATE_HEADER;
                st->kind_delta_n[newest.kind & 3u] += 1;
            }
            p->pkt = ++pkt;
            (void)v2_lsr_sent(&lsr, 0, p->pkt);
            inflight[nin].pkt = p->pkt;
            inflight[nin].sent = now;
            inflight[nin].done = 0;
            nin++;
            p->at = now + o->link.latency_ms + (uint32_t)(mr_next(&net) % (o->link.jitter_ms + 1u));
            if (mr_unif(&net) >= o->link.loss)
                nq++;
        }

        /* receiver: deliveries due now, in arrival order */
        for (;;) {
            size_t best = nq;
            for (j = 0; j < nq; j++)
                if (v2_time_diff(now, q[j].at) >= 0 && (best == nq || v2_time_diff(q[j].at, q[best].at) < 0))
                    best = j;
            if (best == nq)
                break;
            {
                v2_state_reader r;
                v2_state_rec rec;
                v2_motion got;
                const v2_motion *base = NULL, *last = v2_hist_newest(&rhist);
                int ok = v2_state_open(&r, q[best].body, q[best].len) == 0 && v2_state_next(&r, &rec) == 1;
                if (ok && rec.delta)
                    base = v2_hist_find(&rhist, rec.base_seq);
                ok = ok && v2_state_resolve(&rec, base, last ? &last->disc : NULL, &got) == 0;
                if (!ok) {
                    st->decode_fail++;
                } else {
                    uint32_t at = q[best].at;
                    v2_hist_put(&rhist, &got);
                    if (!have_r || v2_seq_diff(got.seq, rmodel.seq) > 0) {
                        v2_pose shown;
                        if (have_r)
                            v2_blend_pose(&rblend, &rmodel, at, &shown);
                        else
                            v2_model(&got, at, &shown);
                        v2_blend_start(&rblend, &shown, &got, at, d.pos_cm, d.att ? d.att : 65535u);
                        rmodel = got;
                        have_r = 1;
                    }
                    if (naq < MR_MAXQ && mr_unif(&net) >= o->link.loss) {
                        aq[naq].pkt = q[best].pkt;
                        aq[naq].at = at + o->link.latency_ms + (uint32_t)(mr_next(&net) % (o->link.jitter_ms + 1u));
                        naq++;
                    }
                }
                q[best] = q[--nq];
            }
        }

        /* what the receiver shows, against the truth */
        if (have_r) {
            v2_pose shown, real;
            double pr, ar = 0;
            uint32_t pe;
            size_t bin;
            v2_blend_pose(&rblend, &rmodel, now, &shown);
            v2_pose_of(&truth, &real);
            pe = v2_dist_cm(&shown, &real, (truth.flags & V2_MF_ON_GROUND) != 0);
            pr = (double)pe / (double)d.pos_cm;
            if (d.att != 0)
                ar = (double)v2_att_err(&shown, &real, head) / (double)d.att;
            st->frames += 1;
            if (pr <= 1.0 && ar <= 1.0)
                st->within += 1;
            if (pr > st->max_pos_ratio)
                st->max_pos_ratio = pr;
            if (ar > st->max_att_ratio)
                st->max_att_ratio = ar;
            bin = (size_t)(pr * 100.0 + 0.5);
            st->hist[bin > 1000 ? 1000 : bin]++;
        }
    }
    return 0;
}

/* Fixed-rate comparison: every frame at the ceiling, as full records. */
static double fixed_rate_hz(int tier, double observer_m)
{
    v2_demand d;
    tier_demand(tier, observer_m, &d);
    return (double)d.ceiling_mhz / 1000.0;
}

static int replay_run(const mr_opts *o, FILE *out)
{
    mr_stats per[N_TIERS], one;
    double secs[N_TIERS], fixed_updates[N_TIERS];
    int tier, pass = 1;
    size_t i;
    memset(per, 0, sizeof per);
    memset(secs, 0, sizeof secs);
    memset(fixed_updates, 0, sizeof fixed_updates);
    for (i = 0; i < N_FLIGHTS; i++) {
        if (o->only != NULL && strcmp(o->only, FLIGHTS[i].name) != 0)
            continue;
        for (tier = 0; tier < N_TIERS; tier++) {
            double s = FLIGHTS[i].secs * o->secs_scale;
            if (run_one(&FLIGHTS[i], tier, o, &one) != 0) {
                fprintf(out, "motion-replay: %s tier %s: encoding failed\n", FLIGHTS[i].name, TIER_NAMES[tier]);
                return 0;
            }
            if (o->verbose)
                fprintf(out,
                        "  %-10s %-6s %6.2f upd/s %7.1f B/s  within %6.2f%%  p99 %.2f  max %.2fx pos %.2fx att  "
                        "resend %.0f  [disc %.0f onset %.0f div %.0f look %.0f refr %.0f stat %.0f]\n",
                        FLIGHTS[i].name, TIER_NAMES[tier], one.sends / s, one.bytes / s,
                        one.frames > 0 ? 100.0 * one.within / one.frames : 100.0, stats_pct(&one, 0.99),
                        one.max_pos_ratio, one.max_att_ratio, one.resends, one.why[1], one.why[2], one.why[3],
                        one.why[4], one.why[5], one.why[6]);
            stats_add(&per[tier], &one);
            secs[tier] += s;
            fixed_updates[tier] += s * fixed_rate_hz(tier, FLIGHTS[i].observer_m);
        }
    }
    fprintf(out, "motion-replay: seed %llu, loss %.1f%%, latency %u+%u ms, %.0f%% of each flight\n", o->seed,
            o->link.loss * 100.0, o->link.latency_ms, o->link.jitter_ms, o->secs_scale * 100.0);
    fprintf(out, "%-7s %8s %8s %8s %8s %6s %6s %6s %7s %7s %9s %9s\n", "tier", "upd/s", "B/s", "B/upd", "within%", "p50",
            "p99", "max", "maxatt", "fixHz", "upd-save", "B-save");
    for (tier = 0; tier < N_TIERS; tier++) {
        const mr_stats *s = &per[tier];
        double within = s->frames > 0 ? 100.0 * s->within / s->frames : 100.0;
        double bpu = s->sends + s->resends > 0 ? s->bytes / (s->sends + s->resends) : 0;
        double fullsz = s->fulls > 0 ? s->full_bytes / s->fulls : 26.0;
        double fixed_bytes = fixed_updates[tier] * fullsz;
        int ok = within >= 99.0 && s->max_pos_ratio <= 3.0 && s->max_att_ratio <= 3.0 && s->decode_fail == 0;
        if (secs[tier] <= 0)
            continue;
        fprintf(out, "%-7s %8.3f %8.1f %8.1f %8.3f %6.2f %6.2f %6.2f %7.2f %7.1f %8.1fx %8.1fx %s\n", TIER_NAMES[tier],
                s->sends / secs[tier], s->bytes / secs[tier], bpu, within, stats_pct(s, 0.5), stats_pct(s, 0.99),
                s->max_pos_ratio, s->max_att_ratio, fixed_rate_hz(tier, 200), fixed_updates[tier] / (s->sends > 0 ? s->sends : 1),
                fixed_bytes / (s->bytes > 0 ? s->bytes : 1), ok ? "ok" : "FAIL");
        if (!ok)
            pass = 0;
    }
    {
        mr_stats all;
        static const char *const KN[4] = {"STATIC", "LINEAR", "TURN", "FULL"};
        int kk;
        memset(&all, 0, sizeof all);
        for (tier = 0; tier < N_TIERS; tier++)
            stats_add(&all, &per[tier]);
        fprintf(out, "records: %.0f sent, %.1f%% full (mean %.1f B);", all.sends + all.resends,
                100.0 * all.fulls / (all.sends + all.resends > 0 ? all.sends + all.resends : 1),
                all.fulls > 0 ? all.full_bytes / all.fulls : 0.0);
        for (kk = 0; kk < 4; kk++)
            fprintf(out, " %s %.1f%% (delta %.1f B)", KN[kk], 100.0 * all.kind_n[kk] / (all.sends > 0 ? all.sends : 1),
                    all.kind_delta_n[kk] > 0 ? all.kind_delta_b[kk] / all.kind_delta_n[kk] : 0.0);
        fprintf(out, "\n");
    }
    fprintf(out, "acceptance (>= 99%% within budget, never > 3x, at %.1f%% loss): %s\n", o->link.loss * 100.0,
            pass ? "PASS" : "FAIL");
    return pass;
}

/* ---- conformance vectors ------------------------------------------------------------ */

static void put_motion(FILE *fp, const v2_motion *m)
{
    fprintf(fp, "\t%u\t%u\t%u\t%u\t%u\t%u\t%d\t%u\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d", m->t0, m->seq, m->kind,
            m->flags, m->lat, m->lon, m->alt, m->hdg, m->pitch, m->bank, m->vn, m->ve, m->vu, m->yaw_rate,
            m->acc_along, m->acc_vert, m->roll_rate, m->pitch_rate);
}

static void put_model_vector(FILE *fp, const char *label, const v2_motion *m, uint32_t now)
{
    v2_pose p;
    v2_model(m, now, &p);
    fprintf(fp, "%s", label);
    put_motion(fp, m);
    fprintf(fp, "\t%u\t%u\t%u\t%d\t%u\t%d\t%d\t%d\t%d\t%d\n", now, p.lat, p.lon, p.alt, p.hdg, p.pitch, p.bank, p.vn,
            p.ve, p.vu);
}

static int32_t vr(mr_rng *r, int32_t lo, int32_t hi)
{
    return (int32_t)((int64_t)lo + (int64_t)(mr_next(r) % (unsigned long long)((int64_t)hi - lo + 1)));
}

/* model.tsv */
static void write_model_vectors(FILE *fp)
{
    mr_rng r;
    int i;
    static const int32_t DTS[] = {0, 1, 33, 500, 999, 1000, 1001, 2500, 15000, 60000, 179999, 180000, 180001, 299999,
                                  300000, 300001, -1, -40};
    r.s = 0x5EED5EEDull;
    fprintf(fp, "# v2 motion model conformance vectors: label, state (18 columns), now, expected pose\n"
                "# (lat lon alt hdg pitch bank vn ve vu). Generated by tools/motion-replay --vectors; every\n"
                "# implementation of docs/protocol-v2-motion.md must reproduce them bit for bit.\n");
    /* hand-picked: each kind, each expiry, wrap, poles, antimeridian */
    {
        v2_motion m;
        memset(&m, 0, sizeof m);
        m.t0 = 0xfffff000u;
        m.lat = 0x5d3ad8f0u;
        m.lon = 0xcb85ab35u;
        m.alt = 300000;
        m.hdg = 12000;
        m.pitch = 400;
        m.bank = -200;
        put_model_vector(fp, "static", &m, m.t0 + 5000u);
        m.kind = V2_MODEL_LINEAR;
        m.vn = 12000;
        m.ve = -16000;
        m.vu = -500;
        for (i = 0; i < (int)(sizeof DTS / sizeof DTS[0]); i++)
            put_model_vector(fp, "linear", &m, m.t0 + (uint32_t)DTS[i]);
        m.kind = V2_MODEL_TURN;
        m.yaw_rate = 4369;
        for (i = 0; i < (int)(sizeof DTS / sizeof DTS[0]); i++)
            put_model_vector(fp, "turn", &m, m.t0 + (uint32_t)DTS[i]);
        m.yaw_rate = -3;
        put_model_vector(fp, "turn-tiny", &m, m.t0 + 179000u);
        m.yaw_rate = V2_RATE_MAX;
        put_model_vector(fp, "turn-max", &m, m.t0 + 170000u);
        m.kind = V2_MODEL_FULL;
        m.yaw_rate = -2000;
        m.acc_along = 250;
        m.acc_vert = -120;
        m.roll_rate = 9000;
        m.pitch_rate = -1500;
        for (i = 0; i < (int)(sizeof DTS / sizeof DTS[0]); i++)
            put_model_vector(fp, "full", &m, m.t0 + (uint32_t)DTS[i]);
        m.flags = V2_MF_ON_GROUND;
        m.vu = m.acc_vert = 0;
        m.vn = 30;
        m.ve = -40; /* under 1 m/s: acceleration along the heading */
        put_model_vector(fp, "full-ground-slow", &m, m.t0 + 1500u);
        m.flags = 0;
        m.lon = 0x7ffffff0u;
        m.lat = V2_LAT_EQUATOR;
        m.ve = 25000;
        m.vn = 0;
        put_model_vector(fp, "antimeridian", &m, m.t0 + 3000u);
        m.lat = V2_LAT_MAX - 2000u;
        m.vn = 25000;
        put_model_vector(fp, "north-pole", &m, m.t0 + 60000u);
        m.lat = 3000u;
        m.vn = -25000;
        put_model_vector(fp, "south-pole", &m, m.t0 + 60000u);
    }
    /* random canonical states of every kind at many times */
    for (i = 0; i < 400; i++) {
        v2_motion m;
        memset(&m, 0, sizeof m);
        m.t0 = (uint32_t)mr_next(&r);
        m.kind = (uint8_t)(i % 4);
        m.flags = (uint8_t)(i % 5 == 0 ? V2_MF_ON_GROUND : 0);
        m.lat = (uint32_t)vr(&r, 0, 0x7fffffff);
        m.lon = (uint32_t)mr_next(&r);
        m.alt = vr(&r, V2_ALT_MIN, V2_ALT_MAX);
        m.hdg = (uint16_t)mr_next(&r);
        m.pitch = (int16_t)vr(&r, -32768, 32767);
        m.bank = (int16_t)vr(&r, -32768, 32767);
        m.vn = vr(&r, -V2_VEL_H_MAX, V2_VEL_H_MAX) >> (i % 3 * 4);
        m.ve = vr(&r, -V2_VEL_H_MAX, V2_VEL_H_MAX) >> (i % 3 * 4);
        m.vu = vr(&r, -V2_VEL_V_MAX, V2_VEL_V_MAX) >> (i % 3 * 4);
        m.yaw_rate = vr(&r, -V2_RATE_MAX, V2_RATE_MAX) >> (i % 7 * 2);
        m.acc_along = vr(&r, -V2_ACC_MAX, V2_ACC_MAX) >> (i % 3 * 2);
        m.acc_vert = vr(&r, -V2_ACC_MAX, V2_ACC_MAX) >> (i % 3 * 2);
        m.roll_rate = vr(&r, -V2_RATE_MAX, V2_RATE_MAX) >> (i % 5 * 2);
        m.pitch_rate = vr(&r, -V2_RATE_MAX, V2_RATE_MAX) >> (i % 5 * 2);
        v2_motion_canon(&m);
        put_model_vector(fp, "random", &m,
                         m.t0 + (uint32_t)(i % 3 == 0 ? DTS[i % (int)(sizeof DTS / sizeof DTS[0])] : vr(&r, 0, 310000)));
    }
}

/* filter.tsv: short pieces of the corpus at several tiers */
static void write_filter_vectors(FILE *fp)
{
    fprintf(fp, "# v2 sender filter conformance traces. A \"trace\" line resets a filter (default parameters)\n"
                "# with a demand: tier flags ceiling_mhz pos_cm att onset_rate onset_acc refresh_ms.\n"
                "# Each \"frame\" line: truth state (18 columns), discrete (6), then the expected result:\n"
                "# reasons (0 = no send), and when sending, the state sent (18 columns, seq 0; its discrete\n"
                "# state is the truth's). A send is committed with seq = 1, 2, ...\n");
    {
        static const struct {
            int flight, tier;
            double from, secs;
        } T[] = {{0, 0, 57, 8},  {0, 0, 148, 8}, {1, 0, 18, 10}, {2, 1, 38, 8}, {3, 0, 10, 8},
                 {6, 2, 58, 8},  {7, 3, 18, 8},  {8, 0, 0, 8},   {9, 0, 18, 8}, {10, 1, 14, 8},
                 {11, 4, 95, 10}, {5, 5, 0, 8},  {4, 6, 58, 8}};
        size_t ti;
        for (ti = 0; ti < sizeof T / sizeof T[0]; ti++) {
            const mr_flight *fl = &FLIGHTS[T[ti].flight];
            mr_sim sim;
            mr_rng rng;
            v2_filter f;
            v2_demand d;
            long k, k0 = (long)(T[ti].from * MR_FPS), k1 = (long)((T[ti].from + T[ti].secs) * MR_FPS);
            uint16_t seq = 1;
            rng.s = 0xF117E5ull + ti;
            fl->init(&sim);
            v2_filter_init(&f, NULL);
            tier_demand(T[ti].tier, fl->observer_m, &d);
            v2_filter_set_demand(&f, &d);
            fprintf(fp, "trace-%s-%s\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\n", fl->name, TIER_NAMES[T[ti].tier], d.tier,
                    d.flags, d.ceiling_mhz, d.pos_cm, d.att, d.onset_rate, d.onset_acc, d.refresh_ms);
            for (k = 0; k < k1; k++) {
                uint32_t now = frame_ms(k) + 0xffff0000u; /* crosses the wrap */
                v2_motion truth, out;
                unsigned why;
                fl->script(&sim, (double)frame_ms(k) / 1000.0);
                sim_truth(&sim, now, &rng, 1.0, &truth);
                sim_frame(&sim, k, &rng);
                if (k < k0)
                    continue;
                why = v2_filter_step(&f, &truth, &out);
                fprintf(fp, "frame");
                put_motion(fp, &truth);
                fprintf(fp, "\t%u\t%u\t%u\t%u\t%u\t%u\t%u", truth.disc.lights, truth.disc.config, truth.disc.flaps,
                        truth.disc.engines, truth.disc.xpdr_code, truth.disc.xpdr_mode, why);
                if (why) {
                    put_motion(fp, &out);
                    out.seq = seq++;
                    v2_filter_commit(&f, &out);
                }
                fprintf(fp, "\n");
            }
        }
    }
}

#ifndef MOTION_REPLAY_NO_MAIN
static int write_vectors(const char *dir)
{
    char path[512];
    FILE *fp;
    snprintf(path, sizeof path, "%s/model.tsv", dir);
    fp = fopen(path, "wb");
    if (fp == NULL)
        return -1;
    write_model_vectors(fp);
    if (fclose(fp) != 0)
        return -1;
    snprintf(path, sizeof path, "%s/filter.tsv", dir);
    fp = fopen(path, "wb");
    if (fp == NULL)
        return -1;
    write_filter_vectors(fp);
    return fclose(fp) != 0 ? -1 : 0;
}
#endif

/* ---- main ----------------------------------------------------------------------------- */

static void opts_default(mr_opts *o)
{
    o->secs_scale = 1.0;
    o->seed = 1;
    o->link.loss = 0.02;
    o->link.latency_ms = 40;
    o->link.jitter_ms = 20;
    o->pct = 0;
    o->only = NULL;
    o->verbose = 0;
}

#ifndef MOTION_REPLAY_NO_MAIN
static int arg_u(const char *s, uint64_t *out)
{
    int64_t v;
    if (slice_to_i64(slice_cstr(s), &v) != 0 || v < 0)
        return -1;
    *out = (uint64_t)v;
    return 0;
}

int main(int argc, char **argv)
{
    mr_opts o;
    int i, check = 0;
    const char *vec = NULL;
    opts_default(&o);
    for (i = 1; i < argc; i++) {
        uint64_t v = 0;
        const char *a = argv[i];
        int has = i + 1 < argc;
        if (strcmp(a, "--check") == 0) {
            check = 1;
        } else if (strcmp(a, "--verbose") == 0) {
            o.verbose = 1;
        } else if (strcmp(a, "--flight") == 0 && has) {
            o.only = argv[++i];
        } else if (strcmp(a, "--vectors") == 0 && has) {
            vec = argv[++i];
        } else if (has && (strcmp(a, "--seed") == 0 || strcmp(a, "--loss") == 0 || strcmp(a, "--latency") == 0 ||
                           strcmp(a, "--jitter") == 0 || strcmp(a, "--pct") == 0)) {
            if (arg_u(argv[++i], &v) != 0) {
                fprintf(stderr, "motion-replay: bad number for %s\n", a);
                return 2;
            }
            if (strcmp(a, "--seed") == 0)
                o.seed = v;
            else if (strcmp(a, "--loss") == 0)
                o.link.loss = (double)v / 100.0;
            else if (strcmp(a, "--latency") == 0)
                o.link.latency_ms = (uint32_t)v;
            else if (strcmp(a, "--jitter") == 0)
                o.link.jitter_ms = (uint32_t)v;
            else
                o.pct = (int)v;
        } else {
            fprintf(stderr, "usage: motion-replay [--check] [--verbose] [--seed N] [--loss PCT] "
                            "[--latency MS] [--jitter MS] [--pct N] [--flight NAME] [--vectors DIR]\n");
            return 2;
        }
    }
    if (vec != NULL) {
        if (write_vectors(vec) != 0) {
            fprintf(stderr, "motion-replay: cannot write vectors to %s\n", vec);
            return 1;
        }
        printf("motion-replay: wrote %s/model.tsv and %s/filter.tsv\n", vec, vec);
        return 0;
    }
    i = replay_run(&o, stdout);
    return check && !i ? 1 : 0;
}
#endif
