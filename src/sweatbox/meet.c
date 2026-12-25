/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where runways and taxiways meet: finding the places, and giving both
 * surfaces a point there, so that aircraft can turn from one onto the other. */
#include "sweatbox/geom.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/text.h"

/* What one sweep looks at. The most that an airport of X-Plane's needs is
 * 45000 comparisons and 3200 pairs. */
#define PAIR_WORK 5000000u   /* box comparisons */
#define MEETS_RAW 40000u     /* near pairs of segments kept */
#define NEAR_FT 60.0         /* a point this close to a meeting place serves it */
#define TOUCH_FT 10.0        /* two touches this close along both surfaces are one */
#define JOIN_ROUNDS 6        /* a new point can make a new neighbour */

/* ---- pairs ----------------------------------------------------------------- */

void sbx_seg_box(sbx_seg *s)
{
    s->x0 = s->a.x < s->b.x ? s->a.x : s->b.x;
    s->x1 = s->a.x < s->b.x ? s->b.x : s->a.x;
    s->y0 = s->a.y < s->b.y ? s->a.y : s->b.y;
    s->y1 = s->a.y < s->b.y ? s->b.y : s->a.y;
}

static int by_y0(const void *pa, const void *pb)
{
    const sbx_seg *a = pa, *b = pb;
    if (a->y0 != b->y0)
        return a->y0 < b->y0 ? -1 : 1;
    if (a->s != b->s)
        return a->s < b->s ? -1 : 1;
    return a->i - b->i;
}

int sbx_seg_pairs(sbx_seg *v, size_t n, double reach, int within, sbx_pair_fn fn, void *ctx)
{
    size_t *act[2], na[2] = {0, 0}, i, k, work = 0;
    int g, rc = 0;
    if (n == 0)
        return 0;
    act[0] = malloc(2u * n * sizeof *act[0]);
    if (act[0] == NULL)
        return -1;
    act[1] = act[0] + n;
    qsort(v, n, sizeof *v, by_y0);
    for (i = 0; i < n && rc == 0; i++) {
        const sbx_seg *s = &v[i];
        for (g = 0; g < 2 && rc == 0; g++) {
            if (g == s->group && !within)
                continue;
            for (k = 0; k < na[g];) {
                const sbx_seg *o = &v[act[g][k]];
                if (++work > PAIR_WORK) {
                    rc = -1;
                    break;
                }
                if (o->y1 + reach < s->y0) { /* below everything still to come */
                    act[g][k] = act[g][--na[g]];
                    continue;
                }
                k++;
                if (o->x1 + reach < s->x0 || s->x1 + reach < o->x0 || (o->s == s->s && o->group == s->group))
                    continue;
                if (o->s < s->s ? fn(ctx, o, s) != 0 : fn(ctx, s, o) != 0) {
                    rc = -1;
                    break;
                }
            }
        }
        act[s->group][na[s->group]++] = i;
    }
    free(act[0]);
    return rc;
}

/* ---- the middle ------------------------------------------------------------ */

static int by_value(const void *pa, const void *pb)
{
    const double *a = pa, *b = pb;
    return *a < *b ? -1 : *a > *b;
}

static int is_way(const sbx_surface *s);

int sbx_apt_median(const sbx_apt *a, int ways, sbx_pt *out)
{
    size_t i, k, n = 0, m = 0;
    double *v, lon0;
    for (i = 0; i < a->ns; i++)
        n += !ways || is_way(&a->s[i]) ? a->s[i].npt : 0;
    if (n == 0 || (v = malloc(2u * n * sizeof *v)) == NULL)
        return -1;
    for (i = 0; a->s[i].npt == 0 || (ways && !is_way(&a->s[i])); i++)
        ;
    lon0 = a->s[i].pt[0].lon;
    for (i = 0; i < a->ns; i++) {
        for (k = 0; k < a->s[i].npt && (!ways || is_way(&a->s[i])); k++, m++) {
            v[m] = a->s[i].pt[k].lat;
            v[n + m] = sbx_angle(0, a->s[i].pt[k].lon - lon0);
        }
    }
    qsort(v, n, sizeof *v, by_value);
    qsort(v + n, n, sizeof *v, by_value);
    out->lat = v[n / 2u];
    out->lon = sbx_angle(0, lon0 + v[n + n / 2u]);
    free(v);
    return 0;
}

/* ---- finding the places ---------------------------------------------------- */

typedef struct {
    sbx_meets *m;
    int only;
    double reach;
    int err;
} finder;

static int is_way(const sbx_surface *s) { return (s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY) && s->npt >= 2; }

static int add_meet(sbx_meets *m, const sbx_meet *x)
{
    if (m->n == m->cap) {
        size_t cap = m->cap ? 2u * m->cap : 256u;
        sbx_meet *v = realloc(m->v, cap * sizeof *v);
        if (v == NULL)
            return -1;
        m->v = v;
        m->cap = cap;
    }
    m->v[m->n++] = *x;
    return 0;
}

/* The stretch of a-b, as lo..hi, that is within r of c-d; at t it is. The
 * distance to a segment has one valley along a line, so halving finds its edges. */
static void span(const sbx_xy *a, const sbx_xy *b, const sbx_xy *c, const sbx_xy *d, double t, double r, double *lo,
                 double *hi)
{
    int side, k;
    for (side = 0; side < 2; side++) {
        double in = t, out = side;
        for (k = 0; k < 24; k++) {
            double m = k == 0 ? out : (in + out) / 2, x;
            sbx_xy p, q;
            p.x = a->x + m * (b->x - a->x);
            p.y = a->y + m * (b->y - a->y);
            if (sbx_seg_near(*c, *d, p, &x, &q) <= r)
                in = m;
            else
                out = m;
            if (k == 0 && in == m)
                break;
        }
        *(side ? hi : lo) = in;
    }
}

/* Where a and b lie one on the other: both ends of that, as t[] along a and u[]
 * along b. 0 if they do not, or only touch or cross. */
static int overlap(const sbx_seg *a, const sbx_seg *b, double la, double lb, double *t, double *u)
{
    double at[4], bt[4];
    int k, n = 0, lo = 0, hi = 0;
    sbx_xy q;
    at[0] = 0, at[1] = 1, bt[2] = 0, bt[3] = 1;
    for (k = 0; k < 4; k++) {
        double ft = k < 2 ? sbx_seg_near(b->a, b->b, k ? a->b : a->a, &bt[k], &q)
                          : sbx_seg_near(a->a, a->b, k > 2 ? b->b : b->a, &at[k], &q);
        if (!(ft <= SBX_SAME_FT))
            continue;
        if (n == 0 || at[k] < at[lo])
            lo = k;
        if (n == 0 || at[k] > at[hi])
            hi = k;
        n++;
    }
    if (n < 2 || (at[hi] - at[lo]) * la <= TOUCH_FT || fabs(bt[hi] - bt[lo]) * lb <= TOUCH_FT)
        return 0;
    t[0] = at[lo], t[1] = at[hi];
    u[0] = bt[lo], u[1] = bt[hi];
    return 1;
}

static int before(const sbx_seg *a, const sbx_seg *b)
{
    double d = a->a.x != b->a.x ? a->a.x - b->a.x : a->a.y != b->a.y ? a->a.y - b->a.y : a->b.x != b->b.x ? a->b.x - b->b.x : a->b.y - b->b.y;
    return d <= 0;
}

/* What is found must not depend on which of the two comes first: a file may
 * have them in another order after it was written. */
static int on_pair(void *ctx, const sbx_seg *a, const sbx_seg *b)
{
    finder *f = ctx;
    sbx_meets *m = f->m;
    sbx_meet x;
    double la, lb, lo, hi, t[2], u[2];
    int k, n = 1;
    if (f->only >= 0 && a->s != f->only && b->s != f->only)
        return 0;
    memset(&x, 0, sizeof x);
    if (before(a, b))
        x.ft = sbx_seg_seg(a->a, a->b, b->a, b->b, &x.ta, &x.tb);
    else
        x.ft = sbx_seg_seg(b->a, b->b, a->a, a->b, &x.tb, &x.ta);
    if (!(x.ft <= f->reach))
        return 0;
    if (m->n >= MEETS_RAW)
        return -1;
    x.sa = a->s;
    x.sb = b->s;
    x.ia = a->i;
    x.ib = b->i;
    la = m->along[x.sa][x.ia + 1] - m->along[x.sa][x.ia];
    lb = m->along[x.sb][x.ib + 1] - m->along[x.sb][x.ib];
    span(&a->a, &a->b, &b->a, &b->b, x.ta, f->reach, &lo, &hi);
    x.a0 = m->along[x.sa][x.ia] + lo * la;
    x.a1 = m->along[x.sa][x.ia] + hi * la;
    span(&b->a, &b->b, &a->a, &a->b, x.tb, f->reach, &lo, &hi);
    x.b0 = m->along[x.sb][x.ib] + lo * lb;
    x.b1 = m->along[x.sb][x.ib] + hi * lb;
    t[0] = x.ta;
    u[0] = x.tb;
    if (x.ft <= SBX_SAME_FT && overlap(a, b, la, lb, t, u))
        n = 2;
    for (k = 0; k < n; k++) {
        x.ta = t[k];
        x.tb = u[k];
        x.la = m->along[x.sa][x.ia] + x.ta * la;
        x.lb = m->along[x.sb][x.ib] + x.tb * lb;
        if (add_meet(m, &x) != 0) {
            f->err = 1;
            return -1;
        }
    }
    return 0;
}

static int by_stretch(const void *pa, const void *pb)
{
    const sbx_meet *a = pa, *b = pb;
    if (a->sa != b->sa)
        return a->sa - b->sa;
    if (a->sb != b->sb)
        return a->sb - b->sb;
    if (a->a0 != b->a0)
        return a->a0 < b->a0 ? -1 : 1;
    if (a->ia != b->ia)
        return a->ia - b->ia;
    if (a->ib != b->ib)
        return a->ib - b->ib;
    return a->ta < b->ta ? -1 : a->ta > b->ta;
}

static int by_place(const void *pa, const void *pb)
{
    const sbx_meet *a = pa, *b = pb;
    if (a->sa != b->sa)
        return a->sa - b->sa;
    if (a->sb != b->sb)
        return a->sb - b->sb;
    if (a->la != b->la)
        return a->la < b->la ? -1 : 1;
    return a->lb < b->lb ? -1 : a->lb > b->lb;
}

/* Near pairs of segments, by_stretch, become places. Pairs of the same two
 * surfaces whose stretches touch along both are one stretch: every crossing or
 * touch in it is a place; where there is none, the nearest approach is. */
static void to_places(sbx_meets *m)
{
    enum { OPEN = 8 };
    sbx_meet run[OPEN];              /* a0..b1: all of it; the rest: its nearest pair */
    int touches[OPEN], at[OPEN];     /* how many places it has, and the last one */
    size_t i, o = 0, k, nopen = 0, turn = 0;
    for (i = 0; i <= m->n; i++) {
        sbx_meet x;
        if (i < m->n)
            x = m->v[i];
        if (i == m->n || (nopen > 0 && (run[0].sa != x.sa || run[0].sb != x.sb))) {
            for (k = 0; k < nopen; k++)
                if (touches[k] == 0)
                    m->v[o++] = run[k]; /* o <= i: each came from one of those before */
            nopen = 0;
            if (i == m->n)
                break;
        }
        for (k = 0; k < nopen; k++)
            if (x.a0 <= run[k].a1 + 1 && x.a1 >= run[k].a0 - 1 && x.b0 <= run[k].b1 + 1 && x.b1 >= run[k].b0 - 1)
                break;
        if (k == nopen) {
            if (nopen < OPEN) {
                nopen++;
            } else {
                k = turn++ % OPEN;
                if (touches[k] == 0)
                    m->v[o++] = run[k];
            }
            run[k] = x;
            touches[k] = 0;
        } else {
            double a0 = run[k].a0 < x.a0 ? run[k].a0 : x.a0, a1 = run[k].a1 > x.a1 ? run[k].a1 : x.a1;
            double b0 = run[k].b0 < x.b0 ? run[k].b0 : x.b0, b1 = run[k].b1 > x.b1 ? run[k].b1 : x.b1;
            int joined = run[k].joined | x.joined;
            if (x.ft < run[k].ft - 1e-6)
                run[k] = x;
            run[k].a0 = a0;
            run[k].a1 = a1;
            run[k].b0 = b0;
            run[k].b1 = b1;
            run[k].joined = joined;
        }
        if (x.ft > SBX_SAME_FT)
            continue;
        if (touches[k] > 0 && fabs(m->v[at[k]].la - x.la) <= TOUCH_FT && fabs(m->v[at[k]].lb - x.lb) <= TOUCH_FT) {
            if (x.ft < m->v[at[k]].ft - 1e-6)
                m->v[at[k]] = x;
            continue;
        }
        touches[k]++;
        at[k] = (int)o;
        m->v[o++] = x;
    }
    m->n = o;
}

static sbx_xy place_on(const sbx_meets *m, int s, int i, double t)
{
    const sbx_xy *p = &m->xy[s][i];
    sbx_xy r;
    r.x = p[0].x + t * (p[1].x - p[0].x);
    r.y = p[0].y + t * (p[1].y - p[0].y);
    return r;
}

/* The point of surface s nearest to p among those near segment i; -1 if none is within ft. */
static int near_point(const sbx_meets *m, const sbx_apt *a, int s, int i, sbx_xy p, double ft)
{
    const sbx_xy *v = m->xy[s];
    const double *along = m->along[s];
    int n = (int)a->s[s].npt, k, best = -1, steps;
    double d, bd = ft;
    for (k = i, steps = 0; k >= 0 && steps < 64 && along[i + 1] - along[k] <= along[i + 1] - along[i] + 2 * ft;
         k--, steps++)
        if ((d = sbx_xy_dist(v[k], p)) < bd || (d <= bd && best < 0)) {
            bd = d;
            best = k;
        }
    for (k = i + 1, steps = 0; k < n && steps < 64 && along[k] - along[i + 1] <= 2 * ft; k++, steps++)
        if ((d = sbx_xy_dist(v[k], p)) < bd || (d <= bd && best < 0)) {
            bd = d;
            best = k;
        }
    return best;
}

int sbx_meets_find(const sbx_apt *a, int only, double reach, sbx_meets *m)
{
    sbx_seg *seg = NULL;
    sbx_xy *xy;
    double *along;
    finder f;
    sbx_pt mid;
    size_t i, k, n = 0, nseg = 0;
    memset(m, 0, sizeof *m);
    for (i = 0; i < a->ns; i++)
        n += is_way(&a->s[i]) ? a->s[i].npt : 0;
    /* without the stands: the writer of a file tries this without them, too */
    if (n == 0 || sbx_apt_median(a, 1, &mid) != 0)
        return n == 0 ? 0 : -1;
    sbx_plane_init(&m->pl, mid);
    m->ns = a->ns;
    m->xy = calloc(a->ns, sizeof *m->xy);
    m->along = calloc(a->ns, sizeof *m->along);
    xy = malloc(n * sizeof *xy);
    along = malloc(n * sizeof *along);
    seg = malloc(n * sizeof *seg);
    if (m->xy == NULL || m->along == NULL || xy == NULL || along == NULL || seg == NULL) {
        free(xy);
        free(along);
        goto fail;
    }
    for (i = 0; i < a->ns; i++) { /* the first one owns the memory */
        const sbx_surface *s = &a->s[i];
        if (!is_way(s))
            continue;
        m->xy[i] = xy;
        m->along[i] = along;
        for (k = 0; k < s->npt; k++) {
            xy[k] = sbx_to_xy(&m->pl, s->pt[k]);
            along[k] = k == 0 ? 0 : along[k - 1u] + sbx_xy_dist(xy[k - 1u], xy[k]);
            if (k == 0)
                continue;
            seg[nseg].a = xy[k - 1u];
            seg[nseg].b = xy[k];
            seg[nseg].s = (int)i;
            seg[nseg].i = (int)k - 1;
            seg[nseg].group = 0;
            sbx_seg_box(&seg[nseg++]);
        }
        xy += s->npt;
        along += s->npt;
    }
    f.m = m;
    f.only = only;
    f.reach = reach;
    f.err = 0;
    m->partial = sbx_seg_pairs(seg, nseg, reach, 1, on_pair, &f) != 0;
    if (f.err)
        goto fail;
    free(seg);
    m->pairs = m->n;
    for (i = 0; i < m->n; i++) {
        sbx_meet *x = &m->v[i];
        double enda = m->along[x->sa][a->s[x->sa].npt - 1u], endb = m->along[x->sb][a->s[x->sb].npt - 1u];
        x->ends = (x->la <= SBX_SAME_FT || x->la >= enda - SBX_SAME_FT ? 1 : 0) |
                  (x->lb <= SBX_SAME_FT || x->lb >= endb - SBX_SAME_FT ? 2 : 0);
        x->pa = near_point(m, a, x->sa, x->ia, place_on(m, x->sa, x->ia, x->ta), NEAR_FT);
        x->pb = near_point(m, a, x->sb, x->ib, place_on(m, x->sb, x->ib, x->tb), NEAR_FT);
        x->joined = x->pa >= 0 && x->pb >= 0 &&
                    sbx_xy_dist(m->xy[x->sa][x->pa], m->xy[x->sb][x->pb]) <= SBX_JOIN_FT;
    }
    if (m->n > 0) {
        qsort(m->v, m->n, sizeof *m->v, by_stretch);
        to_places(m);
        qsort(m->v, m->n, sizeof *m->v, by_place);
    }
    return 0;
fail:
    free(seg);
    sbx_meets_free(m);
    return -1;
}

void sbx_meets_free(sbx_meets *m)
{
    size_t i;
    for (i = 0; i < m->ns; i++) {
        if (m->xy != NULL && m->along != NULL && m->xy[i] != NULL) {
            free(m->xy[i]);
            free(m->along[i]);
            break;
        }
    }
    free(m->xy);
    free(m->along);
    free(m->v);
    memset(m, 0, sizeof *m);
}

/* ---- joining --------------------------------------------------------------- */

size_t sbx_way_points(const sbx_apt *a)
{
    size_t i, n = 0;
    for (i = 0; i < a->ns; i++)
        n += is_way(&a->s[i]) ? a->s[i].npt : 0;
    return n;
}

void sbx_say_too_much(sbx_issues *is, int line, int points)
{
    if (points)
        sbx_issue_add_code(is, SBX_I_TOO_MUCH, SBX_ERROR, line, -1, -1, -1,
                           "The runways and taxiways have more than %u points together. Leave out points where they are straight.",
                           SBX_APT_MAX_WAY_POINTS);
    else
        sbx_issue_add_code(is, SBX_I_TOO_MUCH, SBX_ERROR, line, -1, -1, -1,
                           "The runways and taxiways meet in too many places, or lie on each other. Draw each taxiway once.");
}

void sbx_refuse_too_much(sbx_issues *is, int line, int points)
{
    if (is != NULL)
        sbx_issues_free(is);
    sbx_say_too_much(is, line, points);
}

typedef struct {
    int s, i;       /* into segment i of surface s */
    double t;
    sbx_xy xy;
    sbx_pt p;
} addition;

/* Surface s gets a point at p unless it has one there. */
static void want(addition *v, size_t *n, const sbx_meets *m, const sbx_apt *a, int s, int i, double t, sbx_pt p)
{
    addition *x = &v[*n];
    x->xy = sbx_to_xy(&m->pl, p);
    if (near_point(m, a, s, i, x->xy, SBX_SAME_FT) >= 0)
        return;
    x->s = s;
    x->i = i;
    x->t = t;
    x->p = p;
    ++*n;
}

static int by_segment(const void *pa, const void *pb)
{
    const addition *a = pa, *b = pb;
    if (a->s != b->s)
        return a->s - b->s;
    if (a->i != b->i)
        return a->i - b->i;
    if (a->t != b->t)
        return a->t < b->t ? -1 : 1;
    if (a->p.lat != b->p.lat) /* sorting is not stable: the same order everywhere */
        return a->p.lat < b->p.lat ? -1 : 1;
    return a->p.lon < b->p.lon ? -1 : a->p.lon > b->p.lon;
}

/* Put the additions v[0..n), sorted, into surface s, one for each place.
 * Returns how many, or -1. */
static int put_points(sbx_surface *s, const addition *v, size_t n)
{
    size_t i, k = 0, o = 0, added = 0, last = 0, room = SBX_APT_MAX_POINTS > s->npt ? SBX_APT_MAX_POINTS - s->npt : 0;
    sbx_pt *pt = malloc((s->npt + n) * sizeof *pt);
    if (pt == NULL)
        return -1;
    for (i = 0; i < s->npt; i++) {
        pt[o++] = s->pt[i];
        for (; k < n && v[k].i == (int)i; k++) {
            if (added >= room || (added > 0 && sbx_xy_dist(v[last].xy, v[k].xy) <= SBX_SAME_FT))
                continue;
            pt[o++] = v[k].p;
            last = k;
            added++;
        }
    }
    free(s->pt);
    s->pt = pt;
    s->npt = o;
    s->cappt = s->npt;
    return (int)added;
}

static int join_once(sbx_apt *a, int only, size_t *pairs)
{
    sbx_meets m;
    addition *v;
    size_t i, k, n = 0;
    int rc = 0, r;
    if (sbx_meets_find(a, only, SBX_JOIN_FT, &m) != 0)
        return -1;
    *pairs += m.pairs;
    if (m.partial && only < 0) {
        sbx_meets_free(&m);
        return SBX_TOO_LARGE;
    }
    if (m.n == 0 || (v = malloc(2u * m.n * sizeof *v)) == NULL) {
        rc = m.n == 0 ? 0 : -1;
        sbx_meets_free(&m);
        return rc;
    }
    for (i = 0; i < m.n; i++) {
        const sbx_meet *x = &m.v[i];
        sbx_xy qa, qb;
        int va, vb;
        sbx_pt pa, pb;
        if (x->joined)
            continue;
        qa = place_on(&m, x->sa, x->ia, x->ta);
        qb = place_on(&m, x->sb, x->ib, x->tb);
        va = near_point(&m, a, x->sa, x->ia, qa, SBX_SAME_FT);
        vb = near_point(&m, a, x->sb, x->ib, qb, SBX_SAME_FT);
        pa = va >= 0 ? a->s[x->sa].pt[va] : sbxt_round_pt(sbx_from_xy(&m.pl, qa));
        pb = vb >= 0 ? a->s[x->sb].pt[vb] : sbxt_round_pt(sbx_from_xy(&m.pl, qb));
        if (x->ft <= SBX_SAME_FT) { /* one and the same point on both */
            if (va >= 0)
                pb = pa;
            else
                pa = pb;
        }
        want(v, &n, &m, a, x->sa, x->ia, x->ta, pa);
        want(v, &n, &m, a, x->sb, x->ib, x->tb, pb);
    }
    if (only < 0 && sbx_way_points(a) + n / 2u > SBX_APT_MAX_WAY_POINTS)
        rc = SBX_TOO_LARGE; /* some of them are twice the same, but hardly most */
    else if (n > 0)
        qsort(v, n, sizeof *v, by_segment);
    for (i = 0; i < n && rc >= 0; i = k) {
        for (k = i + 1u; k < n && v[k].s == v[i].s; k++)
            ;
        if ((r = put_points(&a->s[v[i].s], &v[i], k - i)) < 0) {
            rc = -1;
            break;
        }
        rc += r;
    }
    free(v);
    sbx_meets_free(&m);
    return rc;
}

int sbx_apt_join(sbx_apt *a, int only)
{
    size_t pairs = 0;
    return sbx_join_pairs(a, only, &pairs);
}

int sbx_join_pairs(sbx_apt *a, int only, size_t *pairs)
{
    int k = 0, r = 0, n = 0, *order;
    sbx_surface *v;
    size_t i;
    if (only >= 0 && (size_t)only >= a->ns)
        return -1;
    if (a->ns == 0)
        return 0;
    /* In an order of their own: where two lines are one on the other, the first
     * decides which points they get, and a file may have them in another order. */
    v = malloc(a->ns * sizeof *v);
    order = malloc(a->ns * sizeof *order);
    if (v == NULL || order == NULL || sbxt_order(a, order) != 0) {
        free(v);
        free(order);
        return -1;
    }
    for (i = 0; i < a->ns; i++) {
        v[i] = a->s[order[i]];
        if (order[i] == only)
            k = (int)i;
    }
    memcpy(a->s, v, a->ns * sizeof *v);
    if (only >= 0)
        only = k;
    for (k = 0; k < JOIN_ROUNDS && (r = join_once(a, only, pairs)) > 0; k++)
        n += r;
    if (r >= 0 && only < 0 && sbx_way_points(a) > SBX_APT_MAX_WAY_POINTS)
        r = SBX_TOO_LARGE;
    for (i = 0; i < a->ns; i++)
        v[order[i]] = a->s[i];
    memcpy(a->s, v, a->ns * sizeof *v);
    free(v);
    free(order);
    return r < 0 ? r : n;
}

/* ---- the points two surfaces have in common -------------------------------- */

/* The point of b nearest to p (in the plane of cos: feet a degree), its distance in *ft. */
static size_t nearest(const sbx_surface *b, sbx_pt p, double *ft)
{
    sbx_plane pl;
    size_t k, best = b->npt;
    double bd = SBX_JOIN_FT;
    sbx_plane_init(&pl, p);
    for (k = 0; k < b->npt; k++) {
        double dy = (b->pt[k].lat - p.lat) * pl.ky;
        sbx_xy q;
        double d;
        if (dy > bd || dy < -bd)
            continue;
        q = sbx_to_xy(&pl, b->pt[k]);
        d = sqrt(q.x * q.x + q.y * q.y);
        if (d < bd || (d <= bd && best == b->npt)) {
            bd = d;
            best = k;
        }
    }
    *ft = bd;
    return best;
}

size_t sbx_surface_joins(const sbx_surface *a, const sbx_surface *b, sbx_join_at *out, size_t cap)
{
    size_t i, n = 0, have = 0;
    for (i = 0; i < a->npt; i++) {
        double ft, back;
        size_t k = nearest(b, a->pt[i], &ft), at;
        if (k >= b->npt)
            continue;
        /* one pair for a place: each is the nearest of its surface to the other */
        if (nearest(a, b->pt[k], &back) != i)
            continue;
        n++;
        for (at = have; at > 0 && out[at - 1u].ft > ft; at--)
            if (at < cap)
                out[at] = out[at - 1u];
        if (at < cap) {
            out[at].ia = i;
            out[at].ib = k;
            out[at].ft = ft;
            if (have < cap)
                have++;
        }
    }
    return n;
}

/* ---- fewer points ---------------------------------------------------------- */

int sbx_simplify(const sbx_xy *p, size_t n, const unsigned char *keep, double ft, unsigned char *drop)
{
    size_t *stack, top = 0, i;
    memset(drop, 0, n);
    if (n < 3)
        return 0;
    if ((stack = malloc(2u * (n + 1u) * sizeof *stack)) == NULL)
        return -1;
    for (i = 1; i + 1u < n; i++)
        drop[i] = 1;
    stack[top++] = 0;
    stack[top++] = n - 1u;
    /* points that stay cut the line into stretches first */
    if (keep != NULL) {
        top = 0;
        for (i = n - 1u;;) {
            size_t k = i - 1u;
            while (k > 0 && !keep[k])
                k--;
            drop[k] = 0;
            stack[top++] = k;
            stack[top++] = i;
            if (k == 0)
                break;
            i = k;
        }
    }
    while (top > 0) {
        size_t b = stack[--top], a = stack[--top], at = 0;
        double worst = ft;
        for (i = a + 1u; i < b; i++) {
            double t, d;
            sbx_xy q;
            d = sbx_seg_near(p[a], p[b], p[i], &t, &q);
            if (d > worst) {
                worst = d;
                at = i;
            }
        }
        if (at == 0)
            continue;
        drop[at] = 0;
        stack[top++] = a;
        stack[top++] = at;
        stack[top++] = at;
        stack[top++] = b;
    }
    free(stack);
    return 0;
}
