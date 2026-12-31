/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* From the corners of a way (route.c) to the line an aircraft drives along.
 *
 * 1. The driven line: corners cut as far as an aircraft of that size does, a
 *    believable way in from where it stands (pushed back when it stands nose
 *    in), and into the stand at the end.
 * 2. How fast it may be everywhere, and where it holds: with the nose at the
 *    hold line of the airport's file, or as far from the runway as usual.
 * 3. The pushback that an operator asks for: tail first all the way. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define MAX_CORNERS 6000u
#define FAR 1e18
#define PUSH_FT 5.0 /* ft/s: 3 knots */
#define LEAD_IN_FT 15.0 /* ft/s: into a stand, 9 knots */

static void say_why(text_lang lang, char *err, size_t cap, int why)
{
    copy_str(err, cap, why == LIST_TOO_LONG ? TL(lang, sweatbox_route_corners) : TL(lang, sweatbox_load_no_memory));
}

/* Counts n more things looked at: 1 when that is enough. */
static int spent(long *work, size_t n)
{
    *work -= (long)n;
    return *work < 0;
}


/* ---- from corners to a line ----------------------------------------------------- */

typedef struct {
    waypt *p;
    size_t n, cap;
    int err;
} curve;

static void curve_add(curve *c, xy p, double h, double v, int surf)
{
    if (c->err)
        return;
    if (c->n > 0 && sbx_xy_dist(c->p[c->n - 1].p, p) < 0.05) { /* the same place: what follows counts */
        c->p[c->n - 1].v = v;
        c->p[c->n - 1].surf = surf;
        c->p[c->n - 1].h = h;
        return;
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 128;
        waypt *q = c->n > MAX_CORNERS * 20u ? NULL : realloc(c->p, cap * sizeof *q);
        if (q == NULL) {
            c->err = c->n > MAX_CORNERS * 20u ? LIST_TOO_LONG : LIST_NO_MEMORY;
            return;
        }
        c->p = q;
        c->cap = cap;
    }
    memset(&c->p[c->n], 0, sizeof c->p[0]);
    c->p[c->n].p = p;
    c->p[c->n].h = h;
    c->p[c->n].v = v;
    c->p[c->n].surf = surf;
    c->n++;
}

#define TURN_RATE (0.9 * TURN_MOST * RAD) /* a second: a small aircraft in its tightest turn would spin round faster */

static double turn_speed(double r, double side, double most)
{
    return clampd(fmin(sqrt(side * r), TURN_RATE * r), 3.0, most);
}

double corner_radius(double turn_deg, double cut_ft)
{
    double c = cos(clampd(fabs(turn_deg), 0.0, 175.0) * 0.5 * RAD), k = 1.0 / c - 1.0;
    return k < cut_ft / 1500.0 ? 1500.0 : cut_ft / k;
}

/* An arc from a pose; its last point is where the next piece begins. */
static pose curve_arc(curve *c, pose a, double r, int d, double deg, double v, int surf)
{
    dubins one;
    int i, n = (int)ceil(deg / 5.0);
    pose q = a;
    if (deg < 0.01)
        return a;
    memset(&one, 0, sizeof one);
    one.from = a;
    one.r = r;
    one.d1 = one.d2 = d;
    one.a1 = deg;
    one.total = deg * RAD * r;
    for (i = 0; i <= n; i++) {
        q = dubins_at(&one, one.total * i / n);
        curve_add(c, q.p, q.h, v, surf);
    }
    return q;
}

static pose curve_dubins(curve *c, const dubins *d, double side, double most, int surf)
{
    double v = turn_speed(d->r, side, most);
    pose q = curve_arc(c, d->from, d->r, d->d1, d->a1, v, surf);
    curve_add(c, q.p, q.h, most, surf);
    q.p = xy_go(q.p, q.h, d->len);
    if (d->a2 >= 0.01)
        q = curve_arc(c, q, d->r, d->d2, d->a2, v, surf);
    curve_add(c, q.p, q.h, most, surf);
    return q;
}

typedef struct {
    double cut;               /* how far inside a corner it may pass, ft */
    double radius;            /* tightest */
    double side;              /* ft/s2 in turns */
    double most;              /* ft/s */
} manners;

/* Corners that are closer together than an aircraft can turn become one. */
static void tidy(corners *c, double least, long *work)
{
    size_t i, n = 0, from = 1;
    int again = 1, rounds = 0;
    /* points on top of each other, and spikes */
    for (i = 0; i < c->n; i++) {
        if (n > 0 && sbx_xy_dist(c->v[n - 1].p, c->v[i].p) < 3.0)
            c->v[n - 1].surf = c->v[i].surf;
        else
            c->v[n++] = c->v[i];
    }
    c->n = n;
    while (again && rounds++ < 200) {
        again = 0;
        if (spent(work, 1u + c->n / 4u))
            return;
        for (i = from; i + 1 < c->n; i++) { /* what is before `from` has not changed since the last round */
            double la = sbx_xy_dist(c->v[i - 1].p, c->v[i].p), lb = sbx_xy_dist(c->v[i].p, c->v[i + 1].p);
            if ((la < 150.0 || lb < 150.0) && c->n > 3 &&
                fabs(sbx_angle(xy_bearing(c->v[i - 1].p, c->v[i].p), xy_bearing(c->v[i].p, c->v[i + 1].p))) > 160.0) {
                c->v[i - 1].surf = c->v[i].surf;
                memmove(&c->v[i], &c->v[i + 1], (c->n - i - 1) * sizeof c->v[0]);
                c->n--;
                again = 1;
                break;
            }
        }
        if (again) {
            from = i > 2u ? i - 2u : 1u;
            continue;
        }
        from = 1;
        for (i = 1; i + 2 < c->n; i++) {
            rcorner *a = &c->v[i - 1];
            double h1, h2, h3, t1, t2, k;
            xy m;
            if (sbx_xy_dist(a[1].p, a[2].p) >= least)
                continue;
            h1 = xy_bearing(a[0].p, a[1].p);
            h2 = xy_bearing(a[1].p, a[2].p);
            h3 = xy_bearing(a[2].p, a[3].p);
            t1 = sbx_angle(h1, h2);
            t2 = sbx_angle(h2, h3);
            if (fabs(t1) + fabs(t2) < 25.0)
                continue; /* a bend that is easy to follow */
            m.x = (a[1].p.x + a[2].p.x) / 2.0;
            m.y = (a[1].p.y + a[2].p.y) / 2.0;
            if (t1 * t2 > 0.0 && fabs(t1 + t2) < 150.0) {
                xy e = xy_go(a[1].p, h1, 3.0 * least), b = xy_go(a[2].p, h3, -3.0 * least);
                if (seg_cross(a[1].p, e, b, a[2].p, &k)) {
                    m.x = a[1].p.x + k * (e.x - a[1].p.x);
                    m.y = a[1].p.y + k * (e.y - a[1].p.y);
                }
            }
            a[1].p = m;
            a[1].surf = a[2].surf;
            memmove(&c->v[i + 1], &c->v[i + 2], (c->n - i - 2) * sizeof c->v[0]);
            c->n--;
            again = 1;
            break;
        }
        from = i > 2u ? i - 2u : 1u;
    }
    /* a turn right before the end */
    while (c->n > 2 && sbx_xy_dist(c->v[c->n - 2].p, c->v[c->n - 1].p) < 0.6 * least &&
           fabs(sbx_angle(xy_bearing(c->v[c->n - 3].p, c->v[c->n - 2].p), xy_bearing(c->v[c->n - 2].p, c->v[c->n - 1].p))) > 10.0) {
        if (c->v[c->n - 1].surf < 0)
            c->v[c->n - 2] = c->v[c->n - 1]; /* a stand: it has to be there */
        c->n--;
    }
}

#define ROUND_WORK 4000u /* one round_corner, 16 us: as much as so many looks at a link */

/* The best way round a corner with turns of that radius, a little wide before
 * it, a little wide after it. */
static dubins round_corner(double radius, xy turn, double h1, double h2, double room, double *after)
{
    dubins best, d;
    double cost = FAR;
    int i, j, k;
    xy before = xy_go(turn, h1, -1e4), beyond = xy_go(turn, h2, 1e4);
    memset(&best, 0, sizeof best);
    for (i = 0; i <= 6; i++)
        for (j = 0; j <= 6; j++) {
            pose from, to;
            double off = 0.0, q;
            from.p = xy_go(turn, h1, -room * i / 6.0);
            from.h = h1;
            to.p = xy_go(turn, h2, room * j / 6.0);
            to.h = h2;
            dubins_plan(from, to, radius, &d);
            q = (d.a1 + d.a2) * RAD * radius + 0.2 * room * (i + j) / 6.0;
            if (q >= cost)
                continue;
            for (k = 1; k < 8; k++) {
                xy p = dubins_at(&d, d.total * k / 8.0).p;
                off = fmax(off, fmin(seg_dist(p, before, turn, NULL), seg_dist(p, turn, beyond, NULL)));
            }
            q += 3.0 * off;
            if (q < cost) {
                cost = q;
                best = d;
                *after = room * j / 6.0;
            }
        }
    return best;
}

/* A corner too sharp for the usual arc. room: feet of both pieces it may use.
 * Leaves in *after how far beyond the corner it ends. */
static dubins sharp_corner(const manners *m, xy turn, double h1, double h2, double room, double *after, long *work)
{
    dubins d = round_corner(m->radius, turn, h1, h2, room, after), q;
    double r, there, least = fabs(sbx_angle(h1, h2)) + 60.0;
    /* No room but for turning the other way round or in a circle: tighter. */
    for (r = 0.9; r > 0.5 && d.a1 + d.a2 > least && !spent(work, ROUND_WORK); r -= 0.1) {
        q = round_corner(r * m->radius, turn, h1, h2, room, &there);
        if (q.a1 + q.a2 < d.a1 + d.a2 - 30.0) {
            d = q;
            *after = there;
        }
    }
    return d;
}

/* The driven line along corners. */
static void curve_corners(curve *c, const corners *k, const manners *m, long *work)
{
    size_t i;
    double *t;              /* how far before and after each corner its turn may reach */
    double *least;          /* ...and must, or it is tighter than the aircraft can turn */
    unsigned char *sharp;
    if (k->n < 2) {
        if (k->n == 1)
            curve_add(c, k->v[0].p, 0.0, m->most, k->v[0].surf);
        return;
    }
    t = calloc(k->n + 1, sizeof *t);
    least = calloc(k->n + 1, sizeof *least);
    sharp = calloc(k->n + 1, 1);
    if (t == NULL || least == NULL || sharp == NULL) {
        free(t);
        free(least);
        free(sharp);
        c->err = LIST_NO_MEMORY;
        return;
    }
    for (i = 1; i + 1 < k->n; i++) {
        double a = fabs(sbx_angle(xy_bearing(k->v[i - 1].p, k->v[i].p), xy_bearing(k->v[i].p, k->v[i + 1].p)));
        if (a <= 0.05)
            continue;
        least[i] = m->radius * tan(fmin(a, 100.0) * 0.5 * RAD);
        if (a > 150.0 || corner_radius(a, m->cut) < 0.9 * m->radius) {
            sharp[i] = 1;
            t[i] = m->radius * fmin(3.0, tan(fmin(a, 150.0) * 0.5 * RAD));
        } else
            t[i] = corner_radius(a, m->cut) * tan(a * 0.5 * RAD);
    }
    for (i = 0; i + 1 < k->n; i++) {
        double l = sbx_xy_dist(k->v[i].p, k->v[i + 1].p), sum = t[i] + t[i + 1];
        if (sum > l) {
            /* both turn on this piece: what each needs at least, then the rest as each would like */
            double n1 = fmin(t[i], least[i]), n2 = fmin(t[i + 1], least[i + 1]);
            if (n1 + n2 >= l) {
                t[i] = n1 * l / (n1 + n2);
                t[i + 1] = n2 * l / (n1 + n2);
            } else {
                double q = (l - n1 - n2) / (sum - n1 - n2);
                t[i] = n1 + (t[i] - n1) * q;
                t[i + 1] = n2 + (t[i + 1] - n2) * q;
            }
        }
    }
    curve_add(c, k->v[0].p, xy_bearing(k->v[0].p, k->v[1].p), m->most, k->v[0].surf);
    for (i = 1; i + 1 < k->n; i++) {
        double h1 = xy_bearing(k->v[i - 1].p, k->v[i].p), h2 = xy_bearing(k->v[i].p, k->v[i + 1].p);
        double a = sbx_angle(h1, h2);
        if (spent(work, sharp[i] ? ROUND_WORK : 40u))
            break;
        if (fabs(a) <= 0.05) {
            curve_add(c, k->v[i].p, h2, m->most, k->v[i].surf);
        } else if (sharp[i]) {
            double after = 0.0;
            dubins d = sharp_corner(m, k->v[i].p, h1, h2, t[i], &after, work);
            curve_dubins(c, &d, m->side, m->most, k->v[i].surf);
            curve_add(c, xy_go(k->v[i].p, h2, after), h2, m->most, k->v[i].surf);
        } else if (t[i] > 0.0) {
            double r = t[i] / tan(fabs(a) * 0.5 * RAD), v = turn_speed(r, m->side, m->most);
            pose q;
            q.p = xy_go(k->v[i].p, h1, -t[i]);
            q.h = h1;
            q = curve_arc(c, q, r, a > 0.0 ? 1 : -1, fabs(a) * 0.5, v, k->v[i - 1].surf);
            q = curve_arc(c, q, r, a > 0.0 ? 1 : -1, fabs(a) * 0.5, v, k->v[i].surf);
            curve_add(c, q.p, h2, m->most, k->v[i].surf);
        }
    }
    curve_add(c, k->v[k->n - 1].p, xy_bearing(k->v[k->n - 2].p, k->v[k->n - 1].p), m->most, k->v[k->n - 1].surf);
    free(t);
    free(least);
    free(sharp);
}

static void curve_measure(curve *c)
{
    size_t i;
    double s = 0.0;
    for (i = 0; i < c->n; i++) {
        if (i > 0)
            s += sbx_xy_dist(c->p[i - 1].p, c->p[i].p);
        c->p[i].s = s;
    }
}

static pose curve_at(const curve *c, double s, size_t *seg)
{
    size_t i = 0, hi = c->n > 2u ? c->n - 2u : 0;
    pose q;
    double l, k;
    while (i < hi) { /* the last piece that begins at or before s */
        size_t mid = (i + hi + 1u) / 2u;
        if (c->p[mid].s <= s)
            i = mid;
        else
            hi = mid - 1u;
    }
    if (seg != NULL)
        *seg = i;
    if (c->n == 1) {
        q.p = c->p[0].p;
        q.h = c->p[0].h;
        return q;
    }
    l = c->p[i + 1].s - c->p[i].s;
    k = l > 0.0 ? clampd((s - c->p[i].s) / l, 0.0, 1.0) : 0.0;
    q.p.x = c->p[i].p.x + k * (c->p[i + 1].p.x - c->p[i].p.x);
    q.p.y = c->p[i].p.y + k * (c->p[i + 1].p.y - c->p[i].p.y);
    q.h = sbx_norm360(c->p[i].h + k * sbx_angle(c->p[i].h, c->p[i + 1].h));
    return q;
}

/* Part of a curve, from s0 to s1. */
static void curve_part(curve *out, const curve *c, double s0, double s1)
{
    size_t i, seg;
    pose q = curve_at(c, s0, &seg);
    curve_add(out, q.p, q.h, c->p[seg].v, c->p[seg].surf);
    for (i = seg + 1; i < c->n && c->p[i].s < s1; i++)
        curve_add(out, c->p[i].p, c->p[i].h, c->p[i].v, c->p[i].surf);
    q = curve_at(c, s1, &seg);
    curve_add(out, q.p, q.h, c->p[seg].v, c->p[seg].surf);
}

#define PAVED_HALF 45.0     /* half a taxiway's width and its shoulder, when the airport's file does not say */
#define FAR_BESIDE 160.0    /* no pavement for so far: how far does not matter */
#define GRASS_FT_COST 8.0   /* a foot over the grass, for one on a taxiway: it goes a long way round */
#define GRASS_WIDE_COST 6.0 /* a foot further from the pavement at the worst place */
#define GRASS_WORK 60000L   /* all that looking for it may take. Then it takes what is shortest */

/* Where it can drive. */
typedef struct {
    const net *g;
    double turn;            /* so near to where it is, it may need the grass to turn round: that costs little */
    long work;              /* left */
    rwview shut[8];         /* runways that its route does not lead onto: no place to turn round */
    int nshut;
} ground;

static int on_strip(const rwview *v, xy p, double beside)
{
    double u = rw_u(v, p);
    return fabs(rw_w(v, p)) < v->half + beside && u > -beside && u < v->len + beside;
}

/* Which runways are none of its business: it is not on them, and d does not lead onto them soon. */
static void shut_runways(ground *g, xy from, const curve *d)
{
    size_t i;
    for (i = 0; i < g->g->nrw && (size_t)g->nshut < sizeof g->shut / sizeof g->shut[0]; i++) {
        rwview *v = &g->shut[g->nshut];
        double s = 0.0, end = fmin(2500.0, d->p[d->n - 1].s);
        if (rw_view(g->g, g->g->rw[i].surf, 0, v) != 0 || on_strip(v, from, 30.0))
            continue;
        while (s < end && !on_strip(v, curve_at(d, s, NULL).p, 0.0) && !spent(&g->work, 1u))
            s += 30.0;
        g->nshut += s >= end;
    }
}

/* Feet from the edge of the nearest taxiway or runway, 0 on it. At most `most`. */
static double beside_paved(const net *g, xy p, double most, long *work)
{
    double best = most;
    net_iter it;
    uint32_t k;
    net_look(&it, p, p, best + 100.0, NET_WAYS, work);
    while (best > 0.0 && net_next(g, &it, &k)) {
        const sbx_surface *s = &g->apt->s[g->surf[k]];
        double d;
        if (k + 1u >= g->first[g->surf[k] + 1])
            continue;
        d = seg_dist(p, g->p[k], g->p[k + 1u], NULL) - (s->width_ft > 0.0 ? s->width_ft / 2.0 + 7.5 : PAVED_HALF);
        if (d < best) {
            best = fmax(d, 0.0);
            net_closer(&it, p, best + 100.0);
        }
    }
    return best;
}

/* What it costs that b leads over the grass; `enough`, or more: not less than that. turn: it turns round, or turns off late, where b begins. */
static double over_grass(ground *g, const dubins *b, int turn, double enough)
{
    int i, n = (int)clampd(b->total / 45.0, 5.0, 24.0);
    double wide = 0.0, ft = 0.0, step = b->total / n, off = FAR_BESIDE;
    for (i = 1; i < n && GRASS_WIDE_COST * wide + GRASS_FT_COST * ft < enough && g->work >= 0; i++) {
        xy p = dubins_at(b, step * i).p;
        double k;
        int q;
        for (q = 0; q < g->nshut && !on_strip(&g->shut[q], p, 20.0); q++)
            ;
        if (q < g->nshut) { /* worse than any grass */
            wide = 2.0 * FAR_BESIDE;
            ft += 3.0 * step;
            off = FAR_BESIDE;
            continue;
        }
        off = beside_paved(g->g, p, fmin(FAR_BESIDE, off + step + 1.0), &g->work);
        k = turn && sbx_xy_dist(p, b->from.p) < g->turn ? 0.1 : 1.0;
        wide = fmax(wide, k * off);
        ft += k * fmin(off / 20.0, 1.0) * step;
    }
    return GRASS_WIDE_COST * wide + GRASS_FT_COST * ft;
}

/* The best way from a pose onto a curve: where it joins, how, and what that
 * costs in feet. Each foot beside the curve costs `beside` more than one on it. */
#define JOINS 153
static double join_curve(ground *g, pose from, const curve *c, double r, double beside, double least_s, double most_s, dubins *best,
                         double *feet)
{
    double s[JOINS], q[JOINS], at = least_s, cost = FAR, len = c->p[c->n - 1].s, every;
    dubins d;
    int i, n = 0;
    if (most_s > len)
        most_s = len;
    every = fmax(0.33 * r, (most_s - least_s) / 150.0);
    for (i = 0; i < JOINS && (i == 0 || s[i - 1] < most_s); i++) {
        s[i] = i == 0 ? least_s : fmin(least_s + every * i, most_s);
        dubins_plan(from, curve_at(c, s[i], NULL), r, &d);
        q[i] = (1.0 + beside) * d.total + 0.6 * (d.a1 + d.a2) * RAD * r - s[i];
        if (d.a1 + d.a2 > 330.0)
            q[i] += 12.0 * r; /* a circle */
    }
    for (n = i;;) { /* the cheapest one first: when it stays on the pavement, that is all */
        int k = 0;
        double grass;
        for (i = 1; i < n; i++)
            if (q[i] < q[k] - 0.01)
                k = i;
        if (q[k] >= cost - 0.01)
            break;
        dubins_plan(from, curve_at(c, s[k], NULL), r, &d);
        grass = over_grass(g, &d, 1, cost - q[k]);
        if (q[k] + grass < cost - 0.01) {
            cost = q[k] + grass;
            at = s[k];
            *best = d;
        }
        q[k] = FAR;
    }
    *feet = cost;
    return at;
}

/* The same with a way ahead: it joins the first taxiway it was told, unless
 * that takes a loop. It skips the first `past` feet, and joins before `most`.
 * The way may begin behind it: it looks 11 radii beyond where it is itself. */
static double join_way(ground *g, pose from, const curve *d, double radius, double beside, double past, double most, dubins *j, double *feet)
{
    double reach = fmin(most, past + sbx_xy_dist(from.p, d->p[0].p) + 11.0 * radius), end = reach, at, at2, feet2;
    dubins further;
    size_t i;
    for (i = 0; i < d->n && past <= 0.0 && d->p[i].s < reach; i++)
        if (d->p[i].surf != d->p[0].surf) {
            end = d->p[i].s;
            break;
        }
    at = join_curve(g, from, d, radius, beside, past, end, j, feet);
    if (end < reach && j->a1 + j->a2 > 200.0) {
        at2 = join_curve(g, from, d, radius, beside, past, reach, &further, &feet2);
        if (further.a1 + further.a2 < j->a1 + j->a2 - 60.0) {
            *j = further;
            *feet = feet2;
            return at2;
        }
    }
    return at;
}

/* ---- where to hold --------------------------------------------------------------- */

double hold_taxiway_ft(const sbx_type *t)
{
    return 45.0 + 0.45 * t->span_ft;
}

double turn_radius_ft(const sbx_type *t)
{
    return 10.0 + 0.38 * t->length_ft;
}

/* Feet to the nearest part of a runway or taxiway, FAR when that is more than reach. */
static double group_dist(const net *g, int head, xy p, double reach, long *work)
{
    double best = FAR;
    net_iter it;
    uint32_t k;
    net_look_at(g, &it, head, p, p, reach, work);
    while (net_next(g, &it, &k)) {
        int s = g->surf[k];
        double d;
        if (k + 1u >= g->first[s + 1])
            continue;
        d = seg_dist(p, g->p[k], g->p[k + 1u], NULL);
        if (d < best) {
            best = d;
            if (d < reach)
                net_closer(&it, p, d);
        }
    }
    return best;
}

/* Where the way first meets a runway or taxiway, looking from s0 on. */
static double contact(const net *g, way *w, int head, double s0)
{
    size_t i;
    for (i = 0; i + 1 < w->n; i++) {
        double best = FAR;
        net_iter it;
        uint32_t k;
        if (w->p[i + 1].s <= s0)
            continue;
        net_look_at(g, &it, head, w->p[i].p, w->p[i + 1].p, 6.0, w->work);
        while (net_next(g, &it, &k)) {
            int s = g->surf[k];
            double t;
            if (k + 1u >= g->first[s + 1])
                continue;
            if (seg_cross(w->p[i].p, w->p[i + 1].p, g->p[k], g->p[k + 1u], &t))
                best = fmin(best, w->p[i].s + t * (w->p[i + 1].s - w->p[i].s));
            if (seg_dist(w->p[i + 1].p, g->p[k], g->p[k + 1u], NULL) < 6.0)
                best = fmin(best, w->p[i + 1].s);
        }
        if (best < FAR && best >= s0)
            return best;
    }
    return -1.0;
}

/* A surface that ends just beside the way (within SBX_JOIN_FT) also meets it. */
static double contact_near(const net *g, way *w, int head)
{
    double best = SBX_JOIN_FT, at = -1.0;
    size_t i;
    for (i = 0; i + 1 < w->n; i++) {
        net_iter it;
        uint32_t k;
        net_look_at(g, &it, head, w->p[i].p, w->p[i + 1].p, best, w->work);
        while (net_next(g, &it, &k)) {
            int s = g->surf[k], j;
            for (j = 0; j < 2 && k + (uint32_t)j < g->first[s + 1]; j++) {
                double t, d = seg_dist(g->p[k + (uint32_t)j], w->p[i].p, w->p[i + 1].p, &t);
                if (d < best) {
                    best = d;
                    at = w->p[i].s + t * (w->p[i + 1].s - w->p[i].s);
                }
            }
        }
    }
    return at;
}

static xy nose_at(const way *w, double s, double half, size_t *i)
{
    waypt q;
    way_at(w, s, i, &q);
    return xy_go(q.p, q.h, half);
}

/* The hold line the airport's file has for this runway on the way before s. */
static double drawn_hold(const net *g, way *w, int rw, double s, double half)
{
#define LINES 32
    struct {
        xy p;
        double d, at;
        int kind;
    } line[LINES];
    size_t i, wi = 0, n = 0;
    double best = -1.0, q;
    int best_kind = 99;
    xy end = nose_at(w, s, half, &wi);
    if (g->nhold == 0 || spent(w->work, g->apt->ns))
        return -1.0;
    for (i = 0; i < g->apt->ns && n < LINES; i++) {
        if (g->hold_rw[i] != rw || sbx_xy_dist(g->p[g->first[i]], end) > 2500.0 + 60.0 + 2.0 * half)
            continue;
        line[n].p = g->p[g->first[i]];
        line[n].d = 62.0;
        line[n].at = -1.0;
        line[n++].kind = g->apt->s[i].hold == SBX_HOLD_ILS ? 2 : 1;
    }
    for (q = s; n > 0 && q > fmax(w->back, s - 2500.0) && !spent(w->work, 4u + n); q -= 16.0) {
        xy nose = nose_at(w, q, half, &wi);
        for (i = 0; i < n; i++) {
            double e = sbx_xy_dist(nose, line[i].p);
            if (e < line[i].d) {
                line[i].d = e;
                line[i].at = q;
            }
        }
    }
    for (i = 0; i < n; i++) { /* and exactly */
        double from = fmin(line[i].at + 14.0, s), to = fmax(line[i].at - 14.0, w->back);
        for (q = from; line[i].at >= 0.0 && q > to && !spent(w->work, 4u); q -= 2.0) {
            double e = sbx_xy_dist(nose_at(w, q, half, &wi), line[i].p);
            if (e < line[i].d) {
                line[i].d = e;
                line[i].at = q;
            }
        }
    }
    for (i = 0; i < n; i++)
        if (line[i].at >= 0.0 && (line[i].kind < best_kind || (line[i].kind == best_kind && line[i].at > best))) {
            best_kind = line[i].kind;
            best = line[i].at;
        }
    return best;
#undef LINES
}

static double hold_place(const net *g, way *w, int head, double s, const sbx_type *t)
{
    double half = t->length_ft / 2.0, q, clear, best = -1.0, at = s;
    int runway = g->apt->s[head].kind == SBX_RUNWAY;
    size_t wi = 0;
    if (runway) {
        q = drawn_hold(g, w, head, s, half);
        if (q >= 0.0)
            return q;
    }
    clear = runway ? HOLD_RUNWAY_FT : hold_taxiway_ft(t);
    if (!runway) /* its nose is there half its length earlier. Beyond that, it is clear of it on the other side */
        at = s = fmax(s - half, fmin(s, w->back));
    for (q = s; q >= w->back; q -= 3.0) {
        double d = group_dist(g, head, nose_at(w, q, half, &wi), clear, w->work);
        if (d >= clear || *w->work < 0)
            return q;
        if (d > best + 0.5) {
            best = d;
            at = q;
        } else if (at - q > 120.0 && best > 60.0)
            break; /* the taxiway runs along it: this is as far away as it gets */
        if (s - q > 3000.0)
            break;
    }
    return at;
}

static void add_hold(way *w, double s, double at, int surf, unsigned flags, const char *name)
{
    unsigned i;
    if (w->nhold > SBX_MAX_HOLDS)
        return;
    for (i = w->nhold; i > 0 && w->hold[i - 1].s > s; i--)
        w->hold[i] = w->hold[i - 1];
    w->hold[i].s = s;
    w->hold[i].at = at;
    w->hold[i].surf = surf;
    w->hold[i].flags = (unsigned char)flags;
    copy_str(w->hold[i].name, sizeof w->hold[i].name, name);
    w->nhold++;
}

/* One more in a list of names. */
static void add_name(char *list, size_t cap, const char *between, const char *name)
{
    size_t n = strlen(list);
    snprintf(list + n, cap - n, "%s%s", n > 0 ? between : "", name);
}

#define BESIDE_FT 40.0 /* so far from the middle of a taxiway nobody is on it */

/* From s0 on: where the way is off the runway or taxiway that it is on there. */
static double off_it(const net *g, way *w, int head, double s0, double clear)
{
    size_t wi = 0;
    waypt q;
    for (; s0 < w->len && !spent(w->work, 4u); s0 += 10.0) {
        way_at(w, s0, &wi, &q);
        if (group_dist(g, head, q.p, clear, w->work) >= clear)
            break;
    }
    return s0;
}

int way_on(const net *g, int head, xy p)
{
    return group_dist(g, head, p, BESIDE_FT, NULL) < BESIDE_FT;
}

/* It is beside that taxiway, and comes nearer. */
static int comes_to(const net *g, way *w, int head, double clear)
{
    double d = group_dist(g, head, w->p[0].p, clear, w->work);
    size_t wi = 0;
    return d > BESIDE_FT && group_dist(g, head, way_xy(w, fmin(w->back + 15.0, w->len), &wi), clear, w->work) < d - 5.0;
}

/* It holds at s before a runway, and near there before the one it departs from: the two meet.
 * When it would stand on the first to wait for the second, it waits for both at s. Then 1:
 * whoever may line up on the second may cross the first (own), unless somebody asked for that hold. */
static int both_runways(const net *g, way *w, int head, double s, const sbx_type *t, double clear, int own)
{
    const double SAME_LINE = 100.0;
    wayhold d;
    unsigned i;
    size_t wi = 0;
    int k;
    for (i = 0; i < w->nhold && !(w->hold[i].flags & H_DEPARTURE); i++)
        ;
    if (i == w->nhold)
        return 0;
    d = w->hold[i];
    if (d.s < s - SAME_LINE)
        return 0;
    if (d.s > s + 2.0 * HOLD_RUNWAY_FT + t->length_ft)
        return 0; /* also when it taxies along the first one up to there: then it waits on that */
    for (k = -1; k <= 1 && d.s > s + SAME_LINE; k++) /* its tail, its middle, its nose */
        if (group_dist(g, head, nose_at(w, d.s, k * t->length_ft / 2.0, &wi), clear, w->work) < clear)
            break;
    if (k == 2)
        return 0; /* there is room for it between them */
    if (d.s > s) {
        memmove(&w->hold[i], &w->hold[i + 1u], (w->nhold - i - 1u) * sizeof w->hold[0]);
        w->nhold--;
        add_hold(w, own ? s : fmin(d.s, s + 2.0), d.at, d.surf, d.flags, d.name);
    }
    return 1;
}

#define LATE_FT 7.0      /* ft/s2: so hard it brakes at the most for a turn or a line that it is told late */
#define LATE_SIDE_FT 6.5 /* and so firmly it turns */

/* ---- the runways on the way ---- */

/* So many feet that place is beside the runway, or beyond its end; 0: on it. */
static double from_runway(const rwview *v, xy p)
{
    double u = rw_u(v, p), du = u < 0.0 ? -u : fmax(u - v->len, 0.0), dw = fmax(fabs(rw_w(v, p)) - v->half, 0.0);
    return sqrt(du * du + dw * dw);
}

/* From s0 on: where its nose comes onto that runway, or -1. */
static double comes_onto(way *w, const rwview *v, double s0, double half)
{
    size_t wi = 0;
    double s = s0;
    while (!spent(w->work, 3u)) {
        waypt q;
        double gap;
        way_at(w, s, &wi, &q);
        if (from_runway(v, xy_go(q.p, q.h, half)) <= 0.0)
            return s;
        if (s >= w->len)
            break;
        gap = from_runway(v, q.p) - half; /* it cannot be there any sooner than after so many feet */
        s = fmin(w->len, s + fmax(gap, 4.0));
    }
    return -1.0;
}

/* From s0 on: where all of it is well clear of that runway. */
static double leaves_runway(way *w, const rwview *v, double s0, double half)
{
    double clear = fmax(20.0, 0.6 * HOLD_RUNWAY_FT - v->half);
    size_t wi = 0;
    for (; s0 < w->len && !spent(w->work, 3u); s0 += 8.0) {
        waypt q;
        way_at(w, s0, &wi, &q);
        if (from_runway(v, q.p) >= clear && from_runway(v, xy_go(q.p, q.h, half)) >= clear && from_runway(v, xy_go(q.p, q.h, -half)) >= clear)
            break;
    }
    return s0;
}

/* So far along the way it stops before a runway that it comes onto at `at`. Told too late to stop at the line, it
 * stops behind it, but still before the runway. */
static double runway_line(const net *g, way *w, int rw, double from, double at, const sbx_type *t)
{
    double s = fmax(hold_place(g, w, rw, at, t), fmin(from, at));
    if (w->req.rw_surf < 0)
        s = fmax(s, fmin(stop_ft(w->req.v, LATE_FT) + 2.0, at - 5.0));
    return s;
}

/* It holds short of every runway that it comes onto, each time it does, whatever it was told to taxi along: nobody has let it on yet.
 * Not of the one that it is on at the start, until it has left that, nor of those that cross the one it still rolls out on: that it
 * leaves at `off`. The last time onto its departure runway is H_DEPARTURE. -1: more often than it can hold. */
static int runway_holds(const net *g, way *w, const rwords *k, const sbx_type *t, double off)
{
    double half = t->length_ft / 2.0, upto = w->len + 1.0;
    size_t wi = 0;
    xy begin;
    int round;
    size_t r;
    unsigned i;
    for (round = 0; round < 2; round++) /* first the departure runway: what comes after that does not count */
        for (r = 0; r < g->nrw; r++) {
            int rw = g->rw[r].surf, dep = rw == w->dep_surf, asked = 0;
            double from = w->req.rw_surf >= 0 && rw != w->req.rw_surf ? off : 0.0, at;
            rwview v;
            if (dep != (round == 0) || (w->req.kind == W_EXIT && rw == w->req.rw_surf) || rw_view(g, rw, dep ? w->dep_end : 0, &v) != 0)
                continue;
            for (i = 0; i < k->nhs; i++)
                asked |= k->hs[i].surf == rw;
            begin = way_xy(w, from, &wi);
            if ((from <= 0.0 && w->req.surf == rw) || from_runway(&v, begin) <= 0.0)
                from = leaves_runway(w, &v, from, half);
            at = comes_onto(w, &v, from, half);
            while (at >= 0.0 && at < upto) {
                double left = leaves_runway(w, &v, at, half), again = left < w->len ? comes_onto(w, &v, left, half) : -1.0, s;
                const char *name = dep ? rw_name(g, rw, w->dep_end) : rw_name(g, rw, rw_used(g, w->req.ends, rw));
                if (w->nhold >= SBX_MAX_HOLDS)
                    return -1;
                s = runway_line(g, w, rw, from, at, t);
                if (dep && again < 0.0) {
                    add_hold(w, s, at, rw, H_DEPARTURE, name);
                    upto = at;
                } else if (dep || !both_runways(g, w, rw, s, t, 0.6 * HOLD_RUNWAY_FT, !asked) || asked)
                    add_hold(w, s, at, rw, H_ASKED, name);
                from = left;
                at = again;
            }
        }
    return 0;
}

/* Those that it was told to hold short of, besides the runways that it comes onto (runway_holds). */
static void place_holds(const net *g, way *w, const rwords *k, const sbx_type *t, text_lang lang)
{
    unsigned i, j;
    double half = t->length_ft / 2.0;
    char missed[SBX_MAX_HOLDS * (SBX_NAME_MAX + 2) + 1] = "";
    for (i = 0; i < k->nhs; i++) {
        const rstep *h = &k->hs[i];
        double at, s0 = 0.0;
        int found = 0;
        for (j = 0; h->kind == SBX_RUNWAY && j < w->nhold; j++)
            if (w->hold[j].surf == h->surf) {
                found = 1;
                w->hold[j].flags |= H_ASKED;
                if (w->dep_surf != h->surf) { /* "hs 34": not of 16 */
                    copy_str(w->hold[j].name, sizeof w->hold[j].name, h->name);
                    w->hold[j].flags |= H_NAMED;
                }
            }
        if (h->kind == SBX_HOLD) {
            double q, d = 150.0, dq = fmax(4.0, w->len / 20000.0);
            size_t wi = 0;
            xy p = g->p[g->first[h->surf]];
            at = -1.0;
            for (q = w->back; q <= w->len && !spent(w->work, 4u); q += dq) {
                double e = sbx_xy_dist(nose_at(w, q, half, &wi), p);
                if (e < d) {
                    d = e;
                    at = q;
                }
            }
            if (at >= 0.0) {
                add_hold(w, at, at + half, h->surf, H_ASKED, h->name);
                found = 1;
            }
        } else if (w->dep_surf == h->surf) {
            found = 1; /* it holds there anyway */
        } else if (!found) {
            double clear = h->kind == SBX_RUNWAY ? HOLD_RUNWAY_FT * 0.6 : hold_taxiway_ft(t) * 0.6;
            /* On it now: hold where the way comes back to it. Not when it only stands near a taxiway and goes there: it holds at once. */
            if (group_dist(g, h->surf, w->p[0].p, clear, w->work) < clear && (h->kind == SBX_RUNWAY || !comes_to(g, w, h->surf, clear)))
                s0 = off_it(g, w, h->surf, 0.0, clear);
            at = contact(g, w, h->surf, s0);
            if (at < 0.0)
                at = contact_near(g, w, h->surf);
            if (at >= 0.0 && w->nhold < SBX_MAX_HOLDS) {
                add_hold(w, fmax(hold_place(g, w, h->surf, at, t), fmin(s0, at)), at, h->surf, H_ASKED, h->name);
                found = 1;
            }
        }
        if (!found)
            add_name(missed, sizeof missed, ", ", h->name);
    }
    if (missed[0] != '\0') {
        text_snprintf(w->note, sizeof w->note, TL(lang, sweatbox_route_holds_not_crossed), missed);
        sbxt_mend(w->note, sizeof w->note);
    }
}

/* The runways that the instruction itself lets it cross ("taxi m f b, cross 16"): once for each time that is said, in the order of the way. */
static void let_cross(const net *g, way *w, const rwords *k, text_lang lang)
{
    unsigned i, h;
    char missed[SBX_MAX_HOLDS * (SBX_NAME_MAX + 2) + 1] = "";
    for (i = 0; i < k->ncross; i++) {
        for (h = 0; h < w->nhold && (w->hold[h].surf != k->cross[i] || (w->hold[h].flags & (H_DEPARTURE | H_LET))); h++)
            ;
        if (h < w->nhold)
            w->hold[h].flags |= H_LET;
        else
            add_name(missed, sizeof missed, ", ", rw_name(g, k->cross[i], rw_used(g, w->req.ends, k->cross[i])));
    }
    if (missed[0] != '\0' && w->note[0] == '\0') {
        text_snprintf(w->note, sizeof w->note, TL(lang, sweatbox_route_not_crossed), missed);
        sbxt_mend(w->note, sizeof w->note);
    }
}

#define WAY_MAX_FT (100.0 * NM_FT) /* further: a point of the airport's file is wrong */

/* ---- the whole --------------------------------------------------------------------- */

way *way_keep(way *w)
{
    if (w != NULL)
        w->by.refs++;
    return w;
}

void way_drop(way *w)
{
    if (w != NULL && --w->by.refs == 0) {
        free(w->p);
        free(w);
    }
}

size_t way_bytes(const way *w)
{
    return sizeof *w + w->n * sizeof *w->p;
}

/* Can it still slow down for every turn of that way? It has the speed it was planned for. */
static int turns_in_time(const way *w)
{
    double v2 = w->req.v * w->req.v;
    size_t i;
    for (i = 0; i + 1 < w->n && v2 > 2.0 * LATE_FT * w->p[i].s; i++) {
        double turn = fabs(sbx_angle(w->p[i].h, w->p[i + 1].h)) * RAD, ft = w->p[i + 1].s - w->p[i].s;
        if (turn > 0.5 * RAD && v2 - 2.0 * LATE_FT * w->p[i].s > fmax(1.1 * w->p[i].v * w->p[i].v, LATE_SIDE_FT * ft / turn))
            return 0;
    }
    return 1;
}

int way_in_time(const way *w)
{
    unsigned h;
    for (h = 0; h < w->nhold && (w->hold[h].flags & (H_CLEAR | H_LET)); h++) /* nor may it roll over the line of another runway */
        ;
    return turns_in_time(w) && (h == w->nhold || w->req.rw_surf < 0 || w->req.v * w->req.v <= 2.0 * LATE_FT * w->hold[h].s);
}

/* The piece s is on, from *i on, and how far along it (0..1): there are two points. */
static double piece_at(const way *w, double s, size_t *i)
{
    size_t k = *i;
    double l;
    if (k > w->n - 2)
        k = w->n - 2;
    while (k > 0 && w->p[k].s > s)
        k--;
    while (k + 2 < w->n && w->p[k + 1].s <= s)
        k++;
    *i = k;
    l = w->p[k + 1].s - w->p[k].s;
    return l > 0.0 ? clampd((s - w->p[k].s) / l, 0.0, 1.0) : 0.0;
}

xy way_xy(const way *w, double s, size_t *i)
{
    const waypt *a = w->p;
    double f;
    xy p;
    if (w->n < 2)
        return a->p;
    f = piece_at(w, s, i);
    a += *i;
    p.x = a->p.x + f * (a[1].p.x - a->p.x);
    p.y = a->p.y + f * (a[1].p.y - a->p.y);
    return p;
}

void way_at(const way *w, double s, size_t *i, waypt *out)
{
    const waypt *a, *b;
    double f;
    if (w->n < 2) {
        *out = w->p[0];
        out->v = 0.0;
        return;
    }
    f = piece_at(w, s, i);
    a = &w->p[*i];
    b = a + 1;
    *out = *a;
    out->p.x = a->p.x + f * (b->p.x - a->p.x);
    out->p.y = a->p.y + f * (b->p.y - a->p.y);
    out->h = sbx_norm360(a->h + f * sbx_angle(a->h, b->h));
    out->s = s;
}

/* How hard it slows down on that piece: more on the runway it has landed on. */
static double brake_of(const way *w, const waypt *p)
{
    return w->req.v > 40.0 && w->req.rw_surf >= 0 && p->surf == w->req.rw_surf ? 5.0 : TAXI_SLOW_FT;
}

static int finish(way *w, curve *c)
{
    size_t i;
    if (c->err || c->n == 0)
        return -1;
    if (c->n == 1) { /* already there */
        curve_add(c, xy_go(c->p[0].p, c->p[0].h, 0.1), c->p[0].h, c->p[0].v, c->p[0].surf);
        if (c->err)
            return -1;
    }
    w->p = c->p;
    w->n = c->n;
    w->room = c->cap;
    c->p = NULL;
    c->n = c->cap = 0;
    w->p[0].s = 0.0;
    for (i = 1; i < w->n; i++)
        w->p[i].s = w->p[i - 1].s + sbx_xy_dist(w->p[i - 1].p, w->p[i].p);
    w->len = w->p[w->n - 1].s;
    w->p[w->n - 1].e = 0.0;
    for (i = w->n - 1; i-- > 0;) {
        double e = sqrt(w->p[i + 1].e * w->p[i + 1].e + 2.0 * brake_of(w, &w->p[i]) * (w->p[i + 1].s - w->p[i].s));
        if (e > w->p[i].v)
            e = w->p[i].v;
        if (i > 0 && e > w->p[i - 1].v)
            e = w->p[i - 1].v;
        if (w->back > 0.0 && fabs(w->p[i].s - w->back) < 0.1)
            e = 0.0;
        w->p[i].e = e;
    }
    return 0;
}

#define FIRM 2.5 /* so much harder than usual it brakes and turns when it is told late */

/* It taxies onto d with speed v. Is there a turn that it cannot slow down for?
 * Returns the feet to the end of that turn, or -1. */
static double too_fast(const curve *d, double v)
{
    size_t i;
    double end = -1.0;
    for (i = 0; i < d->n; i++) {
        double left = v * v - 2.0 * FIRM * TAXI_SLOW_FT * d->p[i].s, most = d->p[i].v;
        if (left > FIRM * most * most * 1.1)
            end = d->p[i + 1u < d->n ? i + 1u : i].s;
        else if (left <= 0.0)
            break;
    }
    return end;
}

/* How far along the curve it comes closest to p, the first time. */
static double closest(const curve *d, xy p)
{
    size_t i;
    double best = FAR, at = 0.0;
    for (i = 0; i + 1 < d->n; i++) {
        double t, q = seg_dist(p, d->p[i].p, d->p[i + 1].p, &t);
        if (q < best - 1.0) {
            best = q;
            at = d->p[i].s + t * (d->p[i + 1].s - d->p[i].s);
        }
    }
    return at;
}

/* Tail first along b: the last thing in out. */
static int back_along(way *w, curve *out, const dubins *b, const manners *m, int surf)
{
    size_t i = out->n;
    curve_dubins(out, b, m->side, PUSH_FT, surf);
    if (out->err)
        return -1;
    curve_measure(out);
    w->back = out->p[out->n - 1].s;
    for (; i < out->n; i++) {
        out->p[i].h = sbx_norm360(out->p[i].h + 180.0);
        out->p[i].v = PUSH_FT;
    }
    return 0;
}

/* Does it lead over a runway? Nobody is pushed over one: it cannot hold short of it tail first. */
static int over_runway(const ground *g, const dubins *b)
{
    double q;
    size_t r;
    for (r = 0; r < g->g->nrw; r++) {
        rwview v;
        if (rw_view(g->g, g->g->rw[r].surf, 0, &v) != 0)
            continue;
        for (q = 0.0; q <= b->total; q += 30.0) {
            xy p = dubins_at(b, q).p;
            double u = rw_u(&v, p);
            if (fabs(rw_w(&v, p)) <= v.half && u >= 0.0 && u <= v.len)
                return 1;
        }
    }
    return 0;
}

/* Out of a parking space or from wherever it is onto the curve d; leaves in
 * *at how much of d it skips. through: a place it may not cut off, or NULL.
 * Returns -1 out of memory. */
static int drive_onto(ground *g, way *w, curve *out, const curve *d, const manners *m, const sbx_type *t, const xy *through, double *at)
{
    const wayreq *r = &w->req;
    pose first = curve_at(d, 0.0, NULL);
    double off = sbx_xy_dist(r->from.p, first.p), radius = m->radius, past = 0.0, feet;
    int fast = r->v > 40.0 && r->rw_surf >= 0; /* on the landing roll */
    double beside = r->surf < 0 ? 1.0 : r->v > 1.0 && !fast ? 0.3 : 0.0, len = d->p[d->n - 1].s, most = len;
    dubins j;
    *at = 0.0;
    if (through != NULL)
        most = closest(d, *through);
    if (r->any_heading) {
        if (off > 1.0) {
            curve_add(out, r->from.p, xy_bearing(r->from.p, first.p), m->most, -1);
            curve_add(out, first.p, first.h, m->most, d->p[0].surf);
        }
        return 0;
    }
    if (off < 3.0 && fabs(sbx_angle(r->from.h, first.h)) < 6.0) {
        past = fast ? -1.0 : too_fast(d, r->v); /* fast: the exits were chosen for that */
        if (past < 0.0)
            return 0; /* on it already */
        radius = clampd(r->v * r->v / (FIRM * m->side), radius, 600.0);
    } else if (r->v > 1.0)
        radius = clampd(r->v * r->v / m->side, radius, 600.0);
    past = fmin(past, most);
    *at = join_way(g, r->from, d, radius, beside, past, most, &j, &feet);
    if (radius > 1.05 * m->radius && !fast) {
        /* Rather slow down straight ahead and turn there than a wide curve over the grass? As usual, or firmly when that is no
         * place to go straight ahead. */
        double v = turn_speed(m->radius, m->side, m->most), rate;
        for (rate = 1.5; rate <= FIRM; rate += FIRM - 1.5) {
            double feet2, at2, grass;
            dubins on, tight;
            pose slow = r->from;
            slow.p = xy_go(slow.p, slow.h, fmax(0.0, r->v * r->v - v * v) / (2.0 * rate * TAXI_SLOW_FT));
            dubins_plan(r->from, slow, m->radius, &on);
            at2 = join_way(g, slow, d, m->radius, beside, past, most, &tight, &feet2);
            grass = over_grass(g, &on, 0, FAR);
            feet2 += on.total + grass;
            if (feet2 < 0.8 * feet - 40.0) {
                curve_add(out, r->from.p, r->from.h, m->most, r->surf);
                *at = at2;
                j = tight;
                feet = feet2 / 0.8;
            }
            if (grass <= 0.0)
                break;
        }
    }
    if (r->parked && j.a1 + j.a2 > 135.0 && (t->engine == 'J' || t->engine == 'T') && t->weight != 'S') {
        /* It stands nose in: pushed back onto the taxiway, tail away from where it will go. */
        pose tail = r->from, to;
        dubins b, best;
        double k, cost = FAR, kbest = 0.0, rb = 1.3 * m->radius;
        tail.h = sbx_norm360(tail.h + 180.0);
        if (through != NULL && most > 8.0 * rb) { /* a point far behind it: out tail first and to one side, and there nose first */
            const dubins ahead = j;
            const double skip = *at;
            int side;
            for (side = -1; side <= 1; side += 2)
                for (k = 2.0; k <= 4.0; k += 0.5) { /* no further than it has to be */
                    double s, cost2;
                    dubins on;
                    to.h = sbx_norm360(tail.h + 90.0 * side);
                    to.p = xy_go(xy_go(tail.p, tail.h, k * rb), to.h, rb);
                    dubins_plan(tail, to, rb, &b);
                    to.h = sbx_norm360(to.h + 180.0);
                    s = join_way(g, to, d, m->radius, 1.0, 0.0, most, &on, &feet);
                    cost2 = 3.0 * b.total + feet + (b.a1 + b.a2 + on.a1 + on.a2) * RAD * rb;
                    if (cost2 < cost) {
                        cost = cost2;
                        best = b;
                        j = on;
                        *at = s;
                    }
                }
            if (over_runway(g, &best)) {
                *at = skip;
                curve_dubins(out, &ahead, m->side, fmin(m->most, 17.0), r->surf);
                return out->err ? -1 : 0;
            }
            if (back_along(w, out, &best, m, -1) != 0)
                return -1;
            out->p[out->n - 1].v = m->most;
            curve_dubins(out, &j, m->side, fmin(m->most, 17.0), -1);
            return out->err ? -1 : 0;
        }
        if (through != NULL) { /* a point behind it: back to there, and on from there if there is more */
            first = curve_at(d, fmin(most + m->radius, len), NULL);
            if (len - most < m->radius) {
                first.p = d->p[d->n - 1].p;
                dubins_plan(tail, first, rb, &b);
                if (over_runway(g, &b)) {
                    curve_dubins(out, &j, m->side, fmin(m->most, 17.0), r->surf);
                    return out->err ? -1 : 0;
                }
                *at = len;
                return back_along(w, out, &b, m, -1);
            }
        }
        for (k = 1.0; k <= 5.0; k += 0.5) {
            to.p = xy_go(first.p, first.h, -k * rb);
            to.h = sbx_norm360(first.h + 180.0);
            dubins_plan(tail, to, rb, &b);
            feet = b.total + 0.5 * (b.a1 + b.a2) * RAD * rb;
            if (feet < cost)
                feet += over_grass(g, &b, 0, cost - feet);
            if (feet < cost) {
                cost = feet;
                best = b;
                kbest = k;
            }
        }
        if ((best.a1 + best.a2 < j.a1 + j.a2 - 45.0 || through != NULL) && !over_runway(g, &best)) {
            if (back_along(w, out, &best, m, r->surf) != 0)
                return -1;
            /* and forward again: the same place, but the other way */
            to.p = xy_go(first.p, first.h, -kbest * rb);
            out->p[out->n - 1].v = m->most;
            out->p[out->n - 1].surf = d->p[0].surf;
            *at = through != NULL ? fmin(most + m->radius, len) : 0.0;
            return 0;
        }
    }
    curve_dubins(out, &j, m->side, fmin(m->most, r->v > 20.0 ? m->most : 17.0), r->surf);
    return out->err ? -1 : 0;
}

static int drive_on(const net *g, way *w, curve *out, const curve *d, const manners *m, const sbx_type *t, const xy *through, double *at)
{
    ground on;
    long most = *w->work < 2 * GRASS_WORK ? *w->work / 2 : GRASS_WORK;
    int rc;
    on.g = g;
    on.turn = 2.3 * m->radius;
    on.work = most;
    on.nshut = 0;
    if (!w->req.any_heading)
        shut_runways(&on, w->req.from.p, d);
    rc = drive_onto(&on, w, out, d, m, t, through, at);
    *w->work -= most - (on.work > 0 ? on.work : 0);
    return rc;
}

/* The usual way into a stand: straight along the taxiways to where the line begins that leads into it, one turn, and along
 * that line. 0 when there is no room for that turn. */
static int lead_in(corners *c, xy lead, pose stand, const manners *m)
{
    size_t n = c->n;
    double turn, before = 180.0, need, room;
    xy from, was;
    int beyond = sbx_xy_dist(c->v[n - 1u].p, lead) > 3.0; /* straight on from the end of a taxiway */
    if (n < (beyond ? 1u : 2u))
        return 0;
    from = beyond ? c->v[n - 1u].p : c->v[n - 2u].p;
    turn = fabs(sbx_angle(xy_bearing(from, lead), stand.h));
    need = 1.02 * m->radius * tan(fmin(turn, 150.0) * 0.5 * RAD);
    if (turn > 150.0 || sbx_xy_dist(lead, stand.p) < need)
        return 0;
    if (n >= (beyond ? 2u : 3u)) { /* the turn before that one takes some of the room */
        was = beyond ? c->v[n - 2u].p : c->v[n - 3u].p;
        before = fabs(sbx_angle(xy_bearing(was, from), xy_bearing(from, lead)));
        room = sbx_xy_dist(from, lead) - (before <= 1.0 ? 0.0 : (turn > 100.0 ? fmax(corner_radius(before, m->cut), m->radius) : m->radius) *
                                                                    tan(fmin(before, 100.0) * 0.5 * RAD));
        if (before <= 1.0)
            room += sbx_xy_dist(was, from);
        if (room < need)
            return 0;
    }
    if (beyond && before > 1.0)
        corner_add(c, lead, -1);
    else
        c->v[n - 1u].p = lead; /* one piece with the last one */
    corner_add(c, stand.p, -1);
    return 1;
}

/* Everything else: where there is no room for the usual turn, or no such line. The turns that stay closest to the taxiway
 * and to that line, and off other stands. Leaves in tail what comes after the place on d that it returns. */
#define NEIGHBOURS 32u
static double into_stand(const net *g, curve *tail, const curve *d, double s0, pose stand, const manners *m, const sbx_type *t, long *work)
{
    double len = d->p[d->n - 1].s, cost = FAR, at = len, r = m->radius, best_lead = 0.0;
    xy other[NEIGHBOURS], behind = xy_go(stand.p, stand.h, -3000.0);
    unsigned nother = 0;
    size_t first;
    net_iter it;
    uint32_t p;
    dubins best;
    int i, k, tight;
    memset(&best, 0, sizeof best);
    net_look(&it, stand.p, d->p[d->n - 1].p, 4.0 * r, 1u << SBX_PARKING, work);
    while (nother < NEIGHBOURS && net_next(g, &it, &p))
        if (sbx_xy_dist(g->p[p], stand.p) > SAME_STAND_FT)
            other[nother++] = g->p[p];
    (void)curve_at(d, fmax(len - 12.0 * r, 0.0), &first);
    /* No room but for a circle: tighter. */
    for (tight = 0; tight < 3 && (tight == 0 || best.a1 + best.a2 > 230.0); tight++, r *= 0.8)
        for (i = 0; i <= 24; i++) {
            double s = len - 0.33 * m->radius * i;
            if (s < s0 && i > 0)
                break;
            for (k = 0; k <= 4 && !spent(work, 60u); k++) {
                double lead = 0.25 * k * t->length_ft, q, off = 0.0, over = 0.0;
                pose to;
                dubins b;
                int j;
                to.p = xy_go(stand.p, stand.h, -lead);
                to.h = stand.h;
                dubins_plan(curve_at(d, fmax(s, 0.0), NULL), to, r, &b);
                q = b.total + 0.5 * (b.a1 + b.a2) * RAD * m->radius + s + lead * 0.8 + 100.0 * tight;
                for (j = 1; j < 12 && q + 6.0 * off + over < cost && !spent(work, 4u + (unsigned)(d->n - first) + nother); j++) {
                    xy x = dubins_at(&b, b.total * j / 12.0).p;
                    double one = seg_dist(x, stand.p, behind, NULL);
                    size_t f;
                    unsigned o;
                    for (f = first; f + 1u < d->n; f++)
                        one = fmin(one, seg_dist(x, d->p[f].p, d->p[f + 1u].p, NULL));
                    off = fmax(off, one);
                    for (o = 0; o < nother; o++)
                        if (sbx_xy_dist(x, other[o]) < OVER_STAND_FT)
                            over += 200.0;
                }
                q += 6.0 * off + over;
                if (q < cost) {
                    cost = q;
                    at = fmax(s, 0.0);
                    best = b;
                    best_lead = lead;
                }
            }
        }
    if (cost >= FAR) /* there was no time for any */
        dubins_plan(curve_at(d, at, NULL), stand, m->radius, &best);
    curve_dubins(tail, &best, m->side, LEAD_IN_FT, -1);
    if (best_lead > 0.0)
        curve_add(tail, stand.p, stand.h, LEAD_IN_FT, -1);
    return at;
}

/* What it was told, for people, with those of its holds that still stop it: a bit each. A way that is too long loses names at its
 * end: where it goes to and what it holds short of are what counts. */
/* The names along the way, with each runway called after its end in use. */
static void use_along(const net *g, uint64_t ends, const char *names, char *out, size_t cap)
{
    size_t n = 0;
    while (*names != '\0' && n + 1u < cap) {
        char one[SBX_NAME_MAX + 1];
        size_t k = 0;
        int rw;
        if (*names != VIA_RUNWAY) {
            out[n++] = *names++;
            continue;
        }
        for (names++; *names != '\0' && *names != ' ' && k < SBX_NAME_MAX; names++)
            one[k++] = *names;
        one[k] = '\0';
        rw = sbx_apt_find(g->apt, SBX_RUNWAY, one, NULL);
        copy_str(out + n, cap - n, rw >= 0 ? rw_name(g, rw, rw_used(g, ends, rw)) : one);
        n += strlen(out + n);
    }
    out[n] = '\0';
}

void way_todo(const net *g, uint64_t ends, const way *w, unsigned held, text_lang l, char *out, size_t cap)
{
    char via[sizeof w->via + sizeof SBXT_MORE + 1], holds[SBX_MAX_HOLDS * (SBX_NAME_MAX + 1) + 1] = "";
    unsigned i;
    int n;
    if (w->req.kind != W_TAXI) {
        copy_str(out, cap, w->todo);
        return;
    }
    for (i = 0; i < w->nhold; i++) {
        const wayhold *h = &w->hold[i];
        if (!(held & (1u << i)) || !(h->flags & H_ASKED) || (i > 0 && (held & (1u << (i - 1u))) && w->hold[i - 1u].surf == h->surf))
            continue;
        add_name(holds, sizeof holds, " ", use_hold(g, ends, h));
    }
    use_along(g, ends, w->via, via, sizeof w->via);
    for (;;) {
        char *cut;
        if (w->place[0] == '\0' && holds[0] == '\0')
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_via), via);
        else if (w->place[0] == '\0')
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_via_hold), via, holds);
        else if (via[0] == '\0' && holds[0] == '\0')
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to), w->place);
        else if (via[0] == '\0')
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_hold), w->place, holds);
        else if (holds[0] == '\0')
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_via), w->place, via);
        else
            n = text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_via_hold), w->place, via, holds);
        if (n >= 0 && (size_t)n < cap)
            break;
        cut = strrchr(via, ' ');
        if (cut != NULL && strcmp(cut + 1, SBXT_MORE) == 0) {
            *cut = '\0';
            cut = strrchr(via, ' ');
        }
        if (cut == NULL)
            break;
        snprintf(cut, sizeof via - (size_t)(cut - via), " %s", SBXT_MORE);
    }
    sbxt_mend(out, cap);
}

static void say_todo(const net *g, way *w, const rwords *k, const taxiroute *o, text_lang l)
{
    const rstep *last = &k->st[k->n - 1];
    unsigned i, held = 0;
    if (last->kind == SBX_PARKING || last->kind == SBX_RUNWAY)
        snprintf(w->place, sizeof w->place, "%s%s", last->kind == SBX_PARKING ? "@" : "", last->name);
    for (i = 0; i < o->nvia; i++)
        add_name(w->via, sizeof w->via, " ", o->via[i][0] != '\0' ? o->via[i] : TL(l, sweatbox_todo_points));
    for (i = 0; i < w->nhold; i++)
        held |= w->hold[i].flags & H_LET ? 0 : 1u << i;
    way_todo(g, w->req.ends, w, held, l, w->todo, sizeof w->todo);
}

/* Feet of the way until the tail is clear of the runway it has landed on. */
static double clear_of(const net *g, way *w, const rwview *rv, const sbx_type *t, double s0, double upto)
{
    double half = t->length_ft / 2.0, s, line = HOLD_RUNWAY_FT;
    size_t i, wi = 0;
    waypt q;
    way_at(w, s0, &wi, &q);
    for (i = 0; g->nhold > 0 && i < g->apt->ns && !spent(w->work, 1); i++) {
        xy p, from = q.p;
        double dw;
        if (g->hold_rw[i] != rv->surf)
            continue;
        p = g->p[g->first[i]];
        dw = fabs(rw_w(rv, p));
        if (dw <= rv->half || dw >= 600.0 || sbx_xy_dist(p, from) > 2030.0)
            continue;
        for (s = s0; s < fmin(w->len, s0 + 2000.0) && !spent(w->work, 4u); s += 20.0) {
            waypt o;
            way_at(w, s, &wi, &o);
            if (sbx_xy_dist(o.p, p) < 30.0) {
                line = dw;
                break;
            }
        }
    }
    for (s = s0; s < upto && !spent(w->work, 4u); s += 3.0) {
        xy tail;
        double u;
        way_at(w, s, &wi, &q);
        tail = xy_go(q.p, q.h, -half);
        u = rw_u(rv, tail);
        if (fabs(rw_w(rv, tail)) >= line || u > rv->len + line || u < -line)
            return s;
    }
    return upto;
}

/* The way off a runway ends at `stop`, where it is clear of that one. Not on another one: then it goes on until it is over that, once
 * it may cross it. off: where it leaves the first one. */
static double off_others(const net *g, way *w, const sbx_type *t, double off, double stop)
{
    double half = t->length_ft / 2.0;
    int round, more = 1;
    size_t r;
    for (round = 0; more && round < 4; round++) /* a third one can be behind the second */
        for (more = 0, r = 0; r < g->nrw; r++) {
            double from = off, at;
            size_t wi = 0;
            rwview v;
            if (g->rw[r].surf == w->req.rw_surf || rw_view(g, g->rw[r].surf, 0, &v) != 0)
                continue;
            if (from_runway(&v, way_xy(w, from, &wi)) <= 0.0)
                from = leaves_runway(w, &v, from, half);
            at = comes_onto(w, &v, from, half);
            if (at >= 0.0 && at < stop && (at = leaves_runway(w, &v, at, half)) > stop) {
                stop = at;
                more = 1;
            }
        }
    return stop;
}

static int plan_exit(const net *g, way *w, const manners *m, const sbx_type *t, text_lang lang, char *err, size_t cap)
{
    const wayreq *r = &w->req;
    rwview rv;
    corners k;
    curve d, out;
    size_t q = r->point;
    int s, dir = r->step, hops = 0, first = 1, rc = -1;
    double end_w = 0.0, at, walked = 0.0, turned = 0.0; /* turned: where it leaves the runway */
    rwords none;
    xy on, dirpt;
    memset(&k, 0, sizeof k);
    memset(&d, 0, sizeof d);
    memset(&out, 0, sizeof out);
    memset(&none, 0, sizeof none);
    if (q >= g->np || (dir != 1 && dir != -1) || rw_view(g, r->rw_surf, r->rw_end, &rv) != 0) {
        copy_str(err, cap, TL(lang, sweatbox_route_invalid));
        return -1;
    }
    s = g->surf[q];
    if (g->apt->s[s].kind != SBX_TAXIWAY || (dir < 0 ? q == g->first[s] : q + 1 >= g->first[s + 1])) {
        copy_str(err, cap, TL(lang, sweatbox_route_invalid));
        return -1;
    }
    corner_add(&k, r->from.p, r->rw_surf);
    dirpt = g->p[dir < 0 ? q - 1 : q + 1];
    on = rw_at(&rv, rw_u(&rv, g->p[q]), 0.0);
    {
        xy back = xy_go(on, rv.course, -500.0);
        corner_add(&k, surfaces_meet(&back, on, g->p[q], &dirpt), s);
    }
    /* along the taxiway, and on where it ends on another before there is room */
    while (!k.err && hops < 60 && walked < 4000.0) {
        double wn;
        hops++;
        if (dir < 0 ? q == g->first[s] : q + 1 >= g->first[s + 1]) {
            size_t e;
            double best = -1.0;
            size_t bq = q;
            int bd = 0;
            if (spent(w->work, 40u * (g->lat[q + 1] - g->lat[q])))
                goto much;
            for (e = g->lat[q]; e < g->lat[q + 1]; e++) {
                uint32_t j = g->link[e].to;
                int js = g->surf[j], b;
                if (g->apt->s[js].kind != SBX_TAXIWAY)
                    continue;
                for (b = -1; b <= 1; b += 2) {
                    double turn, score;
                    if (b < 0 ? j == g->first[js] : j + 1 >= g->first[js + 1])
                        continue;
                    turn = fabs(sbx_angle(xy_bearing(k.v[k.n - 2].p, k.v[k.n - 1].p),
                                        xy_bearing(g->p[j], g->p[b < 0 ? j - 1 : j + 1])));
                    score = 200.0 - turn + (fabs(rw_w(&rv, g->p[b < 0 ? j - 1 : j + 1])) >= fabs(rw_w(&rv, g->p[j])) - 20.0 ? 100.0 : 0.0);
                    if (turn < 150.0 && score > best) {
                        best = score;
                        bq = j;
                        bd = b;
                    }
                }
            }
            if (bd == 0)
                break;
            if (first) {
                first = 0;
                end_w = fabs(rw_w(&rv, g->p[q]));
            }
            q = bq;
            dir = bd;
            s = g->surf[q];
            k.v[k.n - 1].surf = s;
            continue;
        }
        q = dir < 0 ? q - 1 : q + 1;
        walked += sbx_xy_dist(k.v[k.n - 1].p, g->p[q]);
        corner_add(&k, g->p[q], s);
        wn = fabs(rw_w(&rv, g->p[q]));
        if (wn > HOLD_RUNWAY_FT + 400.0 + t->length_ft)
            break;
    }
    if (k.err)
        goto nomem;
    tidy(&k, 0.7 * m->radius + 8.0, w->work);
    curve_corners(&d, &k, m, w->work);
    if (*w->work < 0)
        goto much;
    if (d.err || d.n < 2)
        goto nomem;
    curve_measure(&d);
    if (drive_on(g, w, &out, &d, m, t, NULL, &at) != 0)
        goto nomem;
    curve_part(&out, &d, at, d.p[d.n - 1].s);
    if (finish(w, &out) != 0)
        goto nomem;
    {
        double stop, sw, turn;
        size_t i, wi = 0;
        waypt p;
        for (i = 0; i < w->n && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0; i++)
            ;
        w->s_off = turn = i < w->n ? w->p[i].s : w->len;
        if (i == 0) { /* it turns round first, and leaves the runway where it turns the next time */
            double off = fabs(rw_w(&rv, w->p[0].p));
            while (i + 1u < w->n && off < rv.half + 2.5 * m->radius && (off > rv.half || fabs(sbx_angle(w->p[i].h, rv.course)) >= 3.0))
                off = fabs(rw_w(&rv, w->p[++i].p));
            if (off < rv.half && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0) {
                while (i + 1u < w->n && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0)
                    i++;
                turn = w->p[i].s;
            }
        }
        stop = clear_of(g, w, &rv, t, turn, w->len);
        if (end_w > 0.0 && end_w - 45.0 - t->length_ft >= rv.half + 10.0) {
            /* room for it between the runway and the next taxiway */
            for (sw = turn; sw < stop; sw += 3.0) {
                way_at(w, sw, &wi, &p);
                if (fabs(rw_w(&rv, xy_go(p.p, p.h, t->length_ft / 2.0))) >= end_w - 45.0)
                    stop = sw;
            }
        }
        stop = off_others(g, w, t, turn, stop);
        turned = turn;
        if (stop < w->len - 1.0) {
            curve cut;
            memset(&cut, 0, sizeof cut);
            d.n = 0;
            free(d.p);
            d.p = w->p;
            d.n = w->n;
            d.cap = w->n;
            w->p = NULL;
            curve_part(&cut, &d, 0.0, stop);
            if (finish(w, &cut) != 0) {
                free(cut.p);
                goto nomem;
            }
        }
    }
    if (runway_holds(g, w, &none, t, turned) != 0) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        goto out;
    }
    if (w->nhold > 0) {
        wayhold *h = &w->hold[w->nhold - 1u];
        rwview v;
        if (rw_view(g, h->surf, 0, &v) == 0 && leaves_runway(w, &v, h->at, t->length_ft / 2.0) >= w->len)
            h->flags |= H_ENDS;
    }
    if (*w->work < 0)
        goto much;
    text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_exiting), g->apt->s[g->surf[r->point]].name);
    sbxt_mend(w->todo, sizeof w->todo);
    rc = 0;
    goto out;
much:
    copy_str(err, cap, TL(lang, sweatbox_route_work));
    goto out;
nomem:
    say_why(lang, err, cap, k.err == LIST_TOO_LONG || d.err == LIST_TOO_LONG || out.err == LIST_TOO_LONG ? LIST_TOO_LONG : LIST_NO_MEMORY);
out:
    free(k.v);
    free(d.p);
    free(out.p);
    return rc;
}

/* The first corner is where the aircraft can first be, not where it is: too
 * near to the first turn, that turn is made from further back. */
static void room_to_turn(corners *c, const wayreq *r, const manners *m)
{
    double l, a, need, h;
    if (r->any_heading || c->n < 3)
        return;
    l = sbx_xy_dist(c->v[0].p, c->v[1].p);
    h = xy_bearing(c->v[0].p, c->v[1].p);
    a = fabs(sbx_angle(h, xy_bearing(c->v[1].p, c->v[2].p)));
    if (a < 25.0)
        return;
    if (l < 0.5 * m->radius + 8.0) { /* it turns onto the next one straight away */
        memmove(&c->v[0], &c->v[1], (c->n - 1) * sizeof c->v[0]);
        c->n--;
        return;
    }
    if (sbx_xy_dist(c->v[0].p, r->from.p) < 3.0 && fabs(sbx_angle(h, r->from.h)) < 6.0)
        return; /* that is where it is */
    need = fmax(corner_radius(a, m->cut), m->radius) * fmin(3.0, tan(fmin(a, 150.0) * 0.5 * RAD));
    if (l < need)
        c->v[0].p = xy_go(c->v[0].p, h, l - need);
}

static int plan_taxi(const net *g, way *w, const manners *m, const sbx_type *t, text_lang lang, char *err, size_t cap)
{
    const wayreq *r = &w->req;
    rwords k;
    taxiroute o;
    curve d, out, tail;
    const rstep *last;
    pose at_stand;
    double at = 0.0, end;
    size_t i;
    rwview rv;
    int rc = -1, landed, stand = -1; /* one that it still has to be turned into */
    memset(&o, 0, sizeof o);
    memset(&d, 0, sizeof d);
    memset(&out, 0, sizeof out);
    memset(&tail, 0, sizeof tail);
    if (route_words(g, r->path, &k, lang, err, cap) != 0)
        return -1;
    last = &k.st[k.n - 1];
    if (route_find(g, r, &k, &o, w->work, lang, err, cap) != 0)
        goto out;
    if (*w->work < 0)
        goto much;
    if (o.c.err)
        goto nomem;
    if (last->kind == SBX_RUNWAY) {
        w->dep_surf = last->surf;
        w->dep_end = last->end;
    } else if (last->kind == SBX_PARKING) {
        w->park = last->surf;
        stand = last->surf;
    }
    w->loose = o.loose;
    tidy(&o.c, 0.7 * m->radius + 8.0, w->work);
    if (stand >= 0 && (!g->apt->s[stand].have_heading || o.straight))
        stand = -1; /* it ends at its middle, and that is all */
    if (stand >= 0) {
        at_stand.p = g->p[g->first[stand]];
        at_stand.h = sbx_norm360(g->apt->s[stand].heading);
        if (o.led && lead_in(&o.c, o.lead, at_stand, m))
            stand = -1;
    }
    room_to_turn(&o.c, r, m);
    curve_corners(&d, &o.c, m, w->work);
    if (*w->work < 0)
        goto much;
    if (d.err || d.n == 0)
        goto nomem;
    if (w->park >= 0)
        for (i = d.n; i-- > 0 && d.p[i].surf < 0;) /* off the taxiways, slower */
            d.p[i].v = fmin(d.p[i].v, LEAD_IN_FT);
    curve_measure(&d);
    if (d.p[d.n - 1].s < 1.0 && sbx_xy_dist(d.p[0].p, r->from.p) < 5.0) {
        copy_str(err, cap, TL(lang, sweatbox_route_already_there));
        goto out;
    }
    if (d.n == 1) {
        curve_add(&d, xy_go(d.p[0].p, r->from.h, 0.5), r->from.h, m->most, d.p[0].surf);
        curve_measure(&d);
    }
    end = d.p[d.n - 1].s;
    if (drive_on(g, w, &out, &d, m, t, o.by_points ? &o.first : NULL, &at) != 0)
        goto nomem;
    if (stand >= 0) {
        end = into_stand(g, &tail, &d, at, at_stand, m, t, w->work);
        if (tail.err)
            goto nomem;
    }
    if (end > at + 0.1)
        curve_part(&out, &d, at, end);
    for (i = 0; i < tail.n; i++)
        curve_add(&out, tail.p[i].p, tail.p[i].h, tail.p[i].v, tail.p[i].surf);
    if (finish(w, &out) != 0)
        goto nomem;
    landed = r->rw_surf >= 0 && w->dep_surf != r->rw_surf && rw_view(g, r->rw_surf, r->rw_end, &rv) == 0;
    if (landed) {
        for (i = 0; r->surf == r->rw_surf && i < w->n && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0; i++)
            ;
        w->s_off = i < w->n ? w->p[i].s : w->len; /* 0: on its way off already */
    }
    if (runway_holds(g, w, &k, t, w->s_off) != 0) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        goto out;
    }
    place_holds(g, w, &k, t, lang);
    if (landed) /* clear of the runway it stops, unless it was told where to taxi */
        add_hold(w, clear_of(g, w, &rv, t, w->s_off, fmin(w->len, w->s_off + 1200.0)), w->s_off, -1, H_CLEAR, "");
    let_cross(g, w, &k, lang);
    if (*w->work < 0)
        goto much;
    say_todo(g, w, &k, &o, lang);
    if (o.gap[0][0] != '\0' && w->note[0] == '\0') {
        text_snprintf(w->note, sizeof w->note, TL(lang, sweatbox_route_gap), o.gap[0], o.gap[1], w->todo);
        sbxt_mend(w->note, sizeof w->note);
    }
    rc = 0;
    goto out;
much:
    copy_str(err, cap, TL(lang, sweatbox_route_work));
    goto out;
nomem:
    say_why(lang, err, cap, o.c.err == LIST_TOO_LONG || d.err == LIST_TOO_LONG || out.err == LIST_TOO_LONG ? LIST_TOO_LONG : LIST_NO_MEMORY);
out:
    route_free(&o);
    free(d.p);
    free(out.p);
    free(tail.p);
    return rc;
}

/* ---- pushback --------------------------------------------------------------------------- */

#define PUSH_REACH_FT 1500.0
#define PUSH_BESIDE_FT 60.0  /* further from the middle of the taxiways, it is not where a tug goes */

typedef struct {
    dubins b;
    double cost;
    double nose;
    int surf;
} pushing;

/* Every place where it could stand on the taxiways around it, facing one way or the other: the shortest
 * push. head: only onto this one, or -1. hdg: facing about this way, or < 0. 1 when there is one. */
static int best_push(const net *g, const way *w, const manners *m, int head, double hdg, pushing *best)
{
    const wayreq *r = &w->req;
    double rb = PUSH_TURN * m->radius, reach = PUSH_REACH_FT;
    int round, near_runway = 0;
    pose tail = r->from;
    net_iter it;
    uint32_t k;
    size_t i;
    tail.h = sbx_norm360(tail.h + 180.0);
    best->cost = FAR;
    for (i = 0; i < g->nrw; i++)
        near_runway |= seg_dist(r->from.p, g->rw[i].a, g->rw[i].b, NULL) < HOLD_RUNWAY_FT;
    for (round = 0; round < 2; round++) { /* how far the nearest one is, then those that are not much further */
        double near = reach;
        if (head >= 0)
            net_look_at(g, &it, head, r->from.p, r->from.p, reach, w->work);
        else
            net_look(&it, r->from.p, r->from.p, reach, 1u << SBX_TAXIWAY, w->work);
        while (net_next(g, &it, &k)) {
            int s = g->surf[k], dir;
            double off, at, len, x;
            if (k + 1u >= g->first[s + 1])
                continue;
            off = seg_dist(r->from.p, g->p[k], g->p[k + 1u], &at);
            if (round == 0) {
                near = fmin(near, off);
                continue;
            }
            if (off > reach || (len = sbx_xy_dist(g->p[k], g->p[k + 1u])) < 1.0)
                continue;
            for (x = fmax(0.0, at * len - 8.0 * rb); x <= fmin(len, at * len + 8.0 * rb); x += 0.5 * rb)
                for (dir = 0; dir < 2; dir++) {
                    double h = xy_bearing(g->p[k + (uint32_t)dir], g->p[k + 1u - (uint32_t)dir]), cost;
                    pose to;
                    dubins b;
                    if (hdg >= 0.0 && fabs(sbx_angle(h, hdg)) > 90.0)
                        continue;
                    if (spent(w->work, 20u))
                        return best->cost < FAR;
                    to.p = xy_go(g->p[k], xy_bearing(g->p[k], g->p[k + 1u]), x);
                    to.h = sbx_norm360(h + 180.0);
                    dubins_plan(tail, to, rb, &b);
                    cost = b.total + 0.5 * (b.a1 + b.a2) * RAD * rb + (b.a1 + b.a2 > 200.0 ? 5000.0 : 0.0) + off;
                    if (cost >= best->cost)
                        continue;
                    for (i = 0; i < g->nrw && !near_runway; i++)
                        if (seg_dist(to.p, g->rw[i].a, g->rw[i].b, NULL) < HOLD_RUNWAY_FT)
                            break;
                    if (i < g->nrw && !near_runway)
                        continue; /* not onto a runway */
                    best->cost = cost;
                    best->b = b;
                    best->nose = h;
                    best->surf = s;
                }
        }
        if (round == 0 && near >= reach)
            return 0;
        reach = head >= 0 ? near + 8.0 * rb : near + 150.0;
    }
    return best->cost < FAR;
}

/* Straight back along the taxiway or runway it is on, or the way it stands. */
static void straight_back(const net *g, const way *w, const manners *m, const sbx_type *t, corners *c)
{
    const wayreq *r = &w->req;
    double left = 1.5 * t->length_ft + 100.0, tail = sbx_norm360(r->from.h + 180.0), best = 60.0;
    uint32_t k, at = 0;
    int dir = 0;
    xy p = r->from.p;
    if (r->surf >= 0)
        for (k = (uint32_t)g->first[r->surf]; k + 1u < g->first[r->surf + 1] && !spent(w->work, 1u); k++) {
            double q, d = seg_dist(r->from.p, g->p[k], g->p[k + 1u], &q), h = xy_bearing(g->p[k], g->p[k + 1u]);
            int turn = fabs(sbx_angle(h, tail)) < 25.0 ? 1 : fabs(sbx_angle(h, tail)) > 155.0 ? -1 : 0;
            if (d < best && turn != 0) {
                best = d;
                dir = turn;
                at = dir > 0 ? k + 1u : k;
                p.x = g->p[k].x + q * (g->p[k + 1u].x - g->p[k].x);
                p.y = g->p[k].y + q * (g->p[k + 1u].y - g->p[k].y);
            }
        }
    corner_add(c, p, r->surf);
    while (dir != 0 && left > 0.0) {
        double d = sbx_xy_dist(p, g->p[at]), h = xy_bearing(p, g->p[at]);
        if (d > 0.5) {
            p = xy_go(p, h, fmin(d, left));
            corner_add(c, p, r->surf);
            left -= d;
            tail = h;
        }
        if (dir > 0 ? at + 1u >= g->first[r->surf + 1] : at <= g->first[r->surf])
            break;
        at = dir > 0 ? at + 1u : at - 1u;
    }
    if (c->n < 2 || left > 0.5 * t->length_ft) { /* the taxiway ends there */
        p = xy_go(p, tail, c->n < 2 ? fmax(left, 50.0) : left);
        corner_add(c, p, -1);
    }
    tidy(c, 0.7 * m->radius + 8.0, w->work);
}

/* ---- a pushback along taxiways ---- */

#define PULL_FT 8.0          /* a tug pulls forward at that speed */
#define PUSH_MOST_FT 5000.0  /* that takes a quarter of an hour. Further, it had better taxi */

/* No corner twice: which way it goes at the end is asked of the last two. */
static void no_doubles(corners *c)
{
    size_t i, n = c->n > 0 ? 1u : 0;
    for (i = 1; i < c->n; i++)
        if (sbx_xy_dist(c->v[n - 1u].p, c->v[i].p) > 1.0)
            c->v[n++] = c->v[i];
        else if (c->v[n - 1u].surf < 0)
            c->v[n - 1u].surf = c->v[i].surf;
    c->n = n;
}

static double last_leg(const corners *c)
{
    return xy_bearing(c->v[c->n - 2u].p, c->v[c->n - 1u].p);
}

/* Which way the nearest piece of that taxiway goes. */
static double line_at(const net *g, int head, xy p, long *work)
{
    double best = FAR, h = 0.0;
    net_iter it;
    uint32_t k;
    net_look_at(g, &it, head, p, p, 200.0, work);
    while (net_next(g, &it, &k)) {
        double d;
        if (k + 1u >= g->first[g->surf[k] + 1] || sbx_xy_dist(g->p[k], g->p[k + 1u]) < 1.0)
            continue;
        d = seg_dist(p, g->p[k], g->p[k + 1u], NULL);
        if (d < best) {
            best = d;
            h = xy_bearing(g->p[k], g->p[k + 1u]);
        }
    }
    return h;
}

/* How far it goes straight on at the end, and how it turned before that. */
static double last_straight(const corners *c, double *turn)
{
    double ft = 0.0, h = last_leg(c);
    size_t i;
    *turn = 0.0;
    for (i = c->n - 1u; i > 0; i--) {
        double before = xy_bearing(c->v[i - 1u].p, c->v[i].p);
        *turn = fabs(sbx_angle(before, h));
        if (*turn > 20.0)
            return ft;
        ft += sbx_xy_dist(c->v[i - 1u].p, c->v[i].p);
    }
    return FAR;
}

/* Does the way on from the end of these corners lead back to where it came from? No tug does that. */
static int folds_back(const corners *c, size_t last, const corners *on)
{
    size_t i;
    for (i = 0; i < on->n && sbx_xy_dist(on->v[i].p, c->v[last].p) < 1.0; i++)
        ;
    return i < on->n && last > 0 && fabs(sbx_angle(xy_bearing(c->v[last - 1u].p, c->v[last].p), xy_bearing(c->v[last].p, on->v[i].p))) > 135.0;
}

/* The corner where these turn round to go back the way they came, or 0. Two corners close to each other are one. */
static size_t turns_round(const corners *c)
{
    size_t i, k;
    for (i = 1; i + 1u < c->n; i++) {
        double in = xy_bearing(c->v[i - 1u].p, c->v[i].p);
        for (k = i; k + 1u < c->n && sbx_xy_dist(c->v[i].p, c->v[k].p) < 30.0; k++)
            if (fabs(sbx_angle(in, xy_bearing(c->v[k].p, c->v[k + 1u].p))) > 135.0)
                return k;
    }
    return 0;
}

/* It ends where it comes onto the taxiway, or too soon after its last turn to stand straight: past that place, and then forward
 * to it. on: from there on. nose: which way it faces then, or -1. 1: there is room; 0: there is none; -1: nothing of that. */
static int past_the_end(const net *g, const way *w, const sbx_type *t, const corners *c, double nose, corners *on)
{
    xy p = c->v[c->n - 1u].p;
    int head = g->head[c->v[c->n - 1u].surf], k;
    double line = line_at(g, head, p, w->work), in = last_leg(c), skew = fabs(sbx_angle(line, in)), turn = 0.0, left = 0.0;
    skew = fmin(skew, 180.0 - skew);
    if (skew < 35.0) {
        left = last_straight(c, &turn);
        if (left >= push_past(t, turn) - 0.4 * t->length_ft || (nose >= 0.0 && fabs(sbx_angle(in + 180.0, nose)) > 90.0))
            return -1;
        line = in;
    } else if (nose >= 0.0 ? fabs(sbx_angle(line + 180.0, nose)) > 90.0 : fabs(sbx_angle(line, in)) > 90.0)
        line += 180.0; /* line: where the tail goes */
    for (k = 0; k < (nose >= 0.0 || skew < 35.0 ? 1 : 2); k++, line += 180.0) {
        double past = skew < 35.0 ? push_past(t, turn) - left : push_past(t, sbx_angle(line, in));
        on->n = 0;
        if (route_on(g, head, p, sbx_norm360(line), past, on, w->work) >= past - 0.25 * t->length_ft && on->n > 0 && !folds_back(c, c->n - 1u, on))
            return 1;
    }
    return 0;
}

/* Degrees that it turns along these corners, and along that curve: more than there are corners for is a circle. */
static double corners_turn(const corners *c)
{
    double sum = 0.0;
    size_t i;
    for (i = 1; i + 1u < c->n; i++)
        sum += fabs(sbx_angle(xy_bearing(c->v[i - 1u].p, c->v[i].p), xy_bearing(c->v[i].p, c->v[i + 1u].p)));
    return sum;
}

static double curve_turns(const curve *c)
{
    double sum = 0.0;
    size_t i;
    for (i = 0; i + 1u < c->n; i++)
        sum += fabs(sbx_angle(c->p[i].h, c->p[i + 1u].h));
    return sum;
}

/* Two corners close together are one, in the middle between them: no tug drives round both. Leaves the first and the last corner
 * alone. 0: none are so close. */
static int one_corner(corners *c)
{
    double least = 130.0;
    size_t i, at = 0;
    for (i = 1; i + 2u < c->n; i++) {
        double d = sbx_xy_dist(c->v[i].p, c->v[i + 1u].p);
        if (d < least) {
            least = d;
            at = i;
        }
    }
    if (at == 0)
        return 0;
    c->v[at + 1u].p.x = 0.5 * (c->v[at].p.x + c->v[at + 1u].p.x);
    c->v[at + 1u].p.y = 0.5 * (c->v[at].p.y + c->v[at + 1u].p.y);
    memmove(&c->v[at], &c->v[at + 1u], (c->n - at - 1u) * sizeof c->v[0]);
    c->n--;
    return 1;
}

/* How far the curve comes from the lines between the corners at the worst place. */
static double curve_aside(const curve *d, const corners *c, long *work)
{
    double worst = 0.0;
    size_t i, k;
    for (i = 0; i < d->n && !spent(work, c->n / 4u + 1u); i++) {
        double best = FAR;
        for (k = 0; k + 1u < c->n && best > worst; k++)
            best = fmin(best, seg_dist(d->p[i].p, c->v[k].p, c->v[k + 1u].p, NULL));
        worst = fmax(worst, c->n > 1u ? best : 0.0);
    }
    return worst;
}

/* The curve of a tug along these corners, in wide turns, and in tighter ones where those lead too far off the taxiways:
 * 0, -1 with d->err or no work left, or 1: it would have to drive in a circle. */
static int tug_curve(curve *d, corners *c, const manners *m, long *work)
{
    static const double TURN[] = {PUSH_TURN, 1.0, 0.8, 0.65};
    corners all = *c;
    double least = FAR;
    curve best;
    int rc = 1;
    size_t i, k;
    memset(&best, 0, sizeof best);
    memset(c, 0, sizeof *c);
    for (k = 0; k < sizeof TURN / sizeof TURN[0] && least > 0.75 * PUSH_BESIDE_FT; k++) {
        manners t = *m;
        double aside;
        int circle;
        t.radius *= TURN[k];
        c->n = 0;
        for (i = 0; i < all.n; i++)
            corner_add(c, all.v[i].p, all.v[i].surf);
        tidy(c, 0.7 * t.radius + 8.0, work);
        do {
            d->n = 0;
            curve_corners(d, c, &t, work);
            if (*work < 0 || d->err || d->n == 0 || c->err) {
                rc = -1;
                goto out;
            }
            circle = curve_turns(d) > corners_turn(c) + 90.0;
        } while (circle && one_corner(c));
        aside = circle ? FAR : curve_aside(d, &all, work);
        if (aside < least - 5.0) {
            curve was = best;
            least = aside;
            best = *d;
            *d = was;
            rc = 0;
        }
    }
out:
    free(all.v);
    if (rc == 0) {
        curve was = *d;
        *d = best;
        best = was;
    }
    free(best.p);
    return rc;
}

/* The last corner where it can be pushed the other way instead and pulled forward from there, and the way for that: the
 * corners behind it are for the pull. head: at the first corner of that taxiway, or -1: the last one that has room. 0: none. */
static size_t turn_back_at(const net *g, const way *w, const sbx_type *t, const corners *c, int head, corners *on)
{
    size_t i, last = 0;
    for (i = c->n; i-- > 1u && !spent(w->work, 4u);) {
        double in, out, a, past;
        if (i + 1u >= c->n || c->v[i].surf < 0 || sbx_xy_dist(c->v[i].p, c->v[i + 1u].p) < 0.5)
            continue;
        if (head >= 0 && (g->head[c->v[i].surf] != head || (i > 1u && c->v[i - 1u].surf >= 0 && g->head[c->v[i - 1u].surf] == head)))
            continue;
        in = xy_bearing(c->v[i - 1u].p, c->v[i].p);
        out = xy_bearing(c->v[i].p, c->v[i + 1u].p);
        a = fabs(sbx_angle(in, out + 180.0));
        if (a > 130.0) /* straight on: there is no other way to push it */
            continue;
        past = push_past(t, a);
        on->n = 0;
        if (route_on(g, g->head[c->v[i].surf], c->v[i].p, sbx_norm360(out + 180.0), past, on, w->work) >= past - 0.25 * t->length_ft && on->n > 0 && !folds_back(c, i, on)) {
            last = i;
            break;
        }
    }
    return last;
}

/* Does it come onto or over a runway that it is not on or beside now? */
static int over_a_runway(const net *g, const way *w, xy from, const corners *c, size_t *rw)
{
    double at;
    size_t i, k;
    for (k = 0; k < g->nrw; k++) {
        const net_rwy *v = &g->rw[k];
        if (seg_dist(from, v->a, v->b, NULL) < v->half + 60.0)
            continue;
        for (i = 0; i + 1u < c->n && !spent(w->work, 1u); i++)
            if (seg_cross(c->v[i].p, c->v[i + 1u].p, v->a, v->b, &at) || seg_dist(c->v[i + 1u].p, v->a, v->b, NULL) < v->half + 20.0) {
                *rw = k;
                return 1;
            }
    }
    return 0;
}

/* The names it takes, as "A B", without the last one. */
static void names_before(const taxiroute *o, char *out, size_t cap)
{
    unsigned i;
    out[0] = '\0';
    for (i = 0; i + 1u < o->nvia; i++)
        if (o->via[i][0] != '\0')
            add_name(out, cap, " ", o->via[i]);
}

/* Over taxiways and junctions: what taxi would do if the tail were the nose, and at the end forward where that is needed. */
static int push_along(const net *g, way *w, const manners *m, const sbx_type *t, const pushwords *p, text_lang lang, char *err, size_t cap)
{
    const wayreq keep = w->req;
    wayreq *r = &w->req;
    manners tug = *m;
    pushwords k = *p;
    taxiroute o, f;
    corners pull, on;
    curve d, out;
    double nose = p->back.nose, before = -1.0, end = 0.0, at = 0.0;
    size_t i, rw = 0, turn = 0;
    int rc = -1, must = 0, head = -1;
    memset(&o, 0, sizeof o);
    memset(&f, 0, sizeof f);
    memset(&pull, 0, sizeof pull);
    memset(&on, 0, sizeof on);
    memset(&d, 0, sizeof d);
    memset(&out, 0, sizeof out);
    tug.radius = PUSH_TURN * m->radius;
    r->from.h = sbx_norm360(r->from.h + 180.0);
    r->parked = r->any_heading = 0;
    r->v = 0.0;
    if (k.back.n == 0 && k.fwd.n > 0) { /* the taxiway behind it */
        int s = r->surf >= 0 ? g->head[r->surf] : route_out_of(g, r->from.p, keep.from.h, w->work);
        if (s < 0) {
            copy_str(err, cap, TL(lang, sweatbox_route_push_nowhere));
            goto out;
        }
        k.back.st[0].kind = (int)g->apt->s[s].kind;
        k.back.st[0].surf = s;
        copy_str(k.back.st[0].name, sizeof k.back.st[0].name, g->apt->s[s].name);
        k.back.n = 1;
    }
    if (k.fwd.n > 0 && k.back.st[k.back.n - 1u].kind == SBX_TAXIWAY) { /* it is not said how far back: as far as it takes */
        head = k.back.st[k.back.n - 1u].surf;
        if (k.fwd.st[k.fwd.n - 1u].kind == SBX_TAXIWAY) { /* push m facing west, pull forward onto f: so it stands on M */
            before = nose;
            nose = -1.0;
        }
        must = nose < 0.0 || k.fwd.n > 1u;
        for (i = 0; i < k.fwd.n; i++) {
            if (k.back.n == SBX_TAXI_MAX_STEPS) {
                text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_steps), SBX_TAXI_MAX_STEPS);
                goto out;
            }
            if (k.fwd.st[i].surf < 0 || k.fwd.st[i].surf != k.back.st[k.back.n - 1u].surf)
                k.back.st[k.back.n++] = k.fwd.st[i];
        }
        k.fwd.n = 0;
    }
    k.back.nose = must ? -1.0 : nose;
    if (route_find(g, r, &k.back, &o, w->work, lang, err, cap) != 0)
        goto out;
    if (*w->work < 0)
        goto much;
    if (o.c.err || o.c.n == 0)
        goto nomem;
    no_doubles(&o.c);
    if (o.c.n < 2u) { /* it stands there */
        copy_str(err, cap, TL(lang, sweatbox_route_already_there));
        goto out;
    }
    turn = turns_round(&o.c); /* onto a taxiway and off it again to where it came from */
    if (turn > 0) {
        int s = o.c.v[turn].surf >= 0 ? o.c.v[turn].surf : o.c.v[turn - 1u].surf;
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), s >= 0 ? g->apt->s[s].name : "");
        goto out;
    }
    if (k.fwd.n > 0) { /* back to a place that was said, and forward from there */
        wayreq all = *r;
        r->kind = W_TAXI;
        r->from.p = o.c.v[o.c.n - 1u].p;
        r->from.h = sbx_norm360(last_leg(&o.c) + 180.0);
        r->surf = o.c.v[o.c.n - 1u].surf;
        rc = route_find(g, r, &k.fwd, &f, w->work, lang, err, cap);
        if (rc == 0 && *w->work >= 0 && f.c.err == 0) {
            corner_add(&pull, r->from.p, r->surf);
            for (i = 0; i < f.c.n; i++)
                corner_add(&pull, f.c.v[i].p, f.c.v[i].surf);
        }
        *r = all;
        if (rc != 0)
            goto out;
        rc = -1;
        if (*w->work < 0)
            goto much;
        if (f.c.err || pull.err)
            goto nomem;
    } else {
        int stop = 0, on_line = k.back.n > 0 && k.back.st[k.back.n - 1u].kind != SBX_TAXIWAY && o.c.v[o.c.n - 1u].surf >= 0;
        int past = on_line && !must ? past_the_end(g, w, t, &o.c, nose, &on) : -1;
        if (past >= 0) {
            turn = past ? o.c.n - 1u : 0;
            stop = 1;
        } else if (must || (nose >= 0.0 && fabs(sbx_angle(last_leg(&o.c) + 180.0, nose)) > 90.0)) {
            /* Tail first it would come there facing the wrong way: past the junction, and then forward to there. */
            turn = turn_back_at(g, w, t, &o.c, must ? head : -1, &on);
            stop = 1;
        }
        if (*w->work < 0)
            goto much;
        if (on.err)
            goto nomem;
        if (stop && turn == 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), o.nvia > 0 ? o.via[o.nvia - 1u] : "");
            goto out;
        }
        if (stop) {
            for (i = on.n; i-- > 0;)
                corner_add(&pull, on.v[i].p, on.v[i].surf);
            for (i = turn; i < o.c.n; i++)
                corner_add(&pull, o.c.v[i].p, o.c.v[i].surf);
            o.c.n = turn + 1u;
            for (i = 0; i < on.n; i++)
                corner_add(&o.c, on.v[i].p, on.v[i].surf);
        }
        if (pull.err || o.c.err)
            goto nomem;
    }
    no_doubles(&pull);
    if (before >= 0.0 && fabs(sbx_angle(last_leg(&o.c) + 180.0, before)) > 90.0) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), head >= 0 ? g->apt->s[head].name : "");
        goto out;
    }
    if (pull.n > 1u && nose >= 0.0 && fabs(sbx_angle(last_leg(&pull), nose)) > 90.0) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), o.nvia > 0 ? o.via[o.nvia - 1u] : "");
        goto out;
    }
    if (over_a_runway(g, w, r->from.p, &o.c, &rw) || over_a_runway(g, w, r->from.p, &pull, &rw)) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_runway), g->apt->s[g->rw[rw].surf].name);
        goto out;
    }
    /* tail first */
    room_to_turn(&o.c, r, &tug);
    rc = tug_curve(&d, &o.c, m, w->work);
    if (*w->work < 0)
        goto much;
    if (rc < 0)
        goto nomem;
    if (rc > 0) {
        rc = -1;
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), o.nvia > 0 ? o.via[o.nvia - 1u] : "");
        goto out;
    }
    rc = -1;
    curve_measure(&d);
    end = d.p[d.n - 1u].s;
    if (drive_on(g, w, &out, &d, &tug, t, NULL, &at) != 0)
        goto nomem;
    if (end > at + 0.1)
        curve_part(&out, &d, at, end);
    if (out.err || out.n == 0)
        goto nomem;
    for (i = 0; i < out.n; i++) {
        out.p[i].h = sbx_norm360(out.p[i].h + 180.0);
        out.p[i].v = PUSH_FT;
    }
    curve_measure(&out);
    w->back = out.p[out.n - 1u].s;
    /* and forward: from where it stands, straight ahead first */
    if (pull.n > 1u) {
        int bad;
        const waypt *e = &out.p[out.n - 1u];
        pull.v[0].p = e->p;
        while (pull.n > 2u && (sbx_xy_dist(e->p, pull.v[1].p) < 0.7 * m->radius + 8.0 || fabs(sbx_angle(xy_bearing(e->p, pull.v[1].p), e->h)) > 60.0)) {
            memmove(&pull.v[1], &pull.v[2], (pull.n - 2u) * sizeof pull.v[0]);
            pull.n--;
        }
        bad = tug_curve(&d, &pull, m, w->work);
        if (*w->work < 0)
            goto much;
        if (bad < 0)
            goto nomem;
        if (bad > 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_push_room), o.nvia > 0 ? o.via[o.nvia - 1u] : "");
            goto out;
        }
        for (i = 0; i < d.n; i++)
            curve_add(&out, d.p[i].p, d.p[i].h, fmin(d.p[i].v, PULL_FT), d.p[i].surf);
    }
    *r = keep;
    if (finish(w, &out) != 0)
        goto nomem;
    if (w->len < 1.0) {
        copy_str(err, cap, TL(lang, sweatbox_route_already_there));
        goto out;
    }
    if (w->len > PUSH_MOST_FT) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_push_long), w->len, PUSH_MOST_FT);
        goto out;
    }
    {
        char via[96];
        const char *onto = "";
        const taxiroute *last = f.nvia > 0 ? &f : &o;
        int mag = (int)floor(sbx_norm360(w->p[w->n - 1u].h + g->apt->magvar) + 0.5);
        mag = mag <= 0 ? 360 : mag;
        names_before(&o, via, sizeof via);
        for (i = 0; i < last->nvia; i++)
            onto = last->via[i][0] != '\0' ? last->via[i] : onto;
        if (onto[0] == '\0' && w->p[w->n - 1u].surf >= 0)
            onto = g->apt->s[w->p[w->n - 1u].surf].name;
        if (pull.n > 1u && via[0] != '\0')
            text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push_via_pull), via, onto, mag);
        else if (pull.n > 1u)
            text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push_onto_pull), onto, mag);
        else if (via[0] != '\0')
            text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push_via), via, onto, mag);
        else
            text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push_onto), onto, mag);
        sbxt_mend(w->todo, sizeof w->todo);
    }
    if (o.gap[0][0] != '\0') {
        text_snprintf(w->note, sizeof w->note, TL(lang, sweatbox_route_gap), o.gap[0], o.gap[1], w->todo);
        sbxt_mend(w->note, sizeof w->note);
    }
    rc = 0;
    goto out;
much:
    copy_str(err, cap, TL(lang, sweatbox_route_work));
    goto out;
nomem:
    say_why(lang, err, cap, o.c.err == LIST_TOO_LONG || d.err == LIST_TOO_LONG || out.err == LIST_TOO_LONG ? LIST_TOO_LONG : LIST_NO_MEMORY);
out:
    w->req = keep;
    route_free(&o);
    route_free(&f);
    free(pull.v);
    free(on.v);
    free(d.p);
    free(out.p);
    return rc;
}

/* Where a push goes: feet from the taxiways and from the line behind the aircraft at the worst place, and over how many other
 * stands. */
static double push_looks(const net *g, const way *w, const way *p, unsigned *stands)
{
    pose tail = w->req.from;
    double worst = 0.0, s;
    xy back = xy_go(tail.p, tail.h, -PUSH_REACH_FT), other[32];
    unsigned char over[32];
    unsigned nother = 0, i;
    size_t wi = 0;
    net_iter it;
    uint32_t q;
    *stands = 0;
    net_look(&it, tail.p, p->p[p->n - 1u].p, 200.0, 1u << SBX_PARKING, w->work);
    while (nother < 32u && net_next(g, &it, &q))
        if (sbx_xy_dist(g->p[q], tail.p) > SAME_STAND_FT && seg_dist(g->p[q], tail.p, back, NULL) > 25.0) {
            over[nother] = 0;
            other[nother++] = g->p[q];
        }
    for (s = 0.0; s <= p->len && s < 2000.0 && !spent(w->work, 2u + nother / 4u); s += 10.0) {
        xy at = way_xy(p, s, &wi);
        double line = seg_dist(at, tail.p, back, NULL);
        if (line > worst)
            worst = fmax(worst, fmin(line, beside_paved(g, at, 3.0 * FAR_BESIDE, w->work) + PAVED_HALF));
        for (i = 0; i < nother; i++)
            if (!over[i] && sbx_xy_dist(at, other[i]) < OVER_STAND_FT) {
                over[i] = 1;
                ++*stands;
            }
    }
    return worst;
}

/* What a push is worth: its length, more for what it goes beside the taxiways, and for every other stand that it goes over. */
static double push_worth(const net *g, const way *w, const way *p)
{
    const double OFF_COST = 2500.0, BESIDE_COST = 5.0, STAND_COST = 1500.0;
    unsigned n;
    double worst = push_looks(g, w, p, &n);
    return p->len + (worst > PUSH_BESIDE_FT ? OFF_COST + BESIDE_COST * (worst - PUSH_BESIDE_FT) : 0.0) + STAND_COST * n;
}

/* Is a push that goes across the apron one that nobody would do: over another stand, or farther from the taxiways than it takes? A
 * stand far from all of them has to be left somehow. */
static int push_wild(const net *g, const way *w, const way *p, const manners *m)
{
    unsigned n;
    double worst = push_looks(g, w, p, &n), most = PUSH_BESIDE_FT;
    if (route_out_of(g, w->req.from.p, w->req.from.h, w->work) < 0)
        most += beside_paved(g, w->req.from.p, 3.0 * FAR_BESIDE, w->work) + PAVED_HALF + 2.0 * m->radius;
    return n > 0 || worst > most;
}

/* push [TAXIWAYS and points] [facing DIRECTION] [pull forward to PLACE] */
static int plan_push(const net *g, way *w, const manners *m, const sbx_type *t, text_lang lang, char *err, size_t cap)
{
    const wayreq *r = &w->req;
    double nose = r->from.h;
    int head = -1, mag, onto = -1, rc;
    curve out;
    pushing best;
    pushwords p;
    memset(&out, 0, sizeof out);
    if (push_words(g, r->path, &p, lang, err, cap) != 0)
        return -1;
    if (p.fwd.n > 0 || p.back.n > 1u || (p.back.n == 1u && p.back.st[0].kind != SBX_TAXIWAY))
        return push_along(g, w, m, t, &p, lang, err, cap);
    if (p.back.n == 0 && p.back.nose < 0.0 && r->surf >= 0) {
        corners c;
        size_t k;
        memset(&c, 0, sizeof c);
        straight_back(g, w, m, t, &c);
        curve_corners(&out, &c, m, w->work);
        if (c.err)
            out.err = c.err;
        free(c.v);
        curve_measure(&out);
        for (k = 0; k < out.n; k++) {
            out.p[k].h = sbx_norm360(out.p[k].h + 180.0);
            out.p[k].v = PUSH_FT;
        }
        if (out.n > 0) {
            nose = out.p[out.n - 1].h;
            onto = out.p[out.n - 1].surf;
        }
    } else {
        /* Straight there; or out along the line that leads into the stand, and along the taxiways. */
        way *along = calloc(1, sizeof *along);
        if (along == NULL)
            goto nomem;
        *along = *w;
        rc = push_along(g, along, m, t, &p, lang, err, cap);
        head = p.back.n > 0 ? p.back.st[0].surf : r->surf >= 0 && g->apt->s[r->surf].kind == SBX_TAXIWAY ? g->head[r->surf] : -1;
        if (*w->work >= 0 && best_push(g, w, m, head, p.back.nose, &best)) {
            if (back_along(w, &out, &best.b, m, -1) != 0)
                out.err = out.err ? out.err : LIST_NO_MEMORY;
            nose = best.nose;
            onto = best.surf;
            if (out.n > 0)
                out.p[out.n - 1].surf = onto;
            if (out.err || finish(w, &out) != 0) {
                free(along->p);
                free(along);
                goto nomem;
            }
            if (rc == 0 && push_worth(g, w, along) > push_worth(g, w, w))
                rc = 1;
            else if (rc != 0 && (p.back.nose >= 0.0 || p.back.n > 0) && push_wild(g, w, w, m)) {
                free(w->p);
                w->p = NULL;
                w->n = 0;
            }
        } else if (rc != 0)
            rc = -1;
        if (*w->work < 0) {
            copy_str(err, cap, TL(lang, sweatbox_route_work));
            rc = -1;
        }
        if (rc == 0) {
            free(w->p);
            *w = *along;
            free(along);
            return 0;
        }
        free(along->p);
        free(along);
        if (w->n == 0 || *w->work < 0) /* err says why */
            return -1;
    }
    if (w->n == 0 && finish(w, &out) != 0)
        goto nomem;
    w->back = w->len;
    mag = (int)floor(sbx_norm360(nose + g->apt->magvar) + 0.5);
    mag = mag <= 0 ? 360 : mag;
    if (onto >= 0 && g->apt->s[onto].kind == SBX_TAXIWAY)
        text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push_onto), g->apt->s[onto].name, mag);
    else
        text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_push), mag);
    sbxt_mend(w->todo, sizeof w->todo);
    return 0;
nomem:
    say_why(lang, err, cap, out.err == LIST_TOO_LONG ? LIST_TOO_LONG : LIST_NO_MEMORY);
    free(out.p);
    return -1;
}

way *way_plan(const net *g, const wayreq *r, long *work, text_lang lang, char *err, size_t cap)
{
    way *w = calloc(1, sizeof *w);
    const sbx_type *t = sbx_type_like(r->type, 'J', 'L');
    manners m;
    long left = *work < WAY_WORK_MAX ? *work : WAY_WORK_MAX, all = left;
    int rc;
    if (w == NULL) {
        copy_str(err, cap, TL(lang, sweatbox_load_no_memory));
        return NULL;
    }
    w->by.refs = 1;
    w->work = &left;
    w->req = *r;
    w->dep_surf = w->dep_end = w->park = -1;
    m.radius = turn_radius_ft(t);
    m.cut = 12.0 + 0.15 * t->length_ft;
    m.side = TAXI_SIDE_FT;
    m.most = SBX_TAXI_KT_MAX * KT; /* what it was told may be less: the aircraft sees to that as it drives */
    if (r->kind == W_EXIT) {
        m.cut = 60.0;
        m.side = 4.5;
        rc = plan_exit(g, w, &m, t, lang, err, cap);
    } else if (r->kind == W_PUSH)
        rc = plan_push(g, w, &m, t, lang, err, cap);
    else
        rc = plan_taxi(g, w, &m, t, lang, err, cap);
    if (rc == 0 && w->len > WAY_MAX_FT) {
        copy_str(err, cap, TL(lang, sweatbox_route_too_far));
        rc = -1;
    }
    *work -= all - left;
    w->work = NULL;
    if (rc != 0) {
        sbxt_mend(err, cap);
        way_drop(w);
        return NULL;
    }
    if (w->n < w->room) { /* it is kept for long */
        waypt *q = realloc(w->p, w->n * sizeof *q);
        if (q != NULL)
            w->p = q;
    }
    return w;
}

way *way_join(const way *a, double from, double to, const way *b)
{
    way *w = malloc(sizeof *w);
    size_t i, n = 0, nb = b != NULL ? b->n : 0;
    unsigned h, k = 0;
    double all;
    if (w == NULL)
        return NULL;
    *w = b != NULL ? *b : *a;
    w->by.refs = 1;
    w->by.past = 0;
    w->no = 0;
    w->room = a->n + nb + 2u;
    w->p = malloc(w->room * sizeof *w->p);
    if (w->p == NULL) {
        free(w);
        return NULL;
    }
    i = 0;
    way_at(a, from, &i, &w->p[n++]);
    for (i = 0; i < a->n; i++)
        if (a->p[i].s > from + 0.1 && a->p[i].s < to - 0.1)
            w->p[n++] = a->p[i];
    for (i = 1; i < n; i++)
        w->p[i].s -= from;
    w->p[0].s = 0.0;
    all = b != NULL ? w->p[n - 1u].s + sbx_xy_dist(w->p[n - 1u].p, b->p[0].p) : -from;
    for (i = 0; i < nb; i++) {
        w->p[n] = b->p[i];
        w->p[n++].s += all;
    }
    if (b == NULL) {
        i = 0;
        way_at(a, to, &i, &w->p[n]);
        w->p[n++].s -= from;
    }
    w->n = n;
    w->len = w->p[n - 1u].s;
    w->back = w->back > 0.0 ? w->back + all : 0.0;
    for (h = 0; b != NULL && h < a->nhold && k < SBX_MAX_HOLDS; h++) /* those of the first part */
        if (a->hold[h].s >= from && a->hold[h].s < to - 1.0) {
            w->hold[k] = a->hold[h];
            w->hold[k].s -= from;
            w->hold[k++].at -= from;
        }
    for (h = 0; h < (b != NULL ? b->nhold : a->nhold) && k <= SBX_MAX_HOLDS; h++) {
        w->hold[k] = b != NULL ? b->hold[h] : a->hold[h];
        w->hold[k].s += all;
        w->hold[k].at += all;
        k += w->hold[k].s >= 0.0;
    }
    w->nhold = k;
    return w;
}

/* The line of a way with a point more at every hold: 0, or -1 out of memory. */
static int route_of(const net *g, const way *w, sbx_route *out)
{
    size_t i, n = 0;
    unsigned h = 0;
    out->pt = malloc((w->n + w->nhold + 1) * sizeof *out->pt);
    if (out->pt == NULL)
        return -1;
    for (i = 0; i < w->n; i++) {
        while (h < w->nhold && w->hold[h].s <= w->p[i].s) {
            size_t wi = 0;
            waypt q;
            way_at(w, w->hold[h].s, &wi, &q);
            if (!(w->hold[h].flags & (H_CLEAR | H_LET))) {
                out->hold[out->nhold].at = n;
                copy_str(out->hold[out->nhold].name, sizeof out->hold[0].name, use_hold(g, w->req.ends, &w->hold[h]));
                out->nhold++;
            }
            out->pt[n++] = sbx_from_xy(&g->pl, q.p);
            h++;
        }
        if (w->back > 0.0 && w->p[i].s <= w->back + 0.01)
            out->back = n;
        out->pt[n++] = sbx_from_xy(&g->pl, w->p[i].p);
    }
    out->npt = n;
    out->length_ft = w->len;
    out->nose = w->n > 0 ? w->p[w->n - 1u].h : 0.0;
    copy_str(out->todo, sizeof out->todo, w->todo);
    copy_str(out->note, sizeof out->note, w->note);
    return 0;
}

/* ---- the words of `taxi` as they are said ------------------------------------------- */

#define AT_RUNWAY_FT 450.0 /* so far from the middle of a runway it can stand and wait in front of it */

/* a, a blank and b behind what is in out. */
static void add_words(char *out, size_t cap, const char *a, const char *b)
{
    size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s%s%s%s", n > 0 && a[0] != '\0' ? " " : "", a, a[0] != '\0' && b[0] != '\0' ? " " : "", b);
}

int way_read(const net *g, const wayreq *r, const char *said, char out[SBX_LINE_MAX + 1], long *work, text_lang lang, char *err, size_t cap)
{
    static const char *const EMPTY[] = {"TO", "RUNWAY", "RWY", "TAXIWAY", "THEN", "AND", "THE", "OF"};
    char w[SBX_LINE_MAX + 1], u[SBX_LINE_MAX + 1], first[SBX_LINE_MAX + 1] = "", rest[SBX_LINE_MAX + 1] = "", hold[SBX_LINE_MAX + 1] = "",
         over[SBX_LINE_MAX + 1] = "", other[SBX_LINE_MAX + 1], z[400];
    const char *p = said, *last = "";
    unsigned n = 0, before = 0; /* names; those in front of VIA */
    int via = 0, hs = 0, cross = 0, rw, meets, there, near;
    size_t i;
    rwords k;
    copy_str(out, SBX_LINE_MAX + 1u, said);
    while (*(p += strspn(p, " \t,")) != '\0') {
        size_t l = strcspn(p, " \t,");
        memcpy(w, p, l < sizeof w ? l : sizeof w - 1u);
        w[l < sizeof w ? l : sizeof w - 1u] = '\0';
        copy_upper(u, sizeof u, w);
        p += l;
        if (sbx_apt_find(g->apt, SBX_TAXIWAY, u, NULL) < 0) {
            for (i = 0; i < sizeof EMPTY / sizeof EMPTY[0] && strcmp(u, EMPTY[i]) != 0; i++)
                ;
            if (i < sizeof EMPTY / sizeof EMPTY[0])
                continue;
            if (strcmp(u, "VIA") == 0 && !hs && !via && n <= 1u) {
                via = 1;
                before = n;
                continue;
            }
            if (strcmp(u, "HS") == 0 || strcmp(u, "SHORT") == 0) {
                hs = 1;
                continue;
            }
            if (strcmp(u, "HOLD") == 0) {
                const char *q = p + strspn(p, " \t,");
                if (strcspn(q, " \t,") == 5u && (q[0] == 's' || q[0] == 'S'))
                    continue;
            }
            if (strcmp(u, "CROSS") == 0 && !cross) { /* "taxi a, cross 16, b": that one word is no part of the way */
                cross = 1;
                continue;
            }
        }
        if (cross) {
            cross = 0;
            add_words(over, sizeof over, "CROSS", w);
            continue;
        }
        if (hs) {
            add_words(hold, sizeof hold, w, "");
            continue;
        }
        if (n++ == 0)
            copy_str(first, sizeof first, w);
        else
            add_words(rest, sizeof rest, w, "");
    }
    if (hold[0] != '\0') {
        copy_str(other, sizeof other, hold);
        copy_str(hold, sizeof hold, " HS ");
        add_words(hold, sizeof hold, "", other);
    }
    if (over[0] != '\0' && !cross) { /* in front of that: behind HS come names */
        add_words(over, sizeof over, "", hold);
        copy_str(hold, sizeof hold, " ");
        add_words(hold, sizeof hold, "", over);
    }
    if (strlen(first) + strlen(rest) + strlen(hold) + 2u > SBX_LINE_MAX || n == 0 || cross)
        return 0; /* what is wrong with it is said by the one who plans it */
    out[0] = other[0] = '\0';
    add_words(out, SBX_LINE_MAX + 1u, first, rest);
    add_words(out, SBX_LINE_MAX + 1u, "", hold);
    add_words(other, sizeof other, rest, first);
    add_words(other, sizeof other, "", hold);
    if (via && before == 1u && n > 1u) { /* "28l via b": what is in front of it is where it goes. People say it again at the end, too */
        for (p = last = rest; *p != '\0'; p++)
            last = *p == ' ' ? p + 1 : last;
        if (sbxt_ieq(slice_cstr(first), last)) {
            copy_str(out, SBX_LINE_MAX + 1u, rest);
            add_words(out, SBX_LINE_MAX + 1u, "", hold);
        } else
            copy_str(out, SBX_LINE_MAX + 1u, other);
        return 0;
    }
    if (route_words(g, out, &k, lang, z, sizeof z) != 0 || k.n < 2u)
        return 0;
    /* "28l b": to that runway by B, or along it and then B? Only when it ends with a taxiway: it does not go to two places. */
    rw = k.st[0].surf;
    if (via || k.st[0].kind != SBX_RUNWAY || k.st[k.n - 1u].kind != SBX_TAXIWAY || r->surf == rw)
        return 0;
    for (i = 1; i < k.n; i++)
        if (k.st[i].kind == STEP_POINT || k.st[i].surf == rw)
            return 0;
    meets = route_meet(g, rw, k.st[1].surf, work);
    there = route_meet(g, k.st[k.n - 1u].surf, rw, work);
    near = r->surf < 0 || g->head[r->surf] != k.st[1].surf ? group_dist(g, rw, r->from.p, AT_RUNWAY_FT, work) < AT_RUNWAY_FT : 0;
    if (meets && near && there) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_ask_runway), k.st[0].name, other, out);
        return -1;
    }
    if (there || !meets)
        copy_str(out, SBX_LINE_MAX + 1u, other);
    return 0;
}

/* The runway that an aircraft on its way off one has landed on: the nearest, but none that it has its nose towards (h < 0: not known).
 * -1: none is near. */
static int beside_runway(const net *g, xy p, double h)
{
    double best = 1500.0;
    int surf = -1;
    size_t i, k;
    for (i = 0; i < g->apt->ns; i++)
        for (k = g->first[i]; g->apt->s[i].kind == SBX_RUNWAY && k + 1u < g->first[i + 1]; k++) {
            double u, d;
            xy q;
            d = sbx_seg_near(g->p[k], g->p[k + 1u], p, &u, &q);
            if (d < best && (h < 0.0 || d < 1.0 || fabs(sbx_angle(h, xy_bearing(q, p))) < 90.0)) {
                best = d;
                surf = (int)i;
            }
        }
    return surf;
}

int sbx_route_plan(const sbx_apt *a, sbx_pt from, const sbx_route_ac *who, int back, const char *path, sbx_route *out,
                   text_lang lang, char *err, size_t cap)
{
    net g;
    wayreq r;
    way *w;
    long work = WAY_WORK_MAX;
    int rc;
    memset(out, 0, sizeof *out);
    rc = net_make(&g, a);
    if (rc != 0) {
        copy_str(err, cap, net_error(rc, lang));
        return -1;
    }
    memset(&r, 0, sizeof r);
    r.kind = back ? W_PUSH : W_TAXI;
    r.from.p = sbx_to_xy(&g.pl, from);
    r.surf = r.rw_surf = r.rw_end = -1;
    copy_str(r.type, sizeof r.type, "A320");
    if (who == NULL) {
        r.any_heading = r.strict = 1;
    } else {
        double best = 200.0;
        size_t i, k;
        r.ends = rw_ends(&g, who->active);
        r.from.h = sbx_norm360(who->hdg_true);
        r.any_heading = who->hdg_true < 0.0;
        r.v = who->gs_kt * KT;
        r.parked = who->parked;
        copy_str(r.type, sizeof r.type, who->type);
        for (i = 0; i < a->ns && !who->parked && who->on[0] != '\0'; i++) /* which part of it */
            if (g.apt->s[i].kind != SBX_PARKING && g.apt->s[i].kind != SBX_HOLD &&
                (sbxt_icmp(a->s[i].name, who->on) == 0 || sbxt_icmp(a->s[i].name2, who->on) == 0))
                for (k = g.first[i]; k + 1u < g.first[i + 1]; k++) {
                    double d = seg_dist(r.from.p, g.p[k], g.p[k + 1u], NULL);
                    if (d < best) {
                        best = d;
                        r.surf = (int)i;
                    }
                }
        r.parked |= r.surf < 0 && r.v < 1.0;
        if (who->landing) {
            rwview rv;
            r.rw_surf = r.surf >= 0 && a->s[r.surf].kind == SBX_RUNWAY ? r.surf : beside_runway(&g, r.from.p, who->hdg_true);
            r.rw_end = r.rw_surf >= 0 && rw_view(&g, r.rw_surf, 0, &rv) == 0 && fabs(sbx_angle(rv.course, r.from.h)) > 90.0;
        }
    }
    copy_str(r.path, sizeof r.path, path);
    w = who != NULL && !back && way_read(&g, &r, path, r.path, &work, lang, err, cap) != 0 ? NULL : way_plan(&g, &r, &work, lang, err, cap);
    if (w != NULL && r.rw_surf >= 0 && !turns_in_time(w)) { /* before another runway it stops already on its way off the first one */
        way_drop(w);
        w = NULL;
        copy_str(err, cap, TL(lang, sweatbox_route_too_fast));
    }
    rc = w == NULL ? -1 : route_of(&g, w, out);
    if (w != NULL && rc != 0)
        copy_str(err, cap, TL(lang, sweatbox_load_no_memory));
    way_drop(w);
    net_free(&g);
    return rc;
}

/* The points of a way that say where it is, within `off` feet: from one on as long as one direction passes all that
 * follow. Returns 0, or -1: too many. */
static int outline(const net *g, uint64_t ends, const way *w, double off, sbx_way *o)
{
    xy a = w->p[0].p, last = a;
    double lo = 0.0, hi = 0.0, far = 0.0, mid = 0.0;
    size_t i = 0;
    unsigned h = 0;
    int open = 0, fresh = 0; /* open: `last` is not in the list yet; fresh: no direction yet */
    o->npt = o->back = o->nhold = 0;
    o->pt[o->npt++] = sbx_from_xy(&g->pl, a);
    fresh = 1;
    while (i < w->n) {
        waypt q = w->p[i];
        int must = i + 1u == w->n || (w->back > 0.0 && fabs(q.s - w->back) < 0.02);
        double d;
        if (h < w->nhold && w->hold[h].s <= q.s) {
            size_t wi = 0;
            way_at(w, w->hold[h].s, &wi, &q);
            must = 2;
        } else
            i++;
        d = sbx_xy_dist(a, q.p);
        if (open && d > off) {
            double half = d > 1.01 * off ? asin(off / d) / RAD : 80.0, dir = xy_bearing(a, q.p), at = fresh ? 0.0 : sbx_angle(mid, dir);
            if (fresh) {
                mid = dir;
                lo = -half;
                hi = half;
                fresh = 0;
            } else if (at < lo || at > hi || d < far - 1.0) { /* not on one line with those before */
                if (o->npt == SBX_WAY_POINTS)
                    return -1;
                o->pt[o->npt++] = sbx_from_xy(&g->pl, last);
                a = last;
                d = sbx_xy_dist(a, q.p);
                half = d > 1.01 * off ? asin(off / d) / RAD : 80.0;
                mid = xy_bearing(a, q.p);
                lo = -half;
                hi = half;
                fresh = d <= off;
                far = 0.0;
            } else {
                lo = fmax(lo, at - half);
                hi = fmin(hi, at + half);
            }
            far = fmax(far, d);
        }
        last = q.p;
        open = 1;
        if (must) {
            if (o->npt == SBX_WAY_POINTS)
                return -1;
            o->pt[o->npt++] = sbx_from_xy(&g->pl, last);
            a = last;
            far = 0.0;
            fresh = 1;
        }
        if (must == 2) {
            o->hold[o->nhold].at = o->npt - 1u;
            copy_str(o->hold[o->nhold].name, sizeof o->hold[0].name, w->hold[h].flags & H_CLEAR ? "" : use_hold(g, ends, &w->hold[h]));
            o->nhold++;
            h++;
        } else if (must && w->back > 0.0 && fabs(q.s - w->back) < 0.02)
            o->back = o->npt - 1u;
    }
    return 0;
}

static int seen_way(const sbx_sim *s, const ac *c, const way *w, sbx_way *out)
{
    double off = 1.5;
    if (w == NULL || w->n < 2)
        return 0;
    while (outline(&sim_field_of(s, c->slot)->g, use_ends(s, c->slot), w, off, out) != 0)
        off *= 2.0;
    out->no = w->no;
    out->push = w->req.kind == W_PUSH;
    out->length_ft = w->len;
    return 1;
}

int sbx_sim_way(const sbx_sim *s, uint32_t id, sbx_way *out)
{
    const ac *c = (const ac *)(const void *)sbx_sim_get(s, id); /* its first member */
    return c != NULL && seen_way(s, c, c->way, out);
}

int sbx_sim_then(const sbx_sim *s, uint32_t id, sbx_way *out)
{
    const ac *c = (const ac *)(const void *)sbx_sim_get(s, id);
    unsigned h;
    size_t n = 0;
    if (c == NULL || !seen_way(s, c, c->then, out))
        return 0;
    for (h = 0; h < out->nhold && h < c->then->nhold; h++) /* where it may cross it does not stop */
        if (!(c->then->hold[h].flags & H_LET))
            out->hold[n++] = out->hold[h];
    out->nhold = n;
    return 1;
}

void sbx_route_free(sbx_route *r)
{
    free(r->pt);
    memset(r, 0, sizeof *r);
}
