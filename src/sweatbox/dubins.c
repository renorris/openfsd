/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Turns of a given radius on the flat map of the airport (geom.h). */
#include <math.h>

#include "sweatbox/internal.h"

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

double xy_bearing(xy a, xy b)
{
    double dx = b.x - a.x, dy = b.y - a.y;
    if (dx == 0.0 && dy == 0.0)
        return 0.0;
    return sbx_norm360(atan2(dx, dy) / RAD);
}

double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

double seg_dist(xy p, xy a, xy b, double *t)
{
    double k;
    xy q;
    return sbx_seg_near(a, b, p, t != NULL ? t : &k, &q);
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
    double a = sbx_norm360((double)d * (g - h));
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
        double dc = sbx_xy_dist(c1, c2), len, th, a1, a2, total;
        if (d1 == d2) {
            len = dc;
            th = dc > 1e-6 ? xy_bearing(c1, c2) : a.h;
        } else {
            if (dc < 2.0 * r)
                continue;
            len = sqrt(dc * dc - 4.0 * r * r);
            th = sbx_norm360(xy_bearing(c1, c2) + d1 * atan2(2.0 * r, len) / RAD);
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
    q.h = sbx_norm360(q.h + d * ft / r / RAD);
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
