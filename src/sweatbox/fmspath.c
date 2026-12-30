/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where a leg of a flight plan goes, on the globe: pieces of great circles and turns
 * round a centre, from where the aircraft is when the leg begins. The pieces are
 * worked out on a plane round the aircraft that keeps the distance and bearing from
 * it, which is exact to a foot at the distances turns need. What is flown and what is
 * drawn both come from here. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"

#define FAR_AWAY (400.0 * NM_FT)  /* a leg that somebody else ends is that long */
#define ON_LINE_FT 200.0          /* next to nothing: following the line does it */

/* ---- pieces -------------------------------------------------------------------- */

static double back_of(double h) { return sbx_norm360(h + 180.0); }

static sbx_pt go(sbx_pt p, double h, double ft) { return sbx_offset(p, h, ft / NM_FT); }

static gpose along_line(sbx_pt p, double h, double ft)
{
    gpose q;
    q.p = go(p, h, ft);
    q.h = ft > 1.0 ? back_of(sbx_bearing(q.p, p)) : ft < -1.0 ? sbx_bearing(q.p, p) : sbx_norm360(h);
    return q;
}

gpose fseg_at(const fseg *g, double s)
{
    gpose q;
    if (g->r <= 0.0)
        return along_line(g->p, g->h, s);
    q.p = go(g->p, sbx_norm360(g->h + g->dir * s / g->r / RAD), g->r);
    q.h = sbx_norm360(back_of(sbx_bearing(q.p, g->p)) + 90.0 * g->dir);
    return q;
}

double fseg_where(const fseg *g, sbx_pt at, double near, double *right, double *crs)
{
    double d = sbx_dist_ft(g->p, at), b = sbx_bearing(g->p, at), s;
    if (g->r <= 0.0) {
        double R = 3440.0648 * NM_FT, t = sbx_angle(g->h, b) * RAD, a = d / R;
        *right = asin(clampd(sin(a) * sin(t), -1.0, 1.0)) * R;
        s = atan2(sin(a) * cos(t), cos(a)) * R;
        *crs = along_line(g->p, g->h, s).h;
        return s;
    }
    if (d < 1.0) { /* the centre itself */
        *right = g->dir * g->r;
        *crs = sbx_norm360(g->h + 90.0 * g->dir);
        return near;
    }
    *right = g->dir * (g->r - d);
    *crs = sbx_norm360(back_of(sbx_bearing(at, g->p)) + 90.0 * g->dir);
    s = g->dir * sbx_angle(g->h, b) * RAD * g->r;
    d = 2.0 * PI * g->r;
    s += d * floor((near - s) / d + 0.5);
    return s;
}

double fway_len(const fway *w)
{
    double l = 0.0;
    int i;
    for (i = 0; i < w->n; i++)
        l += w->v[i].len;
    return l;
}

gpose fway_end(const fway *w, const gpose *from)
{
    return w->n > 0 ? fseg_at(&w->v[w->n - 1], w->v[w->n - 1].len) : *from;
}

/* ---- in the wind -------------------------------------------------------------------- */

double fcond_r(const fcond *k, double h, double deg)
{
    double v;
    if (!(k->pull > 0.0))
        return k->r;
    v = fmax(k->kt + air_most_tail(k->w, h, deg), 0.3 * k->kt) * KT;
    return fmax(v * v / k->pull, v * v / (k->kt * KT * 3.0 * RAD)); /* 3 degrees a second of its nose, not of its way */
}

static int blows(const fcond *k) { return k->w.u < 0.0 || k->w.u > 0.0 || k->w.v < 0.0 || k->w.v > 0.0; }

static double gs_on(const fcond *k, double crs)
{
    double hdg, gs;
    if (!blows(k))
        return k->kt;
    (void)sbx_wind_crab(k->w, crs, k->kt, &hdg, &gs);
    return fmax(gs, 0.2 * k->kt);
}

double fcond_way(const fcond *k, double hdg)
{
    double trk, gs;
    if (!blows(k))
        return hdg;
    sbx_wind_drift(k->w, hdg, k->kt, &trk, &gs);
    return trk;
}

/* ---- making them ------------------------------------------------------------------ */

typedef struct {
    gpose at;                /* so far */
    const fcond *k;
    fway *w;
    int rolled;              /* the first turn has begun */
} maker;

static void put_line(maker *m, double ft)
{
    fseg *g;
    if (!(ft > 0.5))
        return;
    if (m->w->n > 0 && m->w->v[m->w->n - 1].r <= 0.0) { /* one with the straight piece before it */
        g = &m->w->v[m->w->n - 1];
        g->len += ft;
        m->at = fseg_at(g, g->len);
        return;
    }
    if (m->w->n >= FSEG_MAX)
        return;
    g = &m->w->v[m->w->n++];
    g->p = m->at.p;
    g->h = m->at.h;
    g->len = ft;
    g->r = 0.0;
    g->dir = 0;
    m->at = along_line(g->p, g->h, ft);
}

/* deg: right positive. */
static void put_turn(maker *m, double deg, double r)
{
    fseg *g;
    int dir = deg < 0.0 ? -1 : 1;
    if (!(fabs(deg) * RAD * r > 1.0) || m->w->n >= FSEG_MAX) {
        m->at.h = sbx_norm360(m->at.h + deg);
        return;
    }
    g = &m->w->v[m->w->n++];
    g->p = go(m->at.p, m->at.h + 90.0 * dir, r);
    g->h = sbx_bearing(g->p, m->at.p);
    g->len = fabs(deg) * RAD * r;
    g->r = r;
    g->dir = dir;
    m->at = fseg_at(g, g->len);
}

/* A turn does not begin at once: the wings have to come down. */
static void roll_in(maker *m, double deg)
{
    if (!m->rolled && fabs(deg) > 8.0)
        put_line(m, m->k->roll);
    m->rolled = 1;
}

/* Straight to a place, and it is the end. */
static void put_to(maker *m, sbx_pt to)
{
    double d = sbx_dist_ft(m->at.p, to);
    if (d < 1.0)
        return;
    m->at.h = sbx_bearing(m->at.p, to);
    if (m->w->n > 0 && m->w->v[m->w->n - 1].r <= 0.0 && m->w->n < FSEG_MAX) {
        /* a piece of its own: the bearing is not quite that of the one before it */
        fseg *g = &m->w->v[m->w->n++];
        g->p = m->at.p;
        g->h = m->at.h;
        g->len = d;
        g->r = 0.0;
        g->dir = 0;
        m->at = along_line(g->p, g->h, d);
        return;
    }
    put_line(m, d);
}

/* The turn from h to g: the way it was told, or the shorter one. A published
 * direction does not mean a whole circle for a few degrees the other way. */
static double turn_to(double h, double g, int dir)
{
    double a = sbx_angle(h, g);
    if (dir > 0 && a < -45.0)
        a += 360.0;
    else if (dir < 0 && a > 45.0)
        a -= 360.0;
    return a;
}

static xy plane_xy(sbx_pt o, sbx_pt p)
{
    return xy_go((xy){0.0, 0.0}, sbx_bearing(o, p), sbx_dist_ft(o, p));
}

static double plane_dir(sbx_pt o, sbx_pt p, double h)
{
    return xy_bearing(plane_xy(o, p), plane_xy(o, sbx_offset(p, h, 1.0)));
}

/* ---- direct ------------------------------------------------------------------------- */

/* A turn and then straight to the place. *turn: how much of one. For a place inside the
 * circle it would turn on it flies on first. dir: 1 right, -1 left, unless that is nearly a
 * whole circle; 2 and -2: in any case. */
static void direct(maker *m, sbx_pt to, int dir, double *turn)
{
    double d, b, r = m->k->r, best = 1e18, a = 0.0, ext = 0.0, f, g;
    int i, again;
    d = sbx_dist_ft(m->at.p, to);
    b = sbx_angle(m->at.h, sbx_bearing(m->at.p, to));
    if (dir != 0 && fabs(b) < (abs(dir) > 1 ? 10.0 : 45.0) && b * dir < 0.0)
        dir = 0;
    dir = dir > 0 ? 1 : dir < 0 ? -1 : 0;
    if (!m->rolled && fabs(b) > 8.0 && d > 1.0) {
        roll_in(m, b);
        d = sbx_dist_ft(m->at.p, to);
        b = sbx_angle(m->at.h, sbx_bearing(m->at.p, to));
    }
    *turn = 0.0;
    if (d < 1.0)
        return;
    f = d * cos(b * RAD);
    g = d * sin(b * RAD);
    for (i = -1; i <= 1; i += 2) {
        double q = fcond_r(m->k, m->at.h, i * sbx_norm360(i * b)), x, t, deg, len;
        if (dir != 0 && i != dir)
            continue;
        for (again = 0;; again++) {
            double y = i * g - q, dc = hypot(f, y);
            x = 0.0;
            if (dc < q * 1.001) {
                x = f + sqrt(fmax(0.0, q * q * 1.004 - y * y));
                dc = q * 1.002;
            }
            t = sqrt(fmax(0.0, dc * dc - q * q));
            deg = sbx_norm360((atan2(y, f - x) + atan2(q, t)) / RAD);
            if (deg > 359.0)
                deg = 0.0;
            if (again == 1 || !(fcond_r(m->k, m->at.h, i * deg) > 1.01 * q))
                break;
            q = m->k->r; /* it comes round into the wind's direction after all */
        }
        len = x + deg * RAD * q + t;
        if (len < best) {
            best = len;
            a = i * deg;
            ext = x;
            r = q;
        }
    }
    put_line(m, ext);
    put_turn(m, a, r);
    put_to(m, to);
    *turn = a;
}

/* ---- onto a line ---------------------------------------------------------------------- */

typedef struct {             /* arc, straight, arc, beside a line: u along it, w right of it, psi the course against its own */
    double before, a1, r1, len, a2, r2;
    double u, total, cost;
} joined;

static double arc_u(double r, double a, double b, int d) { return d * r * (sin(b * RAD) - sin(a * RAD)); }
static double arc_w(double r, double a, double b, int d) { return d * r * (cos(a * RAD) - cos(b * RAD)); }

static void better(joined *best, joined *j, double u_max)
{
    j->total = j->before + j->len + fabs(j->a1) * RAD * j->r1 + fabs(j->a2) * RAD * j->r2;
    /* the way that is flown until it is established counts more than the way after it */
    j->cost = j->total * 1.35 - j->u;
    if (j->u <= u_max && j->cost < best->cost)
        *best = *j;
}

/* Onto the great circle through `on` with the course crs there, before the place `until`
 * (NULL: anywhere). dir: the direction of the first turn, 0 any. 1, or 0: no room for it. */
static int join_line(maker *m, sbx_pt on, double crs, const sbx_pt *until, int dir)
{
    static const double GAMMA[] = {45, 40, 35, 30, 25, 20, 16, 12, 9, 6, 4, 2, 60, 75, 90};
    fseg line;
    double r = m->k->r, w0, c, s0, psi, u_max = 1e17;
    joined best;
    int i, side, d, ngamma = 12;
    memset(&line, 0, sizeof line);
    line.p = on;
    line.h = crs;
    s0 = fseg_where(&line, m->at.p, 0.0, &w0, &c);
    psi = sbx_angle(c, m->at.h);
    if (until != NULL) {
        double x, y;
        u_max = fseg_where(&line, *until, 0.0, &x, &y) - s0;
        if (u_max < 6.0 * r) /* there is little room: steeper then */
            ngamma = 15;
    }
    if (fabs(w0) < ON_LINE_FT && fabs(psi) < 4.0) {
        if (u_max < 0.0)
            return 0;
        m->at = along_line(on, crs, s0);
        return 1;
    }
    if (!m->rolled) {
        double x = m->k->roll;
        roll_in(m, 90.0);
        w0 += x * sin(psi * RAD);
        s0 += x * cos(psi * RAD);
        u_max -= x * cos(psi * RAD);
    }
    if (dir != 0 && psi * dir > 0.0 && fabs(psi) < 45.0)
        dir = 0;
    memset(&best, 0, sizeof best);
    best.cost = 1e18;
    /* it goes there already: only the turn onto it */
    if (w0 * psi < 0.0 && fabs(psi) > 1.0 && (dir == 0 || dir * psi < 0.0)) {
        joined j;
        double one = 1.0 - cos(psi * RAD), need = fabs(w0) / one;
        r = fcond_r(m->k, m->at.h, -psi);
        memset(&j, 0, sizeof j);
        j.a2 = -psi;
        if (need >= 0.8 * r) {
            j.r2 = need < r ? need : r;
            j.before = need < r ? 0.0 : (fabs(w0) - r * one) / fabs(sin(psi * RAD));
            if (fabs(psi) > 179.0 && need > r) /* against it */
                j.before = 1e17;
            j.u = j.before * cos(psi * RAD) + j.r2 * sin(fabs(psi) * RAD);
            better(&best, &j, u_max);
        }
    }
    if (fabs(psi) > 150.0) { /* against it, about as far beside it as a half circle is wide, as in a hold: one turn, a little wider or closer */
        joined j;
        d = w0 > 0.0 ? 1 : -1;
        r = m->k->r;
        memset(&j, 0, sizeof j);
        j.r2 = fabs(w0) / (1.0 - cos(psi * RAD));
        j.a2 = d * sbx_norm360(-d * psi);
        j.u = arc_u(j.r2, psi, 0.0, d);
        if (j.r2 > 0.85 * r && j.r2 < 1.05 * r && (dir == 0 || d == dir))
            better(&best, &j, u_max);
    }
    for (i = 0; i < ngamma; i++)
        for (side = -1; side <= 1; side += 2)
            for (d = -1; d <= 1; d += 2) {
                joined j;
                double to = side * GAMMA[i], a1 = d * sbx_norm360(d * (to - psi)), w1;
                if ((dir != 0 && d != dir) || fabs(a1) > 330.0)
                    continue;
                memset(&j, 0, sizeof j);
                j.r1 = fcond_r(m->k, m->at.h, a1);
                j.r2 = fcond_r(m->k, m->at.h + a1, -to);
                j.a1 = a1;
                j.a2 = -to;
                w1 = w0 + arc_w(j.r1, psi, to, d) + arc_w(j.r2, to, 0.0, -side);
                j.len = -w1 / sin(to * RAD);
                if (j.len < 0.0)
                    continue;
                j.u = arc_u(j.r1, psi, to, d) + j.len * cos(to * RAD) + arc_u(j.r2, to, 0.0, -side);
                better(&best, &j, u_max);
            }
    if (best.cost > 1e17)
        return 0;
    put_line(m, best.before);
    put_turn(m, best.a1, best.r1);
    put_line(m, best.len);
    put_turn(m, best.a2, best.r2);
    m->at = along_line(on, crs, s0 + best.u);
    return 1;
}

/* ---- to a place on a given course ----------------------------------------------------- */

static double dubins_to(const maker *m, double r, const gpose *to, dubins *d)
{
    pose a, b;
    a.p.x = a.p.y = 0.0;
    a.h = m->at.h;
    b.p = plane_xy(m->at.p, to->p);
    b.h = plane_dir(m->at.p, to->p, to->h);
    dubins_plan(a, b, r, d);
    return d->total;
}

static void put_dubins(maker *m, const dubins *d, const gpose *to)
{
    roll_in(m, 0.0);
    put_turn(m, d->d1 * d->a1, d->r);
    put_line(m, d->len);
    put_turn(m, d->d2 * d->a2, d->r);
    m->at = *to;
}

/* Along a circle round c from where it is: until a bearing from c. 1, or 0: it is past that. */
static int join_circle(maker *m, sbx_pt c, double R, int dir, double until)
{
    double b0 = sbx_bearing(c, m->at.p), d = sbx_dist_ft(c, m->at.p), e, off, sweep, best = 1e18, at = 0.0, r;
    dubins go_there, pick;
    gpose to;
    int i;
    if (!(R > 100.0))
        return 0;
    e = d - R;
    off = sbx_angle(sbx_norm360(b0 + 90.0 * dir), m->at.h);
    sweep = sbx_norm360(dir * (until - b0));
    if (sweep > 340.0) /* a little past the end, or it begins a little before a circle's */
        sweep -= 360.0;
    if (sweep * RAD * R < 30.0)
        return 0;
    r = fcond_r(m->k, m->at.h, -off); /* most of its turning is from here onto the circle */
    memset(&pick, 0, sizeof pick);
    if (fabs(e) > 1200.0 || fabs(off) > 20.0) {
        for (i = 1; i <= 24; i++) {
            double q, a = sweep * i / 24.0;
            to.p = go(c, sbx_norm360(b0 + dir * a), R);
            to.h = sbx_norm360(back_of(sbx_bearing(to.p, c)) + 90.0 * dir);
            q = dubins_to(m, r, &to, &go_there) * 1.35 + (sweep - a) * RAD * R;
            if (q < best) {
                best = q;
                pick = go_there;
                at = a;
            }
        }
        if (pick.total > 3.0 * r + 2.0 * fabs(e) + 2.0 * PI * r)
            return 0;
        to.p = go(c, sbx_norm360(b0 + dir * at), R);
        to.h = sbx_norm360(back_of(sbx_bearing(to.p, c)) + 90.0 * dir);
        put_dubins(m, &pick, &to);
    }
    m->rolled = 1;
    if (m->w->n < FSEG_MAX && (sweep - at) * RAD * R > 1.0) {
        fseg *g = &m->w->v[m->w->n++];
        g->p = c;
        g->h = sbx_norm360(b0 + dir * at);
        g->r = R;
        g->dir = dir;
        g->len = (sweep - at) * RAD * R;
        m->at = fseg_at(g, g->len);
    }
    return 1;
}

/* ---- what a leg is ------------------------------------------------------------------------ */

int fterm_ends_at_fix(int term)
{
    switch (term) {
    case SBX_PT_IF: case SBX_PT_TF: case SBX_PT_CF: case SBX_PT_DF: case SBX_PT_RF: case SBX_PT_AF:
    case SBX_PT_HA: case SBX_PT_HF: case SBX_PT_HM:
        return 1;
    default: return 0;
    }
}

int fterm_heading(int term) { return term == SBX_PT_VA || term == SBX_PT_VD || term == SBX_PT_VI || term == SBX_PT_VM || term == SBX_PT_VR; }

int fleg_ends_at_fix(const fleg *l) { return l->fix.kind != 0 && fterm_ends_at_fix(l->d.term); }

int fleg_open(const fleg *l) { return l->d.term == SBX_PT_FM || l->d.term == SBX_PT_VM; }
int fleg_is_hold(const fleg *l) { return l->d.term == SBX_PT_HA || l->d.term == SBX_PT_HF || l->d.term == SBX_PT_HM; }

static int before_fix(const fplan *p, size_t i, sbx_pt *out)
{
    if (i == 0 || p->v[i - 1u].gap || !fleg_ends_at_fix(&p->v[i - 1u]))
        return 0;
    *out = p->v[i - 1u].fix.pos;
    return 1;
}

int fpath_line(const fplan *p, size_t i, sbx_pt *at, double *crs)
{
    const fleg *l = &p->v[i];
    sbx_pt from;
    if (l->fix.kind == 0)
        return -1;
    *at = l->fix.pos;
    switch (l->d.term) {
    case SBX_PT_TF:
        if (!before_fix(p, i, &from) || sbx_dist_ft(from, *at) < 60.0)
            return -1;
        *crs = back_of(sbx_bearing(*at, from));
        return 0;
    case SBX_PT_CF: case SBX_PT_FA: case SBX_PT_FC: case SBX_PT_FD: case SBX_PT_FM:
    case SBX_PT_HA: case SBX_PT_HF: case SBX_PT_HM:
        if (l->crs_true < 0.0f)
            return -1;
        *crs = (double)l->crs_true;
        return 0;
    default: return -1;
    }
}

/* The circle of an arc: 0, or -1. */
static int circle_of(const fleg *l, sbx_pt *c, double *R, int *dir)
{
    const sbx_nav_pt *m = l->d.term == SBX_PT_RF ? &l->center : &l->rec;
    if ((l->d.term != SBX_PT_RF && l->d.term != SBX_PT_AF) || m->kind == 0 || l->fix.kind == 0 || (l->d.turn != 'L' && l->d.turn != 'R'))
        return -1;
    *c = m->pos;
    *R = sbx_dist_ft(m->pos, l->fix.pos);
    *dir = l->d.turn == 'R' ? 1 : -1;
    return *R > 600.0 && *R < 100.0 * NM_FT ? 0 : -1;
}

int fpath_begins(const fplan *p, size_t i, sbx_pt at, double *crs)
{
    const fleg *l = &p->v[i];
    sbx_pt q;
    double R;
    int dir;
    if (circle_of(l, &q, &R, &dir) == 0) {
        *crs = sbx_norm360(sbx_bearing(q, at) + 90.0 * dir);
        return 0;
    }
    if (fpath_line(p, i, &q, crs) != 0)
        return -1;
    if (l->d.term == SBX_PT_TF)
        *crs = sbx_bearing(at, q);
    return 0;
}

double fpath_lead(const fplan *p, size_t i, const fway *w, const fcond *k)
{
    const fleg *l = &p->v[i], *z;
    const fseg *g;
    double t, next, most = 1e9, crs;
    if (i + 1u >= p->n || l->gap || w->n == 0)
        return 0.0;
    z = &p->v[i + 1u];
    g = &w->v[w->n - 1];
    crs = fseg_at(g, g->len).h;
    if (g->r <= 0.0) /* not back into the turn onto this leg: that comes first */
        most = g->len + 0.15 * k->r;
    if (l->d.term == SBX_PT_CI || l->d.term == SBX_PT_VI) {
        sbx_pt q;
        double R;
        int dir;
        if (circle_of(z, &q, &R, &dir) == 0)
            return fmin(fcond_r(k, crs, dir * 90.0) + k->roll, most);
        if (fpath_line(p, i + 1u, &q, &next) != 0)
            return 0.0;
        t = fabs(sbx_angle(crs, next));
        return fmin(fcond_r(k, crs, sbx_angle(crs, next)) * tan(fmin(t, 130.0) * 0.5 * RAD) + k->roll, most);
    }
    if (!fleg_ends_at_fix(l) || (l->d.flags & SBX_NL_OVERFLY) || fleg_is_hold(l) || fleg_is_hold(z) || !z->on_line ||
        z->d.term == SBX_PT_PI || fpath_begins(p, i + 1u, l->fix.pos, &next) != 0)
        return 0.0;
    t = fabs(sbx_angle(crs, next));
    if (t < 2.0 || t > 120.0)
        return 0.0;
    if ((z->d.term == SBX_PT_TF || z->d.term == SBX_PT_CF) && z->nm > 0.0f) { /* the turn at its other end needs some of it */
        double a = tan(t * 0.5 * RAD), b = 0.0;
        if (i + 2u < p->n && p->v[i + 2u].on_line && !z->gap && !(z->d.flags & SBX_NL_OVERFLY))
            b = tan(fmin(fabs((double)p->v[i + 2u].bend), 120.0) * 0.5 * RAD);
        most = fmin(most, 0.95 * (double)z->nm * NM_FT * a / (a + b));
    }
    return fmin(fcond_r(k, crs, sbx_angle(crs, next)) * tan(t * 0.5 * RAD) + k->roll * fmin(1.0, t / 25.0), most);
}

/* ---- where a leg without a place ends ------------------------------------------------------- */

/* From o with the course h: feet to the line through at with the course crs; < 0: it does not meet it. */
static double to_line(sbx_pt o, double h, sbx_pt at, double crs)
{
    fseg g;
    double w, c, s, sn;
    int i;
    double t = 0.0;
    memset(&g, 0, sizeof g);
    g.p = at;
    g.h = crs;
    for (i = 0; i < 4; i++) { /* far away the course of the line changes: closer and closer */
        gpose q = along_line(o, h, t);
        s = fseg_where(&g, q.p, 0.0, &w, &c);
        (void)s;
        sn = sin(sbx_angle(c, q.h) * RAD);
        if (fabs(sn) < 0.03)
            return -1.0;
        t += -w / sn;
        if (!(t > -NM_FT) || t > 300.0 * NM_FT)
            return -1.0;
    }
    return t;
}

/* ...to the distance R from c, < 0: it does not come there. */
static double to_range(sbx_pt o, double h, sbx_pt c, double R)
{
    double d = sbx_dist_ft(o, c), a = sbx_angle(h, sbx_bearing(o, c)) * RAD;
    double f = d * cos(a), g = d * sin(a), q = R * R - g * g;
    if (q < 0.0)
        return -1.0;
    q = sqrt(q);
    return d <= R ? f + q : f - q > 0.0 ? f - q : -1.0;
}

static double hold_time(const fcond *k) { return k->alt_ft > 14000.0 ? 90.0 : 60.0; }

double fpath_hold_leg(const fleg *l, const fcond *k)
{
    /* what counts is the time on the way in: with the wind behind it there that is a long leg, and against it a short one */
    double v = (l->crs_true >= 0.0f ? gs_on(k, (double)l->crs_true) : k->kt) * KT, d = (double)l->d.dist;
    if (d > 0.0 && !(l->d.flags & SBX_NL_MINUTES))
        return clampd(d, 0.5, 50.0) * NM_FT;
    return (d > 0.0 ? clampd(d, 0.3, 10.0) * 60.0 : hold_time(k)) * v;
}

/* So many feet out from the fix, as the outbound leg goes, it is now. */
static double outbound_ft(const maker *m, sbx_pt fix, double out)
{
    return sbx_dist_ft(fix, m->at.p) * cos(sbx_angle(out, sbx_bearing(fix, m->at.p)) * RAD);
}

/* From the fix, once round and back to it. The first time round this is the entry: which one the
 * course over the fix says. As the FAA has it (AIM 5-3-8): from 70 degrees to the holding side of the
 * outbound course a teardrop, from 110 degrees to the other side parallel, else direct. A minute out for the first two, at any
 * speed and in any wind. Then one turn the way of the hold: onto the course, from its other side where the turn swings through
 * it, or straight to the fix where there is no room for that before it. It can come over the fix at a large angle then, and goes
 * out from there (again) to where the turn back leads onto the course.
 * The time of the first way out counts from abeam the fix or from the end of the turn, whichever is later. Those after it are as
 * long as the way in has to be. Miles count from the fix, whatever the entry. */
static void round_hold(maker *m, const fleg *l, int again)
{
    int side = l->d.turn == 'L' ? -1 : 1, miles = l->d.dist > 0.0f && !(l->d.flags & SBX_NL_MINUTES);
    double in = l->crs_true >= 0.0f ? (double)l->crs_true : m->at.h, out = back_of(in), leg = fpath_hold_leg(l, m->k);
    double rel = side * sbx_angle(in, m->at.h); /* as if it turned right */
    double r = m->k->r, t;
    sbx_pt fix = l->fix.pos;
    int back = side, entry = !again && (rel > 110.0 || rel < -70.0);
    if (entry && rel > 0.0) { /* teardrop: 30 degrees into the holding side */
        put_turn(m, turn_to(m->at.h, sbx_norm360(out - side * 30.0), 0), r);
        if (!miles)
            put_line(m, 60.0 * gs_on(m->k, sbx_norm360(out - side * 30.0)) * KT);
        else { /* as wide as the pattern at most, and then beside the inbound course */
            double far = fmax(leg - outbound_ft(m, fix, out), 0.0) / cos(30.0 * RAD), wide = 2.0 * r / sin(30.0 * RAD) - r * tan(15.0 * RAD);
            put_line(m, fmin(far, wide));
            if (far > wide + r) {
                put_turn(m, side * 30.0, r);
                put_line(m, leg - outbound_ft(m, fix, out));
            }
        }
    } else if (entry) { /* parallel: beside the inbound course, and back the other way round */
        put_turn(m, turn_to(m->at.h, out, 0), r);
        put_line(m, miles ? leg - outbound_ft(m, fix, out) : 60.0 * gs_on(m->k, out) * KT);
        back = -side;
    } else {
        double past;
        if (!again || fabs(rel) < 5.0 || !join_line(m, sbx_offset(fix, sbx_norm360(in + side * 90.0), 2.0 * r / NM_FT), out, NULL, side))
            put_turn(m, side * sbx_norm360(side * (out - m->at.h)), r);
        past = outbound_ft(m, fix, out);
        put_line(m, leg - (miles || again ? past : fmin(past, 0.0)));
    }
    m->rolled = 1;
    if (join_line(m, fix, in, &fix, back) || (!entry && join_line(m, fix, in, &fix, 0)))
        put_to(m, fix);
    else
        direct(m, fix, back, &t);
}

static void begin(maker *m, const gpose *from, const fcond *k, fway *out)
{
    memset(out, 0, sizeof *out);
    m->at = *from;
    m->k = k;
    m->w = out;
    m->rolled = 0;
}

/* One radius for all turns of a hold, its entry's too: a racetrack over the ground, as flight management computers fly it. */
static fcond in_hold(const fcond *k)
{
    fcond h = *k;
    h.r = k->hold_r;
    h.pull = 0.0;
    return h;
}

void fpath_hold(const fplan *p, size_t i, const gpose *from, const fcond *k, int again, fway *out)
{
    maker m;
    fcond h = in_hold(k);
    begin(&m, from, &h, out);
    m.rolled = 1;
    if (p->v[i].fix.kind != 0)
        round_hold(&m, &p->v[i], again);
}

void fpath_hold_end(const fplan *p, size_t i, const gpose *from, const fcond *k, fway *out)
{
    const fleg *l = &p->v[i];
    maker m;
    double t;
    fcond h = in_hold(k);
    begin(&m, from, &h, out);
    if (l->fix.kind == 0)
        return;
    if (l->crs_true >= 0.0f && join_line(&m, l->fix.pos, (double)l->crs_true, &l->fix.pos, l->d.turn == 'L' ? -1 : 1))
        put_to(&m, l->fix.pos);
    else
        direct(&m, l->fix.pos, 0, &t);
}

/* Out along the course, 45 degrees to the side for a minute, round, and until it is on the way back. */
static void procedure_turn(maker *m, const fplan *p, size_t i)
{
    const fleg *l = &p->v[i];
    int dir = l->d.turn == 'L' ? -1 : 1;
    double barb = (double)l->crs_true, out = sbx_norm360(barb + 45.0 * dir), in, v = gs_on(m->k, barb) * KT, r = m->k->r, most, d;
    double leg = 60.0 * v;
    sbx_pt fix = l->fix.pos, q;
    if (i + 1u < p->n && !l->gap && fpath_line(p, i + 1u, &q, &in) == 0 && fabs(sbx_angle(back_of(in), out)) < 30.0)
        out = back_of(in);
    in = back_of(out);
    most = l->d.dist > 0.0f ? clampd((double)l->d.dist, 3.0, 40.0) * NM_FT : 10.0 * NM_FT;
    if (blows(m->k)) /* room to get round between there and the course back */
        leg = fmax(leg, 2.0 * r + 1.5 * m->k->roll);
    d = most * 0.97 - 0.707 * leg - 2.5 * r - 2.0 * m->k->roll; /* it has to stay within those miles of the fix */
    if (d < 0.5 * NM_FT) {
        leg = fmax(20.0 * v, leg - (0.5 * NM_FT - d) / 0.707);
        d = 0.5 * NM_FT;
    }
    d = fmin(d, 90.0 * (gs_on(m->k, out) * KT));
    if (join_line(m, fix, out, NULL, 0)) {
        double w, c, s;
        fseg g;
        memset(&g, 0, sizeof g);
        g.p = fix;
        g.h = out;
        s = fseg_where(&g, m->at.p, 0.0, &w, &c);
        put_line(m, d - s);
    } else {
        put_turn(m, turn_to(m->at.h, out, 0), r);
        put_line(m, d);
    }
    m->rolled = 1;
    put_turn(m, turn_to(m->at.h, barb, 0), r);
    put_line(m, leg);
    put_turn(m, dir * 180.0, r);
    if (!join_line(m, fix, in, &fix, 0))
        direct(m, fix, 0, &d);
}

/* ---- one leg ----------------------------------------------------------------------------------- */

/* Along a line to its fix. must: however long that takes. near: a place closer than that is given up when there is no
 * room for the turn to it, because the next leg goes on from there. */
static void to_fix(maker *m, sbx_pt fix, double crs, int dir, int must, double near)
{
    maker was = *m;
    fway w = *m->w;
    double turn, d = sbx_dist_ft(m->at.p, fix), rel;
    rel = fabs(sbx_angle(m->at.h, crs));
    if (join_line(m, fix, crs, &fix, dir)) {
        put_to(m, fix);
        if (must || rel > 100.0 || fway_len(m->w) < d + 3.0 * m->k->r)
            return;
        /* a round to have room for its line: only if it cannot simply go there */
        {
            maker line = *m;
            fway round = *m->w;
            *m = was;
            *m->w = w;
            direct(m, fix, dir, &turn);
            if (fabs(turn) < 120.0 && fabs(sbx_angle(m->at.h, crs)) < 80.0)
                return;
            *m = line;
            *m->w = round;
            if (d < near) {
                m->w->n = 0;
                m->w->skip = 1;
            }
        }
        return;
    }
    *m = was;
    *m->w = w;
    if (!must && d < near) {
        m->w->skip = 1;
        return;
    }
    if (must || (rel > 100.0 && d > 2.0 * m->k->r)) { /* round, and onto it from outside */
        dubins best, one;
        gpose to, pick;
        double q = 1e18;
        int i;
        memset(&best, 0, sizeof best);
        pick = m->at;
        for (i = 0; i < 12; i++) {
            double a = 0.3 * NM_FT + i * 0.5 * m->k->r, x;
            to.p = go(fix, back_of(crs), a);
            to.h = sbx_bearing(to.p, fix);
            x = dubins_to(m, m->k->r, &to, &one) + a;
            if (x < q) {
                q = x;
                best = one;
                pick = to;
            }
        }
        put_dubins(m, &best, &pick);
        put_to(m, fix);
        return;
    }
    direct(m, fix, dir, &turn);
    if (dir == 0 && fabs(turn) > 150.0 && d < 4.0 * m->k->r) { /* it would circle to a place that is beside it already */
        *m = was;
        *m->w = w;
        m->w->n = 0;
        m->w->skip = 1;
    }
}

/* Does the next leg begin where this one ends, and is long enough (so many times this one) to find its own line? */
static int goes_on(const fplan *p, size_t i, float times)
{
    const fleg *z = i + 1u < p->n ? &p->v[i + 1u] : NULL;
    return z != NULL && !p->v[i].gap && !(p->v[i].d.flags & SBX_NL_OVERFLY) && z->on_line && z->sec == p->v[i].sec &&
           (z->d.term == SBX_PT_TF || z->d.term == SBX_PT_CF) && z->nm > times * p->v[i].nm;
}

/* Is it an arc that begins where this leg ends? Whoever is not on this leg's line there is beside the whole arc. A leg that is only
 * a stub, short beside the turn, is not worth a way round: its end is passed already. */
static int arc_follows(const fplan *p, size_t i, double r)
{
    const fleg *z = i + 1u < p->n ? &p->v[i + 1u] : NULL;
    return z != NULL && !p->v[i].gap && z->on_line && (z->d.term == SBX_PT_RF || z->d.term == SBX_PT_AF) &&
           (double)p->v[i].nm * NM_FT > 0.5 * r;
}

static void onto_course(maker *m, const fleg *l, int dir)
{
    if (l->crs_true >= 0.0f) {
        double a = turn_to(m->at.h, fterm_heading(l->d.term) ? fcond_way(m->k, (double)l->crs_true) : (double)l->crs_true, dir);
        roll_in(m, a);
        put_turn(m, a, fcond_r(m->k, m->at.h, a));
    }
}

void fpath_leg(const fplan *p, size_t i, int how, double crs, const gpose *from, const fcond *k, fway *out)
{
    const fleg *l = &p->v[i];
    maker m;
    fcond h;
    sbx_pt at = l->fix.pos, q;
    double line = 0.0, turn, R, t;
    int dir = l->d.turn == 'R' ? 1 : l->d.turn == 'L' ? -1 : 0, side;
    const int hold = fleg_is_hold(l), there = hold && l->fix.kind != 0 && sbx_dist_ft(from->p, at) < fmax(0.4 * k->r, 1500.0);
    begin(&m, from, k, out);
    if (there)
        how = FHOW_PLAN; /* however it came here: the hold begins */
    if ((how == FHOW_DIRECT || how == FHOW_LEFT || how == FHOW_RIGHT) && l->fix.kind != 0) {
        direct(&m, at, how == FHOW_LEFT ? -2 : how == FHOW_RIGHT ? 2 : 0, &turn);
        out->before = hold;
        return;
    }
    if (how == FHOW_COURSE && l->fix.kind != 0) {
        to_fix(&m, at, crs, 0, 1, 0.0);
        out->before = hold;
        return;
    }
    switch (l->d.term) {
    case SBX_PT_TF:
    case SBX_PT_CF:
        if (l->fix.kind == 0)
            out->skip = 1;
        else if (fpath_line(p, i, &at, &line) == 0)
            to_fix(&m, at, line, l->d.term == SBX_PT_CF ? dir : 0, fabs(sbx_angle(from->h, line)) > 100.0 && arc_follows(p, i, k->r),
                   goes_on(p, i, 2.0f) ? 2.2 * k->r : 0.0);
        else {
            direct(&m, at, dir, &turn);
            if (fabs(turn) > 200.0 && sbx_dist_ft(from->p, at) < 3.0 * k->r) {
                out->n = 0;
                out->skip = 1;
            }
        }
        break;
    case SBX_PT_RF:
    case SBX_PT_AF:
        if (l->fix.kind == 0)
            out->skip = 1;
        else if (circle_of(l, &q, &R, &side) != 0)
            direct(&m, at, 0, &turn);
        else if (!join_circle(&m, q, R, side, sbx_bearing(q, at))) {
            out->n = 0;
            m.at = *from;
            if (sbx_dist_ft(from->p, at) > 2.0 * k->r)
                direct(&m, at, 0, &turn);
            else
                out->skip = 1;
        }
        break;
    case SBX_PT_FA:
    case SBX_PT_FC:
    case SBX_PT_FD:
    case SBX_PT_FM:
        if (fpath_line(p, i, &at, &line) != 0) {
            out->skip = 1;
            break;
        }
        if (!join_line(&m, at, line, NULL, dir))
            onto_course(&m, l, dir);
        t = 0.0;
        if (l->d.term == SBX_PT_FC) {
            fseg g;
            double w, c;
            memset(&g, 0, sizeof g);
            g.p = at;
            g.h = line;
            t = fmax(0.0, clampd((double)l->d.dist, 0.0, 300.0) * NM_FT - fseg_where(&g, m.at.p, 0.0, &w, &c));
        } else if (l->d.term == SBX_PT_FD)
            t = l->rec.kind != 0 && l->d.dist > 0.0f ? fmax(0.0, to_range(m.at.p, m.at.h, l->rec.pos, (double)l->d.dist * NM_FT)) : 0.0;
        else {
            t = FAR_AWAY;
            out->end = l->d.term == SBX_PT_FA ? FEND_ALT : FEND_NEVER;
            out->alt = l->d.alt1;
        }
        put_line(&m, t);
        break;
    case SBX_PT_CA:
    case SBX_PT_VA:
    case SBX_PT_VM:
        onto_course(&m, l, dir);
        put_line(&m, FAR_AWAY);
        out->end = l->d.term == SBX_PT_VM ? FEND_NEVER : FEND_ALT;
        out->alt = l->d.alt1;
        break;
    case SBX_PT_CD:
    case SBX_PT_VD:
        onto_course(&m, l, dir);
        if (l->rec.kind != 0 && l->d.dist > 0.0f)
            put_line(&m, to_range(m.at.p, m.at.h, l->rec.pos, (double)l->d.dist * NM_FT));
        break;
    case SBX_PT_CR:
    case SBX_PT_VR:
        onto_course(&m, l, dir);
        if (l->rec.kind != 0 && l->d.theta >= 0.0f) {
            double radial = sbx_norm360((double)l->d.theta + (double)l->rec.var);
            t = to_line(m.at.p, m.at.h, l->rec.pos, radial);
            put_line(&m, t);
        }
        break;
    case SBX_PT_CI:
    case SBX_PT_VI:
        onto_course(&m, l, dir);
        if (i + 1u >= p->n || l->gap)
            break;
        if (circle_of(&p->v[i + 1u], &q, &R, &side) == 0)
            t = to_range(m.at.p, m.at.h, q, R);
        else if (fpath_line(p, i + 1u, &q, &line) == 0) {
            t = to_line(m.at.p, m.at.h, q, line);
            if (t > 0.0 && fleg_ends_at_fix(&p->v[i + 1u])) { /* past the end of the next leg: that one finds its line itself */
                gpose x = along_line(m.at.p, m.at.h, t);
                if (fabs(sbx_angle(line, sbx_bearing(x.p, p->v[i + 1u].fix.pos))) > 90.0)
                    t = 0.0;
            }
        } else
            t = 0.0;
        put_line(&m, t);
        break;
    case SBX_PT_PI:
        if (l->fix.kind == 0 || l->crs_true < 0.0f)
            out->skip = 1;
        else
            procedure_turn(&m, p, i);
        break;
    case SBX_PT_HA:
    case SBX_PT_HF:
    case SBX_PT_HM:
        if (l->fix.kind == 0) {
            out->skip = 1;
            break;
        }
        if (there) {
            h = in_hold(k);
            m.k = &h;
            m.rolled = 1;
            round_hold(&m, l, 0);
        } else {
            direct(&m, at, 0, &turn);
            out->before = 1;
        }
        break;
    default: /* IF, DF */
        if (l->fix.kind == 0) {
            out->skip = 1;
            break;
        }
        direct(&m, at, dir, &turn);
        if (dir == 0 && fabs(turn) > 200.0 && goes_on(p, i, 1.1f) && sbx_dist_ft(from->p, at) < 2.2 * k->r) {
            out->n = 0; /* inside the turn to it: on to the line that begins there */
            out->skip = 1;
        }
        break;
    }
}
