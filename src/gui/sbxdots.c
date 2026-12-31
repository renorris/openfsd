/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* All airports of the world as circles: see sbxdots.h. */
#include "gui/sbxdots.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RAD (3.14159265358979323846 / 180.0)
#define EARTH_NM 3440.065    /* its radius, as distances are reckoned everywhere here: 60 miles are a degree */
#define MOST 200000u         /* airports: many more than there are */
/* `apart` in steps: from the first one down, each a step less. Farther apart than the first none has to be, and nearer than the last
 * all are there. */
#define STEPS 13
#define APART_MOST 16.0      /* nautical miles */
#define APART_STEP 0.70710678118654752
/* So much farther away one without a tower seems, and a runway with nothing else, as a part of what is seen. On a map 40 miles wide that is
 * what the server does when it is asked (sweatbox/aptindex.c); from near one looks at what is there. */
#define NO_TOWER 0.075
#define STRIP 0.15

typedef struct {
    char code[8];
    uint8_t size, step;      /* step: from which one on it is there */
    float lat, lon;
    float v[3];              /* where it is on a ball of radius 1 */
} dot;

struct sdt {
    dot *v;                  /* by step, and in a step as in the file: those that matter most first */
    size_t n;
    size_t end[STEPS + 1];   /* so many have this step or one before */
};

static void on_ball(double lat, double lon, float v[3])
{
    const double la = lat * RAD, lo = lon * RAD;
    v[0] = (float)(cos(la) * cos(lo));
    v[1] = (float)(cos(la) * sin(lo));
    v[2] = (float)sin(la);
}

/* A distance along the ground as a straight line through the ball, and that squared. */
static double chord2(double nm)
{
    const double c = 2.0 * sin(fmin(nm / EARTH_NM, 3.14159265358979323846) / 2.0);
    return c * c;
}

static double off2(const float a[3], const float b[3])
{
    const double x = (double)(a[0] - b[0]), y = (double)(a[1] - b[1]), z = (double)(a[2] - b[2]);
    return x * x + y * y + z * z;
}

static double miles(double c2) { return 2.0 * EARTH_NM * asin(fmin(sqrt(c2) / 2.0, 1.0)); }

/* ---- who has room ---------------------------------------------------------------------------- */

/* The airports that are there already, in cubes of one size: a table of lists. */
typedef struct {
    int32_t *head, *next;
    uint32_t mask;
    double cube;
} grid;

static uint32_t key_of(const grid *g, int32_t x, int32_t y, int32_t z)
{
    return ((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u) & g->mask;
}

static int32_t cube_of(const grid *g, float x) { return (int32_t)floor(((double)x + 1.0) / g->cube); }

static void grid_put(grid *g, const dot *v, int32_t i)
{
    const uint32_t k = key_of(g, cube_of(g, v[i].v[0]), cube_of(g, v[i].v[1]), cube_of(g, v[i].v[2]));
    g->next[i] = g->head[k];
    g->head[k] = i;
}

/* Is one of them nearer to this one than that? The cubes are twice as wide, so it is in one of eight. */
static int grid_meets(const grid *g, const dot *v, const dot *a, double c2)
{
    int32_t lo[3], i;
    int k;
    for (k = 0; k < 3; k++)
        lo[k] = cube_of(g, a->v[k] - (float)(g->cube / 2.0));
    for (k = 0; k < 8; k++)
        for (i = g->head[key_of(g, lo[0] + (k & 1), lo[1] + (k >> 1 & 1), lo[2] + (k >> 2))]; i >= 0; i = g->next[i])
            if (off2(v[i].v, a->v) < c2)
                return 1;
    return 0;
}

static double apart_of(int step) { return APART_MOST * pow(APART_STEP, (double)step); }

/* From the widest step to the narrowest: whoever has room at one stays at all that follow. */
static int find_room(sdt *d)
{
    grid g;
    size_t cap = 1024, i;
    int s;
    while (cap < 2u * d->n)
        cap *= 2u;
    g.mask = (uint32_t)(cap - 1u);
    g.head = malloc(cap * sizeof *g.head);
    g.next = malloc((d->n + 1u) * sizeof *g.next);
    for (s = 0; g.head != NULL && g.next != NULL && s < STEPS; s++) {
        const double c2 = chord2(apart_of(s));
        g.cube = 2.0 * sqrt(c2);
        for (i = 0; i < cap; i++)
            g.head[i] = -1;
        for (i = 0; i < d->n; i++)
            if (d->v[i].step < s)
                grid_put(&g, d->v, (int32_t)i);
        for (i = 0; i < d->n; i++)
            if (d->v[i].step == STEPS && !grid_meets(&g, d->v, &d->v[i], c2)) {
                d->v[i].step = (uint8_t)s;
                grid_put(&g, d->v, (int32_t)i);
            }
    }
    free(g.head);
    free(g.next);
    return g.head != NULL && g.next != NULL ? 0 : -1;
}

/* ---- the list -------------------------------------------------------------------------------------- */

sdt *sdt_new(slice file)
{
    sdt *d = calloc(1, sizeof *d);
    v2_sbx_place p;
    slice rest = slice_make("", 0);
    dot *v = NULL;
    size_t cap = 0, at[STEPS + 1], i;
    int r = d == NULL || v2_sbx_places_open(file, &rest) != 0 ? -1 : 1;
    while (r == 1 && (r = v2_sbx_places_next(&rest, &p)) == 1) {
        dot *x;
        if (d->n == cap) {
            dot *more = d->n < MOST ? realloc(d->v, (cap = cap != 0 ? 2u * cap : 4096u) * sizeof *more) : NULL;
            if (more == NULL) {
                r = -1;
                break;
            }
            d->v = more;
        }
        x = &d->v[d->n++];
        memset(x, 0, sizeof *x);
        memcpy(x->code, p.code, sizeof x->code);
        x->size = p.size;
        x->step = STEPS;
        x->lat = (float)(p.lat_e7 / 1e7);
        x->lon = (float)(p.lon_e7 / 1e7);
        on_ball(p.lat_e7 / 1e7, p.lon_e7 / 1e7, x->v);
    }
    if (r != 0 || find_room(d) != 0 || (v = malloc((d->n + 1u) * sizeof *v)) == NULL) {
        sdt_free(d);
        return NULL;
    }
    for (i = 0; i < d->n; i++)
        d->end[d->v[i].step]++;
    for (i = 0; i <= STEPS; i++) {
        at[i] = i > 0 ? d->end[i - 1u] : 0;
        d->end[i] += at[i];
    }
    for (i = 0; i < d->n; i++)
        v[at[d->v[i].step]++] = d->v[i];
    free(d->v);
    d->v = v;
    return d;
}

void sdt_free(sdt *d)
{
    if (d == NULL)
        return;
    free(d->v);
    free(d);
}

size_t sdt_count(const sdt *d) { return d->n; }

static sdt_dot of(const dot *x)
{
    sdt_dot o;
    o.code = x->code;
    o.size = x->size;
    o.at.lat = (double)x->lat;
    o.at.lon = (double)x->lon;
    return o;
}

void sdt_each(const sdt *d, sbx_pt mid, double within, double apart, void (*fn)(void *ud, const sdt_dot *x), void *ud)
{
    const double c2 = chord2(within);
    float m[3];
    size_t i;
    int s = 0;
    while (s < STEPS && apart_of(s + 1) >= apart) /* the narrowest that is wide enough; behind the last one all are there */
        s++;
    on_ball(mid.lat, mid.lon, m);
    for (i = d->end[s]; i-- > 0;)
        if (off2(m, d->v[i].v) <= c2) {
            const sdt_dot x = of(&d->v[i]);
            fn(ud, &x);
        }
}

double sdt_score(double nm, int size, double across)
{
    return nm + across * (size >= V2_SBX_PLACE_TOWER ? 0.0 : size == V2_SBX_PLACE_TAXIWAYS ? NO_TOWER : STRIP);
}

int sdt_looks_at(const sdt *d, sbx_pt eye, double across, double most, sdt_dot *out, double *score)
{
    const double c2 = chord2(most);
    double best = HUGE_VAL;
    float m[3];
    size_t i;
    on_ball(eye.lat, eye.lon, m);
    for (i = 0; i < d->n; i++) {
        const double o = off2(m, d->v[i].v);
        double k;
        if (o > c2 || (k = sdt_score(miles(o), d->v[i].size, across)) >= best)
            continue;
        best = k;
        *out = of(&d->v[i]);
    }
    *score = best;
    return best < HUGE_VAL;
}
