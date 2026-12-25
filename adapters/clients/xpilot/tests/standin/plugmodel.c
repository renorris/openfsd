/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "plugmodel.h"

#include <math.h>

#define RAD 0.0174532925
#define DEG 57.2957795
#define M_DEG (60.0 * 6076.0 * 0.3048)

static double lon_scale(double lat) { return RAD * 3437.670013352 * cos(lat * RAD) / 60.0; }
static double half(double d) { return d - 360.0 * floor((d + 180.0) / 360.0); }

/* More than half a second without an update: stop turning, and take the attitude as it was sent. */
static void stop_turning(plug_ac *a)
{
    a->rp = a->ry = a->rr = a->ep = a->ey = a->er = 0;
    a->pitch = a->tpitch;
    a->bank = a->tbank;
    a->hdg = a->thdg;
}

void plug_update(plug_ac *a, double t, double lat, double lon, double alt_ft, double pitch, double bank, double hdg,
                 double vx, double vy, double vz, double rp, double ry, double rr)
{
    a->vx = vx; a->vy = vy; a->vz = vz;
    a->rp = rp; a->ry = ry; a->rr = rr;
    a->tlat = lat; a->tlon = lon; a->talt = alt_ft;
    a->tpitch = pitch; a->tbank = bank; a->thdg = hdg;
    a->seen = 1;
    if (!a->drawn) {
        a->updated = t;
        return;
    }
    if (t - a->updated > 0.5)
        stop_turning(a);
    a->updated = t;
    a->elat = (lat - a->lat) * M_DEG / 2;
    a->elon = half(lon - a->lon) * M_DEG * lon_scale(lat) / 2;
    a->ealt = (alt_ft - a->alt) * 0.3048 / 2;
    if (a->pitch == pitch && a->bank == bank && a->hdg == hdg) {
        a->ep = a->ey = a->er = 0;
    } else {
        double y, p, r;
        fq_angles(fq_mul(fq_conj(fq_euler(a->hdg * RAD, a->pitch * RAD, a->bank * RAD)),
                         fq_euler(hdg * RAD, pitch * RAD, bank * RAD)), &y, &p, &r);
        a->ep = p / 2;
        a->ey = y / 2;
        a->er = r / 2;
    }
    a->correct_until = t + 2.0;
}

void plug_frame(plug_ac *a, double t, double dt)
{
    double vx = a->vx, vy = a->vy, vz = a->vz, rp, ry, rr;
    if (!a->seen)
        return;
    if (!a->drawn) {
        a->drawn = 1;
        a->lat = a->tlat; a->lon = a->tlon; a->alt = a->talt;
        a->pitch = a->tpitch; a->bank = a->tbank; a->hdg = a->thdg;
        return;
    }
    if (t - a->updated > 0.5)
        stop_turning(a);
    rp = a->rp; ry = a->ry; rr = a->rr;
    if (t <= a->correct_until) {
        vx += a->elon; vy += a->ealt; vz += a->elat;
        rp += a->ep; ry += a->ey; rr += a->er;
    }
    a->lon += vx * dt / lon_scale(a->lat) / M_DEG;
    a->lat += vz * dt / M_DEG;
    a->alt += vy * dt * 3.28084;
    if (rp != 0 || ry != 0 || rr != 0) {
        double y, p, r;
        f_quat q = fq_mul(fq_euler(a->hdg * RAD, a->pitch * RAD, a->bank * RAD),
                          fq_pow(fq_euler(ry, rp, rr), dt > 1 ? 1 : dt));
        fq_angles(q, &y, &p, &r);
        a->pitch = p * DEG;
        a->bank = r * DEG;
        a->hdg = y * DEG;
    }
}

double plug_ground(plug_gnd *g, const plug_ac *a, double field_ft, double dt)
{
    double agl = g->has_agl ? g->agl : a->alt - field_ft, want = 0, step;
    if (g->ground) {
        want = field_ft - (a->talt - agl);
        if (a->talt + want > field_ft)
            want = field_ft - a->talt;
    }
    if (want != g->target) {
        g->target = want;
        g->size = fabs(want - g->off) > 0.1 ? fabs(want - g->off) : 0.1;
    }
    step = g->size * dt / (!g->ground && agl >= 50 && want == 0 ? 10 : 2);
    if (!g->late || step >= fabs(want - g->off))
        g->off = want;
    else
        g->off += want > g->off ? step : -step;
    g->late = 1; /* no longer its first frame */
    return a->alt + g->off < field_ft ? field_ft : a->alt + g->off;
}
