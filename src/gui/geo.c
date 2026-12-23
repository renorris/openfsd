/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's base map (geo.h). */
#include "gui/geo.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define NM_PER_RAD (180.0 / PI * 60.0)
#define MAX_SETS 64u
#define MIN_STEP_PX 1.0 /* points closer than this to the last one kept are dropped */
#define EDGE_PX 2.0     /* lines are clipped this far outside the viewport */

/* ---- reading ------------------------------------------------------------------------ */

typedef struct {
    const unsigned char *p, *end;
    int err;
} rd;

static uint64_t rd_var(rd *r)
{
    uint64_t v = 0;
    unsigned s = 0;
    while (r->p < r->end && s <= 63u) {
        unsigned b = *r->p++;
        v |= (uint64_t)(b & 0x7Fu) << s;
        if ((b & 0x80u) == 0)
            return v;
        s += 7u;
    }
    r->err = 1;
    return 0;
}

static int64_t unzig(uint64_t v) { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1u); }

static size_t chunks_of(uint64_t npts) { return (size_t)((npts - 2u) / (GG_CHUNK - 1u) + 1u); }

/* One pass over the data. Without fill it checks the data and counts
 * points and chunks into g; with fill it writes them (g's arrays sized by
 * the first pass). */
static int parse(gg_map *g, const unsigned char *data, size_t len, int fill)
{
    static const unsigned char magic[8] = {'O', 'F', 'G', 'E', 'O', '1', '\n', 0};
    rd r;
    uint64_t quant, nsets, s;
    size_t np = 0, nc = 0;
    int last_level = 0, l;
    int seen[GG_LEVELS + 1];
    if (len < sizeof magic || memcmp(data, magic, sizeof magic) != 0)
        return -1;
    r.p = data + sizeof magic;
    r.end = data + len;
    r.err = 0;
    quant = rd_var(&r);
    nsets = rd_var(&r);
    if (r.err || quant == 0 || quant > 10000000u || nsets > MAX_SETS)
        return -1;
    memset(seen, 0, sizeof seen);
    for (s = 0; s < nsets; s++) {
        uint64_t nlines, i;
        int level, kind;
        if (r.end - r.p < 2)
            return -1;
        level = r.p[0];
        kind = r.p[1];
        r.p += 2;
        if (level >= GG_LEVELS || kind > GG_BORDER || level < last_level)
            return -1;
        last_level = level;
        for (l = 0; l <= level; l++)
            if (!seen[l]) {
                seen[l] = 1;
                if (fill)
                    g->lv[l] = nc;
            }
        nlines = rd_var(&r);
        if (r.err || nlines > (uint64_t)(r.end - r.p))
            return -1;
        for (i = 0; i < nlines; i++) {
            uint64_t npts = rd_var(&r), j;
            int64_t la = 0, lo = 0;
            size_t first = np, c, nch;
            /* every point takes two bytes at least */
            if (r.err || npts < 2u || npts > (uint64_t)(r.end - r.p) / 2u || npts > (uint64_t)UINT32_MAX - np)
                return -1;
            for (j = 0; j < npts; j++) {
                int64_t dla = unzig(rd_var(&r)), dlo = unzig(rd_var(&r));
                if (r.err || dla > (int64_t)(360u * quant) || dla < -(int64_t)(360u * quant) ||
                    dlo > (int64_t)(360u * quant) || dlo < -(int64_t)(360u * quant))
                    return -1;
                la += dla;
                lo += dlo;
                if (la > (int64_t)(90u * quant) || la < -(int64_t)(90u * quant) || lo > (int64_t)(180u * quant) ||
                    lo < -(int64_t)(180u * quant))
                    return -1;
                if (fill) {
                    double p = (double)la / (double)quant * DEG, q = (double)lo / (double)quant * DEG;
                    float *o = g->xyz + 3u * (np + (size_t)j);
                    o[0] = (float)(cos(p) * cos(q));
                    o[1] = (float)(cos(p) * sin(q));
                    o[2] = (float)sin(p);
                }
            }
            nch = chunks_of(npts);
            if (fill) {
                for (c = 0; c < nch; c++) {
                    gg_chunk *k = &g->ch[nc + c];
                    size_t a = first + c * (GG_CHUNK - 1u), rest = (size_t)npts - c * (GG_CHUNK - 1u);
                    k->first = (uint32_t)a;
                    k->n = (uint16_t)(rest < GG_CHUNK ? rest : GG_CHUNK);
                    k->kind = (uint8_t)kind;
                }
                g->lv_pts[level] += (size_t)npts;
            }
            np += (size_t)npts;
            nc += nch;
        }
    }
    if (r.p != r.end)
        return -1;
    if (fill) {
        for (l = 0; l <= GG_LEVELS; l++)
            if (!seen[l])
                g->lv[l] = nc;
    } else {
        g->npts = np;
        g->nch = nc;
    }
    return 0;
}

/* A chunk's cap: the normalised mean of its points, out to the farthest. */
static void chunk_cap(const gg_map *g, gg_chunk *k)
{
    const float *p = g->xyz + 3u * k->first;
    double x = 0, y = 0, z = 0, m, lo = 1.0;
    unsigned i;
    for (i = 0; i < k->n; i++) {
        x += p[3u * i];
        y += p[3u * i + 1u];
        z += p[3u * i + 2u];
    }
    m = sqrt(x * x + y * y + z * z);
    if (m < 1e-9) {
        x = p[0];
        y = p[1];
        z = p[2];
        m = 1.0;
    }
    x /= m;
    y /= m;
    z /= m;
    for (i = 0; i < k->n; i++) {
        double d = x * p[3u * i] + y * p[3u * i + 1u] + z * p[3u * i + 2u];
        if (d < lo)
            lo = d;
    }
    lo -= 1e-6; /* float points */
    if (lo < -1.0)
        lo = -1.0;
    k->cx = (float)x;
    k->cy = (float)y;
    k->cz = (float)z;
    k->cos_r = (float)lo;
    k->sin_r = (float)sqrt(1.0 - lo * lo);
}

int gg_load(gg_map *g, const unsigned char *data, size_t len)
{
    size_t i;
    memset(g, 0, sizeof *g);
    if (data == NULL || parse(g, data, len, 0) != 0)
        goto fail;
    if (g->npts == 0 || g->npts > (size_t)-1 / (3u * sizeof(float)) || g->nch > (size_t)-1 / sizeof(gg_chunk))
        goto fail;
    g->xyz = malloc(g->npts * 3u * sizeof(float));
    g->ch = malloc(g->nch * sizeof(gg_chunk));
    if (g->xyz == NULL || g->ch == NULL || parse(g, data, len, 1) != 0)
        goto fail;
    for (i = 0; i < g->nch; i++)
        chunk_cap(g, &g->ch[i]);
    return 0;
fail:
    gg_free(g);
    return -1;
}

void gg_free(gg_map *g)
{
    free(g->xyz);
    free(g->ch);
    memset(g, 0, sizeof *g);
}

int gg_level(double ppnm)
{
    /* Natural Earth's scales: 1:110m points lie some 15 nm apart (with the
     * 0.25-degree split), 1:50m 2 to 4 nm, 1:10m under 1 nm. A level takes
     * over when the coarser one's corners grow past a few pixels. */
    return ppnm < 0.15 ? 0 : ppnm < 1.5 ? 1 : 2;
}

/* ---- drawing ------------------------------------------------------------------------ */

typedef struct {
    double c[3], e[3], n[3]; /* view centre, east and north there */
    double k, ox, oy;        /* pixels per unit, the centre on screen */
    double x0, y0, x1, y1;   /* clip rectangle */
    gg_line_fn fn;
    void *ctx;
    int kind;
    float buf[2u * (GG_CHUNK + 2u)];
    int nbuf;
    size_t out;
} drawer;

static void flush(drawer *d)
{
    if (d->nbuf >= 2) {
        d->fn(d->ctx, d->kind, d->buf, d->nbuf);
        d->out += (size_t)d->nbuf;
    }
    d->nbuf = 0;
}

static void push(drawer *d, double x, double y)
{
    if (d->nbuf == (int)(sizeof d->buf / sizeof d->buf[0] / 2u)) {
        float lx = d->buf[2 * d->nbuf - 2], ly = d->buf[2 * d->nbuf - 1];
        flush(d);
        d->buf[0] = lx;
        d->buf[1] = ly;
        d->nbuf = 1;
    }
    d->buf[2 * d->nbuf] = (float)x;
    d->buf[2 * d->nbuf + 1] = (float)y;
    d->nbuf++;
}

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void screen(const drawer *d, const double *p, double *x, double *y)
{
    *x = d->ox + d->k * dot3(p, d->e);
    *y = d->oy - d->k * dot3(p, d->n);
}

/* Liang-Barsky: the part of (x0,y0)-(x1,y1) in the clip rectangle. 0 when
 * none; *cut0, *cut1 say whether an end moved. */
static int clip(const drawer *d, double *ax, double *ay, double *bx, double *by, int *cut0, int *cut1)
{
    double dx = *bx - *ax, dy = *by - *ay, t0 = 0.0, t1 = 1.0;
    double p[4], q[4];
    int i;
    p[0] = -dx;
    q[0] = *ax - d->x0;
    p[1] = dx;
    q[1] = d->x1 - *ax;
    p[2] = -dy;
    q[2] = *ay - d->y0;
    p[3] = dy;
    q[3] = d->y1 - *ay;
    for (i = 0; i < 4; i++) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0)
                return 0;
        } else {
            double t = q[i] / p[i];
            if (p[i] < 0.0) {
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
    }
    *cut0 = t0 > 0.0;
    *cut1 = t1 < 1.0;
    *bx = *ax + dx * t1;
    *by = *ay + dy * t1;
    *ax = *ax + dx * t0;
    *ay = *ay + dy * t0;
    return 1;
}

static void draw_chunk(drawer *d, const float *pts, unsigned n)
{
    double prev[3], pd = 0.0, px = 0.0, py = 0.0;
    int open = 0; /* the buffer ends at prev's screen point */
    unsigned i;
    for (i = 0; i < n; i++) {
        double p[3], dep, sx = 0.0, sy = 0.0, a[3], b[3], ax, ay, bx, by;
        int cut_a = 0, cut_b = 0, c0, c1;
        p[0] = pts[3u * i];
        p[1] = pts[3u * i + 1u];
        p[2] = pts[3u * i + 2u];
        dep = dot3(p, d->c);
        if (dep >= 0.0)
            screen(d, p, &sx, &sy);
        if (i == 0) {
            memcpy(prev, p, sizeof prev);
            pd = dep;
            px = sx;
            py = sy;
            continue;
        }
        /* thin out: a point within a pixel of the last one kept (not the last) */
        if (i + 1u < n && dep >= 0.0 && pd >= 0.0 && fabs(sx - px) + fabs(sy - py) < MIN_STEP_PX)
            continue;
        if (dep < 0.0 && pd < 0.0) {
            flush(d);
            open = 0;
        } else {
            /* cut at the horizon (depth 0): that end lands on the globe's edge */
            memcpy(a, prev, sizeof a);
            memcpy(b, p, sizeof b);
            if (pd < 0.0 || dep < 0.0) {
                double t = pd / (pd - dep);
                double h[3];
                int j;
                for (j = 0; j < 3; j++)
                    h[j] = prev[j] + (p[j] - prev[j]) * t;
                if (pd < 0.0) {
                    memcpy(a, h, sizeof a);
                    cut_a = 1;
                } else {
                    memcpy(b, h, sizeof b);
                    cut_b = 1;
                }
            }
            screen(d, a, &ax, &ay);
            screen(d, b, &bx, &by);
            if (!clip(d, &ax, &ay, &bx, &by, &c0, &c1)) {
                flush(d);
                open = 0;
            } else {
                if (!open || cut_a || c0) {
                    flush(d);
                    push(d, ax, ay);
                }
                push(d, bx, by);
                open = !(cut_b || c1);
                if (!open)
                    flush(d);
            }
        }
        memcpy(prev, p, sizeof prev);
        pd = dep;
        px = sx;
        py = sy;
    }
    flush(d);
}

size_t gg_draw(const gg_map *g, const gm_view *v, int level, gg_line_fn fn, void *ctx)
{
    drawer d;
    double p0 = v->lat0 * DEG, l0 = v->lon0 * DEG, rv, cv, sv;
    size_t i;
    if (level < 0 || level >= GG_LEVELS || g->ch == NULL || fn == NULL)
        return 0;
    memset(&d, 0, sizeof d);
    d.c[0] = cos(p0) * cos(l0);
    d.c[1] = cos(p0) * sin(l0);
    d.c[2] = sin(p0);
    d.e[0] = -sin(l0);
    d.e[1] = cos(l0);
    d.e[2] = 0.0;
    d.n[0] = -sin(p0) * cos(l0);
    d.n[1] = -sin(p0) * sin(l0);
    d.n[2] = cos(p0);
    d.k = NM_PER_RAD * v->ppnm;
    d.ox = (double)v->x + (double)v->w / 2.0;
    d.oy = (double)v->y + (double)v->h / 2.0;
    d.x0 = (double)v->x - EDGE_PX;
    d.y0 = (double)v->y - EDGE_PX;
    d.x1 = (double)v->x + (double)v->w + EDGE_PX;
    d.y1 = (double)v->y + (double)v->h + EDGE_PX;
    d.fn = fn;
    d.ctx = ctx;
    /* the view's cap: out to the farthest corner, at most the horizon */
    rv = gm_view_radius_nm(v) / NM_PER_RAD;
    cv = cos(rv);
    sv = sin(rv);
    for (i = g->lv[level]; i < g->lv[level + 1]; i++) {
        const gg_chunk *k = &g->ch[i];
        double dc = d.c[0] * k->cx + d.c[1] * k->cy + d.c[2] * k->cz;
        /* outside when the angle between the centres exceeds both radii */
        if (k->cos_r > 0.0f && dc < cv * (double)k->cos_r - sv * (double)k->sin_r)
            continue;
        d.kind = k->kind;
        draw_chunk(&d, g->xyz + 3u * k->first, k->n);
    }
    return d.out;
}
