/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The ground under a great circle: where the path runs in the grid, and the
 * search for the few points of it that decide the diffraction loss.
 *
 * The ground is a surface over the points of the grid, which are the middles
 * of its cells: straight along the lines that join them, and the path takes its
 * heights where it crosses those lines, of rows and of columns. So it changes
 * steadily with where the ends are; were it the height of the cell below, half
 * the signal could come or go with one step across the edge of a cell.
 *
 * The points wanted are maxima over the profile (the steepest slope from each
 * end, or the closest approach to the line of sight), so most of a path never
 * needs a look: a node's highest cell, put at the most favourable place of the
 * stretch it covers, bounds everything in it, for no point is higher than the
 * cells around it. The course is divided into stretches of 2^level lines, and
 * those that are left into finer ones, down to blocks; then lines are read. The
 * result is that of a look at every point, to the last bit. */
#include <math.h>

#include "radio/internal.h"

#if defined(__clang__) /* one result on every processor; gcc does so with -std=c99 */
#pragma STDC FP_CONTRACT OFF
#endif

#ifdef RADIO_STATS /* tests/bench/bench_radio.c */
extern unsigned long radio_stat_nodes, radio_stat_cells, radio_stat_boxes, radio_stat_parts;
#define COUNT(what, n) (radio_stat_##what += (unsigned long)(n))
#else
#define COUNT(what, n) ((void)0)
#endif

#define PI 3.14159265358979323846
#define BB TERRAIN_BLOCK_BITS
#define BULGE (0.5 / RADIO_AE_M) /* the earth stands d1 * d2 * BULGE above the chord */

/* ---- the course --------------------------------------------------------------- */

/* Sine and cosine of a binary angle: Taylor series on an eighth of a turn,
 * off by less than 1e-12. One result on every platform, and faster than libm. */
static void sin_cos(uint32_t angle, double *s, double *c)
{
    uint32_t turn = angle + 0x20000000u; /* the quarter nearest, then what is left of it */
    int32_t left = (int32_t)(turn & 0x3fffffffu) - 0x20000000;
    double x = left * (PI / 2147483648.0), x2 = x * x, sn, cs;
    sn = x * (1.0 + x2 * (-1.0 / 6 + x2 * (1.0 / 120 + x2 * (-1.0 / 5040 + x2 * (1.0 / 362880 +
         x2 * (-1.0 / 39916800 + x2 * (1.0 / 6227020800.0)))))));
    cs = 1.0 + x2 * (-0.5 + x2 * (1.0 / 24 + x2 * (-1.0 / 720 + x2 * (1.0 / 40320 +
         x2 * (-1.0 / 3628800 + x2 * (1.0 / 479001600.0))))));
    switch (turn >> 30) {
    case 0: *s = sn; *c = cs; break;
    case 1: *s = cs; *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}

static void knot_axes(radio_knot *k, double sin_lat, double cos_lat, double sin_lon, double cos_lon)
{
    k->x = cos_lat * cos_lon;
    k->y = cos_lat * sin_lon;
    k->z = sin_lat;
    k->nx = -sin_lat * cos_lon;
    k->ny = -sin_lat * sin_lon;
    k->nz = cos_lat;
    k->ex = -sin_lon;
    k->ey = cos_lon;
    k->cos_lat = cos_lat;
}

void radio_knot_at(radio_knot *k, uint32_t lat, uint32_t lon, unsigned bits)
{
    double sin_lat, cos_lat, sin_lon, cos_lon, cell = (double)(1u << bits) / 4294967296.0;
    if (lat > 0x80000000u)
        lat = 0x80000000u;
    sin_cos(lat, &cos_lat, &sin_lat); /* a quarter turn below the latitude */
    sin_cos(lon, &sin_lon, &cos_lon);
    knot_axes(k, -sin_lat, cos_lat > 0.0 ? cos_lat : 0.0, sin_lon, cos_lon);
    k->row = lat * cell;
    k->col = lon * cell;
}

/* A point of the course at an angle from a, for the courses that need more
 * than one piece. */
static void knot_on(radio_knot *k, const radio_course *c, double at, unsigned bits)
{
    double tx, ty, tz, s = sin(at), co = cos(at), x, y, z, cos_lat, norm, turn = (double)(1u << bits) / (2.0 * PI), lon;
    tx = (c->b.x - c->a.x * c->cos_angle) / c->sin_angle;
    ty = (c->b.y - c->a.y * c->cos_angle) / c->sin_angle;
    tz = (c->b.z - c->a.z * c->cos_angle) / c->sin_angle;
    x = c->a.x * co + tx * s;
    y = c->a.y * co + ty * s;
    z = c->a.z * co + tz * s;
    cos_lat = sqrt(x * x + y * y);
    norm = 1.0 / sqrt(cos_lat * cos_lat + z * z);
    if (cos_lat > 1e-12)
        knot_axes(k, z * norm, cos_lat * norm, y / cos_lat, x / cos_lat);
    else
        knot_axes(k, z > 0.0 ? 1.0 : -1.0, 0.0, 0.0, 1.0);
    lon = atan2(k->ex == 0.0 && k->ey == 0.0 ? 0.0 : -k->ex, k->ey);
    k->row = (atan2(z, cos_lat) + 0.5 * PI) * turn;
    k->col = (lon < 0.0 ? lon + 2.0 * PI : lon) * turn;
}

void radio_course_between(radio_course *c, const radio_knot *a, const radio_knot *b)
{
    double dx = b->x - a->x, dy = b->y - a->y, dz = b->z - a->z;
    double c2 = dx * dx + dy * dy + dz * dz, chord;
    c->a = *a;
    c->b = *b;
    c2 = c2 < 4.0 ? c2 : 4.0;
    chord = sqrt(c2);
    /* twice the arc sine of half the chord; the series is good to 1e-11 */
    if (c2 < 0.12)
        c->angle = chord * (1.0 + c2 * (1.0 / 24 + c2 * (3.0 / 640 + c2 * (5.0 / 7168 + c2 * (35.0 / 294912 +
                   c2 * (63.0 / 2883584))))));
    else
        c->angle = 2.0 * asin(0.5 * chord);
    c->sin_angle = chord * sqrt(1.0 - 0.25 * c2);
    c->cos_angle = 1.0 - 0.5 * c2;
    c->length = c->angle * RADIO_EARTH_M;
    c->whole = 0;
}

/* ---- pieces ------------------------------------------------------------------- */

/* Longest piece, radians over the cosine of its latitude furthest from the
 * equator. The cubics then leave the great circle by less than 180 m: the
 * error is under 74 km * (length / cos lat)^4. Next to a pole, where that would
 * make pieces ever shorter, they end at PIECE_MIN and are straight lines on
 * the map, off by a quarter of that at worst. */
#define PIECE_MAX 0.222
#define PIECE_MIN 0.003

static double more(double a, double b) { return a > b ? a : b; }
static double less(double a, double b) { return a < b ? a : b; }
static double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static double poly(const double c[4], double k) { return c[0] + k * (c[1] + k * (c[2] + k * c[3])); }

/* Hermite cubic through y0, y0 + dy with slopes m0, m1, over 0 .. 1. */
static void hermite(double out[4], double y0, double dy, double m0, double m1)
{
    out[0] = y0;
    out[1] = m0;
    out[2] = 3.0 * dy - 2.0 * m0 - m1;
    out[3] = m0 + m1 - 2.0 * dy;
}

/* The same in k, which is 0 at x and grows by 1 as that does by per. */
static void in_lines(double c[4], double x, double per)
{
    double c2 = c[2] + 3.0 * x * c[3], c1 = c[1] + x * (c[2] + c2);
    c[0] = poly(c, x);
    c[1] = c1 * per;
    c[2] = c2 * (per * per);
    c[3] *= per * per * per;
}

/* How far a cubic leaves a chord over k: under this times k^2, for f'' k^2 / 8
 * is the most, and here f'' is a line. */
static double bend_of(const double c[4], double lo, double hi)
{
    return 0.25 * more(fabs(c[2] + 3.0 * c[3] * lo), fabs(c[2] + 3.0 * c[3] * hi));
}

/* The place at metres d from a, close to k, where a line is per metres on. */
static double place_of(const radio_piece *p, double d, double k, double per)
{
    k -= (poly(p->d, k) - d) * per;
    return k - (poly(p->d, k) - d) * per;
}

/* Between knots that lie angle apart, near enough for one cubic. */
static void piece_between(const terrain *t, const radio_knot *a, const radio_knot *b, double angle, double sin_angle,
                          double from, double length, radio_piece *p)
{
    const double cols = (double)t->cols, turn = cols * (0.5 / PI), cell_m = RADIO_EARTH_M / turn;
    const double len = angle * RADIO_EARTH_M;
    double scale = turn * angle / sin_angle, mr0, mr1, mc0, mc1, dr, dc, du, dv, mu0, mu1, mv0, mv1, u0, v0, per, end, margin, start;
    /* The direction at each end, along its north and east axes, in cells per piece. */
    mr0 = (b->x * a->nx + b->y * a->ny + b->z * a->nz) * scale;
    mr1 = -(a->x * b->nx + a->y * b->ny + a->z * b->nz) * scale;
    mc0 = (b->x * a->ex + b->y * a->ey) * scale / (a->cos_lat + 1e-9);
    mc1 = -(a->x * b->ex + a->y * b->ey) * scale / (b->cos_lat + 1e-9);
    dr = b->row - a->row;
    dc = b->col - a->col;
    dc -= dc > 0.5 * cols ? cols : dc < -0.5 * cols ? -cols : 0.0;
    /* Lines are what it crosses at the steeper angle where that is flattest. */
    p->rows = mr0 * mr1 >= mc0 * mc1;
    du = p->rows ? dr : dc;
    mu0 = p->rows ? mr0 : mc0;
    mu1 = p->rows ? mr1 : mc1;
    if (mu0 * du <= 0.0 || mu1 * du <= 0.0 || fabs(du) < 0.25 * more(fabs(mu0), fabs(mu1)) ||
        (len <= PIECE_MIN * RADIO_EARTH_M && a->cos_lat + b->cos_lat < 0.1)) { /* next to a pole: straight on the map */
        p->rows = fabs(dr) >= fabs(dc);
        mr0 = mr1 = dr;
        mc0 = mc1 = dc;
        mu0 = mu1 = du = p->rows ? dr : dc;
    }
    dv = p->rows ? dc : dr;
    mv0 = p->rows ? mc0 : mr0;
    mv1 = p->rows ? mc1 : mr1;
    hermite(p->row, a->row, dr, mr0, mr1);
    hermite(p->col, a->col, dc, mc0, mc1);
    p->from = from;
    p->len = len;
    p->lo = 1.0;
    p->hi = 0.0;
    end = fabs(du);
    if (end < 1e-9)
        return;
    u0 = (p->rows ? a->row : a->col) - 0.5 + cols;
    v0 = (p->rows ? a->col : a->row) - 0.5 + cols;

    /* Columns are close together near a pole: every 2nd will do there, or 4th. */
    p->stride = 1;
    for (margin = 4.0 * len / cell_m + 2.0; !p->rows && end > margin * p->stride;)
        p->stride *= 2;
    p->line0 = (int32_t)(u0 / p->stride) * p->stride; /* the one before, or the one after below */
    p->step = p->stride;
    if (du < 0.0)
        p->step = -p->stride;
    else
        p->line0 += p->line0 < u0 ? p->stride : 0;
    per = 1.0 / end;
    start = fabs(p->line0 - u0) * per;
    mu0 = 1.0 / mu0;
    mu1 = 1.0 / mu1;
    hermite(p->v, v0, dv, mv0 * mu0 * du, mv1 * mu1 * du);
    hermite(p->d, from, len, len * mu0 * du, len * mu1 * du);
    per *= p->stride;
    in_lines(p->v, start, per);
    in_lines(p->d, start, per);

    /* where ground counts */
    margin = RADIO_END_CELLS * cell_m;
    p->beg = -fabs(p->line0 - u0) / p->stride;
    p->end = p->beg + end / p->stride;
    p->bend_v = bend_of(p->v, p->beg, p->end);
    p->bend_d = bend_of(p->d, p->beg, p->end);
    p->lo = p->beg;
    p->hi = p->end;
    p->cut_lo = from < margin;
    p->cut_hi = from + len > length - margin;
    if (p->cut_lo) {
        double slope = 1.0 / (len * fabs(mu0) * p->stride);
        p->lo = from + len > margin ? less(place_of(p, margin, p->beg + (margin - from) * slope, slope), p->end) : p->end + 1.0;
    }
    if (p->cut_hi) {
        double slope = 1.0 / (len * fabs(mu1) * p->stride);
        margin = length - margin;
        p->hi = from < margin ? more(place_of(p, margin, p->end - (from + len - margin) * slope, slope), p->beg) : p->beg - 1.0;
    }
    p->first = (int32_t)ceil(p->lo);
    p->last = (int32_t)floor(p->hi);
}

const radio_piece *radio_course_piece(radio_course *c, const terrain *t, double *at)
{
    radio_knot a, b;
    double cos_low, len, left;
    if (c->whole) {
        left = *at;
        *at = c->angle;
        return left == 0.0 ? &c->piece : NULL;
    }
    cos_low = less(c->a.cos_lat, c->b.cos_lat);
    if (*at == 0.0 && c->angle <= PIECE_MAX * cos_low) {
        if (c->sin_angle <= 0.0)
            return NULL;
        piece_between(t, &c->a, &c->b, c->angle, c->sin_angle, 0.0, c->length, &c->piece);
        c->whole = 1;
        *at = c->angle;
        return &c->piece;
    }
    left = c->angle - *at;
    if (left <= 1e-9 || c->sin_angle < 1e-9) /* at the antipode every way is as good: none is looked at */
        return NULL;
    knot_on(&a, c, *at, t->bits);
    /* the cosine falls by no more than the length */
    len = more(a.cos_lat * (PIECE_MAX / (1.0 + PIECE_MAX)), PIECE_MIN);
    if (len < left) {
        knot_on(&b, c, *at + len, t->bits);
    } else {
        len = left;
        b = c->b;
    }
    piece_between(t, &a, &b, len, sin(len), *at * RADIO_EARTH_M, c->length, &c->piece);
    *at += len;
    return &c->piece;
}

/* ---- cells ---------------------------------------------------------------------- */

/* The block that was read last. */
typedef struct {
    uint32_t row, col;
    terrain_block b;
} held_block;

static const held_block NONE = {UINT32_MAX, UINT32_MAX, {0, 0, 0, NULL}};

static inline int32_t cell_of(const terrain *t, held_block *h, uint32_t row, uint32_t col)
{
    if (((row >> BB ^ h->row) | (col >> BB ^ h->col)) != 0) {
        h->row = row >> BB;
        h->col = col >> BB;
        terrain_block_at(t, h->row, h->col, &h->b);
    }
    return terrain_block_cell(&h->b, row & 15u, col & 15u);
}

/* Rows as radio_piece counts them; beyond a pole is the last one before it. */
static inline uint32_t row_of(const terrain *t, int32_t i)
{
    i -= (int32_t)t->cols;
    i = i > 0 ? i : 0;
    return (uint32_t)i < t->rows ? (uint32_t)i : t->rows - 1u;
}

/* The cell on a line, line being u and the place on it v. */
static inline int32_t on_line(const terrain *t, held_block *h, int rows, int32_t u, int32_t v)
{
    return cell_of(t, h, row_of(t, rows ? u : v), (uint32_t)(rows ? v : u) & (t->cols - 1u));
}

/* ---- search ------------------------------------------------------------------- */

/* What the profile is held against: the line of sight, over the earth's bulge
 * or without it. */
typedef struct {
    double grow;  /* its slope at a, turned round */
    double bulge; /* BULGE or 0 */
    double low;   /* where it comes nearest to the ground */
    int bare;     /* without: it is ta, tb and top that are looked for */
} sight;

/* The part of a piece from line k0 to line k1 and on to the lines next to
 * them, or to where the ground ceases to count. */
typedef struct {
    int32_t k0, k1, h; /* no cell there is higher than h */
    double d0, d1;
} stretch;

/* A point of the profile. What is at sea level does not count: the caller's
 * smooth earth has it. The greatest is the greatest in whatever order points
 * come, to the last bit. */
static void point(radio_profile *o, const sight *s, double d, double h)
{
    double far = o->length - d, e = (h - o->ha) + d * (s->grow - d * s->bulge), bare = e - d * far * BULGE;
    if (h <= 0.0)
        return;
    if (s->bare) {
        bare = e;
    } else if (!o->over && e < 0.0) {
        o->q = less(e * e / (d * far), o->q);
        return;
    } else {
        o->over = 1;
        o->sa = more(e / d, o->sa);
        o->sb = more(e / far, o->sb);
    }
    o->top = more(bare, o->top);
    o->ta = more(bare / d, o->ta);
    o->tb = more(bare / far, o->tb);
}

/* A place on a piece. */
typedef struct {
    double k, v, d;
} place;

static inline place place_at(const radio_piece *p, double k)
{
    place x;
    x.k = k;
    x.v = poly(p->v, k);
    x.d = poly(p->d, k);
    return x;
}

/* Where the path goes over from one cell to the next along the lines, between
 * two places on it: there it crosses a line of the other kind. */
static void crossings(const terrain *t, const radio_piece *p, const place *a, const place *b, const sight *s, radio_profile *o)
{
    double va = a->v, vb = b->v;
    int32_t i = (int32_t)less(va, vb) + 1, last = (int32_t)more(va, vb);
    held_block h = NONE;
    for (; i <= last; i++) {
        double part = (i - va) / (vb - va), u = p->line0 + p->step * (a->k + part * (b->k - a->k));
        int32_t at = (int32_t)u, h0 = on_line(t, &h, p->rows, at, i), h1 = on_line(t, &h, p->rows, at + 1, i);
        point(o, s, a->d + part * (b->d - a->d), h0 + (u - at) * (h1 - h0));
    }
}

/* On the surface through the four points around. */
static void at_end(const terrain *t, const radio_piece *p, const place *a, const sight *s, radio_profile *o)
{
    double u = p->line0 + p->step * a->k, h0, h1;
    int32_t i = (int32_t)u, j = (int32_t)a->v, c0, c1;
    held_block h = NONE;
    c0 = on_line(t, &h, p->rows, i, j);
    c1 = on_line(t, &h, p->rows, i, j + 1);
    h0 = c0 + (a->v - j) * (c1 - c0);
    c0 = on_line(t, &h, p->rows, i + 1, j);
    c1 = on_line(t, &h, p->rows, i + 1, j + 1);
    h1 = c0 + (a->v - j) * (c1 - c0);
    point(o, s, a->d, h0 + (u - i) * (h1 - h0));
}

/* Whether ground up to height h between d0 and d1 cannot change the result. */
static inline int out_of_the_way(const radio_profile *o, const sight *s, double h, double d0, double d1)
{
    double d = less(more(s->low, d0), d1), e = (h - o->ha) + d * (s->grow - d * s->bulge), far = o->length - d1;
    if (s->bare)
        return (h <= 0.0) | ((e <= o->top) & (e <= o->ta * d0) & (e <= o->tb * far));
    if (!o->over) {
        d = less(more(0.5 * o->length, d0), d1);
        return (h <= 0.0) | ((e < 0.0) & (e * e >= o->q * (d * (o->length - d))));
    }
    return (h <= 0.0) | ((e <= o->sa * d0) & (e <= o->sb * far));
}

/* A block that lines of a stretch cross, and how to find the cell v on line u
 * in it: at bit (u << across | v << along) * width. */
typedef struct {
    int32_t i, base, step;
    uint32_t width, mask, across, along;
    const uint8_t *cells;
} side_block;

static void next_block(const terrain *t, const radio_piece *p, side_block *x, int32_t u, int32_t v)
{
    static const uint8_t none[1] = {0};
    uint32_t row = row_of(t, p->rows ? u : v), col = (uint32_t)(p->rows ? v : u) & (t->cols - 1u);
    terrain_block b;
    terrain_block_at(t, row >> BB, col >> BB, &b);
    x->i = v >> BB;
    x->base = b.base;
    x->step = b.step;
    x->width = b.width;
    x->mask = (1u << b.width) - 1u;
    x->across = p->rows ? BB : 0;
    x->along = p->rows ? 0 : BB;
    x->cells = b.width != 0 ? b.cells : none;
}

static inline int32_t cell_in(const side_block *x, uint32_t line, int32_t v)
{
    uint32_t bit = (line << x->across | ((uint32_t)v & 15u) << x->along) * x->width;
    return x->base + x->step * (int32_t)((uint32_t)(x->cells[bit >> 3] >> (bit & 7u)) & x->mask);
}

#define GROUP 4

/* Lines next to each other, from the one before the first on: where the path
 * crosses them, and the cells on either side of it there. */
typedef struct {
    double v[GROUP + 1], d[GROUP + 1];
    int32_t at[GROUP + 1], a[GROUP + 1], b[GROUP + 1];
} lines;

static inline void read_line(const terrain *t, const radio_piece *p, side_block held[2], int32_t u, int32_t least, int32_t most,
                             lines *y, int32_t i)
{
    int32_t v0 = y->at[i], v1 = v0 + 1;
    v0 = v0 < least ? least : v0 > most ? most : v0;
    v1 = v1 < least ? least : v1 > most ? most : v1;
    if (v0 >> BB != held[0].i)
        next_block(t, p, &held[0], u, v0);
    if (v1 >> BB != held[1].i)
        next_block(t, p, &held[1], u, v1);
    y->a[i] = cell_in(&held[0], (uint32_t)u & 15u, v0);
    y->b[i] = cell_in(&held[1], (uint32_t)u & 15u, v1);
}

/* The points on lines 1 to n, and those on the way to each from the one before. */
static void take_lines(const terrain *t, const radio_piece *p, int32_t k0, int32_t n, const lines *y, const sight *s, radio_profile *o)
{
    int32_t i;
    for (i = 1; i <= n; i++) {
        int32_t step = y->at[i] - y->at[i - 1];
        if (p->stride == 1 && (step == 1 || step == -1)) { /* as crossings() has it */
            double part = ((step > 0 ? y->at[i] : y->at[i - 1]) - y->v[i - 1]) / (y->v[i] - y->v[i - 1]);
            int32_t h0 = step > 0 ? y->b[i - 1] : y->a[i - 1], h1 = step > 0 ? y->a[i] : y->b[i];
            point(o, s, y->d[i - 1] + part * (y->d[i] - y->d[i - 1]), h0 + part * (h1 - h0));
        } else if (step != 0) {
            place a = place_at(p, k0 + i - 2.0), b = place_at(p, k0 + i - 1.0);
            crossings(t, p, &a, &b, s, o);
        }
        point(o, s, y->d[i], y->a[i] + (y->v[i] - y->at[i]) * (y->b[i] - y->a[i]));
    }
}

/* Every point of a stretch, whose lines are in one row or column of blocks,
 * that may change the result. */
static void search_lines(const terrain *t, const radio_piece *p, const sight *s, const stretch *x, radio_profile *o)
{
    const double v0 = p->v[0], v1 = p->v[1], v2 = p->v[2], v3 = p->v[3];
    const double d0 = p->d[0], d1 = p->d[1], d2 = p->d[2], d3 = p->d[3];
    /* Rows end at the poles: beyond is the last one before it. */
    const int32_t least = p->rows ? 0 : (int32_t)t->cols, most = p->rows ? INT32_MAX : (int32_t)(t->cols + t->rows) - 1;
    side_block held[2];
    place a = place_at(p, x->k0 > p->first ? x->k0 - 1.0 : p->lo), b;
    lines y;
    int32_t k, i, n = 0, high;
    held[0].i = held[1].i = INT32_MAX;
    if (x->k0 == p->first && p->cut_lo)
        at_end(t, p, &a, s, o);
    if (x->k0 > x->k1) { /* between two lines */
        b = place_at(p, p->hi);
        crossings(t, p, &a, &b, s, o);
        if (p->cut_hi)
            at_end(t, p, &b, s, o);
        return;
    }
    y.v[0] = a.v;
    y.d[0] = a.d;
    y.at[0] = -1; /* cells not read */
    for (k = x->k0; k <= x->k1; k += GROUP) {
        double q[GROUP];
        n = x->k1 - k + 1 < GROUP ? x->k1 - k + 1 : GROUP;
        for (i = 0; i < GROUP; i++)
            q[i] = k + i;
        for (i = 0; i < GROUP; i++)
            y.v[i + 1] = v0 + q[i] * (v1 + q[i] * (v2 + q[i] * v3));
        for (i = 0; i < GROUP; i++)
            y.d[i + 1] = d0 + q[i] * (d1 + q[i] * (d2 + q[i] * d3));
        if (out_of_the_way(o, s, x->h, y.d[0], y.d[n])) {
            y.at[0] = -1;
        } else {
            COUNT(cells, n);
            high = 0;
            if (y.at[0] < 0 && k > x->k0) {
                y.at[0] = (int32_t)y.v[0];
                read_line(t, p, held, p->line0 + (k - 1) * p->step, least, most, &y, 0);
            }
            for (i = 1; i <= n; i++) {
                y.at[i] = (int32_t)y.v[i];
                read_line(t, p, held, p->line0 + (k + i - 1) * p->step, least, most, &y, i);
                high = y.a[i] > high ? y.a[i] : high;
                high = y.b[i] > high ? y.b[i] : high;
            }
            if (y.at[0] < 0) { /* the line before is another stretch's */
                if ((int32_t)a.v != y.at[1]) {
                    b.k = k;
                    b.v = y.v[1];
                    b.d = y.d[1];
                    crossings(t, p, &a, &b, s, o);
                }
                y.v[0] = y.v[1];
                y.d[0] = y.d[1];
                y.at[0] = y.at[1];
                y.a[0] = y.a[1];
                y.b[0] = y.b[1];
            }
            high = y.a[0] > high ? y.a[0] : high;
            high = y.b[0] > high ? y.b[0] : high;
            for (i = 1; i <= n; i++) { /* more than one cell on: there are others between */
                int32_t on = y.at[i] - y.at[i - 1];
                high = p->stride != 1 || on * on > 1 ? x->h : high;
            }
            if (!out_of_the_way(o, s, high, y.d[0], y.d[n]))
                take_lines(t, p, k, n, &y, s, o);
            y.at[0] = y.at[n];
            y.a[0] = y.a[n];
            y.b[0] = y.b[n];
        }
        y.v[0] = y.v[n];
        y.d[0] = y.d[n];
    }
    /* and on to the one after */
    b = place_at(p, x->k1 < p->last ? x->k1 + 1.0 : p->hi);
    if ((int32_t)b.v != (int32_t)y.v[0]) {
        a.k = x->k1;
        a.v = y.v[0];
        a.d = y.d[0];
        crossings(t, p, &a, &b, s, o);
    }
    if (x->k1 == p->last && p->cut_hi)
        at_end(t, p, &b, s, o);
}

/* x from line k0 to k1: the metres, and the highest cell or something higher,
 * from nodes of 2^level cells. */
static inline void measure(const terrain *t, const radio_piece *p, unsigned level, stretch *x)
{
    double k0 = x->k0 > p->first ? x->k0 - 1.0 : p->lo, k1 = x->k1 < p->last ? x->k1 + 1.0 : p->hi;
    double a = poly(p->v, k0), b = poly(p->v, k1), bend = p->bend_v * (k1 - k0) * (k1 - k0);
    /* Of the ground between this stretch and the next, half is the next's: a
     * point there is no higher than the higher of the two, and both are held
     * against all of the way between. But next to an end there is no next. */
    int32_t u0 = p->line0 + (x->k0 - (x->k0 == p->first)) * p->step, u1 = p->line0 + (x->k1 + (x->k1 == p->last)) * p->step;
    int32_t v0 = (int32_t)(less(a, b) - bend), v1 = (int32_t)(more(a, b) + bend) + 1, swap = p->step < 0 ? u0 ^ u1 : 0;
    uint32_t r0, r1, c0, c1, mask = t->cols - 1u;
    COUNT(nodes, 1);
    x->d0 = poly(p->d, k0);
    x->d1 = poly(p->d, k1);
    u0 ^= swap;
    u1 ^= swap;
    r0 = row_of(t, p->rows ? u0 : v0);
    r1 = row_of(t, p->rows ? u1 : v1);
    c0 = (uint32_t)(p->rows ? v0 : u0);
    c1 = (uint32_t)(p->rows ? v1 : u1);
    while ((((r1 >> level) - (r0 >> level)) | ((c1 >> level) - (c0 >> level))) > 1u && level < t->top)
        level++;
    if ((c1 >> level) - (c0 >> level) > 1u)
        x->h = t->highest;
    else
        x->h = terrain_highest_of(t, level, r0 >> level, r1 >> level, (c0 & mask) >> level, (c1 & mask) >> level);
}

/* Leaves out the lines at both ends of a stretch where its ground is out of
 * the way. 0 when it is so everywhere. */
static int trim(const radio_profile *o, const sight *s, const radio_piece *p, stretch *x)
{
    double room = o->ha - x->h, d0 = 0.0, d1 = o->length, stray = p->bend_d * (p->end - p->beg) * (p->end - p->beg);
    double per = (p->end - p->beg) / p->len;
    int32_t k0, k1;
    if (s->bare) {
        double cut = s->grow != 0.0 ? room / s->grow : 0.0;
        if (room >= 0.0 && s->grow * o->length <= room)
            return 0;
        if (s->grow > 0.0)
            d0 = cut;
        else if (s->grow < 0.0)
            d1 = cut;
    } else {
        double disc;
        if (!o->over)
            room -= 0.5 * o->length * sqrt(o->q); /* d1 * d2 is never more than length^2 / 4 */
        disc = s->grow * s->grow - 4.0 * BULGE * room;
        if (disc < 0.0)
            return 0;
        disc = sqrt(disc);
        d0 = (s->grow - disc) * RADIO_AE_M;
        d1 = (s->grow + disc) * RADIO_AE_M;
    }
    d0 = p->beg + (clamp(d0, 0.0, o->length) - p->from - stray) * per;
    d1 = p->beg + (clamp(d1, 0.0, o->length) - p->from + stray) * per;
    if (d1 < p->lo || d0 > p->hi)
        return 0;
    d0 = more(d0, p->beg);
    d1 = less(d1, p->end);
    k0 = (int32_t)floor(d0); /* the line before, and the one after */
    k1 = (int32_t)floor(d1) + 1;
    k1 = k1 < x->k0 ? x->k0 : k1;
    k0 = k0 > x->k1 ? x->k1 : k0;
    x->k0 = x->k0 > k0 ? x->k0 : k0;
    x->k1 = x->k1 < k1 ? x->k1 : k1;
    return 1;
}

/* Their cells lie anywhere in a file of many megabytes, so all that will be
 * read is asked for before the first of it is. */
static void ask(const terrain *t, const radio_piece *p, int32_t k, int cells)
{
    int32_t u = p->line0 + k * p->step, v = (int32_t)poly(p->v, k);
    uint32_t row = row_of(t, p->rows ? u : v), col = (uint32_t)(p->rows ? v : u) & (t->cols - 1u);
    terrain_block b;
    if (!cells) {
        const terrain_tile_entry *e = terrain_tile_at(t, BB, row >> BB, col >> BB);
        if (e->off != 0)
            RADIO_PREFETCH(terrain_index_at(t, e, row >> BB, col >> BB));
        return;
    }
    terrain_block_at(t, row >> BB, col >> BB, &b);
    if (b.width != 0)
        RADIO_PREFETCH(b.cells + (((row & 15u) << BB | (col & 15u)) * b.width >> 3));
}

/* Enough for every block along the longest piece of a grid of 16 bits. */
#define STRETCHES 160
#define FIRST_LOOK 12 /* nodes to begin with */

/* The course from line k0 to k1 in nodes of a level, one stretch after the
 * other from x + n on. */
static inline int divide(const terrain *t, const radio_piece *p, unsigned level, int32_t k0, int32_t k1, stretch *x, int n)
{
    const int32_t side = ((int32_t)1 << level) - 1, way = p->step > 0 ? side : 0;
    while (k0 <= k1 && n < STRETCHES) {
        int32_t left = ((p->line0 + k0 * p->step) & side) ^ way, end = k0 + (p->stride == 1 ? left : left / p->stride);
        x[n].k0 = k0;
        x[n].k1 = end < k1 ? end : k1;
        k0 = x[n].k1 + 1;
        measure(t, p, level, &x[n++]);
    }
    return n;
}

/* Those that may change the result. All of a level has been measured by now:
 * where it goes in memory would otherwise wait for what the one before had to say. */
static inline int keep(const radio_profile *o, const sight *s, stretch *x, int n)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        x[m] = x[i];
        m += !out_of_the_way(o, s, x[i].h, x[i].d0, x[i].d1);
    }
    return m;
}

static void search_piece(const terrain *t, const radio_piece *p, const sight *s, radio_profile *o)
{
    unsigned level = BB;
    stretch x[2][STRETCHES + 1], all;
    int n, i, first = 0, now = 0;
    double most = -1e300;
    if (p->lo > p->hi)
        return;
    all.k0 = p->first;
    all.k1 = p->last;
    if (all.k0 > all.k1) { /* between two lines */
        search_lines(t, p, s, &all, o);
        return;
    }
    measure(t, p, level, &all);
    if (all.h == 0 || !trim(o, s, p, &all))
        return;
    while (((all.k1 - all.k0) * p->stride) >> level >= FIRST_LOOK && level < t->top)
        level++;
    n = keep(o, s, x[0], divide(t, p, level, all.k0, all.k1, x[0], 0));
    for (; level > BB; now = !now) {
        int m = 0;
        level--;
        for (i = 0; i < n; i++)
            m = divide(t, p, level, x[now][i].k0, x[now][i].k1, x[!now], m);
        n = keep(o, s, x[!now], m);
    }
    if (n == 0)
        return;
    if (n > 1) {
        /* The highest over the line of sight first, for its place: it may do away with the rest. */
        for (i = 0; i < n; i++) {
            const stretch *y = &x[now][i];
            double d = 0.5 * (y->d0 + y->d1), e = (y->h - o->ha) + d * (s->grow - d * s->bulge);
            double size = e * fabs(e) / (d * (o->length - d));
            if (size > most) {
                most = size;
                first = i;
            }
            ask(t, p, (y->k0 + y->k1) >> 1, 0);
        }
        for (i = 0; i < n; i++) {
            ask(t, p, x[now][i].k0, 1);
            ask(t, p, x[now][i].k1, 1);
        }
    }
    search_lines(t, p, s, &x[now][first], o);
    for (i = 0; i < n; i++)
        if (i != first && !out_of_the_way(o, s, x[now][i].h, x[now][i].d0, x[now][i].d1))
            search_lines(t, p, s, &x[now][i], o);
}

void radio_profile_search(const terrain *t, radio_course *c, radio_profile *p)
{
    const radio_piece *piece;
    double at = 0.0;
    sight s;
    s.grow = p->length * BULGE - (p->hb - p->ha) / p->length;
    s.bulge = BULGE;
    s.low = s.grow * RADIO_AE_M;
    s.bare = 0;
    while ((piece = radio_course_piece(c, t, &at)) != NULL)
        search_piece(t, piece, &s, p);
}

void radio_profile_top(const terrain *t, radio_course *c, radio_profile *p)
{
    const radio_piece *piece;
    double at = 0.0;
    sight s;
    s.grow = -(p->hb - p->ha) / p->length;
    s.bulge = 0.0;
    s.low = s.grow > 0.0 ? p->length : 0.0;
    s.bare = 1;
    while ((piece = radio_course_piece(c, t, &at)) != NULL)
        search_piece(t, piece, &s, p);
}

/* ---- the smooth surface --------------------------------------------------------- */

#define FIT_POINTS 16
#define FIT_CELLS 8.0 /* so many from one point to the next and nodes stand for the ground, not cells */
#define FIT_EVEN 0.1  /* one level of nodes goes over into the next in the last tenth before it */

/* The mean heights of nodes, or the cells' own, evenly from the middle of one to the next. */
static double ground_near(const terrain *t, unsigned level, double row, double col)
{
    double per = 1.0 / (double)(1u << level), r = row * per + 0.5, c = col * per + 0.5, f, g, h0, h1;
    uint32_t r1 = (uint32_t)r, c1 = (uint32_t)c, r0 = r1 - (r1 > 0), c0;
    uint32_t mask = (t->cols - 1u) >> level, most = (t->rows - 1u) >> level;
    int32_t h[4];
    f = r - r1;
    g = c - c1;
    r1 = r1 < most ? r1 : most;
    c0 = (c1 - 1u) & mask;
    c1 &= mask;
    if (level < BB) {
        held_block b = NONE;
        h[0] = cell_of(t, &b, r0, c0);
        h[1] = cell_of(t, &b, r0, c1);
        h[3] = cell_of(t, &b, r1, c1);
        h[2] = cell_of(t, &b, r1, c0);
    } else {
        unsigned up = level < TERRAIN_TILE_BITS ? TERRAIN_TILE_BITS - level : 0;
        const terrain_tile_entry *e = up > 0 && ((r0 ^ r1) | (c0 ^ c1)) >> up == 0 ? terrain_tile_at(t, level, r0, c0) : NULL;
        if (e != NULL && e->off == 0)
            return e->node.mean;
        if (e != NULL) {
            const uint8_t *a = terrain_node_in(t, e, level, r0, c0) + 2, *b = terrain_node_in(t, e, level, r1, c0) + 2;
            h[0] = terrain_high(a);
            h[1] = terrain_high(a + 4);
            h[2] = terrain_high(b);
            h[3] = terrain_high(b + 4);
        } else {
            h[0] = terrain_node_at(t, level, r0, c0).mean;
            h[1] = terrain_node_at(t, level, r0, c1).mean;
            h[2] = terrain_node_at(t, level, r1, c0).mean;
            h[3] = terrain_node_at(t, level, r1, c1).mean;
        }
    }
    h0 = h[0] + g * (h[1] - h[0]);
    h1 = h[2] + g * (h[3] - h[2]);
    return h0 + f * (h1 - h0);
}

/* Places on a course, evenly from one to the next, each in the middle of its part. */
static void places(const terrain *t, radio_course *c, unsigned n, double *row, double *col)
{
    const radio_piece *p;
    double at = 0.0, per = c->length / n;
    unsigned i = 0;
    while (i < n && (p = radio_course_piece(c, t, &at)) != NULL)
        for (; i < n; i++) {
            double part = ((i + 0.5) * per - p->from) / p->len;
            if (part > 1.0 && at < c->angle)
                break;
            row[i] = clamp(poly(p->row, part), 0.0, (double)t->rows);
            col[i] = poly(p->col, part) + (double)t->cols;
        }
    for (; i < n; i++) { /* none on a course to the antipode */
        row[i] = c->a.row;
        col[i] = c->a.col;
    }
}

void radio_profile_fit(const terrain *t, radio_course *c, double *at_a, double *at_b, double *sea)
{
    double row[FIT_POINTS], col[FIT_POINTS], i0 = 0.0, i1 = 0.0, dry = 0.0, wide, full, over = 0.0;
    unsigned level = 0, next = BB, i;
    /* cells from one point to the next */
    wide = fabs(c->b.col - c->a.col);
    wide = wide < 0.5 * t->cols ? wide : t->cols - wide;
    wide = fmax(wide, fabs(c->b.row - c->a.row)) * (1.0 / FIT_POINTS);
    for (full = FIT_CELLS; wide > full && level < t->top; full *= 2.0) {
        level = next;
        next = level + 1u;
    }
    if (wide > full * (1.0 - FIT_EVEN) && level < t->top)
        over = (wide - full * (1.0 - FIT_EVEN)) / (full * FIT_EVEN);
    places(t, c, FIT_POINTS, row, col);
    for (i = 0; i < FIT_POINTS; i++) {
        double h = ground_near(t, level, row[i], col[i]);
        if (over > 0.0)
            h += over * (ground_near(t, next, row[i], col[i]) - h);
        i0 += h;
        i1 += h * (i + 0.5);
        dry += h < 1.0 ? h : 1.0;
    }
    i0 *= 1.0 / FIT_POINTS;
    i1 *= 1.0 / (FIT_POINTS * FIT_POINTS);
    *at_a = 4.0 * i0 - 6.0 * i1;
    *at_b = 6.0 * i1 - 2.0 * i0;
    *sea = clamp(1.0 - dry * (1.0 / FIT_POINTS), 0.0, 1.0);
}

#define SEA_POINTS 32

double radio_sea_share(const terrain *t, radio_course *c)
{
    double row[SEA_POINTS], col[SEA_POINTS], dry = 0.0;
    unsigned i;
    places(t, c, SEA_POINTS, row, col);
    for (i = 0; i < SEA_POINTS; i++) {
        double h = ground_near(t, 0, row[i], col[i]);
        dry += h < 1.0 ? h : 1.0;
    }
    return clamp(1.0 - dry * (1.0 / SEA_POINTS), 0.0, 1.0);
}

double radio_lowest_near(const terrain *t, const radio_knot *k)
{
    double r = clamp(k->row, 0.0, (double)t->rows) + 0.5, c = k->col + 0.5 + t->cols, f, g, h0, h1;
    int32_t row = (int32_t)r, h[4][4], i, j;
    uint32_t col = (uint32_t)c, mask = t->cols - 1u;
    f = r - row;
    g = c - col;
    /* the cells around the four that are nearest: rows and columns -2 .. 1 */
    if (row >= 2 && ((row - 2) ^ (row + 1)) >> BB == 0 && ((col - 2u) ^ (col + 1u)) >> BB == 0) {
        terrain_block b;
        terrain_block_at(t, (uint32_t)row >> BB, (col & mask) >> BB, &b);
        if (b.width == 0)
            return b.base;
        for (i = 0; i < 4; i++) {
            uint32_t bit = ((((uint32_t)row + (uint32_t)i - 2u) & 15u) << BB | ((col - 2u) & 15u)) * b.width;
            for (j = 0; j < 4; j++, bit += b.width)
                h[i][j] = (int32_t)((uint32_t)(b.cells[bit >> 3] >> (bit & 7u)) & ((1u << b.width) - 1u)) * b.step + b.base;
        }
    } else {
        for (j = 0; j < 4; j++) {
            held_block b = NONE;
            for (i = 0; i < 4; i++) {
                int32_t at = row + i - 2;
                uint32_t line = at < 0 ? 0u : (uint32_t)at < t->rows ? (uint32_t)at : t->rows - 1u;
                h[i][j] = cell_of(t, &b, line, (col + (uint32_t)j - 2u) & mask);
            }
        }
    }
    for (i = 0; i < 4; i++) { /* of three in a row, twice */
        int32_t mid = h[i][1] < h[i][2] ? h[i][1] : h[i][2];
        h[i][0] = h[i][0] < mid ? h[i][0] : mid;
        h[i][1] = h[i][3] < mid ? h[i][3] : mid;
    }
    for (j = 0; j < 2; j++) { /* and in a column */
        int32_t mid = h[1][j] < h[2][j] ? h[1][j] : h[2][j];
        h[0][j] = h[0][j] < mid ? h[0][j] : mid;
        h[1][j] = h[3][j] < mid ? h[3][j] : mid;
    }
    h0 = h[0][0] + g * (h[0][1] - h[0][0]);
    h1 = h[1][0] + g * (h[1][1] - h[1][0]);
    return h0 + f * (h1 - h0);
}

double radio_mean_near(const terrain *t, uint32_t lat, uint32_t lon)
{
    double cell = t->cols * (1.0 / 4294967296.0);
    return ground_near(t, BB, (lat < 0x80000000u ? lat : 0x80000000u) * cell, lon * cell + t->cols);
}

/* ---- far above the ground --------------------------------------------------------- */

/* The highest of the nodes that hold a box of cells: four, of a level where
 * they are no smaller than the box. */
static int32_t box_max(const terrain *t, uint32_t r0, uint32_t r1, uint32_t c0, uint32_t c1)
{
    uint32_t span = r1 - r0 > c1 - c0 ? r1 - r0 : c1 - c0, mask;
    unsigned level = BB;
#if defined(CPU_X86) || defined(CPU_NEON)
    level = 32u - (unsigned)__builtin_clz(span | ((1u << BB) - 1u));
#else
    while (span >> level != 0)
        level++;
#endif
    level = level < t->top ? level : t->top;
    mask = (t->cols - 1u) >> level;
    r0 >>= level;
    r1 >>= level;
    c0 = c0 >> level & mask;
    c1 = c1 >> level & mask;
    return terrain_highest_of(t, level, r0, r1, c0, c1);
}

int radio_over_all(const terrain *t, const radio_wave *w, const radio_ray *y)
{
    const uint32_t polar = 0x07000000u; /* 10 degrees from a pole */
    const unsigned shift = 32u - t->bits;
    uint32_t south = y->lat1 < y->lat2 ? y->lat1 : y->lat2, north = y->lat1 < y->lat2 ? y->lat2 : y->lat1;
    uint32_t wide = y->lon2 - y->lon1, west = wide < 0x80000000u ? y->lon1 : y->lon2, bow, c0, last = t->rows - 1u, i;
    double p1 = y->h1 - y->ground1, p2 = y->h2 - y->ground2, room, grow, far, cosine, stray, row1, rows, col1, cols;
    int32_t h;
    wide = wide < 0x80000000u ? wide : 0u - wide;
    if (wide > 0x28000000u || south < polar || north > 0x80000000u - polar)
        return 0;
    /* The box around both ends holds the great circle, but for its bow
     * towards the pole: with the ends on one parallel, wide apart, it leaves
     * that by asin(tan^2(wide / 4)) at most, which is under 1.05 wide^2 / 16
     * up to a radian. And a cell more all around, as the samples are not quite
     * on the circle. */
    bow = (uint32_t)(((uint64_t)wide * wide >> 32) * 27024u >> 16);
    c0 = (west >> shift) - 1u + t->cols;
    i = (north + bow + (1u << shift)) >> shift;
    h = box_max(t, (south - bow - (1u << shift)) >> shift, i < last ? i : last, c0, c0 + (wide >> shift) + 3u);
    if (y->clear > h) {
        COUNT(boxes, 1);
        return 1;
    }

    /* The line is lower than that ground only for a part of the way in the
     * middle, if at all. What is the highest ground there? But the smooth
     * surface is one of all of the path. */
    room = RADIO_NU_CLEAR * sqrt(0.125 * w->length * y->length);
    if ((y->h1 < y->h2 ? y->h1 : y->h2) - room <= h ||
        radio_least_height(w, y->length, p1 < p2 ? p1 : p2, p1 < p2 ? p2 : p1) <= 0.0)
        return 0;
    /* A place found by going straight on the map is off by angle^2 / 8 times
     * the second derivative of latitude or longitude along the circle: under
     * 1 / cos^2 of the latitude, and 1 - x^2 / 2 is under the cosine. */
    far = ((north > 0x80000000u - south ? north : 0x80000000u - south) - 0x40000000u + bow) * (PI / 2147483648.0);
    cosine = 1.0 - 0.5 * far * far;
    if (cosine < 0.2)
        return 0;
    far = y->length / RADIO_EARTH_M / cosine;
    stray = far * far * (0.125 / (2.0 * PI)) * t->cols + 1.0;
    row1 = y->lat1 * (1.0 / 4294967296.0) * t->cols;
    rows = ((double)y->lat2 - (double)y->lat1) * (1.0 / 4294967296.0) * t->cols;
    col1 = y->lon1 * (1.0 / 4294967296.0) * t->cols + t->cols;
    cols = (y->lon1 == west ? 1.0 : -1.0) * wide * (1.0 / 4294967296.0) * t->cols;
    grow = y->length * BULGE - (y->h2 - y->h1) / y->length;
    for (i = 0; i < 4; i++) {
        double disc = grow * grow - 4.0 * BULGE * (y->h1 - room - h), a, b, r0, r1;
        int32_t less;
        if (disc < 0.0) {
            COUNT(parts, 1);
            return 1;
        }
        disc = sqrt(disc);
        a = (grow - disc) * (RADIO_AE_M / y->length);
        b = (grow + disc) * (RADIO_AE_M / y->length);
        a = clamp(a, 0.0, 1.0);
        b = clamp(b, 0.0, 1.0);
        r0 = clamp((rows > 0.0 ? row1 + a * rows : row1 + b * rows) - stray, 0.0, last);
        r1 = clamp((rows > 0.0 ? row1 + b * rows : row1 + a * rows) + stray, 0.0, last);
        less = box_max(t, (uint32_t)r0, (uint32_t)r1, (uint32_t)((cols > 0.0 ? col1 + a * cols : col1 + b * cols) - stray),
                       (uint32_t)((cols > 0.0 ? col1 + b * cols : col1 + a * cols) + stray));
        if (less >= h)
            return 0;
        h = less;
    }
    return 0;
}
