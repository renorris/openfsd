/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/sim.h"
#include "text/gui.h"

#define RAD (3.14159265358979323846 / 180.0)
#define NM SBV_FT_PER_NM

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

/* ---- on the map ----------------------------------------------------------------------- */

/* A point is shown from a scale on where it is far enough from all that matter more. The scales are steps of the distance
 * that points keep, each 1.41 times the one before; which step a point begins at is worked out once. */
#define STEPS 28
#define STEP0_FT 400.0
#define HASH 16384u

struct sbn {
    const sbx_nav *n;
    sbv_plane on;
    sbn_pt *p;               /* those of the widest step first */
    size_t np, upto[STEPS + 1]; /* how many have step s or a wider one; [STEPS]: internal */
    const sbn_pt **seen;
    size_t nseen;
    sbn_seg *g;              /* by a, b: all pieces */
    size_t ng;
    const sbn_seg **run;
    size_t nrun;
};

static double apart(int step) { return STEP0_FT * pow(2.0, step / 2.0); }

static int by_rank(const void *x, const void *y)
{
    const sbn_pt *a = x, *b = y;
    int ka = a->kind == SBX_NV_FIX, kb = b->kind == SBX_NV_FIX;
    if (a->rank != b->rank)
        return a->rank - b->rank;
    return ka != kb ? ka - kb : a->pt < b->pt ? -1 : a->pt > b->pt;
}

static int by_step(const void *x, const void *y)
{
    const sbn_pt *a = x, *b = y;
    return a->step != b->step ? b->step - a->step : by_rank(x, y);
}

typedef struct {
    int32_t head[HASH], *next;
    double cell;
} grid;

static uint32_t cell_at(int32_t cx, int32_t cy) { return ((uint32_t)cx * 73856093u ^ (uint32_t)cy * 19349663u) % HASH; }

static void put_in(grid *g, const sbn_pt *p, size_t i)
{
    uint32_t c = cell_at((int32_t)floor((double)p[i].x / g->cell), (int32_t)floor((double)p[i].y / g->cell));
    g->next[i] = g->head[c];
    g->head[c] = (int32_t)i;
}

static int free_there(const grid *g, const sbn_pt *p, size_t i)
{
    int32_t cx = (int32_t)floor((double)p[i].x / g->cell), cy = (int32_t)floor((double)p[i].y / g->cell), dx, dy, k;
    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++)
            for (k = g->head[cell_at(cx + dx, cy + dy)]; k >= 0; k = g->next[k])
                if (hypot((double)p[k].x - (double)p[i].x, (double)p[k].y - (double)p[i].y) < g->cell)
                    return 0;
    return 1;
}

static int spread(sbn *s)
{
    grid *g = malloc(sizeof *g);
    size_t i, k;
    int st;
    if (g == NULL)
        return -1;
    g->next = malloc((s->np + 1u) * sizeof *g->next);
    if (g->next == NULL) {
        free(g);
        return -1;
    }
    for (i = 0; i < s->np; i++)
        s->p[i].step = -1;
    for (st = STEPS - 1; st >= 0; st--) {
        for (k = 0; k < HASH; k++)
            g->head[k] = -1;
        g->cell = apart(st);
        for (i = 0; i < s->np; i++)
            if (s->p[i].step >= 0)
                put_in(g, s->p, i);
        for (i = 0; i < s->np; i++)
            if (s->p[i].step < 0 && free_there(g, s->p, i)) {
                s->p[i].step = (signed char)st;
                put_in(g, s->p, i);
            }
    }
    free(g->next);
    free(g);
    qsort(s->p, s->np, sizeof *s->p, by_step);
    for (st = 0, i = s->np; st < STEPS; st++) {
        while (i > 0 && s->p[i - 1u].step < st)
            i--;
        s->upto[st] = i;
    }
    return 0;
}

static int by_ends(const void *x, const void *y)
{
    const sbn_seg *a = x, *b = y;
    return a->a != b->a ? (a->a < b->a ? -1 : 1) : a->b != b->b ? (a->b < b->b ? -1 : 1) : a->awy < b->awy ? -1 : a->awy > b->awy;
}

/* What matters more has a smaller rank; NOT_HERE: it is not on this map. */
#define NOT_HERE 255u
typedef struct {
    const sbx_nav *n;
    sbx_pt ref;
    unsigned char *rank;
} ranks;

static int is_near(void *ud, uint32_t i)
{
    const ranks *r = ud;
    const sbx_nav_pt *p = sbx_nav_point(r->n, i);
    if (sbx_dist_nm(r->ref, p->pos) > SBN_NM) /* it goes by latitude and longitude: at a pole that is far more */
        return 0;
    r->rank[i] = p->apt[0] != '\0' ? 3u : p->kind == SBX_NV_VOR || p->kind == SBX_NV_NDB ? 1u : 2u;
    return 0;
}

static int lines(sbn *s, unsigned char *rank)
{
    size_t i, k, n = 0, m = sbx_nav_airways(s->n);
    for (i = 0; i < m; i++)
        n += sbx_nav_airway_at(s->n, i)->n;
    s->g = malloc((n + 1u) * sizeof *s->g);
    s->run = malloc((n + 1u) * sizeof *s->run);
    if (s->g == NULL || s->run == NULL)
        return -1;
    for (i = 0; i < m; i++) {
        const sbx_nav_airway *w = sbx_nav_airway_at(s->n, i);
        for (k = 0; k + 1u < w->n; k++) {
            const sbx_nav_awpt *a = &w->p[k], *b = &w->p[k + 1u];
            const sbx_nav_pt *p = sbx_nav_point(s->n, a->pt), *q = sbx_nav_point(s->n, b->pt);
            sbn_seg *g = &s->g[s->ng];
            int back = a->pt > b->pt;
            sbv_xy x, y;
            if (a->end || p == NULL || q == NULL || a->pt == b->pt || rank[a->pt] == NOT_HERE || rank[b->pt] == NOT_HERE)
                continue;
            rank[a->pt] = rank[a->pt] > 1u ? 1u : rank[a->pt];
            rank[b->pt] = rank[b->pt] > 1u ? 1u : rank[b->pt];
            x = sbv_to(&s->on, back ? q->pos : p->pos);
            y = sbv_to(&s->on, back ? p->pos : q->pos);
            g->x0 = (float)x.x;
            g->y0 = (float)x.y;
            g->x1 = (float)y.x;
            g->y1 = (float)y.y;
            g->a = back ? b->pt : a->pt;
            g->b = back ? a->pt : b->pt;
            g->awy = (uint32_t)i;
            g->same = -1;
            g->dir = a->dir == 0 ? 0 : (a->dir == 1) != back ? 1 : 2;
            s->ng++;
        }
    }
    qsort(s->g, s->ng, sizeof *s->g, by_ends);
    for (i = 0; i + 1u < s->ng; i++)
        if (s->g[i].a == s->g[i + 1u].a && s->g[i].b == s->g[i + 1u].b)
            s->g[i].same = (int32_t)i + 1;
    return 0;
}

sbn *sbn_new(const sbx_nav *n, const char *icao, const sbv_plane *on)
{
    const unsigned kinds = 1u << SBX_NV_FIX | 1u << SBX_NV_VOR | 1u << SBX_NV_DME | 1u << SBX_NV_NDB;
    sbn *s = calloc(1, sizeof *s);
    size_t i, k, np = sbx_nav_points(n), nr;
    ranks here;
    const sbx_nav_route *r;
    here.n = n;
    here.ref.lat = on->lat0;
    here.ref.lon = on->lon0;
    here.rank = malloc(np + 1u);
    if (s == NULL || here.rank == NULL) {
        free(s);
        free(here.rank);
        return NULL;
    }
    s->n = sbx_nav_keep(n);
    s->on = *on;
    memset(here.rank, (int)NOT_HERE, np + 1u);
    sbx_nav_around(n, here.ref, SBN_NM, kinds, is_near, &here);
    for (i = k = 0; i < np; i++)
        k += here.rank[i] != NOT_HERE;
    s->p = malloc((k + 1u) * sizeof *s->p);
    s->seen = malloc((k + 1u) * sizeof *s->seen);
    if (s->p == NULL || s->seen == NULL || lines(s, here.rank) != 0) {
        free(here.rank);
        sbn_free(s);
        return NULL;
    }
    nr = sbx_nav_routes(n, icao, &r);
    for (i = 0; i < nr; i++)
        for (k = 0; k < r[i].nleg; k++) {
            const uint32_t of[2] = {r[i].leg[k].fix, r[i].leg[k].rec};
            int j;
            for (j = 0; j < 2; j++)
                if (of[j] != SBX_NAV_NONE && here.rank[of[j]] != NOT_HERE)
                    here.rank[of[j]] = 0;
        }
    for (i = 0; i < np; i++) {
        const sbx_nav_pt *p = here.rank[i] != NOT_HERE ? sbx_nav_point(n, (uint32_t)i) : NULL;
        sbn_pt *q = &s->p[s->np];
        sbv_xy at;
        if (p == NULL)
            continue;
        at = sbv_to(on, p->pos);
        q->x = (float)at.x;
        q->y = (float)at.y;
        q->pt = (uint32_t)i;
        q->kind = p->kind;
        q->rank = here.rank[i];
        s->np++;
    }
    free(here.rank);
    qsort(s->p, s->np, sizeof *s->p, by_rank);
    if (spread(s) != 0) {
        sbn_free(s);
        return NULL;
    }
    return s;
}

void sbn_free(sbn *s)
{
    if (s == NULL)
        return;
    sbx_nav_drop(s->n);
    free(s->p);
    free(s->seen);
    free(s->g);
    free(s->run);
    free(s);
}

const sbx_nav *sbn_data(const sbn *s) { return s->n; }
const sbv_plane *sbn_plane(const sbn *s) { return &s->on; }

/* What is in view, on the plane, and a little around it. */
static sbv_box box_of(const sbv_view *v, double more)
{
    sbv_box b;
    double w = ((double)v->w / 2.0 + more) / v->ppf, h = ((double)v->h / 2.0 + more) / v->ppf;
    b.x0 = v->cx - w;
    b.x1 = v->cx + w;
    b.y0 = v->cy - h;
    b.y1 = v->cy + h;
    return b;
}

size_t sbn_points(sbn *s, const sbv_view *v, unsigned layers, const sbn_pt *const **out)
{
    size_t i, n = s->np;
    int st = 0, most;
    double across = v->ppf > 0.0 ? (double)v->w / v->ppf / NM : 1e9;
    sbv_box b;
    s->nseen = 0;
    *out = s->seen;
    if (!(layers & (SBN_FIXES | SBN_NAVAIDS)) || v->ppf <= 0.0)
        return 0;
    while (st < STEPS && apart(st) * v->ppf < SBN_APART)
        st++;
    if (st == STEPS)
        return 0;
    if (st > 0)
        n = s->upto[st];
    most = across > 250.0 ? 1 : across > 90.0 ? 2 : 3;
    b = box_of(v, 8.0);
    for (i = 0; i < n; i++) {
        const sbn_pt *p = &s->p[i];
        if (p->rank > most || (double)p->x < b.x0 || (double)p->x > b.x1 || (double)p->y < b.y0 || (double)p->y > b.y1 ||
            !(layers & (p->kind == SBX_NV_FIX ? SBN_FIXES : SBN_NAVAIDS)))
            continue;
        s->seen[s->nseen++] = p;
    }
    return s->nseen;
}

const sbn_pt *sbn_at(const sbn *s, const sbv_view *v, double x, double y, double within)
{
    const sbn_pt *best = NULL;
    size_t i;
    for (i = 0; i < s->nseen; i++) {
        double sx, sy, d;
        sbv_xy q;
        q.x = (double)s->seen[i]->x;
        q.y = (double)s->seen[i]->y;
        sbv_screen(v, q, &sx, &sy);
        d = hypot(sx - x, sy - y);
        if (d < within) {
            within = d;
            best = s->seen[i];
        }
    }
    return best;
}

size_t sbn_airways(sbn *s, const sbv_view *v, const sbn_seg *const **out)
{
    sbv_box b;
    size_t i;
    s->nrun = 0;
    *out = s->run;
    if (v->ppf <= 0.0)
        return 0;
    b = box_of(v, 2.0);
    for (i = 0; i < s->ng; i++) {
        const sbn_seg *g = &s->g[i];
        if (((double)g->x0 < b.x0 && (double)g->x1 < b.x0) || ((double)g->x0 > b.x1 && (double)g->x1 > b.x1) ||
            ((double)g->y0 < b.y0 && (double)g->y1 < b.y0) || ((double)g->y0 > b.y1 && (double)g->y1 > b.y1) ||
            (i > 0 && s->g[i - 1u].same == (int32_t)i))
            continue;
        s->run[s->nrun++] = g;
    }
    return s->nrun;
}

void sbn_seg_name(const sbn *s, const sbn_seg *g, char *out, size_t cap)
{
    gm_str z;
    int n = 0;
    gm_str_init(&z, out, cap);
    for (;; g = &s->g[g->same]) {
        gm_str_puts(&z, n > 0 ? " " : "");
        gm_str_puts(&z, sbx_nav_airway_at(s->n, g->awy)->id);
        if (g->same < 0 || ++n == 4)
            return;
    }
}

/* ---- an airport's procedures ------------------------------------------------------------ */

static size_t of_kind(const sbx_nav *n, const char *apt, int kind, const sbx_nav_route **first)
{
    size_t i, m, k = sbx_nav_routes(n, apt, first);
    for (i = 0; i < k && (*first)[i].kind != kind; i++) {}
    for (m = i; m < k && (*first)[m].kind == kind; m++) {}
    if (m > i)
        *first += i;
    return m - i;
}

/* How exact an approach is: a small number first. */
static int app_order(char type)
{
    static const char ORDER[] = "IJGLXUBHRPDVSNQT";
    const char *at = type != '\0' ? strchr(ORDER, type) : NULL;
    return at != NULL ? (int)(at - ORDER) : (int)sizeof ORDER;
}

static int by_use(const void *x, const void *y)
{
    const sbn_proc *a = x, *b = y;
    int c = app_order(a->type) - app_order(b->type);
    if ((a->rwy[0] == '\0') != (b->rwy[0] == '\0'))
        return a->rwy[0] == '\0' ? 1 : -1;
    c = c != 0 ? c : strcmp(a->rwy, b->rwy);
    return c != 0 ? c : strcmp(a->id, b->id);
}

size_t sbn_procs(const sbx_nav *n, const char *apt, int kind, const char *rwy, sbn_proc *out, size_t cap)
{
    const sbx_nav_route *r;
    size_t i, k, m, k0 = of_kind(n, apt, kind, &r), got = 0;
    for (i = 0; i < k0 && got < cap; i = k) {
        int serves = 0, parted = 0;
        const sbx_nav_route *f = &r[i];
        for (k = i; k < k0 && strcmp(r[k].id, r[i].id) == 0; k++) {
            if (r[k].part == SBX_NR_FINAL)
                f = &r[k];
            if (kind == SBX_NP_APPROACH)
                continue;
            parted |= r[k].part == SBX_NR_RUNWAY;
            serves |= (r[k].part == SBX_NR_RUNWAY || (r[k].part == SBX_NR_COMMON && r[k].trans[0] != '\0')) &&
                      sbx_nav_serves(r[k].trans, rwy);
        }
        if (kind == SBX_NP_APPROACH)
            serves = strcmp(f->rwy, rwy) == 0;
        else if (!parted && !serves) { /* one part for every runway, unless it names one */
            for (serves = 1, m = i; m < k; m++)
                serves &= r[m].part != SBX_NR_COMMON || r[m].trans[0] == '\0';
        }
        if (rwy[0] != '\0' && !serves)
            continue;
        memset(&out[got], 0, sizeof out[got]);
        copy(out[got].id, sizeof out[got].id, f->id);
        if (kind == SBX_NP_APPROACH) {
            out[got].type = f->type;
            copy(out[got].rwy, sizeof out[got].rwy, f->rwy);
            sbx_app_words(out[got].name, sizeof out[got].name, f->type, f->id, f->rwy);
        } else
            copy(out[got].name, sizeof out[got].name, f->id);
        got++;
    }
    if (kind == SBX_NP_APPROACH)
        qsort(out, got, sizeof *out, by_use);
    return got;
}

size_t sbn_transitions(const sbx_nav *n, const char *apt, int kind, const char *id, char out[][8], size_t cap)
{
    const sbx_nav_route *r;
    size_t i, k = of_kind(n, apt, kind, &r), got = 0;
    int part = kind == SBX_NP_APPROACH ? SBX_NR_TRANSITION : SBX_NR_ENROUTE;
    for (i = 0; i < k && got < cap; i++)
        if (r[i].part == part && strcmp(r[i].id, id) == 0 && r[i].trans[0] != '\0')
            copy(out[got++], 8, r[i].trans);
    return got;
}

size_t sbn_app_runways(const sbx_nav *n, const char *apt, char out[][4], size_t cap)
{
    const sbx_nav_route *r;
    size_t i, m, k = of_kind(n, apt, SBX_NP_APPROACH, &r), got = 0;
    int circling = 0;
    for (i = 0; i < k; i++) {
        size_t at;
        if (r[i].part != SBX_NR_FINAL)
            continue;
        if (r[i].rwy[0] == '\0') {
            circling = 1;
            continue;
        }
        for (at = 0; at < got && strcmp(out[at], r[i].rwy) < 0; at++) {}
        if ((at < got && strcmp(out[at], r[i].rwy) == 0) || got == cap)
            continue;
        for (m = got++; m > at; m--)
            memcpy(out[m], out[m - 1u], 4);
        copy(out[at], 4, r[i].rwy);
    }
    if (circling && got < cap)
        out[got++][0] = '\0';
    return got;
}

static sbx_pt off(sbx_pt c, double brg, double nm)
{
    sbx_pt p;
    gm_destination(c.lat, c.lon, brg, nm, &p.lat, &p.lon);
    return p;
}

static void add(sbx_pt *out, size_t cap, size_t *n, sbx_pt p)
{
    if (*n < cap)
        out[(*n)++] = p;
}

/* Round c from the last point to `to`. */
static void arc(sbx_pt *out, size_t cap, size_t *n, sbx_pt c, sbx_pt to, char turn)
{
    sbx_pt from;
    double a, b, r, sweep;
    int i, k;
    if (*n == 0)
        return;
    from = out[*n - 1u];
    a = gm_bearing_deg(c.lat, c.lon, from.lat, from.lon);
    b = gm_bearing_deg(c.lat, c.lon, to.lat, to.lon);
    r = gm_dist_nm(c.lat, c.lon, to.lat, to.lon);
    sweep = fmod(b - a + 720.0, 360.0);
    if (turn == 'L')
        sweep -= 360.0;
    k = 1 + (int)(fabs(sweep) / 6.0);
    for (i = 1; i < k; i++)
        add(out, cap, n, off(c, a + sweep * i / k, r));
}

size_t sbn_trace(const sbx_nav *n, const sbx_nav_route *r, int missed, sbx_pt *out, size_t cap)
{
    size_t i, got = 0;
    int behind = 0;
    for (i = 0; i < r->nleg; i++) {
        const sbx_nav_leg *l = &r->leg[i];
        const sbx_nav_pt *p = sbx_nav_point(n, l->fix), *c;
        behind |= (l->flags & SBX_NL_MISSED) != 0;
        if (behind != missed) {
            if (p != NULL && missed) { /* it begins where the other part ends */
                got = 0;
                add(out, cap, &got, p->pos);
            }
            continue;
        }
        if (p == NULL)
            continue;
        if (l->term == SBX_PT_RF && (c = sbx_nav_point(n, l->center)) != NULL)
            arc(out, cap, &got, c->pos, p->pos, (char)l->turn);
        else if (l->term == SBX_PT_AF && (c = sbx_nav_point(n, l->rec)) != NULL)
            arc(out, cap, &got, c->pos, p->pos, (char)l->turn);
        add(out, cap, &got, p->pos);
    }
    return got > 1u ? got : 0;
}

size_t sbn_leg_path(const sbx_nav *n, const char *apt, const char *app, sbx_pt from, const v2_sbx_leg *l, sbx_pt *out, size_t cap)
{
    const sbx_nav_route *r;
    size_t i, j, got = 0, k = n != NULL && app[0] != '\0' ? of_kind(n, apt, SBX_NP_APPROACH, &r) : 0;
    sbx_pt to;
    to.lat = l->pos.lat_e7 * 1e-7;
    to.lon = l->pos.lon_e7 * 1e-7;
    for (i = 0; i < k && got == 0; i++)
        for (j = 1; j < r[i].nleg && got == 0 && strcmp(r[i].id, app) == 0; j++) {
            const sbx_nav_leg *g = &r[i].leg[j];
            const sbx_nav_pt *p = sbx_nav_point(n, g->fix), *c = sbx_nav_point(n, g->term == SBX_PT_RF ? g->center : g->rec),
                             *b = sbx_nav_point(n, g[-1].fix);
            if ((g->term != SBX_PT_RF && g->term != SBX_PT_AF) || p == NULL || c == NULL || b == NULL || strcmp(p->id, l->name) != 0 ||
                sbx_dist_nm(b->pos, from) > 0.5 || cap < 2u)
                continue;
            out[got++] = from;
            arc(out, cap, &got, c->pos, p->pos, (char)g->turn);
        }
    if (got > 0) { /* `from` was only where the arc begins */
        memmove(out, out + 1, (got - 1u) * sizeof *out);
        got--;
    }
    add(out, cap, &got, to);
    return got;
}

size_t sbn_finals(const sbx_nav *n, const char *apt, double nm, sbn_final *out, size_t cap)
{
    char rw[40][4];
    size_t i, got = 0, k = sbn_app_runways(n, apt, rw, 40);
    uint32_t p, np = (uint32_t)sbx_nav_points(n);
    for (p = 0; p < np; p++) {
        const sbx_nav_pt *q = sbx_nav_point(n, p);
        if (q->kind != SBX_NV_RUNWAY || strcmp(q->apt, apt) != 0)
            continue;
        for (i = 0; i < k && strcmp(rw[i], q->id) != 0; i++) {}
        if (i == k || got == cap)
            continue;
        copy(out[got].rwy, sizeof out[got].rwy, q->id);
        out[got].from = q->pos;
        out[got].to = off(q->pos, (double)q->course + (double)q->var + 180.0, nm);
        got++;
    }
    return got;
}

/* ---- flight plans ------------------------------------------------------------------------ */

int sbn_sign_of(const sbx_nav_pt *p)
{
    switch (p->kind) {
    case SBX_NV_VOR: return p->has_dme ? SBN_SIGN_VORDME : SBN_SIGN_VOR;
    case SBX_NV_DME: return SBN_SIGN_DME;
    case SBX_NV_NDB: return SBN_SIGN_NDB;
    case SBX_NV_RUNWAY: return SBN_SIGN_RUNWAY;
    default: return SBN_SIGN_FIX;
    }
}

/* The point of the data that a leg ends at, NULL: it is not there. */
static const sbx_nav_pt *point_of(const sbx_nav *n, const v2_sbx_leg *l)
{
    sbx_pt at;
    uint32_t i;
    at.lat = l->pos.lat_e7 * 1e-7;
    at.lon = l->pos.lon_e7 * 1e-7;
    i = n != NULL && sbn_named(l) ? sbx_nav_find(n, l->name, at, "", 0) : SBX_NAV_NONE;
    return i != SBX_NAV_NONE && sbx_dist_nm(sbx_nav_point(n, i)->pos, at) < 0.5 ? sbx_nav_point(n, i) : NULL;
}

int sbn_leg_sign(const sbx_nav *n, const v2_sbx_leg *l)
{
    const sbx_nav_pt *p;
    if (l->name[0] == '(' || l->name[0] == '\0')
        return SBN_SIGN_DOT; /* an altitude, a heading: no place of its own */
    if (l->flags & V2_SBX_L_MAP && l->name[0] >= '0' && l->name[0] <= '9')
        return SBN_SIGN_RUNWAY;
    if (l->flags & V2_SBX_L_FAF)
        return SBN_SIGN_FAF;
    p = point_of(n, l);
    if (p != NULL && p->kind != SBX_NV_FIX && p->kind <= SBX_NV_NDB)
        return sbn_sign_of(p);
    return l->flags & V2_SBX_L_OVERFLY ? SBN_SIGN_FLYOVER : SBN_SIGN_WAYPOINT;
}

int sbn_hold_sign(const sbx_nav *n, const v2_sbx_leg *l)
{
    const sbx_nav_pt *p = l->turn == 0 ? point_of(n, l) : NULL; /* an older server does not say it: as it is published there */
    const sbx_nav_hold *h = p != NULL ? sbx_nav_hold_at(n, sbx_nav_find(n, l->name, p->pos, "", 0)) : NULL;
    return l->turn == 'L' || (h != NULL && h->turn == 'L') ? SBN_SIGN_HOLD_LEFT : SBN_SIGN_HOLD_RIGHT;
}

int sbn_trans_ft(const sbx_nav *n, const char *apt)
{
    size_t i, k = n != NULL && apt[0] != '\0' ? sbx_nav_points(n) : 0;
    for (i = 0; i < k; i++) {
        const sbx_nav_pt *p = sbx_nav_point(n, (uint32_t)i);
        if (p->kind == SBX_NV_AIRPORT && strcmp(p->id, apt) == 0 && p->trans_alt > 0)
            return (int)p->trans_alt;
    }
    return 18000;
}

int sbn_vectors(const v2_sbx_leg *l) { return (l->flags & (V2_SBX_L_GAP | V2_SBX_L_OPEN)) != 0 || strcmp(l->name, "(VECT)") == 0; }

static void chart_height(char out[8], int ft, int trans_ft)
{
    gm_str s;
    gm_str_init(&s, out, 8);
    if (ft > trans_ft) {
        gm_str_puts(&s, "FL");
        gm_str_zpad(&s, (uint64_t)((ft + 50) / 100), 3);
    } else
        gm_str_zpad(&s, (uint64_t)(ft < 0 ? 0 : ft), 1);
}

void sbn_chart_of(const v2_sbx_leg *l, int trans_ft, sbn_chart *o)
{
    static const unsigned char BAR[] = {0, SBN_OVER | SBN_UNDER, SBN_UNDER, SBN_OVER, SBN_OVER, 0};
    gm_str s;
    memset(o, 0, sizeof *o);
    if (l->alt != SBX_ALT_NONE && l->alt <= SBX_ALT_GLIDE && !(l->flags & V2_SBX_L_MAP)) { /* a threshold's elevation is no limit */
        chart_height(o->alt[0], l->alt1, trans_ft);
        o->bar[0] = BAR[l->alt];
        o->n = 1;
        if (l->alt == SBX_ALT_BETWEEN) {
            chart_height(o->alt[1], l->alt2, trans_ft);
            o->bar[1] = SBN_UNDER;
            o->n = 2;
        }
    }
    if (l->spd == SBX_SPD_NONE || l->kt == 0)
        return;
    gm_str_init(&s, o->spd, sizeof o->spd);
    gm_str_fmt(&s, l->spd == SBX_SPD_MOST ? T(gui_sweatbox_navigation_limit_most) : l->spd == SBX_SPD_LEAST ? T(gui_sweatbox_navigation_limit_least)
                   : T(gui_sweatbox_navigation_limit_speed), (int)l->kt);
}

/* ---- a flight as it is drawn ---- */

#define LEGS_MOST V2_SBX_FMS_LEGS
#define PIECES_MOST (V2_SBX_FMS_POINTS + 1u)

/* The best way to share out the pieces: the sum of all distances is the least, and nobody goes back. A leg that is farther from
 * the line than `off` is left out, for that price. */
#define CORNER 3.0 /* times as far from the line as another fix may be */

void sbn_ends(const sbv_xy *line, size_t n, const sbv_xy *fix, size_t nfix, double off, double *end)
{
    unsigned short from[LEGS_MOST][PIECES_MOST]; /* which piece the leg before had, for the best way that ends here */
    unsigned char out[LEGS_MOST][PIECES_MOST];
    double cost[PIECES_MOST], least, t;
    size_t i, j, best;
    for (i = 0; i < nfix; i++)
        end[i] = -1.0;
    if (n < 2u || nfix == 0 || nfix > LEGS_MOST || n > PIECES_MOST)
        return;
    for (j = 0; j + 1u < n; j++)
        cost[j] = 0.0;
    for (i = 0; i < nfix; i++) {
        double run = 1e30;
        size_t at = 0;
        for (j = 0; j + 1u < n; j++) {
            double d = sbv_dist(fix[i], line[j], line[j + 1u], &t);
            if (cost[j] < run) { /* the leg before may end at any piece up to this one */
                run = cost[j];
                at = j;
            }
            from[i][j] = (unsigned short)at;
            out[i][j] = d >= off;
            cost[j] = run + (d < off ? d : off);
        }
    }
    least = 1e30;
    best = 0;
    for (j = 0; j + 1u < n; j++)
        if (cost[j] < least - 1.0) {
            least = cost[j];
            best = j;
        }
    for (i = nfix; i-- > 0;) {
        if (!out[i][best]) {
            (void)sbv_dist(fix[i], line[best], line[best + 1u], &t);
            end[i] = (double)best + t;
        }
        best = from[i][best];
    }
    for (i = 1, t = end[0]; i < nfix; i++) { /* two on one piece: not backwards */
        if (end[i] >= 0.0 && end[i] < t)
            end[i] = t;
        t = end[i] >= 0.0 ? end[i] : t;
    }
    /* A sharp turn at a high speed cuts the corner by more than that. Where the line goes on to a later leg it has passed this one all the
     * same: nearest to it, between the two beside it. */
    for (i = 0, t = 0.0; i < nfix; i++) {
        double to = -1.0, d, k, near_by = CORNER * off, a = t;
        if (end[i] >= 0.0) {
            t = end[i];
            continue;
        }
        for (j = i + 1u; j < nfix && to < 0.0; j++)
            to = end[j];
        for (j = (size_t)a; to >= 0.0 && (double)j < to && j + 1u < n; j++) {
            d = sbv_dist(fix[i], line[j], line[j + 1u], &k);
            k = fmin(fmax((double)j + k, a), to);
            if (d < near_by) {
                near_by = d;
                end[i] = t = k;
            }
        }
    }
}

double sbn_round(const sbv_xy *line, size_t n, double from, double to, sbv_xy fix, double off)
{
    double was = from, d, t;
    size_t j;
    int away = 0;
    for (j = from > 0.0 ? (size_t)from : 0; j + 1u < n && (double)j < to; j++) {
        d = sbv_dist(fix, line[j], line[j + 1u], &t);
        if (away && d < off && (double)j + t <= to) {
            was = (double)j + t;
            away = 0;
        }
        away |= hypot(line[j + 1u].x - fix.x, line[j + 1u].y - fix.y) > 2.0 * off;
    }
    return was;
}

#define AT_THE_AIRPORT (2.5 * SBV_FT_PER_NM) /* from the runway of the approach to the end of the one that it circles to */

int sbn_goes_around(const v2_sbx_fms *f, const sbv_xy *line, size_t n, const sbv_xy *fix)
{
    size_t i, j, first;
    double t;
    for (first = 0; first < f->nleg && (f->leg[first].flags & V2_SBX_L_DONE); first++) {}
    if (first < f->nleg && f->leg[first].sec == 4)
        return 1;
    for (i = first; i < f->nleg && f->leg[i].sec != 4; i++) {}
    if (i == f->nleg || i == first || n < 2u || hypot(line[n - 1u].x - fix[i - 1u].x, line[n - 1u].y - fix[i - 1u].y) < AT_THE_AIRPORT)
        return 0;
    for (first = i - 1u; i < f->nleg; i++) /* it could end anywhere else because of a gap: is it one of these it comes to? */
        if (hypot(fix[i].x - fix[first].x, fix[i].y - fix[first].y) > AT_THE_AIRPORT)
            for (j = 0; j + 1u < n; j++)
                if (sbv_dist(fix[i], line[j], line[j + 1u], &t) < SBV_FT_PER_NM * 3.0 && hypot(line[n - 1u].x - fix[i].x, line[n - 1u].y - fix[i].y) < SBV_FT_PER_NM * 3.0)
                    return 1;
    return 0;
}

int sbn_lands(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *icao)
{
    return a->lnav == 0 && !a->on_ground && a->st >= SBX_ST_UPWIND && a->st <= SBX_ST_LANDING && f != NULL && strcmp(f->arr, icao) == 0;
}

int sbn_off(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *icao)
{
    return a->fms != 0 && !a->on_ground && a->lnav == 0 && !sbn_lands(a, f, icao);
}

size_t sbn_over(const v2_sbx_fms *f)
{
    size_t i;
    for (i = 0; i < f->nleg; i++)
        if ((f->leg[i].flags & (V2_SBX_L_END | V2_SBX_L_DONE)) == V2_SBX_L_END)
            return i + 1u;
    return i;
}

int sbn_hold(const v2_sbx_fms *f, int around, const char *fix, int *first)
{
    size_t i;
    *first = 1;
    for (i = 0; i < f->nleg; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        if ((l->flags & (V2_SBX_L_DONE | V2_SBX_L_HOLD)) != V2_SBX_L_HOLD || (l->sec == 4 && !around))
            continue;
        if (fix[0] == '\0' || strcmp(l->name, fix) == 0)
            return (int)i;
        *first = 0;
    }
    return -1;
}

sbv_xy sbn_on(const sbv_xy *line, size_t n, double at)
{
    static const sbv_xy none;
    size_t i;
    sbv_xy p;
    if (n == 0)
        return none;
    if (at <= 0.0 || n == 1u)
        return line[0];
    i = (size_t)at;
    if (i + 1u >= n)
        return line[n - 1u];
    p.x = line[i].x + (line[i + 1u].x - line[i].x) * (at - (double)i);
    p.y = line[i].y + (line[i + 1u].y - line[i].y) * (at - (double)i);
    return p;
}

size_t sbn_cut(const sbv_xy *line, size_t n, double from, double to, sbv_xy *out, size_t cap)
{
    size_t k = 0, i;
    from = from < 0.0 ? 0.0 : from;
    to = to > (double)n - 1.0 ? (double)n - 1.0 : to;
    if (n < 2u || cap < 2u || to <= from)
        return 0;
    out[k++] = sbn_on(line, n, from);
    for (i = (size_t)from + 1u; i < n && (double)i < to && k + 1u < cap; i++)
        out[k++] = line[i];
    out[k++] = sbn_on(line, n, to);
    return k;
}

double sbn_ahead(const sbv_xy *line, size_t n, double from, double feet)
{
    size_t i;
    sbv_xy at = sbn_on(line, n, from);
    for (i = (size_t)(from < 0.0 ? 0.0 : from) + 1u; i < n; i++) {
        double d = hypot(line[i].x - at.x, line[i].y - at.y), all = hypot(line[i].x - line[i - 1u].x, line[i].y - line[i - 1u].y);
        if (d >= feet)
            return all > 0.0 ? (double)i - (d - feet) / all : (double)i;
        feet -= d;
        at = line[i];
    }
    return n > 0 ? (double)(n - 1u) : 0.0;
}

static int goes_too(sbv_xy p, sbv_xy dir, const sbv_xy *b, size_t nb, double off)
{
    size_t j;
    double t;
    for (j = 0; j + 1u < nb; j++)
        if ((b[j + 1u].x - b[j].x) * dir.x + (b[j + 1u].y - b[j].y) * dir.y > 0.0 && sbv_dist(p, b[j], b[j + 1u], &t) <= off)
            return 1;
    return 0;
}

static double feet_of(const sbv_xy *a, size_t n, double from, double to)
{
    double sum = 0.0;
    sbv_xy p = sbn_on(a, n, from), q;
    size_t i;
    for (i = (size_t)from + 1u; (double)i < to; i++) {
        sum += hypot(a[i].x - p.x, a[i].y - p.y);
        p = a[i];
    }
    q = sbn_on(a, n, to);
    return sum + hypot(q.x - p.x, q.y - p.y);
}

double sbn_top(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const sbv_xy *line, size_t n, const double *end, double from)
{
    double left = a->tod_nm10, all = a->next_nm10, to; /* tenths of a mile: of that leg, and of what is to come of it */
    size_t i = a->fms_leg >= 0 ? (size_t)a->fms_leg : f->nleg;
    if (a->tod_nm10 <= 0 || a->next_nm10 < 0 || n < 2u)
        return -1.0;
    /* by its share of the leg that it is on: far from the airport the map's miles are a little longer or shorter */
    for (; i < f->nleg && end[i] >= 0.0; i++) {
        to = end[i];
        if (left <= all && to > from)
            return sbn_ahead(line, n, from, feet_of(line, n, from, to) * left / fmax(all, 1.0));
        left -= all;
        from = fmax(from, to);
        if (i + 1u < f->nleg)
            all = f->leg[i + 1u].flags & V2_SBX_L_HOLD ? 0.0 : f->leg[i + 1u].nm10;
    }
    return -1.0;
}

size_t sbn_same(const sbv_xy *a, size_t na, const sbv_xy *b, size_t nb, double off, sbn_span *out, size_t cap)
{
    size_t i, n = 0;
    double from = 0.0, before = 0.0;
    int on = 0;
    if (na < 2u || nb < 2u || cap == 0)
        return 0;
    for (i = 0; i + 1u < na; i++) {
        sbv_xy dir;
        double len;
        int k, parts;
        dir.x = a[i + 1u].x - a[i].x;
        dir.y = a[i + 1u].y - a[i].y;
        len = hypot(dir.x, dir.y);
        if (!(len > 0.0))
            continue; /* it goes nowhere: as the piece before */
        parts = len > 48.0 * off ? 12 : 1 + (int)(len / (4.0 * off));
        for (k = 0; k <= parts; k++) {
            double at = (double)i + (double)k / parts;
            int is = goes_too(sbn_on(a, na, at), dir, b, nb, off);
            if (is != on) { /* where exactly */
                double lo = before, hi = at;
                int step;
                for (step = 0; step < 12 && hi > lo; step++) {
                    double mid = (lo + hi) / 2.0;
                    if (goes_too(sbn_on(a, na, mid), dir, b, nb, off) == is)
                        hi = mid;
                    else
                        lo = mid;
                }
                if (is)
                    from = hi;
                else if (n < cap && feet_of(a, na, from, hi) > 8.0 * off) {
                    out[n].from = from;
                    out[n++].to = hi;
                }
                on = is;
            }
            before = at;
        }
    }
    if (on && n < cap && feet_of(a, na, from, (double)(na - 1u)) > 8.0 * off) {
        out[n].from = from;
        out[n++].to = (double)(na - 1u);
    }
    return n;
}

int sbn_in(const sbn_span *s, size_t n, double at)
{
    while (n-- > 0)
        if (at > s[n].from - 0.01 && at < s[n].to + 0.01)
            return 1;
    return 0;
}

int sbn_named(const v2_sbx_leg *l)
{
    const char *z;
    if (l->name[0] == '\0' || (l->flags & V2_SBX_L_MAP))
        return 0;
    for (z = l->name; *z != '\0'; z++)
        if (!((*z >= 'A' && *z <= 'Z') || (*z >= '0' && *z <= '9')))
            return 0;
    return 1;
}

void sbn_low(const char *z, char *out, size_t cap)
{
    size_t i;
    for (i = 0; z[i] != '\0' && i + 1u < cap; i++)
        out[i] = z[i] >= 'A' && z[i] <= 'Z' ? (char)(z[i] - 'A' + 'a') : z[i];
    out[i] = '\0';
}

static int in_plan(const v2_sbx_fms *f, const char *word)
{
    size_t i;
    if (f == NULL)
        return 0;
    for (i = 0; i < f->nleg; i++)
        if (strcmp(f->leg[i].name, word) == 0 || strcmp(f->leg[i].via, word) == 0)
            return 1;
    return strcmp(f->sid, word) == 0 || strcmp(f->star, word) == 0 || strcmp(f->dep, word) == 0 || strcmp(f->arr, word) == 0;
}

static int has_procedure(const sbx_nav *n, const char *apt, const char *word)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_routes(n, apt, &r);
    for (i = 0; i < k; i++)
        if (strcmp(r[i].id, word) == 0)
            return 1;
    return 0;
}

/* "N0450F350", "K0830", "M084F390", "F350": a speed or a level. */
static int is_speed(const char *w)
{
    size_t i;
    if (strchr("NKMFAS", w[0]) == NULL)
        return 0;
    for (i = 1; w[i] != '\0'; i++)
        if ((w[i] < '0' || w[i] > '9') && strchr("FASM", w[i]) == NULL)
            return 0;
    return i > 3u;
}

size_t sbn_unknown(const sbx_nav *n, const char *route, const char *dep, const char *arr, const v2_sbx_fms *f, char out[][12], size_t cap)
{
    static const char *const NONE[] = {"DCT", "DIRECT", "GPS", "IFR", "VFR", "SID", "STAR", "OAT", "GAT", "RNAV"};
    static const sbx_pt nowhere;
    const char *p = route;
    size_t got = 0, i, k;
    while (n != NULL && got < cap && *p != '\0') {
        char w[12];
        int skip = 0, after = 0;
        while (*p == ' ' || *p == '.')
            p++;
        for (k = 0; *p != '\0' && *p != ' ' && *p != '.'; p++) {
            char c = *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p;
            after |= c == '/'; /* a runway, or a speed and level there */
            if (after)
                continue;
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) || k + 1u >= sizeof w)
                skip = 1;
            else
                w[k++] = c;
        }
        w[k] = '\0';
        if (skip || k < 2u || (w[0] >= '0' && w[0] <= '9') || is_speed(w) || strcmp(w, dep) == 0 || strcmp(w, arr) == 0)
            continue;
        for (i = 0; i < sizeof NONE / sizeof NONE[0]; i++)
            skip |= strcmp(w, NONE[i]) == 0;
        for (i = 0; i < got; i++)
            skip |= strcmp(w, out[i]) == 0;
        if (skip || in_plan(f, w) || sbx_nav_find(n, w, nowhere, arr, 0) != SBX_NAV_NONE || sbx_nav_airway_find(n, w) != NULL ||
            has_procedure(n, dep, w) || has_procedure(n, arr, w))
            continue;
        copy(out[got++], sizeof out[0], w);
    }
    return got;
}

/* ---- the command line ---------------------------------------------------------------------- */

int sbn_wants(const sct_hint *h)
{
    const char *p;
    size_t i;
    if (h->cmd == NULL || h->p1 <= h->p0)
        return SBN_NO;
    p = h->cmd->params;
    for (i = h->p0; i < h->p1; i += 1u + strcspn(p + i, "| ]")) {
        size_t n = strcspn(p + i, "| ]");
        if (n == 3 && memcmp(p + i, "FIX", 3) == 0)
            return SBN_FIX;
        if (n == 5 && memcmp(p + i, "ROUTE", 5) == 0 && h->cmd->group == SBX_G_NAV)
            return SBN_ROUTE;
    }
    return SBN_NO;
}

int sbn_begins(const char *line)
{
    size_t n = strcspn(line, " ");
    const sbx_cmd *c = sbx_cmd_find(line, n);
    return c != NULL && line[n] == ' ' && line[n + 1u] == '\0' && strncmp(c->params, "FIX", 3) == 0;
}

int sbn_shows(const sct_hint *h)
{
    const sbx_cmd *c = h->cmd;
    return c != NULL && (c->flags & SBX_C_AIRCRAFT) && (c->group == SBX_G_NAV || c->group == SBX_G_APPROACH || strcmp(c->name, "dct") == 0);
}

int sbn_fill(const char *line, const sct_hint *h, const char *name, char *out, size_t cap)
{
    size_t n = strlen(line), k = strlen(name);
    const char *rest;
    char z[32];
    if (h->from > h->to || h->to > n || k >= sizeof z)
        return -1;
    rest = line + h->to;
    rest += *rest == ' '; /* the blank behind it is ours */
    if (h->from + k + 1u + strlen(rest) + 1u > cap)
        return -1;
    sbn_low(name, z, sizeof z);
    memcpy(out, line, h->from);
    memcpy(out + h->from, z, k);
    out[h->from + k] = ' ';
    memcpy(out + h->from + k + 1u, rest, strlen(rest) + 1u);
    return 0;
}
