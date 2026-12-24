/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The speeds a simulator gives, corrected (see speed.h). */
#include "adapter/speed.h"

#include <math.h>
#include <string.h>

#define DEG (3.14159265358979323846 / 180.0)
#define M_PER_DEG 111194.92664455873 /* the model's sphere: 6371 km */

#define SLOWEST_MS 20.0  /* below, there is too little to measure */
#define GAP_US 1000000u  /* no frame for so long: a new line */
#define FADE_S 4.0       /* the line's memory */
#define FOLLOW_S 2.0     /* a new correction comes in over this time */
/* A frame further off the line than this, as a time, is a late one; if they
 * all are for LATE_US, something else has changed (a stutter, the rate, the
 * simulator's axes), and a new line begins. */
#define OFF_S 0.020
#define LATE_US 400000u
/* A line counts once it is ENOUGH_US long and its points are within ROUGH_S
 * of it (rms). One that says something quite different along the track (CLEAR:
 * the rate has changed) counts sooner, and at once. */
#define ENOUGH_US 5000000u
#define ROUGH_S 0.010
#define CLEAR_US 1500000u
#define CLEAR 0.03
#define EARTH 0.01       /* more than this along the track is the simulator's rate */

static double wrap180(double d)
{
    d = fmod(d, 360.0);
    return d > 180.0 ? d - 360.0 : d <= -180.0 ? d + 360.0 : d;
}

void speed_init(speed_fit *f) { memset(f, 0, sizeof *f); }

/* The line begins at the newest frame. What was measured stays in use. */
static void begin(speed_fit *f)
{
    f->since = f->good = f->last.t;
    f->n = 1.0;
    f->s = f->sum_s = f->sum_ss = f->sum_aa = 0.0;
    memset(f->off, 0, sizeof f->off);
    memset(f->sum_off, 0, sizeof f->sum_off);
    memset(f->sum_so, 0, sizeof f->sum_so);
}

void speed_break(speed_fit *f)
{
    f->have = 0;
    if (fabs(f->now[0]) > EARTH) /* who knows at which rate it goes on */
        memset(f->now, 0, sizeof f->now);
    memcpy(f->want, f->now, sizeof f->want);
}

/* The line's slopes, and how far its points are off it (rms, m, along the
 * track). 0: too few points. */
static int line(const speed_fit *f, double *slope, double *rms)
{
    double ss = f->sum_ss - f->sum_s * f->sum_s / f->n, left;
    unsigned i;
    if (f->n < 5.0 || ss <= 0.0)
        return 0;
    for (i = 0; i < 3; i++)
        slope[i] = (f->sum_so[i] - f->sum_s * f->sum_off[i] / f->n) / ss;
    left = f->sum_aa - f->sum_off[0] * f->sum_off[0] / f->n - slope[0] * slope[0] * ss;
    *rms = sqrt((left > 0.0 ? left : 0.0) / f->n);
    return 1;
}

/* Is the newest frame on the line? */
static int on_line(const speed_fit *f, const double *slope, double v)
{
    unsigned i;
    for (i = 0; i < 3; i++)
        if (fabs(f->off[i] - f->sum_off[i] / f->n - slope[i] * (f->s - f->sum_s / f->n)) > OFF_S * v)
            return 0;
    return 1;
}

static void add_point(speed_fit *f, double fade)
{
    unsigned i;
    f->n = f->n * fade + 1.0;
    f->sum_s = f->sum_s * fade + f->s;
    f->sum_ss = f->sum_ss * fade + f->s * f->s;
    f->sum_aa = f->sum_aa * fade + f->off[0] * f->off[0];
    for (i = 0; i < 3; i++) {
        f->sum_off[i] = f->sum_off[i] * fade + f->off[i];
        f->sum_so[i] = f->sum_so[i] * fade + f->s * f->off[i];
    }
}

void speed_feed(speed_fit *f, const speed_frame *x)
{
    double dt, vn, ve, v, north, east, slope[3], rms;
    uint64_t age;
    unsigned i;
    if (f->have && x->t <= f->last.t)
        return;
    dt = f->have ? (double)(x->t - f->last.t) / 1e6 : 0.0;
    vn = (f->last.vn + x->vn) / 2.0;
    ve = (f->last.ve + x->ve) / 2.0;
    v = hypot(vn, ve);
    if (!f->have || dt * 1e6 > GAP_US || v < SLOWEST_MS) {
        speed_break(f);
        f->last = *x;
        f->have = 1;
        begin(f);
        return;
    }
    north = (x->lat - f->last.lat) * M_PER_DEG - vn * dt;
    east = wrap180(x->lon - f->last.lon) * M_PER_DEG * cos((x->lat + f->last.lat) / 2.0 * DEG) - ve * dt;
    f->s += v * dt;
    f->off[0] += (north * vn + east * ve) / v;
    f->off[1] += (east * vn - north * ve) / v;
    f->off[2] += x->alt_m - f->last.alt_m - (f->last.vu + x->vu) / 2.0 * dt;
    f->last = *x;
    for (i = 0; i < 3; i++)
        f->now[i] += (f->want[i] - f->now[i]) * (dt / (dt + FOLLOW_S));
    age = x->t - f->since;
    if (age > CLEAR_US && line(f, slope, &rms) && !on_line(f, slope, v)) {
        if (x->t - f->good > LATE_US)
            begin(f);
        return;
    }
    f->good = x->t;
    add_point(f, exp(-dt / FADE_S));
    if (age < CLEAR_US || !line(f, slope, &rms) || rms > ROUGH_S * v)
        return;
    if (fabs(slope[0] - f->now[0]) > CLEAR)
        memcpy(f->now, slope, sizeof f->now);
    else if (age < ENOUGH_US)
        return;
    memcpy(f->want, slope, sizeof f->want);
}

void speed_apply(const speed_fit *f, double *vn, double *ve, double *vu)
{
    double n = *vn, e = *ve;
    *vn += f->now[0] * n - f->now[1] * e;
    *ve += f->now[0] * e + f->now[1] * n;
    *vu += f->now[2] * hypot(n, e);
}
