/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The geometry of the sweatbox's map: see sbxview.h. */
#include "gui/sbxview.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define EARTH_FT (180.0 / PI * 60.0 * SBV_FT_PER_NM) /* one minute of arc is a nautical mile */

/* ---- the plane ------------------------------------------------------------------------ */

void sbv_plane_at(sbv_plane *p, sbx_pt ref)
{
    p->lat0 = ref.lat;
    p->lon0 = ref.lon;
    p->sin0 = sin(ref.lat * DEG);
    p->cos0 = cos(ref.lat * DEG);
}

sbv_xy sbv_to(const sbv_plane *p, sbx_pt at)
{
    double la = at.lat * DEG, dl = (at.lon - p->lon0) * DEG, sla = sin(la), cla = cos(la), cdl = cos(dl);
    double x = cla * sin(dl), y = p->cos0 * sla - p->sin0 * cla * cdl, z = p->sin0 * sla + p->cos0 * cla * cdl;
    double s = sqrt(x * x + y * y), k = s < 1e-9 ? 1.0 : atan2(s, z) / s;
    sbv_xy r;
    r.x = EARTH_FT * k * x;
    r.y = EARTH_FT * k * y;
    return r;
}

sbx_pt sbv_from(const sbv_plane *p, sbv_xy at)
{
    double d = sqrt(at.x * at.x + at.y * at.y), c = d / EARTH_FT, sc = sin(c), cc = cos(c), sla;
    sbx_pt r;
    if (d < 1e-9) {
        r.lat = p->lat0;
        r.lon = p->lon0;
        return r;
    }
    sla = cc * p->sin0 + at.y * sc * p->cos0 / d;
    r.lat = asin(sla > 1.0 ? 1.0 : sla < -1.0 ? -1.0 : sla) / DEG;
    r.lon = p->lon0 + atan2(at.x * sc, d * p->cos0 * cc - at.y * p->sin0 * sc) / DEG;
    while (r.lon > 180.0)
        r.lon -= 360.0;
    while (r.lon < -180.0)
        r.lon += 360.0;
    return r;
}

/* How far north is turned from up at a place. */
static double turned(const sbv_plane *p, sbx_pt at)
{
    sbx_pt n = at;
    sbv_xy a, b;
    n.lat += at.lat > 89.0 ? -0.001 : 0.001;
    a = sbv_to(p, at);
    b = sbv_to(p, n);
    return at.lat > 89.0 ? atan2(a.x - b.x, a.y - b.y) / DEG : atan2(b.x - a.x, b.y - a.y) / DEG;
}

static double norm(double d)
{
    d = fmod(d, 360.0);
    return d < 0.0 ? d + 360.0 : d;
}

double sbv_heading(const sbv_plane *p, sbx_pt at, double true_deg) { return norm(true_deg + turned(p, at)); }
double sbv_true(const sbv_plane *p, sbx_pt at, double plane_deg) { return norm(plane_deg - turned(p, at)); }

/* ---- the view ------------------------------------------------------------------------- */

void sbv_screen(const sbv_view *v, sbv_xy p, double *x, double *y)
{
    *x = (double)v->x + (double)v->w / 2.0 + (p.x - v->cx) * v->ppf;
    *y = (double)v->y + (double)v->h / 2.0 - (p.y - v->cy) * v->ppf;
}

sbv_xy sbv_world(const sbv_view *v, double x, double y)
{
    sbv_xy r;
    r.x = v->cx + (x - (double)v->x - (double)v->w / 2.0) / v->ppf;
    r.y = v->cy - (y - (double)v->y - (double)v->h / 2.0) / v->ppf;
    return r;
}

static void keep_near(sbv_view *v)
{
    double d = sqrt(v->cx * v->cx + v->cy * v->cy);
    if (d > SBV_FAR_FT) {
        v->cx *= SBV_FAR_FT / d;
        v->cy *= SBV_FAR_FT / d;
    }
}

void sbv_pan(sbv_view *v, double dx, double dy)
{
    v->cx -= dx / v->ppf;
    v->cy += dy / v->ppf;
    keep_near(v);
}

static double clamp_ppf(double p) { return p < SBV_PPF_MIN ? SBV_PPF_MIN : p > SBV_PPF_MAX ? SBV_PPF_MAX : p; }

void sbv_zoom(sbv_view *v, double factor, double ax, double ay)
{
    sbv_xy at = sbv_world(v, ax, ay);
    v->ppf = clamp_ppf(v->ppf * factor);
    v->cx = at.x - (ax - (double)v->x - (double)v->w / 2.0) / v->ppf;
    v->cy = at.y + (ay - (double)v->y - (double)v->h / 2.0) / v->ppf;
    keep_near(v);
}

void sbv_fit(sbv_view *v, sbv_xy lo, sbv_xy hi, double margin)
{
    double w = hi.x - lo.x, h = hi.y - lo.y, aw = (double)v->w - 2.0 * margin, ah = (double)v->h - 2.0 * margin, px, py;
    aw = aw < 20.0 ? 20.0 : aw;
    ah = ah < 20.0 ? 20.0 : ah;
    v->cx = (lo.x + hi.x) / 2.0;
    v->cy = (lo.y + hi.y) / 2.0;
    px = w > 1.0 ? aw / w : 1.0;
    py = h > 1.0 ? ah / h : 1.0;
    v->ppf = clamp_ppf(px < py ? px : py);
    keep_near(v);
}

sbv_bar sbv_scale_bar(double ppf, double most)
{
    static const double feet[] = {1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000};
    static const double miles[] = {0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500};
    sbv_bar b;
    size_t i;
    b.nm = 0;
    b.value = b.ft = feet[0];
    for (i = 0; i < sizeof feet / sizeof feet[0]; i++)
        if (feet[i] * ppf <= most)
            b.value = b.ft = feet[i];
    for (i = 0; i < sizeof miles / sizeof miles[0]; i++)
        if (miles[i] * SBV_FT_PER_NM * ppf <= most) {
            b.nm = 1;
            b.value = miles[i];
            b.ft = miles[i] * SBV_FT_PER_NM;
        }
    b.units = b.ft * ppf;
    return b;
}

/* ---- a plane that moves on ------------------------------------------------------------- */

void sbv_plane_of(sbv_plane *p, sbv_xy (*to)(const void *ud, sbx_pt at), const void *ud, sbx_pt near_it)
{
    int i;
    sbv_plane_at(p, near_it);
    for (i = 0; i < 40; i++) { /* from here the reference is that way: nearly, as north is turned a little */
        sbv_xy at = to(ud, near_it);
        if (hypot(at.x, at.y) < 1e-4)
            return;
        at.x = -at.x;
        at.y = -at.y;
        near_it = sbv_from(p, at);
        sbv_plane_at(p, near_it);
    }
}

#define TURN_FT 10000.0
sbv_turn sbv_turn_of(const sbv_plane *was, const sbv_plane *is)
{
    static const double at[4][2] = {{TURN_FT, 0}, {-TURN_FT, 0}, {0, TURN_FT}, {0, -TURN_FT}};
    sbv_xy q[4];
    sbv_turn t;
    int i;
    for (i = 0; i < 4; i++) {
        q[i].x = at[i][0];
        q[i].y = at[i][1];
        q[i] = sbv_to(is, sbv_from(was, q[i]));
    }
    t.xx = (q[0].x - q[1].x) / (2.0 * TURN_FT);
    t.yx = (q[0].y - q[1].y) / (2.0 * TURN_FT);
    t.xy = (q[2].x - q[3].x) / (2.0 * TURN_FT);
    t.yy = (q[2].y - q[3].y) / (2.0 * TURN_FT);
    q[0].x = q[0].y = 0.0;
    q[0] = sbv_to(is, sbv_from(was, q[0]));
    t.x = q[0].x;
    t.y = q[0].y;
    return t;
}

sbv_xy sbv_turned(const sbv_turn *t, sbv_xy p)
{
    sbv_xy q;
    q.x = t->x + t->xx * p.x + t->xy * p.y;
    q.y = t->y + t->yx * p.x + t->yy * p.y;
    return q;
}

void sbv_move(sbv_view *v, const sbv_plane *was, const sbv_plane *is, double x, double y)
{
    const sbv_xy at = sbv_world(v, x, y), to = sbv_to(is, sbv_from(was, at));
    v->cx += to.x - at.x;
    v->cy += to.y - at.y;
}

static void corner(const sbv_view *v, int i, double *x, double *y)
{
    *x = (double)v->x + (i & 1 ? (double)v->w : 0.0);
    *y = (double)v->y + (i & 2 ? (double)v->h : 0.0);
}

double sbv_shift(const sbv_view *v, const sbv_plane *was, const sbv_plane *is, double x, double y)
{
    sbv_view to = *v;
    double most = 0.0;
    int i;
    sbv_move(&to, was, is, x, y);
    for (i = 0; i < 4; i++) {
        double cx, cy, sx, sy;
        corner(v, i, &cx, &cy);
        sbv_screen(&to, sbv_to(is, sbv_from(was, sbv_world(v, cx, cy))), &sx, &sy);
        most = fmax(most, hypot(sx - cx, sy - cy));
    }
    return most;
}

double sbv_moved(const sbv_view *was, const sbv_view *is)
{
    double most = 0.0;
    int i;
    for (i = 0; i < 4; i++) {
        double cx, cy, sx, sy;
        corner(is, i, &cx, &cy);
        sbv_screen(was, sbv_world(is, cx, cy), &sx, &sy);
        most = fmax(most, hypot(sx - cx, sy - cy));
    }
    return most;
}

#define FOLLOW_FROM 1.5  /* units: less than that is left as it is, so that a map moved about one airport keeps its plane */
#define FOLLOW_PART 0.05 /* of what the map moves anyway, */
#define FOLLOW_MORE 0.25 /* and that much where the reference is so far behind that the map would come to its end */
int sbv_follow(sbv_plane *p, sbv_view *v, double moved, double x, double y, int *on)
{
    const double off = hypot(v->cx, v->cy) / SBV_FAR_FT, late = off < 0.4 ? 0.0 : off > 0.8 ? 1.0 : (off - 0.4) / 0.4,
                 may = moved * (FOLLOW_PART + late * (FOLLOW_MORE - FOLLOW_PART));
    sbv_plane to;
    sbv_xy mid;
    double shift, part;
    if (moved < 0.01)
        return 0;
    mid.x = v->cx;
    mid.y = v->cy;
    sbv_plane_at(&to, sbv_from(p, mid));
    shift = sbv_shift(v, p, &to, x, y);
    if (shift < (*on ? 0.02 : FOLLOW_FROM)) {
        *on = 0;
        return 0;
    }
    part = may >= shift ? 1.0 : may / shift;
    *on = part < 1.0;
    if (part < 1.0) {
        mid.x *= part;
        mid.y *= part;
        sbv_plane_at(&to, sbv_from(p, mid));
    }
    sbv_move(v, p, &to, x, y);
    *p = to;
    return 1;
}

/* ---- lines and areas ------------------------------------------------------------------ */

int sbv_clip(const sbv_box *b, sbv_xy *p, sbv_xy *q)
{
    double t0 = 0.0, t1 = 1.0, dx = q->x - p->x, dy = q->y - p->y, d[4], r[4];
    sbv_xy a = *p;
    int i;
    d[0] = -dx, r[0] = p->x - b->x0;
    d[1] = dx, r[1] = b->x1 - p->x;
    d[2] = -dy, r[2] = p->y - b->y0;
    d[3] = dy, r[3] = b->y1 - p->y;
    for (i = 0; i < 4; i++) {
        double t;
        if (d[i] == 0.0) {
            if (r[i] < 0.0)
                return 0;
            continue;
        }
        t = r[i] / d[i];
        if (d[i] < 0.0) {
            if (t > t1)
                return 0;
            if (t > t0)
                t0 = t;
        } else {
            if (t < t0)
                return 0;
            if (t < t1)
                t1 = t;
        }
    }
    if (t1 < 1.0) {
        q->x = a.x + t1 * dx;
        q->y = a.y + t1 * dy;
    }
    if (t0 > 0.0) {
        p->x = a.x + t0 * dx;
        p->y = a.y + t0 * dy;
    }
    return 1;
}

static double over(const sbv_box *b, int side, sbv_xy p)
{
    return side == 0 ? p.x - b->x0 : side == 1 ? b->x1 - p.x : side == 2 ? p.y - b->y0 : b->y1 - p.y;
}

size_t sbv_clip_poly(const sbv_box *b, const sbv_xy *in, size_t n, sbv_xy *out)
{
    sbv_xy t[SBV_CLIP_MAX];
    size_t i, m = n;
    int side;
    if (n + 4u > SBV_CLIP_MAX)
        return 0;
    memcpy(out, in, n * sizeof *out);
    for (side = 0; side < 4 && m > 0; side++) {
        size_t k = 0;
        memcpy(t, out, m * sizeof *t);
        for (i = 0; i < m; i++) {
            sbv_xy p = t[i], q = t[(i + 1u) % m];
            double a = over(b, side, p), c = over(b, side, q);
            if (a >= 0.0)
                out[k++] = p;
            if ((a >= 0.0) != (c >= 0.0)) {
                double u = a / (a - c);
                out[k].x = p.x + u * (q.x - p.x);
                out[k++].y = p.y + u * (q.y - p.y);
            }
        }
        m = k;
    }
    return m >= 3u ? m : 0u;
}

double sbv_dist(sbv_xy p, sbv_xy a, sbv_xy b, double *t)
{
    double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy, u;
    u = l2 > 0.0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2 : 0.0;
    u = u < 0.0 ? 0.0 : u > 1.0 ? 1.0 : u;
    if (t != NULL)
        *t = u;
    dx = a.x + u * dx - p.x;
    dy = a.y + u * dy - p.y;
    return sqrt(dx * dx + dy * dy);
}

int sbv_inside(const sbv_xy *r, size_t n, sbv_xy p)
{
    size_t i, j;
    int in = 0;
    if (n < 3u)
        return 0;
    for (i = 0, j = n - 1u; i < n; j = i++)
        if ((r[i].y > p.y) != (r[j].y > p.y) && p.x < (r[j].x - r[i].x) * (p.y - r[i].y) / (r[j].y - r[i].y) + r[i].x)
            in = !in;
    return in;
}

/* ---- triangles: ears cut off an outline that its holes were joined to ---- */

typedef struct {
    uint32_t i;          /* the point */
    int prev, next;
    int reflex;
} node;

static double cross(sbv_xy a, sbv_xy b, sbv_xy c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

static int same(sbv_xy a, sbv_xy b) { return a.x == b.x && a.y == b.y; }

static double area(const sbv_xy *pt, size_t from, size_t to)
{
    double s = 0.0;
    size_t i, j;
    for (i = from, j = to - 1u; i < to; j = i++)
        s += pt[j].x * pt[i].y - pt[i].x * pt[j].y;
    return s;
}

/* Ring from..to as a loop of nodes, counter-clockwise when ccw: one of them, or -1. */
static int loop_of(node *nd, int *used, const sbv_xy *pt, size_t from, size_t to, int ccw)
{
    int first = *used, k, rev;
    size_t i, n = to - from;
    if (n < 3u)
        return -1;
    rev = (area(pt, from, to) > 0.0) != ccw;
    for (i = 0; i < n; i++) {
        k = *used;
        nd[k].i = (uint32_t)(rev ? to - 1u - i : from + i);
        if (k > first && same(pt[nd[k].i], pt[nd[k - 1].i]))
            continue; /* said twice */
        nd[k].prev = k - 1;
        nd[k].next = k + 1;
        (*used)++;
    }
    while (*used - first > 1 && same(pt[nd[*used - 1].i], pt[nd[first].i]))
        (*used)--;
    if (*used - first < 3) {
        *used = first;
        return -1;
    }
    nd[first].prev = *used - 1;
    nd[*used - 1].next = first;
    return first;
}

static int in_tri(sbv_xy a, sbv_xy b, sbv_xy c, sbv_xy p)
{
    return cross(a, b, p) >= 0.0 && cross(b, c, p) >= 0.0 && cross(c, a, p) >= 0.0;
}

/* The corner of the loop that sees the hole's corner h (its rightmost). */
static int bridge(const node *nd, const sbv_xy *pt, int start, sbv_xy h)
{
    double bx = HUGE_VAL, best = HUGE_VAL;
    int k = start, at = -1, pick;
    do { /* the first side to the right of it */
        sbv_xy a = pt[nd[k].i], b = pt[nd[nd[k].next].i];
        if (a.y <= h.y && b.y >= h.y && a.y != b.y) { /* the inside is on its left */
            double x = a.x + (h.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (x >= h.x && x < bx) {
                bx = x;
                at = a.x > b.x ? k : nd[k].next;
            }
        }
        k = nd[k].next;
    } while (k != start);
    if (at < 0)
        return -1;
    /* anything between it and that corner is seen instead: the one closest in direction */
    pick = at;
    k = start;
    {
        sbv_xy m = pt[nd[at].i], q;
        int ccw;
        q.x = bx;
        q.y = h.y;
        ccw = cross(h, q, m) >= 0.0;
        do {
            sbv_xy p = pt[nd[k].i];
            if (k != at && p.x >= h.x && (ccw ? in_tri(h, q, m, p) : in_tri(h, m, q, p)) && !same(p, m)) {
                double tan = p.x > h.x ? fabs(p.y - h.y) / (p.x - h.x) : HUGE_VAL;
                if (tan < best && cross(pt[nd[nd[k].prev].i], p, pt[nd[nd[k].next].i]) < 0.0) {
                    best = tan;
                    pick = k;
                }
            }
            k = nd[k].next;
        } while (k != start);
    }
    return pick;
}

typedef struct {
    double x;
    int at;
} hole_at;

static int hole_cmp(const void *a, const void *b)
{
    double x = ((const hole_at *)a)->x, y = ((const hole_at *)b)->x;
    return x > y ? -1 : x < y;
}

static int put_tri(sbv_tris *o, uint32_t a, uint32_t b, uint32_t c)
{
    if (o->n + 3u > o->cap) {
        size_t cap = o->cap ? 2u * o->cap : 384u;
        uint32_t *v = realloc(o->v, cap * sizeof *v);
        if (v == NULL)
            return -1;
        o->v = v;
        o->cap = cap;
    }
    o->v[o->n++] = a;
    o->v[o->n++] = b;
    o->v[o->n++] = c;
    return 0;
}

/* Cut the loop into triangles. */
static int ears(node *nd, const sbv_xy *pt, int at, int left, int *refl, sbv_tris *out)
{
    int k, i, nr = 0, since = 0;
    k = at;
    do {
        nd[k].reflex = cross(pt[nd[nd[k].prev].i], pt[nd[k].i], pt[nd[nd[k].next].i]) <= 0.0;
        if (nd[k].reflex)
            refl[nr++] = k;
        k = nd[k].next;
    } while (k != at);
    while (left > 3) {
        int p = nd[at].prev, n = nd[at].next, ear;
        sbv_xy a = pt[nd[p].i], b = pt[nd[at].i], c = pt[nd[n].i];
        double cr = cross(a, b, c), x0, x1, y0, y1;
        ear = cr > 0.0;
        if (ear) {
            x0 = a.x < b.x ? a.x : b.x, x0 = x0 < c.x ? x0 : c.x;
            x1 = a.x > b.x ? a.x : b.x, x1 = x1 > c.x ? x1 : c.x;
            y0 = a.y < b.y ? a.y : b.y, y0 = y0 < c.y ? y0 : c.y;
            y1 = a.y > b.y ? a.y : b.y, y1 = y1 > c.y ? y1 : c.y;
            for (i = 0; i < nr && ear; i++) {
                int r = refl[i];
                sbv_xy q;
                if (!nd[r].reflex) { /* cut off, or no longer one */
                    refl[i--] = refl[--nr];
                    continue;
                }
                q = pt[nd[r].i];
                if (r == p || r == n || r == at || q.x < x0 || q.x > x1 || q.y < y0 || q.y > y1)
                    continue;
                if (!same(q, a) && !same(q, b) && !same(q, c) && in_tri(a, b, c, q))
                    ear = 0;
            }
        }
        if (!ear && cr != 0.0 && since <= left) {
            at = n;
            since++;
            continue;
        }
        /* an ear; a corner without an area; or nothing goes on (the outline crosses itself): cut it anyway */
        if (cr > 0.0 && put_tri(out, nd[p].i, nd[at].i, nd[n].i) != 0)
            return -1;
        nd[at].reflex = 0;
        nd[p].next = n;
        nd[n].prev = p;
        left--;
        since = 0;
        for (i = 0; i < 2; i++) {
            int e = i == 0 ? p : n, was = nd[e].reflex;
            nd[e].reflex = cross(pt[nd[nd[e].prev].i], pt[nd[e].i], pt[nd[nd[e].next].i]) <= 0.0;
            if (nd[e].reflex && !was)
                refl[nr++] = e;
        }
        at = nd[n].next; /* not the next one: thin fans look bad and are slow */
    }
    {
        int p = nd[at].prev, n = nd[at].next;
        if (cross(pt[nd[p].i], pt[nd[at].i], pt[nd[n].i]) > 0.0)
            return put_tri(out, nd[p].i, nd[at].i, nd[n].i);
    }
    return 0;
}

int sbv_triangulate(const sbv_xy *pt, size_t n, const size_t *ring, size_t nring, sbv_tris *out)
{
    node *nd;
    hole_at *h = NULL;
    int *refl, used = 0, outer, rc = 0, count = 0, k;
    size_t i, nh = 0;
    if (nring == 0 || n < 3u || n > 0x3fffffffu)
        return 0;
    nd = malloc((n + 2u * nring) * sizeof *nd);
    refl = malloc(3u * (n + 2u * nring) * sizeof *refl);
    h = malloc(nring * sizeof *h);
    if (nd == NULL || refl == NULL || h == NULL) {
        rc = -1;
        goto out;
    }
    outer = loop_of(nd, &used, pt, 0, nring > 1u ? ring[1] : n, 1);
    if (outer < 0)
        goto out;
    for (i = 1; i < nring; i++) {
        int at = loop_of(nd, &used, pt, ring[i], i + 1u < nring ? ring[i + 1u] : n, 0), best = at;
        if (at < 0)
            continue;
        for (k = nd[at].next; k != at; k = nd[k].next)
            if (pt[nd[k].i].x > pt[nd[best].i].x)
                best = k;
        h[nh].x = pt[nd[best].i].x;
        h[nh++].at = best;
    }
    if (nh > 1u)
        qsort(h, nh, sizeof *h, hole_cmp);
    for (i = 0; i < nh; i++) { /* there and back again: two more corners */
        int a = bridge(nd, pt, outer, pt[nd[h[i].at].i]), b = h[i].at, a2, b2;
        if (a < 0)
            continue; /* it is not in the outline */
        a2 = used++;
        b2 = used++;
        nd[a2].i = nd[a].i;
        nd[b2].i = nd[b].i;
        nd[a2].next = nd[a].next;
        nd[nd[a].next].prev = a2;
        nd[b2].prev = nd[b].prev;
        nd[nd[b].prev].next = b2;
        nd[a].next = b;
        nd[b].prev = a;
        nd[b2].next = a2;
        nd[a2].prev = b2;
    }
    k = outer;
    do {
        count++;
        k = nd[k].next;
    } while (k != outer);
    rc = ears(nd, pt, outer, count, refl, out);
out:
    free(nd);
    free(refl);
    free(h);
    return rc;
}

int sbv_band_meets(double ax, double ay, double bx, double by, double half, sbv_rect r)
{
    double w = (double)r.w / 2.0, h = (double)r.h / 2.0, cx = (double)r.x + w, cy = (double)r.y + h, dx = bx - ax, dy = by - ay,
           len = hypot(dx, dy), mx = (ax + bx) / 2.0 - cx, my = (ay + by) / 2.0 - cy, u, v;
    u = len > 0.0 ? dx / len : 1.0;
    v = len > 0.0 ? dy / len : 0.0;
    len /= 2.0;
    /* two boxes are apart if they are along a side of one of them */
    return fabs(mx) < w + fabs(u) * len + fabs(v) * half && fabs(my) < h + fabs(v) * len + fabs(u) * half &&
           fabs(mx * u + my * v) < len + fabs(u) * w + fabs(v) * h && fabs(my * u - mx * v) < half + fabs(v) * w + fabs(u) * h;
}

/* ---- placing labels ------------------------------------------------------------------- */

#define ROOM 4.0f /* what a label that did not show needs around it */

void sbv_placer_init(sbv_placer *p) { memset(p, 0, sizeof *p); }

void sbv_placer_free(sbv_placer *p)
{
    free(p->seen);
    free(p->order);
    free(p->cell);
    free(p->line);
    memset(p, 0, sizeof *p);
}

static int seen_cmp(const void *a, const void *b)
{
    uint64_t x = ((const struct sbv_seen *)a)->key, y = ((const struct sbv_seen *)b)->key;
    return x < y ? -1 : x > y;
}

/* What it was in the last frame, NULL: not there. */
static const struct sbv_seen *seen_before(const sbv_placer *p, uint64_t key)
{
    struct sbv_seen k;
    if (p->nseen == 0)
        return NULL;
    k.key = key;
    k.slot = -1;
    k.size = 0;
    return bsearch(&k, p->seen, p->nseen, sizeof *p->seen, seen_cmp);
}

/* Label i of those being placed comes before j: slot holds what it had before. */
static int first(const sbv_label *a, const sbv_label *b)
{
    if (a->prio != b->prio)
        return a->prio > b->prio;
    if ((a->slot >= 0) != (b->slot >= 0))
        return a->slot >= 0;
    return a->key < b->key;
}

static void sift(uint32_t *o, size_t n, size_t i, const sbv_label *l)
{
    for (;;) {
        size_t c = 2u * i + 1u;
        uint32_t t;
        if (c >= n)
            return;
        if (c + 1u < n && first(&l[o[c]], &l[o[c + 1u]]))
            c++;
        if (!first(&l[o[i]], &l[o[c]]))
            return;
        t = o[i];
        o[i] = o[c];
        o[c] = t;
        i = c;
    }
}

static int grow(void **p, size_t *cap, size_t want, size_t each)
{
    void *v;
    size_t n = *cap ? *cap : 64u;
    if (want <= *cap)
        return 0;
    while (n < want)
        n *= 2u;
    v = realloc(*p, n * each);
    if (v == NULL)
        return -1;
    *p = v;
    *cap = n;
    return 0;
}

/* The cells a rectangle reaches into, held within the grid. */
static void cells(const sbv_rect *view, float x, float y, float w, float h, int at[4])
{
    float cw = view->w / SBV_GRID, ch = view->h / SBV_GRID, v[4];
    int i;
    v[0] = (x - view->x) / (cw > 0.0f ? cw : 1.0f);
    v[1] = (y - view->y) / (ch > 0.0f ? ch : 1.0f);
    v[2] = (x + w - view->x) / (cw > 0.0f ? cw : 1.0f);
    v[3] = (y + h - view->y) / (ch > 0.0f ? ch : 1.0f);
    for (i = 0; i < 4; i++)
        at[i] = v[i] > 0.0f ? v[i] < (float)SBV_GRID ? (int)v[i] : SBV_GRID - 1 : 0;
}

static int take(sbv_placer *p, const sbv_rect *view, const sbv_rect *r)
{
    int at[4], x, y;
    if (r->x > view->x + view->w || r->y > view->y + view->h || r->x + r->w < view->x || r->y + r->h < view->y)
        return 0;
    cells(view, r->x, r->y, r->w, r->h, at);
    for (y = at[1]; y <= at[3]; y++)
        for (x = at[0]; x <= at[2]; x++) {
            void *v = p->cell;
            if (grow(&v, &p->cell_cap, p->ncell + 1u, sizeof *p->cell) != 0)
                return -1;
            p->cell = v;
            p->cell[p->ncell].r = *r;
            p->cell[p->ncell].next = p->head[y][x];
            p->head[y][x] = (int32_t)p->ncell++;
        }
    return 0;
}

static int is_free(const sbv_placer *p, const sbv_rect *view, float x, float y, float w, float h)
{
    int at[4], i, j;
    int32_t k;
    cells(view, x, y, w, h, at);
    for (j = at[1]; j <= at[3]; j++)
        for (i = at[0]; i <= at[2]; i++)
            for (k = p->head[j][i]; k >= 0; k = p->cell[k].next) {
                const sbv_rect *t = &p->cell[k].r;
                if (x < t->x + t->w && x + w > t->x && y < t->y + t->h && y + h > t->y)
                    return 0;
            }
    return 1;
}

int sbv_lines_begin(sbv_placer *p, sbv_rect view, double at_x, double at_y)
{
    int w = (int)(view.w / SBV_CELL) + 2, h = (int)(view.h / SBV_CELL) + 2;
    void *v = p->line;
    p->line_w = p->line_h = 0;
    if (!(view.w > 0.0f) || !(view.h > 0.0f) || w > 8192 || h > 8192 || grow(&v, &p->line_cap, (size_t)w * (size_t)h, 1u) != 0)
        return -1;
    p->line = v;
    memset(p->line, 0, (size_t)w * (size_t)h);
    p->line_w = w;
    p->line_h = h;
    at_x = ((double)view.x - at_x) / (double)SBV_CELL;
    at_y = ((double)view.y - at_y) / (double)SBV_CELL;
    if (!(fabs(at_x) < 1e12 && fabs(at_y) < 1e12))
        at_x = at_y = 0.0;
    p->line_x = view.x - (float)(at_x - floor(at_x)) * SBV_CELL; /* the cells move with the map: the same ones are taken wherever it is */
    p->line_y = view.y - (float)(at_y - floor(at_y)) * SBV_CELL;
    return 0;
}

void sbv_lines_add(sbv_placer *p, double x0, double y0, double x1, double y1, double half, int flight)
{
    double lo_x = (double)p->line_x, lo_y = (double)p->line_y, hi_x = lo_x + (double)((float)p->line_w * SBV_CELL),
           hi_y = lo_y + (double)((float)p->line_h * SBV_CELL), len, k, t0 = 0.0, t1 = 1.0, d[2], o[2], lo[2], hi[2];
    int i, n;
    if (p->line_w == 0 || !(fabs(x0) < 1e9 && fabs(y0) < 1e9 && fabs(x1) < 1e9 && fabs(y1) < 1e9))
        return;
    /* only the part in the view */
    d[0] = x1 - x0, d[1] = y1 - y0, o[0] = x0, o[1] = y0;
    lo[0] = lo_x - half, lo[1] = lo_y - half, hi[0] = hi_x + half, hi[1] = hi_y + half;
    for (i = 0; i < 2; i++) {
        double a, b;
        if (fabs(d[i]) < 1e-9) {
            if (o[i] < lo[i] || o[i] > hi[i])
                return;
            continue;
        }
        a = (lo[i] - o[i]) / d[i];
        b = (hi[i] - o[i]) / d[i];
        t0 = fmax(t0, fmin(a, b));
        t1 = fmin(t1, fmax(a, b));
    }
    if (t0 > t1)
        return;
    len = hypot(d[0], d[1]) * (t1 - t0);
    n = 1 + (int)(len / ((double)SBV_CELL * 0.7));
    for (i = 0; i <= n; i++) {
        double x, y;
        int c[4], j, m;
        k = t0 + (t1 - t0) * i / n;
        x = x0 + d[0] * k - lo_x;
        y = y0 + d[1] * k - lo_y;
        c[0] = (int)floor((x - half) / (double)SBV_CELL);
        c[1] = (int)floor((y - half) / (double)SBV_CELL);
        c[2] = (int)floor((x + half) / (double)SBV_CELL);
        c[3] = (int)floor((y + half) / (double)SBV_CELL);
        for (m = c[1] < 0 ? 0 : c[1]; m <= c[3] && m < p->line_h; m++)
            for (j = c[0] < 0 ? 0 : c[0]; j <= c[2] && j < p->line_w; j++)
                p->line[(size_t)m * (size_t)p->line_w + (size_t)j] |= flight ? 1u : 2u;
    }
}

int sbv_lines_in(const sbv_placer *p, sbv_rect r, int any)
{
    int x0, y0, x1, y1, x, y;
    unsigned what = any ? 3u : 1u;
    if (p->line_w == 0)
        return 0;
    x0 = (int)floorf((r.x - p->line_x) / SBV_CELL);
    y0 = (int)floorf((r.y - p->line_y) / SBV_CELL);
    x1 = (int)floorf((r.x + r.w - p->line_x) / SBV_CELL);
    y1 = (int)floorf((r.y + r.h - p->line_y) / SBV_CELL);
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= p->line_w ? p->line_w - 1 : x1;
    y1 = y1 >= p->line_h ? p->line_h - 1 : y1;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (p->line[(size_t)y * (size_t)p->line_w + (size_t)x] & what)
                return 1;
    return 0;
}

int sbv_is_free(const sbv_placer *p, sbv_rect view, sbv_rect r)
{
    return r.x >= view.x && r.y >= view.y && r.x + r.w <= view.x + view.w && r.y + r.h <= view.y + view.h &&
           is_free(p, &view, r.x, r.y, r.w, r.h) && !sbv_lines_in(p, r, 0);
}

/* Label a in one of its sizes and places. */
static sbv_rect rect_of(const sbv_label *a, int size, int slot)
{
    sbv_rect r;
    r.x = size == 0 ? a->place[slot].x : a->less[size - 1].place[slot].x;
    r.y = size == 0 ? a->place[slot].y : a->less[size - 1].place[slot].y;
    r.w = size == 0 ? a->w : a->less[size - 1].w;
    r.h = size == 0 ? a->h : a->less[size - 1].h;
    return r;
}

/* May it be there? spare: with so much room around it. any: beside all lines. */
static int fits(const sbv_placer *p, const sbv_rect *view, const sbv_label *a, int size, int slot, float spare, int any)
{
    sbv_rect r = rect_of(a, size, slot);
    if (r.x < view->x || r.y < view->y || r.x + r.w > view->x + view->w || r.y + r.h > view->y + view->h)
        return 0;
    if (a->lines != SBV_LINES_ANY && sbv_lines_in(p, r, any))
        return 0;
    return is_free(p, view, r.x - spare, r.y - spare, r.w + 2.0f * spare, r.h + 2.0f * spare);
}

/* The first of its places that will do in one size: 1, or 0. */
static int find_place(const sbv_placer *p, const sbv_rect *view, sbv_label *a, int size, float spare)
{
    int any, k;
    for (any = a->lines == SBV_LINES_AVOID; any >= 0; any--)
        for (k = 0; k < a->nplace; k++) {
            int s = a->ordered ? a->order[k] : k;
            if (s < a->nplace && fits(p, view, a, size, s, spare, any)) {
                a->slot = s;
                a->size = size;
                return 1;
            }
        }
    return 0;
}

/* All labels in their order. 0, or -1 (no memory). */
static int place_all(sbv_placer *p, sbv_label *l, size_t n, const sbv_rect *view, const sbv_rect *keep, size_t nkeep)
{
    size_t i;
    memset(p->head, 0xff, sizeof p->head);
    p->ncell = 0;
    for (i = 0; i < nkeep; i++)
        if (take(p, view, &keep[i]) != 0)
            return -1;
    for (i = 0; i < n; i++) {
        sbv_label *a = &l[p->order[i]];
        const struct sbv_seen *was = seen_before(p, a->key);
        int had = was != NULL && was->slot < a->nplace, k, got = a->fixed != 0;
        const int size = !had ? 0 : was->size < a->nless ? was->size : a->nless; /* it may have had more of them */
        a->slot = got ? 0 : -1;
        a->size = 0;
        for (k = 0; had && a->stays && !got && k <= a->nless; k++)
            if (fits(p, view, a, k, was->slot, 0.0f, 0)) {
                a->slot = was->slot;
                a->size = k;
                got = 1;
            }
        /* more in it than before only with room to spare, else it would come and go; in the place that it has, if that will do */
        for (k = 0; had && !got && k < size; k++) {
            if (fits(p, view, a, k, was->slot, 3.0f * ROOM, 0)) {
                a->slot = was->slot;
                a->size = k;
                got = 1;
            } else
                got = find_place(p, view, a, k, 3.0f * ROOM);
        }
        if (had && !got && fits(p, view, a, size, was->slot, 0.0f, 0)) {
            a->slot = was->slot;
            a->size = size;
            got = 1;
        }
        for (k = 0; k <= a->nless && !got; k++)
            got = find_place(p, view, a, k, ROOM);
        if (!got && a->lines == SBV_LINES_RATHER) {
            a->lines = SBV_LINES_ANY;
            if (had && fits(p, view, a, size, was->slot, 0.0f, 0)) {
                a->slot = was->slot;
                a->size = size;
                got = 1;
            }
            for (k = 0; k <= a->nless && !got; k++)
                got = find_place(p, view, a, k, ROOM);
            a->lines = SBV_LINES_RATHER;
        }
        if (got) {
            sbv_rect r = rect_of(a, a->size, a->slot);
            if (take(p, view, &r) != 0)
                return -1;
        }
    }
    return 0;
}

void sbv_place(sbv_placer *p, sbv_label *l, size_t n, sbv_rect view, const sbv_rect *keep, size_t nkeep)
{
    size_t i;
    void *v;
    int bad;
    v = p->order;
    bad = grow(&v, &p->order_cap, n, sizeof *p->order);
    p->order = v;
    for (i = 0; i < n && !bad; i++) {
        l[i].slot = seen_before(p, l[i].key) != NULL ? 0 : -1;
        p->order[i] = (uint32_t)i;
    }
    if (!bad) {
        /* heap sort, the last first: stays quick for any input, needs no context */
        for (i = n / 2u; i-- > 0;)
            sift(p->order, n, i, l);
        for (i = n; i > 1u; i--) {
            uint32_t t = p->order[0];
            p->order[0] = p->order[i - 1u];
            p->order[i - 1u] = t;
            sift(p->order, i - 1u, 0, l);
        }
        bad = place_all(p, l, n, &view, keep, nkeep);
    }
    v = p->seen;
    if (bad || grow(&v, &p->cap, n, sizeof *p->seen) != 0) {
        for (i = 0; i < n; i++)
            l[i].slot = -1;
        p->nseen = 0;
        return;
    }
    p->seen = v;
    p->nseen = 0;
    for (i = 0; i < n; i++)
        if (l[i].slot >= 0) {
            p->seen[p->nseen].key = l[i].key;
            p->seen[p->nseen].size = (int8_t)l[i].size;
            p->seen[p->nseen++].slot = (int8_t)l[i].slot;
        }
    if (p->nseen > 1u)
        qsort(p->seen, p->nseen, sizeof *p->seen, seen_cmp);
}
