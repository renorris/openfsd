/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The geometry of the sweatbox's map (src/gui/sbxview.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/sbxview.h"

static int near(double a, double b, double by) { return fabs(a - b) <= by; }

static sbx_pt pt(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

static sbv_xy xy(double x, double y)
{
    sbv_xy p;
    p.x = x;
    p.y = y;
    return p;
}

static void test_plane(void)
{
    sbv_plane p;
    sbv_xy a;
    sbx_pt b;
    double lat, lon;
    int bad = 0;
    sbv_plane_at(&p, pt(53.42, -6.27));
    a = sbv_to(&p, pt(53.42, -6.27));
    T_ASSERT(near(a.x, 0, 1e-6) && near(a.y, 0, 1e-6));
    a = sbv_to(&p, pt(54.42, -6.27)); /* a degree of latitude is 60 nm */
    T_ASSERT(near(a.x, 0, 1e-3) && near(a.y, 60 * SBV_FT_PER_NM, 1));
    for (lat = 48; lat < 59; lat += 0.7) /* there and back */
        for (lon = -14; lon < 2; lon += 0.9) {
            b = sbv_from(&p, sbv_to(&p, pt(lat, lon)));
            bad += !near(b.lat, lat, 1e-9) || !near(b.lon, lon, 1e-9);
        }
    T_EQ_INT(bad, 0);
    /* across the date line */
    sbv_plane_at(&p, pt(-17.75, 179.9));
    a = sbv_to(&p, pt(-17.75, -179.9));
    T_ASSERT(a.x > 0 && near(a.x, 0.2 * 60 * cos(17.75 * 3.14159265358979 / 180) * SBV_FT_PER_NM, 5));
    b = sbv_from(&p, a);
    T_ASSERT(near(b.lon, -179.9, 1e-9));
    /* north leans away from the reference: more to the east of it, more to the right... and back */
    sbv_plane_at(&p, pt(53.42, -6.27));
    T_ASSERT(near(sbv_heading(&p, pt(53.42, -6.27), 100), 100, 1e-6));
    T_ASSERT(sbv_heading(&p, pt(53.42, 0), 90) != 90);
    T_ASSERT(near(sbv_true(&p, pt(53.42, 0), sbv_heading(&p, pt(53.42, 0), 271)), 271, 1e-6));
}

static void test_view(void)
{
    sbv_view v;
    sbv_xy a, b;
    sbv_bar bar;
    double x, y, z;
    int i, bad = 0;
    memset(&v, 0, sizeof v);
    v.ppf = 0.1;
    v.x = 100;
    v.y = 50;
    v.w = 800;
    v.h = 600;
    a = sbv_world(&v, 333, 444);
    sbv_screen(&v, a, &x, &y);
    T_ASSERT(near(x, 333, 1e-9) && near(y, 444, 1e-9));
    for (i = 0; i < 60; i++) { /* what is under the cursor stays there, all the way in and out */
        sbv_zoom(&v, i < 30 ? 1.3 : 1 / 1.3, 333, 444);
        b = sbv_world(&v, 333, 444);
        bad += !near(a.x, b.x, 1e-3) || !near(a.y, b.y, 1e-3);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(near(v.ppf, 0.1, 0.09));
    sbv_pan(&v, 10, -20);
    sbv_screen(&v, a, &x, &y);
    T_ASSERT(near(x, 343, 1e-3) && near(y, 424, 1e-3));
    sbv_zoom(&v, 1e9, 0, 0);
    T_ASSERT(v.ppf <= SBV_PPF_MAX);
    sbv_zoom(&v, 1e-12, 0, 0);
    T_ASSERT(v.ppf >= SBV_PPF_MIN);
    for (i = 0; i < 100; i++)
        sbv_pan(&v, 5000, 5000);
    T_ASSERT(hypot(v.cx, v.cy) <= SBV_FAR_FT * 1.0001);
    sbv_fit(&v, xy(-1000, 0), xy(3000, 500), 20);
    sbv_screen(&v, xy(-1000, 250), &x, &y);
    T_ASSERT(near(x, 120, 0.01) && near(y, 350, 0.01));
    for (z = SBV_PPF_MIN; z < SBV_PPF_MAX; z *= 1.1) {
        bar = sbv_scale_bar(z, 130);
        bad += (bar.units > 130 && bar.ft > 1) || (bar.units < 40 && z > 0.0003 && z < 50);
    }
    T_EQ_INT(bad, 0);
    bar = sbv_scale_bar(0.02, 130);
    T_ASSERT(bar.nm && bar.value == 1.0);
    bar = sbv_scale_bar(0.2, 130);
    T_ASSERT(!bar.nm && bar.value == 500.0);
}

static void test_clip(void)
{
    sbv_box b = {0, 0, 10, 10};
    sbv_xy p = xy(-5, 5), q = xy(15, 5), out[SBV_CLIP_MAX], tri[3], sq[4];
    double t;
    T_ASSERT(sbv_clip(&b, &p, &q));
    T_ASSERT(near(p.x, 0, 1e-12) && near(q.x, 10, 1e-12) && near(p.y, 5, 1e-12));
    p = xy(-5, 0), q = xy(0, 20);
    T_ASSERT(!sbv_clip(&b, &p, &q));
    p = xy(2, 3), q = xy(4, 5);
    T_ASSERT(sbv_clip(&b, &p, &q) && p.x == 2 && q.y == 5);
    p = q = xy(11, 11);
    T_ASSERT(!sbv_clip(&b, &p, &q));
    tri[0] = xy(-10, 5), tri[1] = xy(5, 20), tri[2] = xy(5, -10);
    T_ASSERT(sbv_clip_poly(&b, tri, 3, out) >= 4u);
    sq[0] = xy(20, 20), sq[1] = xy(30, 20), sq[2] = xy(30, 30), sq[3] = xy(20, 30);
    T_EQ_INT((int)sbv_clip_poly(&b, sq, 4, out), 0);
    T_ASSERT(near(sbv_dist(xy(5, 5), xy(0, 0), xy(10, 0), &t), 5, 1e-12) && near(t, 0.5, 1e-12));
    T_ASSERT(near(sbv_dist(xy(-3, 4), xy(0, 0), xy(10, 0), &t), 5, 1e-12) && t == 0);
    T_ASSERT(near(sbv_dist(xy(3, 4), xy(0, 0), xy(0, 0), NULL), 5, 1e-12));
}

static double tri_area(const sbv_xy *p, const sbv_tris *t)
{
    double s = 0;
    size_t i;
    for (i = 0; i + 2 < t->n; i += 3) {
        sbv_xy a = p[t->v[i]], b = p[t->v[i + 1]], c = p[t->v[i + 2]];
        s += fabs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2;
    }
    return s;
}

static double ring_area(const sbv_xy *p, size_t n)
{
    double s = 0;
    size_t i;
    for (i = 0; i < n; i++)
        s += p[i].x * p[(i + 1) % n].y - p[(i + 1) % n].x * p[i].y;
    return fabs(s) / 2;
}

static unsigned rnd;
static double r01(void)
{
    rnd = rnd * 1103515245u + 12345u;
    return (double)(rnd >> 8 & 0xffffu) / 65536.0;
}

static void test_triangles(void)
{
    static sbv_xy p[4000];
    size_t ring[8], n, i, k;
    sbv_tris t;
    int bad = 0, round;
    memset(&t, 0, sizeof t);
    ring[0] = 0;
    p[0] = xy(0, 0), p[1] = xy(0, 10), p[2] = xy(10, 10), p[3] = xy(10, 0); /* either way round */
    T_EQ_INT(sbv_triangulate(p, 4, ring, 1, &t), 0);
    T_EQ_INT((int)t.n, 6);
    T_ASSERT(near(tri_area(p, &t), 100, 1e-9));
    /* a hole */
    t.n = 0;
    p[4] = xy(3, 3), p[5] = xy(6, 3), p[6] = xy(6, 6), p[7] = xy(3, 6);
    ring[1] = 4;
    T_EQ_INT(sbv_triangulate(p, 8, ring, 2, &t), 0);
    T_ASSERT(near(tri_area(p, &t), 91, 1e-9));
    for (i = 0; i + 2 < t.n; i += 3) { /* nothing in it */
        sbv_xy m = xy((p[t.v[i]].x + p[t.v[i + 1]].x + p[t.v[i + 2]].x) / 3, (p[t.v[i]].y + p[t.v[i + 1]].y + p[t.v[i + 2]].y) / 3);
        bad += sbv_inside(p + 4, 4, m);
    }
    T_EQ_INT(bad, 0);
    /* two holes, points said twice, points in line */
    t.n = 0;
    p[4] = xy(1, 1), p[5] = xy(2, 1), p[6] = xy(2, 1), p[7] = xy(2, 2), p[8] = xy(1, 2);
    p[9] = xy(5, 5), p[10] = xy(6, 5), p[11] = xy(7, 5), p[12] = xy(7, 7), p[13] = xy(5, 7), p[14] = xy(5, 5);
    ring[2] = 9;
    T_EQ_INT(sbv_triangulate(p, 15, ring, 3, &t), 0);
    T_ASSERT(near(tri_area(p, &t), 100 - 1 - 4, 1e-9));
    /* stars with a hole: the area says whether anything is missing or twice */
    rnd = 7;
    for (round = 0; round < 60; round++) {
        double want;
        n = 5 + (size_t)(r01() * 900);
        for (i = 0; i < n; i++) {
            double a = 6.283185307179586 * (double)i / (double)n, r = 500 + 900 * r01();
            p[i] = xy(r * cos(a), r * sin(a));
        }
        want = ring_area(p, n);
        ring[1] = n;
        for (k = 0; k < 40; k++)
            p[n + k] = xy(200 * cos((double)k * 0.15707963) * (0.5 + r01()), 200 * sin((double)k * 0.15707963) * 0.9);
        if (n > 40) { /* with few points the outline may cut the hole */
            for (k = 0; k < 40; k++) {
                double a = (double)k * 0.15707963, r = 100 + 200 * r01();
                p[n + k] = xy(r * cos(a), r * sin(a));
            }
            want -= ring_area(p + n, 40);
        }
        t.n = 0;
        T_EQ_INT(sbv_triangulate(p, n > 40 ? n + 40 : n, ring, n > 40 ? 2 : 1, &t), 0);
        bad += !near(tri_area(p, &t), want, want * 1e-9);
    }
    T_EQ_INT(bad, 0);
    /* anything ends: lines that cross, all points the same, holes outside */
    for (round = 0; round < 200; round++) {
        n = 3 + (size_t)(r01() * 200);
        for (i = 0; i < n; i++)
            p[i] = xy(floor(r01() * 12), floor(r01() * 12));
        ring[1] = n / 2;
        ring[2] = n / 2 + n / 4;
        t.n = 0;
        T_EQ_INT(sbv_triangulate(p, n, ring, n > 12 ? 3 : 1, &t), 0);
        for (i = 0; i < t.n; i++)
            bad += t.v[i] >= n;
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(sbv_triangulate(p, 0, ring, 0, &t), 0);
    free(t.v);
}

static void label(sbv_label *l, uint64_t key, int prio, float x, float y)
{
    int i;
    memset(l, 0, sizeof *l);
    l->key = key;
    l->prio = prio;
    l->w = 40;
    l->h = 12;
    l->nplace = 4;
    for (i = 0; i < 4; i++) {
        l->place[i].x = x + (i & 1 ? -46.0f : 6.0f);
        l->place[i].y = y + (i & 2 ? 4.0f : -16.0f);
    }
}

static void test_labels(void)
{
    sbv_placer p;
    sbv_label l[200];
    sbv_rect view = {0, 0, 1000, 800}, keep = {0, 780, 200, 20};
    int i, k, frame, bad = 0, changed = 0, was[200], blink = 0;
    sbv_placer_init(&p);
    label(&l[0], 5, 1, 300, 300);
    label(&l[1], 6, 9, 300, 300); /* the same place: the important one gets the best side */
    sbv_place(&p, l, 2, view, NULL, 0);
    T_EQ_INT(l[1].slot, 0);
    T_ASSERT(l[0].slot > 0);
    label(&l[0], 5, 1, 300, 300);
    sbv_place(&p, l, 1, view, NULL, 0); /* the other has gone: it stays where it was */
    T_ASSERT(l[0].slot > 0);
    label(&l[0], 7, 1, 995, 5); /* whole inside the view */
    sbv_place(&p, l, 1, view, NULL, 0);
    T_EQ_INT(l[0].slot, 3);
    label(&l[0], 8, 1, 50, 775);
    sbv_place(&p, l, 1, view, &keep, 1);
    T_ASSERT(l[0].slot == 0 || l[0].slot == 1);
    /* many that drift: none covers another, and none comes and goes from frame to frame */
    rnd = 11;
    for (i = 0; i < 200; i++)
        was[i] = -2;
    for (frame = 0; frame < 120; frame++) {
        unsigned keep_rnd = rnd;
        rnd = 99;
        for (i = 0; i < 200; i++) {
            float x = (float)(50 + 900 * r01()), y = (float)(50 + 700 * r01());
            label(&l[i], (uint64_t)i + 100, i % 5, x + (float)frame * 0.01f * (float)(i % 3), y);
        }
        rnd = keep_rnd;
        sbv_place(&p, l, 200, view, NULL, 0);
        for (i = 0; i < 200; i++) {
            if (l[i].slot < 0)
                continue;
            for (k = 0; k < i; k++)
                if (l[k].slot >= 0) {
                    float ax = l[i].place[l[i].slot].x, ay = l[i].place[l[i].slot].y, bx = l[k].place[l[k].slot].x,
                          by = l[k].place[l[k].slot].y;
                    bad += ax < bx + 40 && ax + 40 > bx && ay < by + 12 && ay + 12 > by;
                }
        }
        for (i = 0; i < 200; i++) {
            if (was[i] != -2 && (was[i] < 0) != (l[i].slot < 0))
                blink++;
            if (was[i] != -2 && was[i] != l[i].slot)
                changed++;
            was[i] = l[i].slot;
        }
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(blink < 20);
    T_ASSERT(changed < 40);
    sbv_placer_free(&p);
}

/* One that says more while the mouse is on it: where it is, and with less in it rather than somewhere else. */
static void more(sbv_label *l, float x, float y)
{
    int i;
    label(l, 5, 1, x, y);
    l->stays = 1;
    l->nless = 1;
    l->less[0].w = l->w;
    l->less[0].h = l->h;
    for (i = 0; i < l->nplace; i++) {
        l->less[0].place[i].x = l->place[i].x;
        l->less[0].place[i].y = l->place[i].y;
    }
    l->h = 2.0f * l->h;
}

static void test_stays(void)
{
    sbv_placer p;
    sbv_label l[2];
    sbv_rect view = {0, 0, 1000, 800}, keep = {300, 319, 100, 20};
    int k;
    sbv_placer_init(&p);
    label(&l[0], 5, 1, 300, 300);
    label(&l[1], 6, 9, 300, 300);
    sbv_place(&p, l, 2, view, NULL, 0);
    label(&l[1], 6, 9, 600, 300);
    k = l[0].slot;
    T_ASSERT(k > 0);
    more(&l[0], 300, 300);
    sbv_place(&p, l, 1, view, NULL, 0); /* there is room */
    T_ASSERT(l[0].slot == k && l[0].size == 0);
    label(&l[0], 7, 1, 300, 300);
    l[0].place[0].y = l[0].place[2].y;
    l[0].nplace = 1;
    sbv_place(&p, l, 1, view, NULL, 0);
    T_EQ_INT(l[0].slot, 0);
    for (k = 0; k < 3; k++) { /* and there is none below it: frame after frame the same */
        more(&l[0], 300, 300);
        l[0].key = 7;
        l[0].place[0].y = l[0].less[0].place[0].y = l[0].place[2].y;
        sbv_place(&p, l, 1, view, &keep, 1);
        T_ASSERT(l[0].slot == 0 && l[0].size == 1);
    }
    label(&l[0], 7, 1, 300, 300); /* the mouse is somewhere else: it is still there */
    l[0].place[0].y = l[0].place[2].y;
    sbv_place(&p, l, 1, view, &keep, 1);
    T_ASSERT(l[0].slot == 0 && l[0].size == 0);
    sbv_placer_free(&p);
}

/* A label that stays where it is: over what is there, and the others go around it. */
static void test_fixed(void)
{
    sbv_placer p;
    sbv_label l[3];
    sbv_rect view = {0, 0, 400, 300}, keep = {90, 90, 80, 60};
    int i;
    sbv_placer_init(&p);
    for (i = 0; i < 3; i++) {
        label(&l[0], 1, 1000, 100, 120); /* more important, but not fixed */
        label(&l[1], 2, 2000, 100, 120);
        l[1].fixed = 1;
        label(&l[2], 3, 10, 300, 120);
        sbv_place(&p, l, 3, view, &keep, 1);
        T_ASSERT(l[1].slot == 0);
        T_ASSERT(l[2].slot >= 0);
        if (l[0].slot >= 0) {
            float x = l[0].place[l[0].slot].x, y = l[0].place[l[0].slot].y;
            T_ASSERT(x >= l[1].place[0].x + l[1].w || x + l[0].w <= l[1].place[0].x || y >= l[1].place[0].y + l[1].h ||
                     y + l[0].h <= l[1].place[0].y);
        }
    }
    sbv_placer_free(&p);
}

/* A chart: a flight goes through the view and turns, other lines cross it, a name with limits belongs to each of its fixes.
 * They are spread over so many units: with room for everything, and so close that something has to go. */
static void beside_lines(double wide, int tight)
{
    enum { FIXES = 24, FRAMES = 300 };
    sbv_placer p;
    sbv_label l[FIXES];
    sbv_rect view = {0, 0, 900, 700};
    double x[FIXES], y[FIXES];
    int frame, i, k, on_flight = 0, over = 0, shown = 0, whole = 0, moved = 0, was[FIXES], size[FIXES];
    sbv_placer_init(&p);
    rnd = 5;
    for (i = 0; i < FIXES; i++) {
        x[i] = 60 + wide * i / (FIXES - 1);
        y[i] = 350 + 200 * sin(i * 0.9) + 40 * r01();
        was[i] = -2;
        size[i] = 0;
    }
    for (frame = 0; frame < FRAMES; frame++) {
        double dx = frame * 0.13, dy = 0.05 * frame; /* the map is moved slowly */
        T_EQ_INT(sbv_lines_begin(&p, view, dx, dy), 0);
        for (i = 0; i + 1 < FIXES; i++)
            sbv_lines_add(&p, x[i] + dx, y[i] + dy, x[i + 1] + dx, y[i + 1] + dy, 2.0, 1);
        for (i = 0; i < 6; i++)
            sbv_lines_add(&p, 150.0 * i + dx, 0, 150.0 * i + 90 + dx, 700, 1.0, 0);
        for (i = 0; i < FIXES; i++) {
            label(&l[i], (uint64_t)i + 1, 100 - i, (float)(x[i] + dx), (float)(y[i] + dy));
            l[i].h = 36;
            for (k = 0; k < 4; k++)
                l[i].place[k].y = (float)(y[i] + dy) + (k & 2 ? 4.0f : -40.0f);
            l[i].nless = 1;
            l[i].less[0].w = 40;
            l[i].less[0].h = 12;
            for (k = 0; k < 4; k++) {
                l[i].less[0].place[k].x = l[i].place[k].x;
                l[i].less[0].place[k].y = (float)(y[i] + dy) + (k & 2 ? 4.0f : -16.0f);
            }
            l[i].ordered = 1;
            for (k = 0; k < 4; k++)
                l[i].order[k] = (uint8_t)((k + i) % 4);
            l[i].lines = i % 3 == 0 ? SBV_LINES_AVOID : SBV_LINES_NEVER;
        }
        sbv_place(&p, l, FIXES, view, NULL, 0);
        for (i = 0; i < FIXES; i++) {
            sbv_rect r;
            if (l[i].slot < 0) {
                was[i] = -1;
                continue;
            }
            r.x = l[i].size ? l[i].less[0].place[l[i].slot].x : l[i].place[l[i].slot].x;
            r.y = l[i].size ? l[i].less[0].place[l[i].slot].y : l[i].place[l[i].slot].y;
            r.w = 40;
            r.h = l[i].size ? 12.0f : 36.0f;
            shown++;
            whole += l[i].size == 0;
            for (k = 0; k + 1 < FIXES; k++)
                on_flight += sbv_band_meets(x[k] + dx, y[k] + dy, x[k + 1] + dx, y[k + 1] + dy, 0.5, r);
            for (k = 0; k < i; k++)
                if (l[k].slot >= 0) {
                    float ox = l[k].size ? l[k].less[0].place[l[k].slot].x : l[k].place[l[k].slot].x, oy = l[k].size ? l[k].less[0].place[l[k].slot].y : l[k].place[l[k].slot].y,
                          oh = l[k].size ? 12.0f : 36.0f;
                    over += r.x < ox + 40 && r.x + 40 > ox && r.y < oy + oh && r.y + r.h > oy;
                }
            if (was[i] != -2 && (was[i] != l[i].slot || size[i] != l[i].size))
                moved++;
            was[i] = l[i].slot;
            size[i] = l[i].size;
        }
    }
    T_EQ_INT(on_flight, 0);
    T_EQ_INT(over, 0);
    if (getenv("OPENFSD_TEST_TIMES") != NULL)
        printf("sbxview: %d of %d names, %d whole, %d moves\n", shown, FRAMES * FIXES, whole, moved);
    if (tight)
        T_ASSERT(whole > 0 && whole < shown && shown < FRAMES * FIXES); /* limits go first, then names */
    else
        T_ASSERT(shown > FRAMES * FIXES * 9 / 10 && whole == shown);
    T_ASSERT(moved < FRAMES / 6); /* and they stay where they are */
    sbv_placer_free(&p);
}

static void test_beside_lines(void)
{
    beside_lines(780.0, 0);
    beside_lines(240.0, 1);
}

/* The only place is on the line of a flight: a label that would rather be beside it is there all the same, frame after
 * frame, and goes beside it as soon as there is room. */
static void test_rather(void)
{
    sbv_placer p;
    sbv_label l[2];
    sbv_rect view = {0, 0, 400, 300}, keep[3];
    int i, k;
    sbv_placer_init(&p);
    for (i = 0; i < 6; i++) {
        size_t nkeep = 0;
        for (k = 0; k < 2; k++) {
            label(&l[k], (uint64_t)k + 1u, 10, 100.0f + 200.0f * (float)k, 120);
            l[k].lines = k == 0 ? SBV_LINES_RATHER : SBV_LINES_NEVER;
            if (i < 3) { /* all its other places are taken */
                sbv_rect r = {l[k].place[1].x, l[k].place[1].y, l[k].w, l[k].h};
                l[k].nplace = 2;
                keep[nkeep++] = r;
            }
        }
        T_EQ_INT(sbv_lines_begin(&p, view, 0, 0), 0);
        for (k = 0; k < 2; k++)
            sbv_lines_add(&p, l[k].place[0].x - 5.0, l[k].place[0].y + 6.0, l[k].place[0].x + 45.0, l[k].place[0].y + 6.0, 1.0, 1);
        sbv_place(&p, l, 2, view, keep, nkeep);
        T_EQ_INT(l[0].slot > 0, i >= 3);
        T_ASSERT(i < 3 ? l[0].slot == 0 && l[1].slot < 0 : l[1].slot > 0);
    }
    sbv_placer_free(&p);
}

static void test_bands(void)
{
    sbv_rect r = {100, 100, 40, 12};
    T_ASSERT(sbv_band_meets(0, 106, 300, 106, 5, r));   /* right through */
    T_ASSERT(!sbv_band_meets(0, 90, 300, 90, 5, r));    /* above */
    T_ASSERT(sbv_band_meets(0, 96, 300, 96, 5, r));
    T_ASSERT(!sbv_band_meets(0, 106, 90, 106, 5, r));   /* ends before it */
    T_ASSERT(!sbv_band_meets(60, 100, 110, 50, 5, r));  /* past its corner, though their boxes meet */
    T_ASSERT(sbv_band_meets(60, 140, 160, 60, 5, r));
    T_ASSERT(sbv_band_meets(120, 106, 120, 106, 1, r)); /* no length */
}

static sbv_xy on_that(const void *ud, sbx_pt at) { return sbv_to(ud, at); }

/* A plane that goes along with the view: what has another place on it, and what does not move in the window. */
static void test_moving_plane(void)
{
    static const double far_nm[] = {0.0, 0.5, 40.0, 200.0, 600.0};
    sbv_plane was, is, found;
    sbv_view v, old;
    size_t i;
    int k, on = 0, planes = 0;
    double most = 0.0, north = 0.0;
    sbv_plane_at(&was, pt(53.42, -6.27));
    for (i = 0; i < sizeof far_nm / sizeof far_nm[0]; i++) { /* found by what it does to a place */
        sbv_plane_of(&found, on_that, &was, sbv_from(&was, xy(far_nm[i] * 0.6 * SBV_FT_PER_NM, far_nm[i] * -0.8 * SBV_FT_PER_NM)));
        T_ASSERT(hypot(sbv_to(&was, pt(found.lat0, found.lon0)).x, sbv_to(&was, pt(found.lat0, found.lon0)).y) < 0.01);
    }
    for (i = 0; i < sizeof far_nm / sizeof far_nm[0]; i++) { /* what is about the one reference, shifted and turned, is where the other plane has it */
        sbv_turn t;
        sbv_plane_at(&is, sbv_from(&was, xy(far_nm[i] * 0.8 * SBV_FT_PER_NM, far_nm[i] * 0.6 * SBV_FT_PER_NM)));
        t = sbv_turn_of(&was, &is);
        for (k = 0; k < 8; k++) {
            const sbv_xy p = xy(3.0 * SBV_FT_PER_NM * sin(k * 0.785), 3.0 * SBV_FT_PER_NM * cos(k * 0.785)), a = sbv_turned(&t, p),
                         b = sbv_to(&is, sbv_from(&was, p));
            T_ASSERT(hypot(a.x - b.x, a.y - b.y) < 1.0);
        }
    }
    memset(&v, 0, sizeof v);
    v.w = 1300.0f;
    v.h = 800.0f;
    v.ppf = 800.0 / (40.0 * SBV_FT_PER_NM);
    is = was;
    for (k = 0; k < 3000; k++) { /* 1500 miles to the north-east, 12 units a frame, by a mouse at one side of the window */
        const double x = 1250.0, y = 60.0;
        sbx_pt under, corner;
        double sx, sy, by;
        old = v;
        v.cx += 10.0 / v.ppf;
        v.cy += (k < 2000 ? 6.0 : -6.0) / v.ppf;
        under = sbv_from(&is, sbv_world(&v, x, y));
        corner = sbv_from(&is, sbv_world(&v, 0.0, 800.0));
        by = sbv_moved(&old, &v);
        T_ASSERT(near(by, hypot(10.0, 6.0), 1e-6));
        planes += sbv_follow(&is, &v, by, x, y, &on);
        sbv_screen(&v, sbv_to(&is, under), &sx, &sy);
        T_ASSERT(hypot(sx - x, sy - y) < 1e-3);
        sbv_screen(&v, sbv_to(&is, corner), &sx, &sy);
        most = fmax(most, hypot(sx, sy - 800.0) / by);
        by = sbv_heading(&is, sbv_from(&is, xy(v.cx, v.cy)), 0.0);
        north = fmax(north, by > 180.0 ? 360.0 - by : by);
    }
    T_ASSERT(planes > 100 && most <= 0.0501 && north < 0.5);
    T_ASSERT(hypot(v.cx, v.cy) < 0.4 * 400.0 * SBV_FT_PER_NM); /* it has come along */
    old = v;
    T_EQ_INT(sbv_follow(&is, &v, 0.0, 650.0, 400.0, &on), 0); /* a map that is still keeps it */
    T_ASSERT(v.cx == old.cx && v.cy == old.cy);
    /* and one that is moved about one airport does too */
    sbv_plane_at(&is, pt(53.42, -6.27));
    found = is;
    v.cx = v.cy = 0.0;
    v.ppf = 800.0 / (3.0 * SBV_FT_PER_NM);
    for (on = 0, k = 0; k < 400; k++) {
        old = v;
        v.cx += (k / 100 % 2 ? -8.0 : 8.0) / v.ppf;
        T_EQ_INT(sbv_follow(&is, &v, sbv_moved(&old, &v), 650.0, 400.0, &on), 0);
    }
    T_ASSERT(is.lat0 == found.lat0 && is.lon0 == found.lon0);
}

void suite_gui_sbxview(void)
{
    T_CASE("sbxview: plane");
    test_plane();
    T_CASE("sbxview: a plane that moves on");
    test_moving_plane();
    T_CASE("sbxview: view");
    test_view();
    T_CASE("sbxview: clip");
    test_clip();
    T_CASE("sbxview: triangles");
    test_triangles();
    T_CASE("sbxview: labels");
    test_labels();
    T_CASE("sbxview: a label that stays");
    test_stays();
    test_fixed();
    T_CASE("sbxview: names beside lines");
    test_beside_lines();
    test_rather();
    T_CASE("sbxview: bands");
    test_bands();
}
