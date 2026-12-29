/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "follow.h"

#include <math.h>
#include <string.h>

#define RAD 0.017453292519943295
/* One degree of latitude in metres: openfsd's sphere (6371 km), and the plug-in's (6076 ft to the
 * nautical mile). Without the difference an aircraft would lag by 0.07 % of its speed for 2 s. */
#define M_DEG 111194.92664455873
#define PLUG_M_DEG (6076.0 * 0.3048 * 60.0)
#define PLUG_LON (0.0174532925 * 3437.670013352 / 60.0) /* its degree of longitude at the equator, of that */
#define PLUG_FT 3.28084
#define GAP 0.5                 /* s: after a longer pause it takes the attitude as it is */

f_quat fq_euler(double yaw, double pitch, double roll)
{
    double cy = cos(yaw / 2), sy = sin(yaw / 2), cp = cos(pitch / 2), sp = sin(pitch / 2);
    double cr = cos(roll / 2), sr = sin(roll / 2);
    f_quat q;
    q.w = cy * cp * cr + sy * sp * sr;
    q.x = cy * cp * sr - sy * sp * cr;
    q.y = cy * sp * cr + sy * cp * sr;
    q.z = sy * cp * cr - cy * sp * sr;
    return q;
}

void fq_angles(f_quat q, double *yaw, double *pitch, double *roll)
{
    double s = 2 * (q.w * q.y - q.z * q.x);
    s = s > 1 ? 1 : s < -1 ? -1 : s;
    *pitch = asin(s);
    *yaw = atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
    *roll = atan2(2 * (q.w * q.x + q.y * q.z), 1 - 2 * (q.x * q.x + q.y * q.y));
}

f_quat fq_mul(f_quat a, f_quat b)
{
    f_quat q;
    q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return q;
}

f_quat fq_conj(f_quat a)
{
    a.x = -a.x;
    a.y = -a.y;
    a.z = -a.z;
    return a;
}

f_quat fq_pow(f_quat a, double t)
{
    double v = sqrt(a.x * a.x + a.y * a.y + a.z * a.z), h, k;
    f_quat q;
    if (a.w < 0) {
        a.w = -a.w;
        a.x = -a.x;
        a.y = -a.y;
        a.z = -a.z;
    }
    h = atan2(v, a.w) * t;
    k = v < 1e-12 ? t : sin(h) / v;
    q.w = cos(h);
    q.x = a.x * k;
    q.y = a.y * k;
    q.z = a.z * k;
    return q;
}

f_quat fq_turn(double roll, double pitch, double yaw, double t)
{
    double n = sqrt(roll * roll + pitch * pitch + yaw * yaw), k = n < 1e-9 ? t / 2 : sin(n * t / 2) / n;
    f_quat q;
    q.w = cos(n * t / 2);
    q.x = roll * k;
    q.y = pitch * k;
    q.z = yaw * k;
    return q;
}

static f_quat later(const f_pose *p, double s)
{
    return fq_mul(fq_euler(p->heading * RAD, p->pitch * RAD, p->bank * RAD),
                  fq_turn(p->bank_rate * RAD, p->pitch_rate * RAD, p->yaw_rate * RAD, s));
}

static double wrap180(double d) { return d - 360.0 * floor((d + 180.0) / 360.0); }

void follow_shift(f_pose *p, double s)
{
    double c = cos(p->lat * RAD), y, t, r;
    f_quat q = later(p, s);
    p->lat += p->vn * s / M_DEG;
    p->lon = wrap180(p->lon + p->ve * s / (M_DEG * (c < 0.01 ? 0.01 : c)));
    p->alt_ft += p->vu * s / 0.3048;
    fq_angles(q, &y, &t, &r);
    p->heading = y / RAD < 0 ? y / RAD + 360 : y / RAD;
    p->pitch = t / RAD;
    p->bank = r / RAD;
}

void follow_reset(follow *f) { memset(f, 0, sizeof *f); }

void follow_step(follow *f, double t, double next, const f_pose *p, f_vel *out)
{
    double c = cos(p->lat * RAD), dt = t - f->t, ep, ey, er, gp, gy, gr;
    f_quat now = fq_euler(p->heading * RAD, p->pitch * RAD, p->bank * RAD), then;
    if (c < 0.01)
        c = 0.01;
    if (next < 0.01)
        next = 0.01;
    if (!f->on || dt < 0) {
        f->on = 1;
        f->lat = p->lat;
        f->lon = p->lon;
        f->alt_ft = p->alt_ft;
        f->q = now;
    } else {
        double d = dt < 2.0 ? dt : 2.0; /* it corrects for 2 s, and never waits that long */
        f->lat += f->dlat * d;
        f->lon = wrap180(f->lon + f->dlon * d);
        f->alt_ft += f->dalt * d;
        f->q = dt > GAP ? now : fq_mul(f->q, fq_pow(fq_euler(f->ry, f->rp, f->rr), d));
    }
    f->t = t;

    /* What it will add by itself for the difference it sees now ... */
    ep = (p->lat - f->lat) / 2;
    ey = wrap180(p->lon - f->lon) / 2;
    er = (p->alt_ft - f->below - f->alt_ft) / 2;
    /* ... and what it has to do altogether to be right at the next update. */
    f->dlat = (p->lat + p->vn / M_DEG * next - f->lat) / next;
    f->dlon = wrap180(p->lon + p->ve / (M_DEG * c) * next - f->lon) / next;
    f->dalt = (p->alt_ft + p->vu * PLUG_FT * next - f->alt_ft) / next;
    out->vz = (f->dlat - ep) * PLUG_M_DEG;
    out->vx = (f->dlon - ey) * PLUG_M_DEG * PLUG_LON * cos(f->lat * RAD);
    out->vy = (f->dalt - er) / PLUG_FT;

    /* The same for the attitude: turns about the aircraft's own axes, over one second. */
    then = later(p, next);
    fq_angles(fq_mul(fq_conj(f->q), now), &ey, &ep, &er);
    fq_angles(fq_pow(fq_mul(fq_conj(f->q), then), 1.0 / next), &gy, &gp, &gr);
    f->rp = gp;
    f->ry = gy;
    f->rr = gr;
    out->rp = gp - ep / 2;
    out->ry = gy - ey / 2;
    out->rr = gr - er / 2;
}

void follow_start(follow *f, double t, double next, double frame, const f_pose *p, f_pose *place, f_vel *out)
{
    f_pose x = *p;
    follow_reset(f);
    follow_shift(&x, -frame / 2); /* what follow_step is given from now on: the place in the frame before */
    follow_step(f, t, next, &x, out);
    *place = *p;
    follow_shift(place, frame / 2);
}
