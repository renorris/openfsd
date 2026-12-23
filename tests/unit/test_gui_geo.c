/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's base map (src/gui/geo.c): the packed Natural Earth data
 * loads, bad data is refused, lines are drawn where the coast is and only
 * inside the viewport and on the near side of the globe, and the level of
 * detail follows the zoom. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/geo.h"
#include "gui/model.h"

typedef struct {
    const gm_view *v;
    size_t lines, pts, coast, border;
    int inside;   /* every point in the viewport, give or take EDGE_PX */
    int on_globe; /* every point within the globe's disc */
    int sizes;    /* every line 2..GG_CHUNK + 1 points */
} tally;

static void count(void *ctx, int kind, const float *xy, int n)
{
    tally *t = ctx;
    double cx = (double)t->v->x + (double)t->v->w / 2.0, cy = (double)t->v->y + (double)t->v->h / 2.0;
    double r = gm_globe_px(t->v) + 0.5;
    int i;
    t->lines++;
    t->pts += (size_t)n;
    if (kind == GG_COAST)
        t->coast += (size_t)n;
    else
        t->border += (size_t)n;
    if (n < 2 || n > (int)GG_CHUNK + 1)
        t->sizes = 0;
    for (i = 0; i < n; i++) {
        double x = xy[2 * i], y = xy[2 * i + 1];
        if (x < t->v->x - 2.5 || x > t->v->x + t->v->w + 2.5 || y < t->v->y - 2.5 || y > t->v->y + t->v->h + 2.5)
            t->inside = 0;
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) > r * r)
            t->on_globe = 0;
    }
}

static tally draw(const gg_map *g, const gm_view *v, int level)
{
    tally t;
    size_t got;
    memset(&t, 0, sizeof t);
    t.v = v;
    t.inside = t.on_globe = t.sizes = 1;
    got = gg_draw(g, v, level, count, &t);
    if (got != t.pts)
        t.sizes = 0;
    return t;
}

/* A tiny data set: one coastline of n points along the equator from 0E. */
static size_t tiny(unsigned char *out, int level, int kind, unsigned n, int lat_units)
{
    static const unsigned char magic[8] = {'O', 'F', 'G', 'E', 'O', '1', '\n', 0};
    size_t k = 0;
    unsigned i;
    memcpy(out, magic, 8);
    k = 8;
    out[k++] = 0xA0; /* 100000 */
    out[k++] = 0x8D;
    out[k++] = 0x06;
    out[k++] = 1; /* one set */
    out[k++] = (unsigned char)level;
    out[k++] = (unsigned char)kind;
    out[k++] = 1;                  /* one line */
    out[k++] = (unsigned char)n;   /* n < 128 */
    for (i = 0; i < n; i++) {
        /* lat: lat_units then 0; lon: +0.1 degree a step (10000 units, zigzag 20000) */
        int dla = i == 0 ? lat_units : 0;
        unsigned z = dla >= 0 ? (unsigned)dla * 2u : (unsigned)(-dla) * 2u - 1u;
        do {
            out[k++] = (unsigned char)((z & 0x7Fu) | (z >= 0x80u ? 0x80u : 0u));
            z >>= 7;
        } while (z != 0);
        out[k++] = i == 0 ? 0x00 : 0xA0; /* 20000 = 0xA0 0x9C 0x01 */
        if (i != 0) {
            out[k++] = 0x9C;
            out[k++] = 0x01;
        }
    }
    return k;
}

static void test_tiny(void)
{
    unsigned char d[2048];
    gg_map g;
    gm_view v;
    size_t n, cut;
    tally t;
    int bad = 0;
    T_CASE("gui geo: reads a small data set and refuses bad ones");
    n = tiny(d, 1, GG_COAST, 100, 0);
    T_EQ_INT(gg_load(&g, d, n), 0);
    T_EQ_INT(g.npts, 100);
    /* 100 points in chunks of 64 sharing an end: 2 chunks */
    T_EQ_INT(g.nch, 2);
    T_EQ_INT(g.ch[0].n, 64);
    T_EQ_INT(g.ch[1].first, 63);
    T_EQ_INT(g.ch[1].n, 37);
    T_EQ_INT(g.lv[0], 0);
    T_EQ_INT(g.lv[1], 0);
    T_EQ_INT(g.lv[2], 2);
    T_EQ_INT(g.lv[3], 2);
    T_EQ_INT(g.lv_pts[1], 100);
    /* the line runs 0E..9.9E on the equator: right of a centre at 0N 0E */
    gm_view_init(&v, 0, 0, 900, 800, 600);
    t = draw(&g, &v, 1);
    T_ASSERT(t.pts >= 2 && t.coast == t.pts && t.inside && t.sizes);
    T_EQ_INT(draw(&g, &v, 0).pts, 0);
    T_EQ_INT(draw(&g, &v, 2).pts, 0);
    T_EQ_INT(draw(&g, &v, 3).pts, 0);
    {
        float x0 = 0, y0 = 0;
        (void)gm_project(&v, 0.0, 9.9, &x0, &y0);
        T_ASSERT(x0 > 400.0f && fabsf(y0 - 300.0f) < 0.01f);
    }
    /* seen from the far side: nothing */
    gm_view_init(&v, 0, 180, 900, 800, 600);
    T_EQ_INT(draw(&g, &v, 1).pts, 0);
    gg_free(&g);
    gg_free(&g); /* twice is fine */

    /* every truncation is refused, and leaves g empty */
    n = tiny(d, 1, GG_COAST, 100, 0);
    for (cut = 0; cut < n; cut++)
        if (gg_load(&g, d, cut) != -1 || g.xyz != NULL || g.ch != NULL)
            bad = 1;
    T_ASSERT(!bad);
    /* a trailing byte */
    d[n] = 0;
    T_EQ_INT(gg_load(&g, d, n + 1), -1);
    /* bad magic, level, kind, too few points, latitude past the pole */
    n = tiny(d, 1, GG_COAST, 10, 0);
    d[0] = 'X';
    T_EQ_INT(gg_load(&g, d, n), -1);
    n = tiny(d, GG_LEVELS, GG_COAST, 10, 0);
    T_EQ_INT(gg_load(&g, d, n), -1);
    n = tiny(d, 0, 2, 10, 0);
    T_EQ_INT(gg_load(&g, d, n), -1);
    n = tiny(d, 0, GG_BORDER, 1, 0);
    T_EQ_INT(gg_load(&g, d, n), -1);
    n = tiny(d, 0, GG_BORDER, 10, 9000001);
    T_EQ_INT(gg_load(&g, d, n), -1);
    n = tiny(d, 0, GG_BORDER, 10, -9000000);
    T_EQ_INT(gg_load(&g, d, n), 0);
    gg_free(&g);
    T_EQ_INT(gg_load(&g, NULL, 0), -1);
}

static void test_natural_earth(void)
{
    size_t len, i;
    const unsigned char *d = gg_embedded(&len);
    gg_map g;
    gm_view v;
    tally t;
    int l, ok = 1;
    T_CASE("gui geo: Natural Earth coastlines and borders, culled and clipped");
    T_ASSERT(len > 1000000u);
    T_EQ_INT(gg_load(&g, d, len), 0);
    /* three levels, each finer than the one before */
    for (l = 0; l < GG_LEVELS; l++)
        T_ASSERT(g.lv[l + 1] > g.lv[l]);
    T_ASSERT(g.lv_pts[0] > 20000u && g.lv_pts[1] > 2u * g.lv_pts[0] && g.lv_pts[2] > 4u * g.lv_pts[1]);
    for (i = 0; i < g.nch; i++)
        if (g.ch[i].n < 2u || g.ch[i].n > GG_CHUNK || (size_t)g.ch[i].first + g.ch[i].n > g.npts ||
            g.ch[i].cos_r < 0.9f)
            ok = 0;
    T_ASSERT(ok); /* chunks are small caps (0.25-degree steps, 64 points) */

    /* the Strait of Dover: coast at every level */
    for (l = 0; l < GG_LEVELS; l++) {
        gm_view_init(&v, 51.0, 1.4, 15, 800, 600);
        t = draw(&g, &v, l);
        T_ASSERT(t.coast > 0 && t.inside && t.sizes);
    }
    /* Dublin Airport at 15 nm: the coast of Dublin Bay, no border (the
     * one with Northern Ireland is 45 nm north) */
    gm_view_init(&v, 53.42, -6.27, 15, 800, 600);
    t = draw(&g, &v, 2);
    T_ASSERT(t.coast > 0 && t.border == 0);
    /* the middle of Ireland at 15 nm (Athlone): no coast, no border */
    gm_view_init(&v, 53.42, -7.94, 15, 800, 600);
    T_EQ_INT(draw(&g, &v, 2).pts, 0);
    /* Basel, where France, Germany and Switzerland meet: borders, no coast */
    gm_view_init(&v, 47.59, 7.59, 15, 800, 600);
    t = draw(&g, &v, 2);
    T_ASSERT(t.border > 0 && t.coast == 0);
    /* the middle of the Pacific: nothing */
    gm_view_init(&v, 0.0, -140.0, 50, 800, 600);
    T_EQ_INT(draw(&g, &v, 2).pts, 0);

    /* the whole globe at the coarse level: lines on the near side only,
     * and fewer of them than the level holds */
    gm_view_init(&v, 53.42, -6.27, 8000, 800, 600);
    gm_view_set_rect(&v, 30, 40, 800, 600);
    T_EQ_INT(gm_view_whole(&v), 1);
    t = draw(&g, &v, gg_level(v.ppnm));
    T_EQ_INT(gg_level(v.ppnm), 0);
    T_ASSERT(t.coast > 1000u && t.border > 100u && t.inside && t.on_globe && t.sizes);
    T_ASSERT(t.pts < g.lv_pts[0]);
    /* a zoomed view at the finest level stays inside its viewport, and
     * thinning points closer than a pixel keeps it far under the level */
    gm_view_init(&v, 54.5, 10.5, 300, 800, 600); /* the Danish islands */
    t = draw(&g, &v, 2);
    T_ASSERT(t.coast > 500u && t.inside && t.sizes);
    T_ASSERT(t.pts < g.lv_pts[2] / 10u);
    /* near the edge of the globe: cut at the horizon */
    gm_view_init(&v, 0.0, -100.0, 6000, 800, 600);
    t = draw(&g, &v, 0);
    T_ASSERT(t.pts > 0 && t.on_globe && t.inside);
    /* the level follows the zoom */
    T_EQ_INT(gg_level(GM_PPNM_MIN), 0);
    T_EQ_INT(gg_level(1.0), 1);
    T_EQ_INT(gg_level(GM_PPNM_MAX), 2);
    {
        double p;
        int last = 0;
        for (p = GM_PPNM_MIN; p < GM_PPNM_MAX; p *= 1.1) {
            if (gg_level(p) < last)
                ok = 0;
            last = gg_level(p);
        }
        T_ASSERT(ok);
    }
    gg_free(&g);
}

void suite_gui_geo(void)
{
    test_tiny();
    test_natural_earth();
}
