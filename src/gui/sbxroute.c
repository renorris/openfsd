/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Taxi instructions by clicking: see sbxroute.h. */
#include "gui/sbxroute.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "gui/sbxview.h"

#define TURN_FT 250.0  /* what one more name costs */
#define ON_RUNWAY 6.0  /* how much longer a runway counts */
#define BACKTRACK 2.0
#define TURN_BACK 20000.0 /* onto what it came from: it was sent this way to go on */
#define NONE UINT32_MAX

typedef struct {
    sbv_xy p;
    uint32_t surf;
    uint32_t join, njoin;  /* into sbr.join */
} node;

typedef struct {
    int kind;
    char name[SBX_NAME_MAX + 1], name2[SBX_NAME_MAX + 1];
    uint32_t first, n;     /* its nodes; a stand's only one is not part of the ways */
} place;

struct sbr {
    sbv_plane pl;
    node *v;
    uint32_t nv;
    place *s;
    size_t ns;
    uint32_t *join;
    size_t njoin;
};

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int same(const char *a, const char *b)
{
    while (*a != '\0' && low(*a) == low(*b))
        a++, b++;
    return low(*a) == low(*b);
}

/* ---- the ways of an airport -------------------------------------------------------------- */

typedef struct {
    uint32_t a, b;
} pair;

static int pair_cmp(const void *x, const void *y)
{
    const pair *a = x, *b = y;
    return a->a != b->a ? (a->a < b->a ? -1 : 1) : a->b < b->b ? -1 : a->b > b->b;
}

static int joins(sbr *g, const sbx_apt *a)
{
    pair *p = NULL;
    size_t n = 0, cap = 0, i, k, j;
    sbx_join_at at[16];
    for (i = 0; i < a->ns; i++)
        for (k = i + 1u; k < a->ns; k++) {
            size_t have;
            if ((a->s[i].kind != SBX_TAXIWAY && a->s[i].kind != SBX_RUNWAY) || (a->s[k].kind != SBX_TAXIWAY && a->s[k].kind != SBX_RUNWAY))
                continue;
            have = sbx_surface_joins(&a->s[i], &a->s[k], at, sizeof at / sizeof at[0]);
            have = have > sizeof at / sizeof at[0] ? sizeof at / sizeof at[0] : have;
            if (n + 2u * have > cap) {
                size_t c = cap ? 2u * cap : 256u;
                pair *q = realloc(p, c * sizeof *q);
                if (q == NULL) {
                    free(p);
                    return -1;
                }
                p = q;
                cap = c;
            }
            for (j = 0; j < have; j++) {
                uint32_t x = g->s[i].first + (uint32_t)at[j].ia, y = g->s[k].first + (uint32_t)at[j].ib;
                p[n].a = x;
                p[n++].b = y;
                p[n].a = y;
                p[n++].b = x;
            }
        }
    g->join = malloc((n + 1u) * sizeof *g->join);
    if (g->join == NULL) {
        free(p);
        return -1;
    }
    if (n > 1u)
        qsort(p, n, sizeof *p, pair_cmp);
    for (i = 0; i < n; i++) {
        node *v = &g->v[p[i].a];
        if (v->njoin == 0)
            v->join = (uint32_t)i;
        v->njoin++;
        g->join[i] = p[i].b;
    }
    g->njoin = n;
    free(p);
    return 0;
}

sbr *sbr_new(const sbx_apt *a)
{
    sbr *g = calloc(1, sizeof *g);
    sbx_pt mid;
    size_t i, k, n = 0;
    if (g == NULL)
        return NULL;
    if (sbx_apt_centre(a, &mid) != 0)
        mid.lat = mid.lon = 0.0;
    sbv_plane_at(&g->pl, mid);
    for (i = 0; i < a->ns; i++)
        n += a->s[i].npt;
    g->v = calloc(n + 1u, sizeof *g->v);
    g->s = calloc(a->ns + 1u, sizeof *g->s);
    if (g->v == NULL || g->s == NULL || n >= NONE) {
        sbr_free(g);
        return NULL;
    }
    g->ns = a->ns;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *q = &a->s[i];
        place *s = &g->s[i];
        s->kind = (int)q->kind;
        memcpy(s->name, q->name, sizeof s->name);
        memcpy(s->name2, q->name2, sizeof s->name2);
        s->first = g->nv;
        s->n = (uint32_t)q->npt;
        for (k = 0; k < q->npt; k++) {
            g->v[g->nv].p = sbv_to(&g->pl, q->pt[k]);
            g->v[g->nv++].surf = (uint32_t)i;
        }
    }
    if (joins(g, a) != 0) {
        sbr_free(g);
        return NULL;
    }
    return g;
}

void sbr_free(sbr *g)
{
    if (g == NULL)
        return;
    free(g->v);
    free(g->s);
    free(g->join);
    free(g);
}

/* ---- the shortest way ------------------------------------------------------------------- */

typedef struct {
    double d;
    uint32_t v;
} heapent;

typedef struct {
    double *d;
    uint32_t *from;
    heapent *h;
    size_t n, cap;
    int bad;
} search;

static void push(search *q, uint32_t v, double d, uint32_t from)
{
    size_t i;
    if (d >= q->d[v])
        return;
    q->d[v] = d;
    q->from[v] = from;
    if (q->n == q->cap) {
        size_t cap = q->cap ? 2u * q->cap : 256u;
        heapent *h = realloc(q->h, cap * sizeof *h);
        if (h == NULL) {
            q->bad = 1;
            return;
        }
        q->h = h;
        q->cap = cap;
    }
    for (i = q->n++; i > 0 && q->h[(i - 1u) / 2u].d > d; i = (i - 1u) / 2u)
        q->h[i] = q->h[(i - 1u) / 2u];
    q->h[i].d = d;
    q->h[i].v = v;
}

static heapent pop(search *q)
{
    heapent top = q->h[0], last = q->h[--q->n];
    size_t i = 0;
    for (;;) {
        size_t c = 2u * i + 1u;
        if (c >= q->n)
            break;
        if (c + 1u < q->n && q->h[c + 1u].d < q->h[c].d)
            c++;
        if (q->h[c].d >= last.d)
            break;
        q->h[i] = q->h[c];
        i = c;
    }
    if (q->n > 0)
        q->h[i] = last;
    return top;
}

static double dist(sbv_xy a, sbv_xy b) { return hypot(a.x - b.x, a.y - b.y); }

/* From everything pushed so far to everywhere. `to` is the runway it goes to: along that it may
 * have to go back, but not without need. It is on `on`, and came there from `came` (NONE: neither). */
static void run(const sbr *g, search *q, uint32_t to, uint32_t on, uint32_t came)
{
    while (q->n > 0 && !q->bad) {
        heapent e = pop(q);
        const node *v = &g->v[e.v];
        const place *s = &g->s[v->surf];
        double k = s->kind != SBX_RUNWAY ? 1.0 : v->surf == to ? BACKTRACK : ON_RUNWAY;
        uint32_t i;
        if (e.d > q->d[e.v])
            continue;
        if (e.v > s->first)
            push(q, e.v - 1u, e.d + k * dist(v->p, g->v[e.v - 1u].p), e.v);
        if (e.v + 1u < s->first + s->n)
            push(q, e.v + 1u, e.d + k * dist(v->p, g->v[e.v + 1u].p), e.v);
        for (i = 0; i < v->njoin; i++) {
            uint32_t w = g->join[v->join + i];
            push(q, w, e.d + dist(v->p, g->v[w].p) + (same(g->s[g->v[w].surf].name, s->name) ? 0.0 : TURN_FT) +
                           (v->surf == on && g->v[w].surf == came ? TURN_BACK : 0.0), e.v);
        }
    }
}

/* Begin at a place on a surface: at both ends of the piece it is on. */
static void push_on(const sbr *g, search *q, uint32_t surf, sbv_xy at, double more, double times)
{
    const place *s = &g->s[surf];
    double best = 1e30, t;
    uint32_t i, k = 0;
    if (s->n == 1u) {
        push(q, s->first, more + times * dist(at, g->v[s->first].p), NONE);
        return;
    }
    for (i = 0; i + 1u < s->n; i++) {
        double d = sbv_dist(at, g->v[s->first + i].p, g->v[s->first + i + 1u].p, &t);
        if (d < best) {
            best = d;
            k = i;
        }
    }
    for (i = k; s->n > 0 && i < k + 2u; i++)
        push(q, s->first + i, more + times * dist(at, g->v[s->first + i].p), NONE);
}

static double off(const sbr *g, uint32_t surf, sbv_xy at)
{
    const place *s = &g->s[surf];
    double best = 1e30, t;
    uint32_t i;
    for (i = 0; i + 1u < s->n; i++) {
        double d = sbv_dist(at, g->v[s->first + i].p, g->v[s->first + i + 1u].p, &t);
        best = d < best ? d : best;
    }
    return best;
}

static int is_way(const place *s) { return (s->kind == SBX_TAXIWAY || s->kind == SBX_RUNWAY) && s->n > 1u; }

/* ---- the line --------------------------------------------------------------------------- */

typedef struct {
    char (*name)[SBX_NAME_MAX + 2];
    int n;
} names;

static int add_name(names *w, const char *z, int stand)
{
    char t[SBX_NAME_MAX + 2];
    size_t i;
    t[0] = '@';
    for (i = 0; z[i] != '\0' && i < SBX_NAME_MAX; i++)
        t[i + (stand ? 1u : 0u)] = low(z[i]);
    t[i + (stand ? 1u : 0u)] = '\0';
    if (w->n > 0 && strcmp(w->name[w->n - 1], t) == 0)
        return 0;
    if (w->n == SBR_NAMES)
        return -1;
    memcpy(w->name[w->n++], t, sizeof t);
    return 0;
}

static int runway_of(const sbr *g, const char *name)
{
    size_t i;
    for (i = 0; i < g->ns; i++)
        if (g->s[i].kind == SBX_RUNWAY && (same(g->s[i].name, name) || same(g->s[i].name2, name)))
            return (int)i;
    return -1;
}

/* The way to the runway `to` leaves the taxiway clicked before where it came onto it (`last`): it was clicked for
 * nothing then, unless as the way onto the runway. The place on the runway where the two meet, or NONE: they do
 * not, or the taxiway is on the way. */
static uint32_t entry(const sbr *g, const search *q, uint32_t last, uint32_t best, uint32_t to)
{
    uint32_t on = g->v[last].surf, v, step = best, i, k, found = NONE;
    const place *s = &g->s[on];
    double least = 1e30;
    if (s->kind != SBX_TAXIWAY)
        return NONE;
    for (v = best; q->from[v] != NONE; v = q->from[v])
        if (g->v[v].surf != on)
            step = v; /* at the end: the first place that is not on it any more */
    if (g->v[step].surf == to || dist(g->v[step].p, g->v[last].p) > 50.0)
        return NONE;
    for (v = s->first; v < s->first + s->n; v++)
        for (i = 0; i < g->v[v].njoin; i++) {
            k = g->join[g->v[v].join + i];
            if (g->v[k].surf == to && q->d[v] < least) {
                least = q->d[v];
                found = k;
            }
        }
    return found;
}

/* From the clicks to the line. 0, or -1: there is no way, the line is as it was. */
static int build(const sbr *g, sbr_route *r)
{
    char text[SBR_NAMES][SBX_NAME_MAX + 2];
    names w;
    search q;
    size_t i;
    int k, rc = -1;
    uint32_t last = NONE, came = NONE; /* where it came onto what was clicked before, and from what */
    gm_str s;
    char line[sizeof r->line];
    w.name = text;
    w.n = 0;
    memset(&q, 0, sizeof q);
    q.d = malloc((g->nv + 1u) * sizeof *q.d);
    q.from = malloc((g->nv + 1u) * sizeof *q.from);
    if (q.d == NULL || q.from == NULL)
        goto out;
    for (k = 0; k < r->nclick; k++) {
        const place *t = &g->s[r->click[k].surface];
        sbv_xy at = sbv_to(&g->pl, r->click[k].at);
        uint32_t v, best = NONE, chain[4 * SBR_NAMES];
        double d, least = 1e30;
        int nc = 0, end = 0;
        for (i = 0; i <= g->nv; i++) {
            q.d[i] = 1e30;
            q.from[i] = NONE;
        }
        q.n = 0;
        if (last != NONE)
            push(&q, last, 0.0, NONE);
        else if (r->head[0] != '\0') { /* anywhere on what was named last */
            const char *name = strrchr(r->head, ' ') != NULL ? strrchr(r->head, ' ') + 1 : r->head;
            for (i = 0; i < g->nv; i++) {
                const place *p = &g->s[g->v[i].surf];
                if (is_way(p) && (same(p->name, name) || (p->kind == SBX_RUNWAY && same(p->name2, name))))
                    push(&q, (uint32_t)i, 0.0, NONE);
            }
        } else {
            sbv_xy me = sbv_to(&g->pl, r->from);
            double nearest = 1e30;
            int on = 0;
            for (i = 0; i < g->ns; i++) /* what it stands on, if that is known */
                if (is_way(&g->s[i]) && r->on[0] != '\0' && (same(g->s[i].name, r->on) || same(g->s[i].name2, r->on)) &&
                    off(g, (uint32_t)i, me) < 200.0) {
                    push_on(g, &q, (uint32_t)i, me, 0.0, 1.0);
                    on = 1;
                }
            for (i = 0; i < g->ns && !on; i++)
                if (g->s[i].kind == SBX_TAXIWAY && g->s[i].n > 1u && (d = off(g, (uint32_t)i, me)) < nearest)
                    nearest = d;
            for (i = 0; i < g->ns && !on; i++) /* else the ways next to it; getting there counts more */
                if (g->s[i].kind == SBX_TAXIWAY && g->s[i].n > 1u && off(g, (uint32_t)i, me) < 1.5 * nearest + 60.0)
                    push_on(g, &q, (uint32_t)i, me, 0.0, 2.0);
        }
        run(g, &q, t->kind == SBX_RUNWAY ? (uint32_t)r->click[k].surface : NONE, last != NONE ? g->v[last].surf : NONE, came);
        if (q.bad)
            goto out;
        if (t->kind == SBX_RUNWAY) { /* to the end that is nearer, along as little of it as can be */
            sbv_xy a = g->v[t->first].p, b = g->v[t->first + t->n - 1u].p;
            end = dist(at, a) > dist(at, b);
            at = end ? b : a;
        }
        if (t->kind == SBX_PARKING || t->kind == SBX_HOLD) { /* the taxiway beside it */
            for (v = 0; v < g->nv; v++) {
                const place *p = &g->s[g->v[v].surf];
                if (p->kind != SBX_TAXIWAY || q.d[v] >= 1e30 || (d = 4.0 * dist(at, g->v[v].p) + q.d[v]) >= least)
                    continue;
                least = d;
                best = v;
            }
        } else
            for (v = t->first; v < t->first + t->n; v++) {
                d = q.d[v] + (t->kind == SBX_RUNWAY ? 3.0 : 1.0) * dist(at, g->v[v].p);
                if (q.d[v] < 1e30 && d < least) {
                    least = d;
                    best = v;
                }
            }
        if (best == NONE)
            goto out;
        v = t->kind == SBX_RUNWAY && last != NONE ? entry(g, &q, last, best, (uint32_t)r->click[k].surface) : NONE;
        if (v != NONE) { /* straight onto it */
            came = g->v[last].surf;
            last = v;
            chain[nc++] = g->v[v].surf;
        } else {
            for (v = best; q.from[v] != NONE && g->v[q.from[v]].surf == g->v[best].surf; v = q.from[v]) {}
            if (q.from[v] != NONE)
                came = g->v[q.from[v]].surf;
            last = v;
        }
        for (v = nc > 0 ? NONE : best; v != NONE; v = q.from[v]) /* its names, from the end */
            if (nc == 0 || chain[nc - 1] != g->v[v].surf) {
                if (nc == (int)(sizeof chain / sizeof chain[0]))
                    goto out;
                chain[nc++] = g->v[v].surf;
            }
        while (nc-- > 0) {
            const place *p = &g->s[chain[nc]];
            const char *z = p->name;
            if (p->kind == SBX_RUNWAY && nc == 0 && t->kind == SBX_RUNWAY)
                z = end ? p->name2 : p->name;
            if (w.n == 0 && r->head[0] != '\0') { /* it is there already */
                const char *name = strrchr(r->head, ' ') != NULL ? strrchr(r->head, ' ') + 1 : r->head;
                if (same(p->name, name) || (p->name2[0] != '\0' && same(p->name2, name)))
                    continue;
            }
            if (add_name(&w, z, 0) != 0)
                goto out;
        }
        if (t->kind == SBX_PARKING && add_name(&w, t->name, 1) != 0)
            goto out;
    }
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "taxi");
    if (r->head[0] != '\0') {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, r->head);
    }
    for (k = 0; k < w.n; k++) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, w.name[k]);
    }
    if (r->nhold > 0)
        gm_str_puts(&s, " hs");
    for (k = 0; k < r->nhold; k++) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, r->hold[k]);
    }
    if (r->nclick == 0 && r->head[0] == '\0' && r->nhold == 0)
        gm_str_putc(&s, ' ');
    memcpy(r->line, line, sizeof line);
    rc = 0;
out:
    free(q.d);
    free(q.from);
    free(q.h);
    return rc;
}

void sbr_begin(sbr_route *r, sbx_pt from, const char *on, const char *line)
{
    int hs = 0;
    size_t n, h = 0;
    memset(r, 0, sizeof *r);
    r->from = from;
    gm_str o;
    gm_str_init(&o, r->on, sizeof r->on);
    gm_str_puts(&o, on);
    line += strspn(line, " ");
    line += strcspn(line, " "); /* "taxi" */
    for (;;) {
        line += strspn(line, " ");
        n = strcspn(line, " ");
        if (n == 0)
            break;
        if (n == 2u && low(line[0]) == 'h' && low(line[1]) == 's')
            hs = 1;
        else if (hs) {
            if (r->nhold < SBR_HOLDS && n <= SBX_NAME_MAX)
                memcpy(r->hold[r->nhold++], line, n);
        } else if (h + n + 2u < sizeof r->head) {
            if (h > 0)
                r->head[h++] = ' ';
            memcpy(r->head + h, line, n);
            h += n;
        }
        line += n;
    }
}

int sbr_click(const sbr *g, sbr_route *r, int surface, sbx_pt at)
{
    sbr_route keep = *r;
    int k;
    if (surface < 0 || (size_t)surface >= g->ns)
        return -1;
    /* where it went to is no place on the way */
    if (r->nclick > 0) {
        k = g->s[r->click[r->nclick - 1].surface].kind;
        if (k == SBX_RUNWAY || k == SBX_PARKING)
            r->nclick--;
    } else if (r->head[0] != '\0') {
        char *last = strrchr(r->head, ' ');
        char *name = last != NULL ? last + 1 : r->head;
        if (name[0] == '@' || runway_of(g, name) >= 0)
            *(last != NULL ? last : r->head) = '\0';
    }
    if (r->nclick == SBR_CLICKS) {
        *r = keep;
        return -1;
    }
    r->click[r->nclick].surface = surface;
    r->click[r->nclick++].at = at;
    if (build(g, r) != 0) {
        *r = keep;
        return -1;
    }
    return 0;
}

void sbr_undo(const sbr *g, sbr_route *r)
{
    if (r->nclick > 0)
        r->nclick--;
    else
        r->head[0] = '\0';
    (void)build(g, r);
}

int sbr_hold(const sbr *g, sbr_route *r, const char *name)
{
    size_t i;
    int k;
    for (k = 0; k < r->nhold; k++) {
        int a = runway_of(g, r->hold[k]);
        if (same(r->hold[k], name) || (a >= 0 && a == runway_of(g, name))) {
            memmove(r->hold[k], r->hold[k + 1], (size_t)(r->nhold - k - 1) * sizeof r->hold[0]);
            memset(r->hold[--r->nhold], 0, sizeof r->hold[0]);
            return build(g, r);
        }
    }
    if (r->nhold == SBR_HOLDS)
        return -1;
    memset(r->hold[r->nhold], 0, sizeof r->hold[0]);
    for (i = 0; name[i] != '\0' && i < SBX_NAME_MAX; i++)
        r->hold[r->nhold][i] = low(name[i]);
    r->nhold++;
    return build(g, r);
}

/* ---- crossings ------------------------------------------------------------------------- */

size_t sbr_crossings(const sbx_apt *a, const sbx_pt *pt, size_t n, const char *not, sbr_cross *out, size_t cap)
{
    size_t i, k, j, have = 0;
    double c;
    if (n < 2u)
        return 0;
    c = cos(pt[0].lat * 3.14159265358979323846 / 180.0);
    for (i = 0; i + 1u < n; i++)
        for (k = 0; k < a->ns; k++) {
            const sbx_surface *s = &a->s[k];
            if (s->kind != SBX_RUNWAY || same(s->name, not) || same(s->name2, not))
                continue;
            for (j = 0; j + 1u < s->npt; j++) {
                double ax = (pt[i + 1u].lon - pt[i].lon) * c, ay = pt[i + 1u].lat - pt[i].lat,
                       bx = (s->pt[j + 1u].lon - s->pt[j].lon) * c, by = s->pt[j + 1u].lat - s->pt[j].lat,
                       dx = (s->pt[j].lon - pt[i].lon) * c, dy = s->pt[j].lat - pt[i].lat, det = ax * by - ay * bx, u, v;
                if (fabs(det) < 1e-16)
                    continue;
                u = (dx * by - dy * bx) / det;
                v = (dx * ay - dy * ax) / det;
                if (u < 0.0 || u >= 1.0 || v < 0.0 || v > 1.0 || have == cap || (have > 0 && same(out[have - 1u].name, s->name)))
                    continue;
                memcpy(out[have].name, s->name, sizeof out[0].name);
                out[have].at.lat = pt[i].lat + u * (pt[i + 1u].lat - pt[i].lat);
                out[have++].at.lon = pt[i].lon + u * (pt[i + 1u].lon - pt[i].lon);
            }
        }
    return have;
}
