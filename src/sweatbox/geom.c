/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A flat map around the airport, and turns of a given radius. */
#include <math.h>

#include "sweatbox/internal.h"

static double cos_mid(double lat0, double lat)
{
    double c = cos((lat0 + lat) * 0.5 * RAD);
    return c < 0.02 ? 0.02 : c;
}

xy to_xy(sbx_pt o, sbx_pt p)
{
    xy r;
    double dlon = p.lon - o.lon;
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    r.x = dlon * DEG_FT * cos_mid(o.lat, p.lat);
    r.y = (p.lat - o.lat) * DEG_FT;
    return r;
}

sbx_pt to_pt(sbx_pt o, xy p)
{
    sbx_pt r;
    r.lat = o.lat + p.y / DEG_FT;
    r.lon = o.lon + p.x / (DEG_FT * cos_mid(o.lat, r.lat));
    if (r.lon > 180.0)
        r.lon -= 360.0;
    else if (r.lon < -180.0)
        r.lon += 360.0;
    return r;
}

xy xy_dir(double h)
{
    xy r;
    r.x = sin(h * RAD);
    r.y = cos(h * RAD);
    return r;
}

xy xy_go(xy p, double h, double ft)
{
    p.x += sin(h * RAD) * ft;
    p.y += cos(h * RAD) * ft;
    return p;
}

double xy_dist(xy a, xy b)
{
    double dx = b.x - a.x, dy = b.y - a.y;
    return sqrt(dx * dx + dy * dy);
}

double norm360(double d)
{
    d = fmod(d, 360.0);
    if (d < 0.0)
        d += 360.0;
    return d >= 360.0 ? 0.0 : d;
}

double xy_bearing(xy a, xy b)
{
    double dx = b.x - a.x, dy = b.y - a.y;
    if (dx == 0.0 && dy == 0.0)
        return 0.0;
    return norm360(atan2(dx, dy) / RAD);
}

double turn_to(double from, double to)
{
    double d = norm360(to - from);
    return d > 180.0 ? d - 360.0 : d;
}

double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

double seg_dist(xy p, xy a, xy b, double *t)
{
    double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy, k = 0.0;
    xy q;
    if (l2 > 1e-9)
        k = clampd(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0, 1.0);
    q.x = a.x + k * dx;
    q.y = a.y + k * dy;
    if (t != NULL)
        *t = k;
    return xy_dist(p, q);
}

int seg_cross(xy a, xy b, xy c, xy d, double *t)
{
    double rx = b.x - a.x, ry = b.y - a.y, sx = d.x - c.x, sy = d.y - c.y;
    double den = rx * sy - ry * sx, u, v;
    if (fabs(den) < 1e-9)
        return 0;
    u = ((c.x - a.x) * sy - (c.y - a.y) * sx) / den;
    v = ((c.x - a.x) * ry - (c.y - a.y) * rx) / den;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
        return 0;
    *t = u;
    return 1;
}

/* Degrees turned from h to g in direction d; next to nothing counts as nothing. */
static double arc_deg(double h, double g, int d)
{
    double a = norm360((double)d * (g - h));
    return a > 359.9 ? 0.0 : a;
}

static xy right_of(xy p, double h, double ft)
{
    p.x += cos(h * RAD) * ft;
    p.y -= sin(h * RAD) * ft;
    return p;
}

void dubins_plan(pose a, pose b, double r, dubins *out)
{
    static const int WORD[4][2] = {{1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    int i, best = -1;
    if (r < 1.0)
        r = 1.0;
    out->from = a;
    out->r = r;
    out->total = 0.0;
    for (i = 0; i < 4; i++) {
        int d1 = WORD[i][0], d2 = WORD[i][1];
        xy c1 = right_of(a.p, a.h, d1 * r), c2 = right_of(b.p, b.h, d2 * r);
        double dc = xy_dist(c1, c2), len, th, a1, a2, total;
        if (d1 == d2) {
            len = dc;
            th = dc > 1e-6 ? xy_bearing(c1, c2) : a.h;
        } else {
            if (dc < 2.0 * r)
                continue;
            len = sqrt(dc * dc - 4.0 * r * r);
            th = norm360(xy_bearing(c1, c2) + d1 * atan2(2.0 * r, len) / RAD);
        }
        a1 = arc_deg(a.h, th, d1);
        a2 = arc_deg(th, b.h, d2);
        total = (a1 + a2) * RAD * r + len;
        if (best < 0 || total < out->total) {
            best = i;
            out->d1 = d1;
            out->d2 = d2;
            out->a1 = a1;
            out->len = len;
            out->a2 = a2;
            out->total = total;
        }
    }
}

/* Along an arc from a pose: ft feet in direction d. */
static pose along_arc(pose q, double r, int d, double ft)
{
    xy c = right_of(q.p, q.h, d * r);
    q.h = norm360(q.h + d * ft / r / RAD);
    q.p = right_of(c, q.h, -d * r);
    return q;
}

pose dubins_at(const dubins *d, double s)
{
    pose q = d->from;
    double l1 = d->a1 * RAD * d->r, l2 = d->a2 * RAD * d->r;
    s = clampd(s, 0.0, d->total);
    if (s <= l1)
        return along_arc(q, d->r, d->d1, s);
    q = along_arc(q, d->r, d->d1, l1);
    s -= l1;
    if (s <= d->len) {
        q.p = xy_go(q.p, q.h, s);
        return q;
    }
    q.p = xy_go(q.p, q.h, d->len);
    s -= d->len;
    return along_arc(q, d->r, d->d2, s < l2 ? s : l2);
}
