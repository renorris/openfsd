/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wind at a place, an altitude and a time: see wind.h. */
#include "sweatbox/wind.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/atomic.h"
#include "sweatbox/text.h"

#define PI 3.14159265358979323846
#define RAD (PI / 180.0)
#define KT_MS 1.9438445 /* knots in a metre a second */

/* ---- vectors ------------------------------------------------------------------------ */

sbx_uv sbx_uv_from(double dir, double kt)
{
    sbx_uv w;
    w.u = -kt * sin(dir * RAD);
    w.v = -kt * cos(dir * RAD);
    return w;
}

void sbx_uv_say(sbx_uv w, double *dir, double *kt)
{
    *kt = sqrt(w.u * w.u + w.v * w.v);
    *dir = *kt > 1e-9 ? sbx_norm360(atan2(-w.u, -w.v) / RAD) : 0.0;
    if (*dir <= 0.0)
        *dir = 360.0;
}

static sbx_uv mix(sbx_uv a, sbx_uv b, double t)
{
    a.u += (b.u - a.u) * t;
    a.v += (b.v - a.v) * t;
    return a;
}

/* ---- the forecast --------------------------------------------------------------------- */

const int sbx_wg_hpa[SBX_WG_LEVELS] = {1000, 925, 850, 700, 500, 400, 300, 250, 200, 150};
const float sbx_wg_ft[SBX_WG_LEVELS] = {364.0f, 2500.0f, 4781.0f, 9882.0f, 18289.0f, 23574.0f, 30065.0f, 33999.0f, 38662.0f, 44647.0f};

typedef int16_t point[SBX_WG_LEVELS][SBX_WG_WHAT];

struct sbx_windgrid {
    a32 refs;
    int part;
    int64_t valid, made;
    point p[SBX_WG_LATS][SBX_WG_LONS]; /* what one place needs is together */
};

sbx_windgrid *sbx_windgrid_new(int64_t valid)
{
    sbx_windgrid *g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    a32_store(&g->refs, 1);
    g->valid = valid;
    return g;
}

const sbx_windgrid *sbx_windgrid_keep(const sbx_windgrid *g)
{
    union { /* only the count changes */
        const sbx_windgrid *c;
        sbx_windgrid *g;
    } x;
    x.c = g;
    if (g != NULL)
        a32_add(&x.g->refs, 1);
    return g;
}

void sbx_windgrid_drop(const sbx_windgrid *g)
{
    union {
        const sbx_windgrid *c;
        sbx_windgrid *g;
    } x;
    x.c = g;
    if (g != NULL && a32_add(&x.g->refs, UINT32_MAX) == 1)
        free(x.g);
}

int64_t sbx_windgrid_valid(const sbx_windgrid *g) { return g->valid; }
int64_t sbx_windgrid_made(const sbx_windgrid *g) { return g->made; }
void sbx_windgrid_set_made(sbx_windgrid *g, int64_t made) { g->made = made; }
int sbx_windgrid_part(const sbx_windgrid *g) { return g->part; }

/* Where `at` is from the one to the other: 0 .. 1. */
static double way(const sbx_windgrid *a, const sbx_windgrid *b, double at)
{
    double f = b->valid > a->valid ? (at - (double)a->valid) / (double)(b->valid - a->valid) : 0.0;
    return f > 0.0 ? (f < 1.0 ? f : 1.0) : 0.0;
}

sbx_windgrid *sbx_windgrid_between(const sbx_windgrid *a, const sbx_windgrid *b, int64_t at)
{
    sbx_windgrid *g = sbx_windgrid_new(at);
    double f;
    unsigned i, j, l, k;
    if (a == NULL)
        a = b;
    if (b == NULL)
        b = a;
    if (g == NULL || a == NULL) {
        sbx_windgrid_drop(g);
        return NULL;
    }
    g->made = b->made;
    f = way(a, b, (double)at);
    for (i = 0; i < SBX_WG_LATS; i++)
        for (j = 0; j < SBX_WG_LONS; j++)
            for (l = 0; l < SBX_WG_LEVELS; l++)
                for (k = 0; k < SBX_WG_WHAT; k++) {
                    double x = a->p[i][j][l][k], y = b->p[i][j][l][k];
                    g->p[i][j][l][k] = (int16_t)floor(x + (y - x) * f + 0.5);
                }
    return g;
}

void sbx_windgrid_set(sbx_windgrid *g, unsigned level, int what, unsigned lat, unsigned lon, double value)
{
    double t = value * 10.0;
    if (!(t > -(double)SBX_WG_MOST)) /* also when it is no number */
        t = -(double)SBX_WG_MOST;
    if (t > (double)SBX_WG_MOST)
        t = (double)SBX_WG_MOST;
    g->p[lat][lon][level][what] = (int16_t)(t < 0.0 ? t - 0.5 : t + 0.5);
}

/* Level l of `what` from those that are there: between two of them, or as the nearest. */
static void fill_level(sbx_windgrid *g, unsigned l, int what, unsigned have)
{
    int below = -1, above = -1, k;
    unsigned i, j;
    double t = 0.0;
    for (k = (int)l; k >= 0 && below < 0; k--)
        if (have & (1u << k))
            below = k;
    for (k = (int)l; k < (int)SBX_WG_LEVELS && above < 0; k++)
        if (have & (1u << k))
            above = k;
    if (below < 0)
        below = above;
    if (above < 0)
        above = below;
    if (below != above)
        t = ((double)sbx_wg_ft[l] - (double)sbx_wg_ft[below]) / ((double)sbx_wg_ft[above] - (double)sbx_wg_ft[below]);
    for (i = 0; i < SBX_WG_LATS; i++)
        for (j = 0; j < SBX_WG_LONS; j++) {
            int16_t *v = g->p[i][j][l];
            double a = g->p[i][j][below][what], b = g->p[i][j][above][what];
            v[what] = (int16_t)floor(a + (b - a) * t + 0.5);
        }
}

int sbx_windgrid_finish(sbx_windgrid *g, const unsigned have[SBX_WG_WHAT])
{
    unsigned wind = have[SBX_WG_U] & have[SBX_WG_V], l, i, j;
    if ((wind & (wind - 1u)) == 0) /* none, or one */
        return -1;
    for (l = 0; l < SBX_WG_LEVELS; l++) {
        if (!(wind & (1u << l))) {
            fill_level(g, l, SBX_WG_U, wind);
            fill_level(g, l, SBX_WG_V, wind);
        }
        if (have[SBX_WG_T] & (1u << l))
            continue;
        if (have[SBX_WG_T] != 0)
            fill_level(g, l, SBX_WG_T, have[SBX_WG_T]);
        else
            for (i = 0; i < SBX_WG_LATS; i++)
                for (j = 0; j < SBX_WG_LONS; j++)
                    sbx_windgrid_set(g, l, SBX_WG_T, i, j, sbx_isa_c((double)sbx_wg_ft[l]));
    }
    return 0;
}

/* ---- as text ---- */

#define TILES_ROUND 18u /* and ten from pole to pole, the last one with only the pole in it */

static double east(double lon)
{
    lon = fmod(lon, 360.0);
    if (lon < 0.0)
        lon += 360.0;
    return lon < 360.0 ? lon : 0.0;
}

unsigned sbx_windgrid_tile(sbx_pt p)
{
    double lat = p.lat > 90.0 ? 90.0 : p.lat < -90.0 ? -90.0 : p.lat;
    unsigned i = (unsigned)((lat + 90.0) / SBX_WG_DEG) / SBX_WG_TILE, j = (unsigned)(east(p.lon) / SBX_WG_DEG) / SBX_WG_TILE;
    return i * TILES_ROUND + (j < TILES_ROUND ? j : TILES_ROUND - 1u);
}

static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void sbx_windgrid_tile_write(const sbx_windgrid *g, unsigned tile, char out[SBX_WG_TILE_TEXT + 1u])
{
    unsigned i, j, l, k, i0 = tile / TILES_ROUND * SBX_WG_TILE, j0 = tile % TILES_ROUND * SBX_WG_TILE;
    for (i = 0; i < SBX_WG_TILE; i++)
        for (j = 0; j < SBX_WG_TILE; j++)
            for (l = 0; l < SBX_WG_LEVELS; l++)
                for (k = 0; k < SBX_WG_WHAT; k++) {
                    unsigned v = (unsigned)((i0 + i < SBX_WG_LATS ? g->p[i0 + i][j0 + j][l][k] : 0) + 2048);
                    *out++ = digits[v >> 6 & 63u];
                    *out++ = digits[v & 63u];
                }
    *out = '\0';
}

static int digit(char c)
{
    const char *at = c != '\0' ? strchr(digits, c) : NULL;
    return at != NULL ? (int)(at - digits) : -1;
}

int sbx_windgrid_tile_read(sbx_windgrid *g, unsigned tile, slice text)
{
    unsigned i, j, l, k, i0 = tile / TILES_ROUND * SBX_WG_TILE, j0 = tile % TILES_ROUND * SBX_WG_TILE;
    const char *p = text.p;
    if (tile >= SBX_WG_TILES || text.n != SBX_WG_TILE_TEXT)
        return -1;
    for (i = 0; i < SBX_WG_TILE; i++)
        for (j = 0; j < SBX_WG_TILE; j++)
            for (l = 0; l < SBX_WG_LEVELS; l++)
                for (k = 0; k < SBX_WG_WHAT; k++, p += 2) {
                    int a = digit(p[0]), b = digit(p[1]), v = a * 64 + b - 2048;
                    if (a < 0 || b < 0 || v < -SBX_WG_MOST)
                        return -1;
                    if (i0 + i < SBX_WG_LATS)
                        g->p[i0 + i][j0 + j][l][k] = (int16_t)v;
                }
    return 0;
}

/* The point of n in a row, from `from` on, that is nearest to i; round: behind the last comes the first. */
static unsigned nearest(unsigned i, unsigned from, unsigned n, unsigned round, unsigned *off)
{
    unsigned last = from + n - 1u, a, b;
    if (i >= from && i <= last) {
        *off = 0;
        return i;
    }
    a = i < from ? from - i : round > 0 ? from + round - i : UINT32_MAX;
    b = i > last ? i - last : round > 0 ? i + round - last : UINT32_MAX;
    *off = a < b ? a : b;
    return a < b ? from : last;
}

void sbx_windgrid_tiles_finish(sbx_windgrid *g, const unsigned char have[SBX_WG_TILES])
{
    unsigned i, j, t;
    g->part = 1;
    for (i = 0; i < SBX_WG_LATS; i++) {
        double c = cos(((double)i * SBX_WG_DEG - 90.0) * RAD);
        for (j = 0; j < SBX_WG_LONS; j++) {
            double best = 1e18;
            unsigned bi = 0, bj = 0;
            if (have[i / SBX_WG_TILE * TILES_ROUND + j / SBX_WG_TILE])
                continue;
            for (t = 0; t < SBX_WG_TILES; t++) {
                unsigned di, dj, y, x, i0 = t / TILES_ROUND * SBX_WG_TILE, rows = SBX_WG_LATS - i0 < SBX_WG_TILE ? SBX_WG_LATS - i0 : SBX_WG_TILE;
                double d;
                if (!have[t])
                    continue;
                y = nearest(i, i0, rows, 0, &di);
                x = nearest(j, t % TILES_ROUND * SBX_WG_TILE, SBX_WG_TILE, SBX_WG_LONS, &dj);
                d = (double)di * di + (double)dj * dj * c * c;
                if (d < best) {
                    best = d;
                    bi = y;
                    bj = x;
                }
            }
            if (best < 1e17)
                memcpy(g->p[i][j], g->p[bi][bj], sizeof(point));
        }
    }
}

/* ---- in it ---- */

typedef struct { /* where a place is between the points of a grid */
    unsigned i, j, j1;
    double fi, fj;
} spot;

static spot spot_of(sbx_pt p)
{
    spot s;
    double y = (p.lat + 90.0) / SBX_WG_DEG, x = east(p.lon) / SBX_WG_DEG;
    y = y > 0.0 ? (y < SBX_WG_LATS - 1u ? y : SBX_WG_LATS - 1u) : 0.0;
    s.i = (unsigned)y;
    if (s.i > SBX_WG_LATS - 2u)
        s.i = SBX_WG_LATS - 2u;
    s.fi = y - s.i;
    s.j = (unsigned)x % SBX_WG_LONS;
    s.fj = x - floor(x);
    s.j1 = (s.j + 1u) % SBX_WG_LONS;
    return s;
}

/* u, v (knots) and temperature between the four points and two levels around it. */
static void in_grid(const sbx_windgrid *g, const spot *s, unsigned l, double fl, double part, double sum[SBX_WG_WHAT])
{
    const point *a = &g->p[s->i][s->j], *b = &g->p[s->i][s->j1], *c = &g->p[s->i + 1u][s->j], *d = &g->p[s->i + 1u][s->j1];
    double wa = (1.0 - s->fi) * (1.0 - s->fj), wb = (1.0 - s->fi) * s->fj, wc = s->fi * (1.0 - s->fj), wd = s->fi * s->fj;
    int k;
    for (k = 0; k < SBX_WG_WHAT; k++) {
        double lo = wa * (*a)[l][k] + wb * (*b)[l][k] + wc * (*c)[l][k] + wd * (*d)[l][k];
        double hi = wa * (*a)[l + 1u][k] + wb * (*b)[l + 1u][k] + wc * (*c)[l + 1u][k] + wd * (*d)[l + 1u][k];
        sum[k] += part * 0.1 * (lo + (hi - lo) * fl) * (k == SBX_WG_T ? 1.0 : KT_MS);
    }
}

int64_t sbx_wind_time(const sbx_wind *w, uint32_t ms) { return w->t0 != 0 ? w->t0 + ms / 1000u : 0; }

int64_t sbx_wind_step(int64_t t) { return t - ((t % SBX_WIND_STEP_S) + SBX_WIND_STEP_S) % SBX_WIND_STEP_S; }

/* The forecast there. 0: there is none. */
static int forecast(const sbx_wind *w, const spot *s, double alt, uint32_t ms, sbx_uv *out, double *temp)
{
    double sum[SBX_WG_WHAT] = {0.0, 0.0, 0.0}, f = 0.0, fl;
    const sbx_windgrid *a = w->g[0], *b = w->g[1];
    unsigned l;
    if (!w->real || (a == NULL && b == NULL))
        return 0;
    if (a == NULL)
        a = b;
    if (b != NULL)
        f = way(a, b, (double)w->t0 + ms / 1000.0);
    for (l = 0; l + 2u < SBX_WG_LEVELS && alt >= (double)sbx_wg_ft[l + 1u]; l++)
        ;
    fl = (alt - (double)sbx_wg_ft[l]) / ((double)sbx_wg_ft[l + 1u] - (double)sbx_wg_ft[l]);
    fl = fl > 0.0 ? (fl < 1.0 ? fl : 1.0) : 0.0;
    in_grid(a, s, l, fl, 1.0 - f, sum);
    if (f > 0.0)
        in_grid(b, s, l, fl, f, sum);
    out->u = sum[SBX_WG_U];
    out->v = sum[SBX_WG_V];
    *temp = sum[SBX_WG_T];
    return 1;
}

/* ---- the ground ------------------------------------------------------------------------------ */

#define MAST_FT 33.0      /* reports are of 10 m above the ground */
#define POWER (1.0 / 7.0) /* how the wind grows from there on, over open country and in air that is well mixed */
#define BACKS 25.0        /* degrees that the ground turns it, to the left in the north */

/* How much of the way from the wind on the ground to the one above the layer it is at that height: 0 .. 1. */
static double layer(double agl)
{
    double low = pow(MAST_FT / SBX_WIND_LAYER_FT, POWER);
    if (agl <= MAST_FT)
        return 0.0;
    if (agl >= SBX_WIND_LAYER_FT)
        return 1.0;
    return (pow(agl / SBX_WIND_LAYER_FT, POWER) - low) / (1.0 - low);
}

/* What is left on the ground of a wind above that layer. */
static sbx_uv estimate(sbx_uv w, double lat)
{
    double a = BACKS * RAD * (lat > 15.0 ? 1.0 : lat < -15.0 ? -1.0 : lat / 15.0), k = pow(MAST_FT / SBX_WIND_LAYER_FT, POWER);
    sbx_uv r;
    r.u = k * (w.u * cos(a) - w.v * sin(a));
    r.v = k * (w.u * sin(a) + w.v * cos(a));
    return r;
}

int sbx_wind_ground(const sbx_wind *w, const sbx_wind_station *t, uint32_t ms, sbx_blow *out)
{
    sbx_uv up;
    double temp;
    spot s;
    memset(out, 0, sizeof *out);
    if (t->have & SBX_BLOW_HAND) {
        *out = t->hand;
        return SBX_BLOW_HAND;
    }
    if (w->have_all && !(t->have & SBX_BLOW_FREE)) {
        *out = w->all;
        return SBX_BLOW_HAND;
    }
    if (w->real && (t->have & SBX_BLOW_REPORT)) {
        *out = t->report;
        return SBX_BLOW_REPORT;
    }
    s = spot_of(t->pos);
    if (!forecast(w, &s, t->ft + SBX_WIND_LAYER_FT, ms, &up, &temp))
        return 0;
    out->w = estimate(up, t->pos.lat);
    return SBX_BLOW_ESTIMATE;
}

/* Its report, and what is left of the one before. */
static sbx_blow reported(const sbx_wind_station *t, uint32_t ms)
{
    sbx_blow b = t->report;
    if ((t->have & SBX_BLOW_WAS) && ms - t->was_ms < SBX_WIND_TURNS_S * 1000u) {
        double turned = (ms - t->was_ms) / (SBX_WIND_TURNS_S * 1000.0);
        b.w = mix(t->was.w, b.w, turned);
        b.gust = t->was.gust + (b.gust - t->was.gust) * turned;
    }
    return b;
}

void sbx_wind_reported(sbx_wind_station *t, const sbx_blow *b, int64_t at, uint32_t ms)
{
    t->at = at;
    if ((t->have & SBX_BLOW_REPORT) && memcmp(b, &t->report, sizeof *b) == 0)
        return;
    if (t->have & SBX_BLOW_REPORT) {
        t->was = reported(t, ms);
        t->was_ms = ms;
        t->have |= SBX_BLOW_WAS;
    }
    t->report = *b;
    t->have |= SBX_BLOW_REPORT;
}

/* The ground around that place, from the stations near it: how much of what it says counts (0: none is near). */
static double ground(const sbx_wind *w, sbx_pt p, uint32_t ms, sbx_blow *out, double *ft)
{
    double sum = 0.0, most = 0.0, c = cos(p.lat * RAD);
    unsigned i;
    memset(out, 0, sizeof *out);
    *ft = 0.0;
    for (i = 0; i < w->nst; i++) {
        const sbx_wind_station *t = &w->st[i];
        double y = (t->pos.lat - p.lat) * 60.0, x, d, near, k;
        sbx_blow b;
        if (fabs(y) >= SBX_WIND_FAR_NM)
            continue;
        x = t->pos.lon - p.lon;
        x = (x > 180.0 ? x - 360.0 : x < -180.0 ? x + 360.0 : x) * 60.0 * c;
        d = sqrt(x * x + y * y);
        if (d >= SBX_WIND_FAR_NM)
            continue;
        near = d <= SBX_WIND_NEAR_NM ? 1.0 : (SBX_WIND_FAR_NM - d) / (SBX_WIND_FAR_NM - SBX_WIND_NEAR_NM);
        near = near * near * (3.0 - 2.0 * near);
        k = near / (d * d + 0.05); /* right at a station the others count for nothing */
        if (sbx_wind_ground(w, t, ms, &b) == SBX_BLOW_REPORT)
            b = reported(t, ms);
        out->w.u += k * b.w.u;
        out->w.v += k * b.w.v;
        out->gust += k * b.gust;
        *ft += k * t->ft;
        sum += k;
        most = near > most ? near : most;
    }
    if (sum > 0.0) {
        out->w.u /= sum;
        out->w.v /= sum;
        out->gust /= sum;
        *ft /= sum;
    }
    return most;
}

/* ---- all of it together ------------------------------------------------------------------------ */

const double sbx_wind_standard_ft[SBX_WIND_STANDARD] = {3000, 6000, 9000, 12000, 18000, 24000, 30000, 34000, 39000, 45000, 53000};

/* A place, and what is known of the ground there. */
typedef struct {
    const sbx_wind *w;
    uint32_t ms;
    spot s;
    double near, ft;         /* how much the stations around it count, and how high the ground is there */
    sbx_uv g;                /* what they say */
    sbx_uv low;              /* the same with what is set for everywhere, */
    double low_ft;           /* and the ground of that */
} place;

/* The wind there but for what was set by hand for altitudes. */
static sbx_uv between(const place *p, double alt, double *temp)
{
    sbx_uv up, over;
    double k, t;
    if (!forecast(p->w, &p->s, alt, p->ms, &up, temp)) { /* calm, but the wind on the ground is also that of the circuit */
        *temp = sbx_isa_c(alt);
        k = (p->low_ft + SBX_WIND_LAYER_FT - alt) / (SBX_WIND_LAYER_FT - SBX_WIND_CIRCUIT_FT);
        k = k > 0.0 ? (k < 1.0 ? k : 1.0) : 0.0;
        up.u = k * p->low.u;
        up.v = k * p->low.v;
        return up;
    }
    k = layer(alt - p->ft);
    if (p->near > 0.0 && k < 1.0) {
        (void)forecast(p->w, &p->s, p->ft + SBX_WIND_LAYER_FT, p->ms, &over, &t);
        up = mix(up, mix(p->g, over, k), p->near);
    }
    return up;
}

/* And with it. */
static sbx_uv aloft(const place *p, double alt, double *temp)
{
    const sbx_wind_level *lo = NULL, *hi = NULL;
    sbx_uv is = between(p, alt, temp);
    double up = 1e9, down = p->low_ft, t; /* the next standard altitudes above lo and below hi: there it is not theirs any more */
    unsigned i;
    for (i = 0; i < p->w->nlevel && hi == NULL; i++)
        if (p->w->level[i].ft > alt)
            hi = &p->w->level[i];
        else
            lo = &p->w->level[i];
    for (i = SBX_WIND_STANDARD; i-- > 0 && lo != NULL;)
        if (sbx_wind_standard_ft[i] >= lo->ft + SBX_WIND_APART_FT)
            up = sbx_wind_standard_ft[i];
    for (i = 0; i < SBX_WIND_STANDARD && hi != NULL; i++)
        if (sbx_wind_standard_ft[i] <= hi->ft - SBX_WIND_APART_FT && sbx_wind_standard_ft[i] > down)
            down = sbx_wind_standard_ft[i];
    if (lo != NULL && hi != NULL && up > down)
        return mix(lo->w, hi->w, (alt - lo->ft) / (hi->ft - lo->ft));
    if (lo != NULL && alt < up)
        return up < 1e9 ? mix(lo->w, between(p, up, &t), (alt - lo->ft) / (up - lo->ft)) : lo->w;
    if (hi != NULL && alt > down)
        return mix(between(p, down, &t), hi->w, (alt - down) / (hi->ft - down));
    return is;
}

void sbx_wind_at(const sbx_wind *w, sbx_pt at, double alt, uint32_t ms, sbx_air_now *out)
{
    static const sbx_uv calm = {0.0, 0.0};
    sbx_blow g;
    place p;
    p.w = w;
    p.ms = ms;
    p.s = spot_of(at);
    p.near = ground(w, at, ms, &g, &p.ft);
    p.g = g.w;
    p.low = mix(w->have_all ? w->all.w : calm, g.w, p.near);
    p.low_ft = p.near * p.ft + (1.0 - p.near) * w->all_ft;
    out->gust = p.near * g.gust * (1.0 - layer(alt - p.ft)) + (1.0 - p.near) * (w->have_all ? w->all.gust : 0.0) * (1.0 - layer(alt - w->all_ft));
    out->w = aloft(&p, alt, &out->temp_c);
}

/* ---- what is in it ---------------------------------------------------------------------------------- */

sbx_blow sbx_blow_of(const sbx_wind_report *r)
{
    sbx_blow b;
    memset(&b, 0, sizeof b);
    if (!r->known)
        return b;
    b.vrb = r->vrb;
    if (r->vrb)
        b.gust = r->gust_kt > r->kt ? r->gust_kt : r->kt;
    else {
        b.w = sbx_uv_from(r->dir, r->kt);
        b.gust = r->gust_kt > r->kt ? r->gust_kt - r->kt : 0.0;
    }
    return b;
}

sbx_wind_station *sbx_wind_find(sbx_wind *w, const char *icao)
{
    unsigned i;
    for (i = 0; i < w->nst; i++)
        if (strcmp(w->st[i].icao, icao) == 0)
            return &w->st[i];
    return NULL;
}

sbx_wind_station *sbx_wind_station_at(sbx_wind *w, const char *icao, sbx_pt pos, double ft)
{
    sbx_wind_station *t = sbx_wind_find(w, icao);
    unsigned i;
    if (t == NULL && w->nst < SBX_WIND_STATIONS)
        t = &w->st[w->nst++];
    else if (t == NULL) {
        double far = -1.0;
        for (i = 0; i < w->nst; i++) {
            double d = sbx_dist_nm(w->st[i].pos, pos);
            if (!(w->st[i].have & SBX_BLOW_HAND) && d > far) {
                far = d;
                t = &w->st[i];
            }
        }
        if (t == NULL)
            return NULL;
    } else {
        t->pos = pos;
        t->ft = ft;
        return t;
    }
    memset(t, 0, sizeof *t);
    (void)sbxt_copy(t->icao, sizeof t->icao, slice_cstr(icao));
    t->pos = pos;
    t->ft = ft;
    return t;
}

void sbx_wind_forget(sbx_wind *w, const char *icao)
{
    sbx_wind_station *t = sbx_wind_find(w, icao);
    if (t != NULL)
        *t = w->st[--w->nst];
}

void sbx_wind_everywhere(sbx_wind *w, sbx_uv v, double ft)
{
    unsigned i;
    memset(&w->all, 0, sizeof w->all);
    w->have_all = 1;
    w->all.w = v;
    w->all_ft = ft;
    w->nlevel = 0;
    for (i = 0; i < w->nst; i++)
        w->st[i].have &= (unsigned char)~(SBX_BLOW_HAND | SBX_BLOW_FREE);
    for (i = 0; i < SBX_WIND_STANDARD; i++)
        (void)sbx_wind_level_set(w, sbx_wind_standard_ft[i], v);
}

int sbx_wind_level_off(sbx_wind *w, double ft)
{
    unsigned i;
    for (i = 0; i < w->nlevel && fabs(w->level[i].ft - ft) >= 50.0; i++)
        ;
    if (i == w->nlevel)
        return -1;
    memmove(&w->level[i], &w->level[i + 1u], (w->nlevel - i - 1u) * sizeof w->level[0]);
    w->nlevel--;
    return 0;
}

int sbx_wind_level_set(sbx_wind *w, double ft, sbx_uv v)
{
    unsigned i;
    (void)sbx_wind_level_off(w, ft);
    if (w->nlevel == SBX_WIND_BY_HAND)
        return -1;
    for (i = w->nlevel; i > 0 && w->level[i - 1u].ft > ft; i--)
        w->level[i] = w->level[i - 1u];
    w->level[i].ft = ft;
    w->level[i].w = v;
    w->nlevel++;
    return 0;
}

void sbx_wind_grid(sbx_wind *w, const sbx_windgrid *g, uint32_t ms)
{
    const sbx_windgrid *x[3], *before = NULL, *after = NULL;
    int64_t t = sbx_wind_time(w, ms);
    int i;
    x[0] = w->g[0];
    x[1] = w->g[1];
    x[2] = sbx_windgrid_keep(g);
    for (i = 0; i < 3; i++) {
        if (x[i] == NULL)
            continue;
        if (x[i]->valid <= t && (before == NULL || x[i]->valid >= before->valid))
            before = x[i];
        if (x[i]->valid > t && (after == NULL || x[i]->valid <= after->valid))
            after = x[i];
    }
    w->g[0] = sbx_windgrid_keep(before);
    w->g[1] = sbx_windgrid_keep(after);
    for (i = 0; i < 3; i++)
        sbx_windgrid_drop(x[i]);
}

int sbx_wind_catch_up(sbx_wind *w, const sbx_windgrid *a, const sbx_windgrid *b, int64_t now, uint32_t ms)
{
    sbx_windgrid *was = sbx_windgrid_between(w->g[0], w->g[1], sbx_wind_time(w, ms)), *to = sbx_windgrid_between(a, b, now + SBX_WIND_TURNS_S);
    if (was == NULL || to == NULL) {
        sbx_windgrid_drop(was);
        sbx_windgrid_drop(to);
        return -1;
    }
    was->valid = now; /* the old one goes over into the new one as one forecast into the next */
    sbx_windgrid_drop(w->g[0]);
    sbx_windgrid_drop(w->g[1]);
    w->g[0] = was;
    w->g[1] = to;
    w->t0 = now - ms / 1000u;
    return 0;
}

/* ---- reports --------------------------------------------------------------------------------------------- */

#define REPORT_MOST_KT 250.0 /* 220 kt is the most that was ever measured on the ground: more is a damaged report */

static int number(const char *p, size_t n, int *v)
{
    size_t i;
    *v = 0;
    for (i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9')
            return -1;
        *v = *v * 10 + (p[i] - '0');
    }
    return 0;
}

int sbx_wind_group(slice z, sbx_wind_report *out)
{
    static const struct {
        const char *unit;
        double kt;
    } units[] = {{"KT", 1.0}, {"MPS", KT_MS}, {"KMH", 1.0 / 1.852}};
    char w[16];
    size_t n, i, k;
    int dir = 0, kt, gust = 0;
    memset(out, 0, sizeof *out);
    if (z.n >= sizeof w)
        return -1;
    for (i = 0; i < z.n; i++)
        w[i] = sbxt_up(z.p[i]);
    w[z.n] = '\0';
    n = z.n;
    for (k = 0; k < sizeof units / sizeof units[0]; k++) {
        size_t u = strlen(units[k].unit);
        if (n > u && strcmp(w + n - u, units[k].unit) == 0) {
            n -= u;
            break;
        }
    }
    if (k == sizeof units / sizeof units[0] || n < 5u)
        return -1;
    if (strspn(w, "/") >= 5u)
        return 0; /* the station does not know */
    out->vrb = strncmp(w, "VRB", 3) == 0;
    if (!out->vrb && (number(w, 3, &dir) != 0 || dir > 360))
        return -1;
    for (i = 3; i < n && w[i] != 'G'; i++) /* two digits, or three */
        ;
    if (i < 5u || i > 6u || number(w + 3, i - 3u, &kt) != 0)
        return -1;
    if (i < n && (n - i < 3u || n - i > 4u || number(w + i + 1u, n - i - 1u, &gust) != 0))
        return -1;
    if (kt * units[k].kt > REPORT_MOST_KT || gust * units[k].kt > REPORT_MOST_KT)
        return -1;
    out->known = 1;
    out->kt = kt * units[k].kt;
    out->gust_kt = gust * units[k].kt;
    out->dir = kt == 0 ? 0.0 : dir;
    return 0;
}

int sbx_wind_metar(slice r, sbx_wind_report *out)
{
    size_t i = 0;
    memset(out, 0, sizeof *out);
    while (i < r.n) {
        size_t from;
        slice w;
        while (i < r.n && (unsigned char)r.p[i] <= ' ')
            i++;
        for (from = i; i < r.n && (unsigned char)r.p[i] > ' '; i++)
            ;
        w = slice_make(r.p + from, i - from);
        if (slice_eq_cstr(w, "RMK") || slice_eq_cstr(w, "TEMPO") || slice_eq_cstr(w, "BECMG"))
            break; /* what comes now is of another time */
        if (sbx_wind_group(w, out) == 0)
            return 0;
    }
    return -1;
}

/* The day of the month, of a day counted from 1970-01-01. */
static int month_day(int64_t days)
{
    int e = (int)((days + 719468) % 146097), y = (e - e / 1460 + e / 36524 - e / 146096) / 365, d = e - (365 * y + y / 4 - y / 100), m = (5 * d + 2) / 153;
    return d - (153 * m + 2) / 5 + 1;
}

int64_t sbx_wind_metar_time(slice r, int64_t now)
{
    size_t i;
    for (i = 0; i + 7u <= r.n; i++) {
        int day, hour, minute;
        int64_t t;
        if (r.p[i + 6u] != 'Z' || (i > 0 && (unsigned char)r.p[i - 1u] > ' ') || (i + 7u < r.n && (unsigned char)r.p[i + 7u] > ' ') ||
            number(r.p + i, 2, &day) != 0 || number(r.p + i + 2u, 2, &hour) != 0 || number(r.p + i + 4u, 2, &minute) != 0)
            continue;
        if (day < 1 || day > 31 || hour > 23 || minute > 59)
            break;
        /* Which month it was does not matter: a report is hours old, not weeks. */
        for (t = now - now % 86400 + 86400; t > now - 27 * 86400; t -= 86400)
            if (month_day(t / 86400) == day && t + hour * 3600 + minute * 60 <= now + 3600)
                return t + hour * 3600 + minute * 60;
        break;
    }
    return now;
}

/* ---- speeds ----------------------------------------------------------------------------------------------------- */

int sbx_wind_crab(sbx_uv w, double track, double tas, double *hdg, double *gs)
{
    double e = sin(track * RAD), n = cos(track * RAD), along = w.u * e + w.v * n, across = w.u * n - w.v * e; /* to the right */
    double x = tas > 0.0 ? across / tas : 2.0;
    if (fabs(x) >= 1.0 || tas * sqrt(1.0 - x * x) + along <= 0.0) {
        double dir, kt;
        sbx_uv_say(w, &dir, &kt);
        *hdg = dir;
        *gs = fabs(tas - kt);
        return 0;
    }
    *hdg = sbx_norm360(track - asin(x) / RAD);
    *gs = tas * sqrt(1.0 - x * x) + along;
    return 1;
}

void sbx_wind_drift(sbx_uv w, double hdg, double tas, double *track, double *gs)
{
    double e = tas * sin(hdg * RAD) + w.u, n = tas * cos(hdg * RAD) + w.v;
    *gs = sqrt(e * e + n * n);
    *track = *gs > 1e-6 ? sbx_norm360(atan2(e, n) / RAD) : hdg;
}

double sbx_isa_c(double alt) { return alt < 36089.24 ? 15.0 - 0.0019812 * alt : -56.5; }

/* Pressure there against that at sea level, in the standard atmosphere: altitudes are those of the altimeter. */
static double pressure(double alt)
{
    return alt < 36089.24 ? pow(1.0 - 6.8755856e-6 * alt, 5.2558797) : 0.2233609 * exp((36089.24 - alt) / 20805.8);
}

double sbx_mach_kt(double temp_c) { return 38.967854 * sqrt(temp_c + 273.15); }

#define MACH1_KT 661.4786 /* at sea level, standard */

double sbx_tas_kt(double ias, double alt, double temp_c)
{
    double q = pow(1.0 + 0.2 * (ias / MACH1_KT) * (ias / MACH1_KT), 3.5) - 1.0;
    return sbx_mach_kt(temp_c) * sqrt(5.0 * (pow(q / pressure(alt) + 1.0, 2.0 / 7.0) - 1.0));
}

double sbx_ias_kt(double tas, double alt, double temp_c)
{
    double m = tas / sbx_mach_kt(temp_c), q = (pow(1.0 + 0.2 * m * m, 3.5) - 1.0) * pressure(alt);
    return MACH1_KT * sqrt(5.0 * (pow(q + 1.0, 2.0 / 7.0) - 1.0));
}
