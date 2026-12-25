/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Distances, bearings and the flat plane around an airport. The earth is a
 * ball of the mean radius: a training airport needs no better, and every part
 * of the sweatbox measures with the same. */
#include "sweatbox/geom.h"

#include <math.h>

#define PI 3.14159265358979323846
#define RAD (PI / 180.0)
#define EARTH_NM 3440.0648
#define FT_PER_NM 6076.115485564304

double sbx_norm360(double deg)
{
    double r = deg > -360.0 && deg < 360.0 ? deg : fmod(deg, 360.0);
    if (!(r == r))
        return 0.0;
    if (r < 0)
        r += 360.0;
    return r >= 360.0 ? 0.0 : r;
}

double sbx_angle(double from, double to)
{
    double d = sbx_norm360(to - from);
    return d > 180.0 ? d - 360.0 : d;
}

static double dlon(double a, double b)
{
    double d = b - a;
    return d > -180.0 && d <= 180.0 ? d : sbx_angle(0, d);
}

double sbx_dist_nm(sbx_pt a, sbx_pt b)
{
    double s1 = sin((b.lat - a.lat) * RAD / 2.0), s2 = sin(dlon(a.lon, b.lon) * RAD / 2.0);
    double h = s1 * s1 + cos(a.lat * RAD) * cos(b.lat * RAD) * s2 * s2;
    return 2.0 * EARTH_NM * asin(sqrt(h < 1.0 ? h : 1.0));
}

double sbx_dist_ft(sbx_pt a, sbx_pt b) { return sbx_dist_nm(a, b) * FT_PER_NM; }

double sbx_bearing(sbx_pt a, sbx_pt b)
{
    double dl = dlon(a.lon, b.lon) * RAD, la = a.lat * RAD, lb = b.lat * RAD;
    double y = sin(dl) * cos(lb), x = cos(la) * sin(lb) - sin(la) * cos(lb) * cos(dl);
    if (a.lat == b.lat && a.lon == b.lon)
        return 0.0;
    return sbx_norm360(atan2(y, x) / RAD);
}

sbx_pt sbx_offset(sbx_pt from, double true_deg, double nm)
{
    double d = nm / EARTH_NM, t = true_deg * RAD, la = from.lat * RAD, s, lb;
    sbx_pt r;
    s = sin(la) * cos(d) + cos(la) * sin(d) * cos(t);
    lb = asin(s > 1.0 ? 1.0 : s < -1.0 ? -1.0 : s);
    r.lat = lb / RAD;
    r.lon = from.lon + atan2(sin(t) * sin(d) * cos(la), cos(d) - sin(la) * sin(lb)) / RAD;
    r.lon = sbx_angle(0, r.lon);
    return r;
}

/* ---- the plane ------------------------------------------------------------- */

void sbx_plane_init(sbx_plane *pl, sbx_pt origin)
{
    double c = cos(origin.lat * RAD);
    pl->o = origin;
    pl->ky = EARTH_NM * FT_PER_NM * RAD;
    pl->kx = pl->ky * (c > 1e-3 ? c : 1e-3);
}

sbx_xy sbx_to_xy(const sbx_plane *pl, sbx_pt p)
{
    sbx_xy r;
    r.x = dlon(pl->o.lon, p.lon) * pl->kx;
    r.y = (p.lat - pl->o.lat) * pl->ky;
    return r;
}

sbx_pt sbx_from_xy(const sbx_plane *pl, sbx_xy q)
{
    sbx_pt p;
    p.lat = pl->o.lat + q.y / pl->ky;
    p.lon = pl->o.lon + q.x / pl->kx;
    if (p.lon > 180.0 || p.lon < -180.0)
        p.lon = sbx_angle(0, p.lon);
    return p;
}

double sbx_xy_dist(sbx_xy a, sbx_xy b)
{
    double dx = a.x - b.x, dy = a.y - b.y;
    return sqrt(dx * dx + dy * dy);
}

double sbx_seg_near(sbx_xy a, sbx_xy b, sbx_xy p, double *t, sbx_xy *q)
{
    double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy, u = 0;
    if (l2 > 0)
        u = ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2;
    u = u > 0 ? (u < 1 ? u : 1) : 0; /* also for a NaN */
    q->x = u < 1 ? a.x + u * dx : b.x;
    q->y = u < 1 ? a.y + u * dy : b.y;
    *t = u;
    return sbx_xy_dist(*q, p);
}

double sbx_seg_seg(sbx_xy a, sbx_xy b, sbx_xy c, sbx_xy d, double *t, double *u)
{
    double rx = b.x - a.x, ry = b.y - a.y, sx = d.x - c.x, sy = d.y - c.y, den = rx * sy - ry * sx;
    double best, x, k;
    sbx_xy q;
    /* on one line, den is what rounding left of 0, and so would be tt and uu */
    if (fabs(den) > 1e-7 * hypot(rx, ry) * hypot(sx, sy)) {
        double tt = ((c.x - a.x) * sy - (c.y - a.y) * sx) / den, uu = ((c.x - a.x) * ry - (c.y - a.y) * rx) / den;
        if (tt >= 0 && tt <= 1 && uu >= 0 && uu <= 1) {
            *t = tt;
            *u = uu;
            return 0;
        }
    }
    /* no crossing: the nearest approach is at an end of one of them */
    best = sbx_seg_near(c, d, a, &k, &q);
    *t = 0;
    *u = k;
    if ((x = sbx_seg_near(c, d, b, &k, &q)) < best) {
        best = x;
        *t = 1;
        *u = k;
    }
    if ((x = sbx_seg_near(a, b, c, &k, &q)) < best) {
        best = x;
        *t = k;
        *u = 0;
    }
    if ((x = sbx_seg_near(a, b, d, &k, &q)) < best) {
        best = x;
        *t = k;
        *u = 1;
    }
    return best;
}
