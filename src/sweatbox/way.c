/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* From "A B 27 HS 33L" to the line an aircraft drives along.
 *
 * 1. The words: steps and what to hold short of.
 * 2. The shortest way over the points of the surfaces, step by step: a step
 *    is all parts of a taxiway, and a change to the next is where a point of
 *    the one is within SBX_JOIN_FT of a point of the other.
 * 3. A line of corners, and from it the driven line: corners cut as far as
 *    an aircraft of that size does, a believable way in from where it stands
 *    (pushed back when it stands nose in), and into the stand at the end.
 * 4. How fast it may be everywhere, and where it holds: with the nose at the
 *    hold line of the airport's file, or as far from the runway as usual. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define MAX_CORNERS 6000u
#define FAR 1e18

/* Errors of a list that grows. */
enum { NO_MEMORY = 1, TOO_LONG };

static void say_why(text_lang lang, char *err, size_t cap, int why)
{
    copy_str(err, cap, why == TOO_LONG ? TL(lang, sweatbox_route_corners) : TL(lang, sweatbox_load_no_memory));
}

/* Counts n more things looked at: 1 when that is enough. */
static int spent(long *work, size_t n)
{
    *work -= (long)n;
    return *work < 0;
}


/* ---- the words -------------------------------------------------------------- */

typedef struct {
    int kind, surf, end;      /* surf: the first part */
    char name[SBX_NAME_MAX + 1];
} step;

typedef struct {
    step st[SBX_TAXI_MAX_STEPS + 2];
    unsigned n;
    step hs[SBX_MAX_HOLDS];
    unsigned nhs;
} words;

static int runway_name(const char *s)
{
    int n = 0, v = 0;
    while (s[n] >= '0' && s[n] <= '9' && n < 3)
        v = v * 10 + (s[n++] - '0');
    if (n == 0 || n > 2 || v < 1 || v > 36)
        return 0;
    if (s[n] == 'L' || s[n] == 'R' || s[n] == 'C')
        n++;
    return s[n] == '\0';
}

/* The next word in capitals; 0 at the end, -1 too long to be a name. */
static int path_word(const char **p, char out[SBX_NAME_MAX + 2])
{
    size_t n = 0;
    int longer = 0;
    while (**p == ' ' || **p == '\t' || **p == ',')
        (*p)++;
    if (**p == '\0')
        return 0;
    while (**p != '\0' && **p != ' ' && **p != '\t' && **p != ',') {
        if (n < SBX_NAME_MAX + 1u)
            out[n++] = upper(**p);
        else
            longer = 1;
        (*p)++;
    }
    out[n] = '\0';
    return longer ? -1 : 1;
}

static int find_step(const net *g, const char *w, int hold, step *st, text_lang lang, char *err, size_t cap)
{
    int i;
    st->end = 0;
    copy_str(st->name, sizeof st->name, w[0] == '@' ? w + 1 : w);
    if (w[0] == '@') {
        st->kind = SBX_PARKING;
        st->surf = sbx_apt_find(g->apt, SBX_PARKING, w + 1, NULL);
        if (st->surf < 0 || g->apt->s[st->surf].npt == 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_no_stand), w + 1);
            return -1;
        }
        return 0;
    }
    if (runway_name(w)) {
        const char *q = w[0] == '0' ? w + 1 : w;
        i = sbx_apt_find(g->apt, SBX_RUNWAY, q, &st->end);
        if (i >= 0 && net_runway(g, i) != NULL) {
            st->kind = SBX_RUNWAY;
            st->surf = i;
            copy_str(st->name, sizeof st->name, rw_name(g, i, st->end));
            return 0;
        }
    }
    i = sbx_apt_find(g->apt, SBX_TAXIWAY, w, NULL);
    if (i >= 0) {
        st->kind = SBX_TAXIWAY;
        st->surf = g->head[i];
        return 0;
    }
    if (hold) {
        i = sbx_apt_find(g->apt, SBX_HOLD, w, NULL);
        if (i >= 0 && g->apt->s[i].npt > 0) {
            st->kind = SBX_HOLD;
            st->surf = i;
            return 0;
        }
    }
    if (runway_name(w))
        text_snprintf(err, cap, TL(lang, sweatbox_route_no_runway), w);
    else if (w[0] >= 'A' && w[0] <= 'Z')
        text_snprintf(err, cap, TL(lang, sweatbox_route_no_taxiway), w);
    else
        text_snprintf(err, cap, TL(lang, sweatbox_route_unknown_step), w);
    return -1;
}

static int read_words(const net *g, const char *path, words *out, text_lang lang, char *err, size_t cap)
{
    char w[SBX_NAME_MAX + 2];
    int hold = 0, rc;
    out->n = out->nhs = 0;
    while ((rc = path_word(&path, w)) != 0) {
        step st;
        if (rc < 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_unknown_step), w);
            return -1;
        }
        if (strcmp(w, "HS") == 0) {
            hold = 1;
            continue;
        }
        if (hold && w[0] == '@') {
            copy_str(err, cap, TL(lang, sweatbox_route_hold_stand));
            return -1;
        }
        if (find_step(g, w, hold, &st, lang, err, cap) != 0)
            return -1;
        if (hold) {
            if (out->nhs == SBX_MAX_HOLDS) {
                text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
                return -1;
            }
            out->hs[out->nhs++] = st;
            continue;
        }
        if (out->n == SBX_TAXI_MAX_STEPS) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_steps), SBX_TAXI_MAX_STEPS);
            return -1;
        }
        if (out->n > 0 && out->st[out->n - 1].kind == SBX_PARKING) {
            copy_str(err, cap, TL(lang, sweatbox_route_stand_last));
            return -1;
        }
        if (out->n > 0 && out->st[out->n - 1].surf == st.surf) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_twice), st.name);
            return -1;
        }
        out->st[out->n++] = st;
    }
    if (out->n == 0) {
        copy_str(err, cap, TL(lang, sweatbox_route_nothing));
        return -1;
    }
    if (out->st[out->n - 1].kind == SBX_RUNWAY && out->nhs == SBX_MAX_HOLDS) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        return -1;
    }
    return 0;
}

/* ---- the shortest way --------------------------------------------------------- */

typedef struct {
    xy p;
    int surf;                 /* from here on */
} corner;

typedef struct {
    corner *v;
    size_t n, cap;
    int err;
} corners;

static void corner_add(corners *c, xy p, int surf)
{
    if (c->err)
        return;
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64;
        corner *q = c->n >= MAX_CORNERS ? NULL : realloc(c->v, cap * sizeof *q);
        if (q == NULL) {
            c->err = c->n >= MAX_CORNERS ? TOO_LONG : NO_MEMORY;
            return;
        }
        c->v = q;
        c->cap = cap;
    }
    c->v[c->n].p = p;
    c->v[c->n++].surf = surf;
}

enum { FROM_NOWHERE = 0, FROM_START, FROM_SAME, FROM_BEFORE };

typedef struct {
    int head;
    uint32_t n;
    uint32_t *pt;             /* its points: numbers in the net */
    double *d;
    uint32_t *from;           /* the point before, a number in the net */
    unsigned char *how;
} layer;

typedef struct {
    double d;
    uint32_t i;
} heapent;

typedef struct {
    heapent *e;
    size_t n, cap;
    int err;
} heap;

static void heap_put(heap *h, double d, uint32_t i)
{
    size_t k;
    if (h->n == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 256;
        heapent *q = realloc(h->e, cap * sizeof *q);
        if (q == NULL) {
            h->err = 1;
            return;
        }
        h->e = q;
        h->cap = cap;
    }
    k = h->n++;
    while (k > 0 && h->e[(k - 1) / 2].d > d) {
        h->e[k] = h->e[(k - 1) / 2];
        k = (k - 1) / 2;
    }
    h->e[k].d = d;
    h->e[k].i = i;
}

static heapent heap_take(heap *h)
{
    heapent top = h->e[0], last = h->e[--h->n];
    size_t k = 0;
    for (;;) {
        size_t c = 2 * k + 1;
        if (c >= h->n)
            break;
        if (c + 1 < h->n && h->e[c + 1].d < h->e[c].d)
            c++;
        if (h->e[c].d >= last.d)
            break;
        h->e[k] = h->e[c];
        k = c;
    }
    if (h->n > 0)
        h->e[k] = last;
    return top;
}

static int layer_make(const net *g, int head, layer *l)
{
    size_t i, j;
    l->head = head;
    l->n = g->hcount[head];
    l->pt = malloc((l->n + 1u) * sizeof *l->pt);
    l->d = malloc((l->n + 1u) * sizeof *l->d);
    l->from = malloc((l->n + 1u) * sizeof *l->from);
    l->how = calloc(l->n + 1u, 1);
    if (l->pt == NULL || l->d == NULL || l->from == NULL || l->how == NULL)
        return -1;
    for (i = 0; i < g->apt->ns; i++)
        if (g->head[i] == head)
            for (j = g->first[i]; j < g->first[i + 1]; j++) {
                l->pt[g->hpos[j]] = (uint32_t)j;
                l->d[g->hpos[j]] = FAR;
            }
    return 0;
}

static void layer_free(layer *l)
{
    free(l->pt);
    free(l->d);
    free(l->from);
    free(l->how);
}

/* All distances inside a step, from those its points have already. */
static int layer_spread(const net *g, layer *l, const rwview *ahead, long *work)
{
    heap h;
    uint32_t i;
    memset(&h, 0, sizeof h);
    for (i = 0; i < l->n; i++)
        if (l->d[i] < FAR)
            heap_put(&h, l->d[i], i);
    while (h.n > 0 && !h.err) {
        heapent t = heap_take(&h);
        uint32_t p, q, nb[2];
        int s, k, m = 0;
        size_t e;
        if (t.d > l->d[t.i])
            continue;
        p = l->pt[t.i];
        s = g->surf[p];
        if (spent(work, 8u + g->lat[p + 1] - g->lat[p]))
            break;
        if (p > g->first[s])
            nb[m++] = p - 1;
        if (p + 1 < g->first[s + 1])
            nb[m++] = p + 1;
        for (k = 0; k < m; k++) {
            double d = t.d + sbx_xy_dist(g->p[p], g->p[nb[k]]);
            if (ahead != NULL && rw_u(ahead, g->p[nb[k]]) < rw_u(ahead, g->p[p]))
                continue; /* it is rolling: not back */
            q = g->hpos[nb[k]];
            if (d < l->d[q]) {
                l->d[q] = d;
                l->from[q] = p;
                l->how[q] = FROM_SAME;
                heap_put(&h, d, q);
            }
        }
        for (e = g->lat[p]; e < g->lat[p + 1]; e++) {
            double d = t.d + 2.0 * g->link[e].ft + 1.0;
            if (g->head[g->surf[g->link[e].to]] != l->head)
                continue;
            q = g->hpos[g->link[e].to];
            if (d < l->d[q]) {
                l->d[q] = d;
                l->from[q] = p;
                l->how[q] = FROM_SAME;
                heap_put(&h, d, q);
            }
        }
    }
    free(h.e);
    return h.err ? -1 : 0;
}

typedef struct {
    xy q;                     /* the place on the surface */
    double off;               /* how far that is */
    uint32_t a;               /* between this point and the next */
} foot;

/* The nearest place of a surface (surf >= 0) or of a whole taxiway. */
static foot nearest_foot(const net *g, const layer *l, int surf, xy p)
{
    foot best;
    uint32_t i;
    best.q = p;
    best.off = FAR;
    best.a = l->pt[0];
    for (i = 0; i < l->n; i++) {
        uint32_t a = l->pt[i];
        int s = g->surf[a];
        double t, d;
        if (a + 1 >= g->first[s + 1] || (surf >= 0 && s != surf))
            continue;
        d = seg_dist(p, g->p[a], g->p[a + 1], &t);
        if (d < best.off) {
            best.off = d;
            best.a = a;
            best.q.x = g->p[a].x + t * (g->p[a + 1].x - g->p[a].x);
            best.q.y = g->p[a].y + t * (g->p[a + 1].y - g->p[a].y);
        }
    }
    return best;
}

typedef struct {
    layer *l;
    unsigned n;
    foot from;                /* where it gets onto the first step */
    foot to;                  /* where it leaves the last for the parking space */
    int direct;               /* both on one piece: no point between */
    uint32_t end;             /* the last point */
    unsigned end_layer;
} search;

/* Does the way over a layer to point p meet something to hold short of? */
static int passes_hold(const net *g, const layer *l, uint32_t p, const words *w, long *work)
{
    for (;;) {
        uint32_t q = g->hpos[p];
        unsigned k;
        size_t e;
        if (spent(work, 1u + w->nhs * (1u + g->lat[p + 1] - g->lat[p])))
            return 0;
        for (k = 0; k < w->nhs; k++) {
            if (w->hs[k].kind == SBX_HOLD && sbx_xy_dist(g->p[p], g->p[g->first[w->hs[k].surf]]) < 200.0)
                return 1;
            for (e = g->lat[p]; e < g->lat[p + 1]; e++)
                if (g->head[g->surf[g->link[e].to]] == w->hs[k].surf)
                    return 1;
        }
        if (l->how[q] != FROM_SAME)
            return 0;
        p = l->from[q];
    }
}

/* Which steps lead where. 0, or -1 with TWRTrainer's reason. With work used up: 0, and nothing is found. */
static int find_way(const net *g, const wayreq *r, const words *w, search *s, long *work, text_lang lang, char *err, size_t cap)
{
    unsigned k, first = 0, nsurf = w->n;
    const step *last = &w->st[w->n - 1];
    int implicit = -1, rolling = r->v > 30.0 && r->rw_surf >= 0 && r->surf == r->rw_surf;
    rwview rv;
    uint32_t i;
    double umin = 0.0;
    if (rolling && rw_view(g, r->rw_surf, r->rw_end, &rv) != 0)
        rolling = 0;
    if (last->kind == SBX_PARKING)
        nsurf--;
    if (r->surf >= 0 && (nsurf == 0 || g->head[r->surf] != w->st[0].surf))
        implicit = g->head[r->surf];
    s->n = nsurf + (implicit >= 0 ? 1u : 0u);
    s->l = calloc(s->n + 1u, sizeof *s->l);
    if (s->l == NULL)
        goto nomem;
    for (k = 0; k < s->n; k++) {
        int head = implicit >= 0 ? (k == 0 ? implicit : w->st[k - 1].surf) : w->st[k].surf;
        if (spent(work, g->apt->ns + 8u * g->hcount[head]))
            return 0;
        if (layer_make(g, head, &s->l[k]) != 0)
            goto nomem;
        if (s->l[k].n < 2) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_short_taxiway), g->apt->s[head].name);
            return -1;
        }
    }
    if (s->n == 0)
        return 0; /* straight to a parking space */
    /* onto the first step */
    s->from = nearest_foot(g, &s->l[0], r->surf, r->from.p);
    if (s->from.off >= FAR)
        s->from = nearest_foot(g, &s->l[0], -1, r->from.p);
    if (rolling)
        umin = rw_u(&rv, r->from.p);
    for (k = 0; k < 2; k++) {
        uint32_t p = s->from.a + k, q = g->hpos[p];
        double along = sbx_xy_dist(s->from.q, g->p[p]), d = 3.0 * s->from.off + along;
        if (r->surf >= 0 && !r->parked && !r->any_heading && along > 1.0 &&
            fabs(sbx_angle(r->from.h, xy_bearing(s->from.q, g->p[p]))) > 100.0) {
            if (rolling)
                continue;
            d += 1500.0; /* turning round on a taxiway only if nothing else leads there */
        }
        s->l[0].d[q] = d;
        s->l[0].how[q] = FROM_START;
    }
    for (k = 0; k < s->n; k++) {
        layer *a = &s->l[k], *b = &s->l[k + 1];
        int any = 0;
        if (k == s->n - 1 && last->kind == SBX_RUNWAY && k > 0)
            break; /* the first contact with the departure runway is the end */
        if (layer_spread(g, a, rolling && k == 0 ? &rv : NULL, work) != 0)
            goto nomem;
        if (*work < 0)
            return 0;
        if (k == s->n - 1)
            break;
        for (i = 0; i < a->n; i++) {
            uint32_t p = a->pt[i];
            size_t e;
            if (spent(work, 1u + g->lat[p + 1] - g->lat[p]))
                return 0;
            for (e = g->lat[p]; e < g->lat[p + 1]; e++) {
                double d = a->d[i] + 2.0 * g->link[e].ft + 1.0;
                uint32_t q;
                if (g->head[g->surf[g->link[e].to]] != b->head)
                    continue;
                any = 1;
                if (a->d[i] >= FAR)
                    continue;
                if (rolling && k == 0) {
                    /* room to slow down for the turn */
                    double need = (r->v * r->v - 30.0 * 30.0) / (2.0 * 5.5) + 60.0;
                    if (rw_u(&rv, g->p[p]) < umin + need)
                        continue;
                }
                if (k + 1 == s->n - 1 && last->kind == SBX_RUNWAY) {
                    rwview dep;
                    if (rw_view(g, last->surf, last->end, &dep) == 0)
                        d += 3.0 * fmax(0.0, rw_u(&dep, g->p[g->link[e].to])); /* the full length, if it can */
                }
                q = g->hpos[g->link[e].to];
                if (d < b->d[q]) {
                    b->d[q] = d;
                    b->from[q] = p;
                    b->how[q] = FROM_BEFORE;
                }
            }
        }
        if (!any) {
            const char *na = g->apt->s[a->head].name, *nb = w->st[implicit >= 0 ? k : k + 1].name;
            if (implicit >= 0 && k == first)
                text_snprintf(err, cap, TL(lang, sweatbox_route_first_step), na, nb);
            else
                text_snprintf(err, cap, TL(lang, sweatbox_route_no_crossing),
                         w->st[implicit >= 0 ? k - 1 : k].kind == SBX_RUNWAY ? w->st[implicit >= 0 ? k - 1 : k].name : na, nb);
            return -1;
        }
        any = 0;
        for (i = 0; i < b->n && !any; i++)
            any = b->d[i] < FAR;
        if (!any) {
            if (rolling && k == 0)
                text_snprintf(err, cap, TL(lang, sweatbox_route_behind), w->st[implicit >= 0 ? k : k + 1].name);
            else
                text_snprintf(err, cap, TL(lang, sweatbox_route_unreachable), w->st[implicit >= 0 ? k : k + 1].name);
            return -1;
        }
    }
    /* the end */
    {
        layer *l = &s->l[s->n - 1];
        double best = FAR;
        s->end_layer = s->n - 1;
        if (last->kind == SBX_PARKING) {
            xy at = g->p[g->first[last->surf]];
            uint32_t b;
            double da, db;
            s->to = nearest_foot(g, l, -1, at);
            if (s->n == 1 && s->to.a == s->from.a) {
                s->direct = 1;
                return 0;
            }
            b = s->to.a + 1;
            da = l->d[g->hpos[s->to.a]] + sbx_xy_dist(g->p[s->to.a], s->to.q);
            db = l->d[g->hpos[b]] + sbx_xy_dist(g->p[b], s->to.q);
            s->end = da <= db ? s->to.a : b;
            if (l->d[g->hpos[s->end]] >= FAR) {
                text_snprintf(err, cap, TL(lang, sweatbox_route_unreachable), last->name);
                return -1;
            }
            return 0;
        }
        if (last->kind == SBX_TAXIWAY) {
            /* No destination: on along the last taxiway to its end, past what it was told to hold short of
             * when only one way leads there. */
            for (i = 0; i < l->n; i++) {
                uint32_t p = l->pt[i];
                int f = g->surf[p];
                double d = l->d[i];
                if (d >= FAR || (p != g->first[f] && p + 1 != g->first[f + 1]))
                    continue;
                d = passes_hold(g, l, p, w, work) ? -1e9 - d : -d;
                if (d < best) {
                    best = d;
                    s->end = p;
                }
            }
        } else
            for (i = 0; i < l->n; i++)
                if (l->d[i] < best) {
                    best = l->d[i];
                    s->end = l->pt[i];
                }
        if (best >= FAR) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_unreachable), last->name);
            return -1;
        }
    }
    return 0;
nomem:
    copy_str(err, cap, TL(lang, sweatbox_load_no_memory));
    return -1;
}

static void search_free(search *s)
{
    unsigned k;
    for (k = 0; s->l != NULL && k < s->n; k++)
        layer_free(&s->l[k]);
    free(s->l);
}

/* Where two surfaces meet that were not drawn to the same point: the corner
 * their lines make, when there is one. */
static xy meeting(const xy *before, xy i, xy j, const xy *after)
{
    xy m;
    if (sbx_xy_dist(i, j) < 0.5)
        return j;
    m.x = (i.x + j.x) / 2.0;
    m.y = (i.y + j.y) / 2.0;
    if (before != NULL && after != NULL && sbx_xy_dist(*before, i) > 1.0 && sbx_xy_dist(j, *after) > 1.0) {
        double h1 = xy_bearing(*before, i), h2 = xy_bearing(j, *after), t = fabs(sbx_angle(h1, h2));
        if (t > 15.0 && t < 165.0) {
            xy a0 = xy_go(i, h1, -400.0), a1 = xy_go(i, h1, 400.0), b0 = xy_go(j, h2, -400.0), b1 = xy_go(j, h2, 400.0), c;
            double k;
            if (seg_cross(a0, a1, b0, b1, &k)) {
                c.x = a0.x + k * (a1.x - a0.x);
                c.y = a0.y + k * (a1.y - a0.y);
                if (sbx_xy_dist(c, i) < 150.0 && sbx_xy_dist(c, j) < 150.0)
                    return c;
            }
        }
    }
    return m;
}

/* The corners of the way found. */
static int trace(const net *g, const search *s, corners *out)
{
    uint32_t *seq;
    size_t n = 0, cap = 64, i;
    uint32_t p = s->end;
    unsigned k = s->end_layer;
    if (s->direct) {
        corner_add(out, s->from.q, g->surf[s->from.a]);
        corner_add(out, s->to.q, g->surf[s->from.a]);
        return out->err ? -1 : 0;
    }
    seq = malloc(cap * sizeof *seq);
    if (seq == NULL)
        return -1;
    for (;;) {
        const layer *l = &s->l[k];
        uint32_t q = g->hpos[p];
        if (n == cap) {
            uint32_t *t;
            cap *= 2;
            t = n > MAX_CORNERS ? NULL : realloc(seq, cap * sizeof *seq);
            if (t == NULL) {
                free(seq);
                return -1;
            }
            seq = t;
        }
        seq[n++] = p;
        if (l->how[q] == FROM_START || l->how[q] == FROM_NOWHERE)
            break;
        p = l->from[q];
        if (l->how[q] == FROM_BEFORE)
            k--;
    }
    corner_add(out, s->from.q, g->surf[seq[n - 1]]);
    for (i = n; i-- > 0;) {
        uint32_t a = seq[i];
        if (i > 0 && g->surf[seq[i - 1]] != g->surf[a]) {
            /* over to another surface: the two points are one corner */
            uint32_t b = seq[i - 1];
            xy before = out->n > 0 ? out->v[out->n - 1].p : s->from.q, after = g->p[b];
            int have_after = 0;
            if (i >= 2 && g->surf[seq[i - 2]] == g->surf[b]) {
                after = g->p[seq[i - 2]];
                have_after = 1;
            } else if (i == 1 && g->apt->s[g->surf[b]].kind == SBX_RUNWAY) {
                const net_rwy *rw = net_runway(g, g->surf[b]);
                if (rw != NULL) {
                    after = xy_go(g->p[b], rw->course, 500.0);
                    have_after = 1;
                }
            }
            corner_add(out, meeting(&before, g->p[a], g->p[b], have_after ? &after : NULL), g->surf[b]);
            i--;
            continue;
        }
        corner_add(out, g->p[a], g->surf[a]);
    }
    free(seq);
    return out->err ? -1 : 0;
}

/* ---- from corners to a line ----------------------------------------------------- */

typedef struct {
    waypt *p;
    size_t n, cap;
    int err;
} curve;

static void curve_add(curve *c, xy p, double h, double v, int surf)
{
    if (c->err)
        return;
    if (c->n > 0 && sbx_xy_dist(c->p[c->n - 1].p, p) < 0.05) { /* the same place: what follows counts */
        c->p[c->n - 1].v = v;
        c->p[c->n - 1].surf = surf;
        c->p[c->n - 1].h = h;
        return;
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 128;
        waypt *q = c->n > MAX_CORNERS * 20u ? NULL : realloc(c->p, cap * sizeof *q);
        if (q == NULL) {
            c->err = c->n > MAX_CORNERS * 20u ? TOO_LONG : NO_MEMORY;
            return;
        }
        c->p = q;
        c->cap = cap;
    }
    memset(&c->p[c->n], 0, sizeof c->p[0]);
    c->p[c->n].p = p;
    c->p[c->n].h = h;
    c->p[c->n].v = v;
    c->p[c->n].surf = surf;
    c->n++;
}

#define TURN_RATE 0.6 /* radians a second: a small aircraft in its tightest turn would spin round faster */

static double turn_speed(double r, double side, double most)
{
    return clampd(fmin(sqrt(side * r), TURN_RATE * r), 3.0, most);
}

double corner_radius(double turn_deg, double cut_ft)
{
    double c = cos(clampd(fabs(turn_deg), 0.0, 175.0) * 0.5 * RAD), k = 1.0 / c - 1.0;
    return k < cut_ft / 1500.0 ? 1500.0 : cut_ft / k;
}

/* An arc from a pose; its last point is where the next piece begins. */
static pose curve_arc(curve *c, pose a, double r, int d, double deg, double v, int surf)
{
    dubins one;
    int i, n = (int)ceil(deg / 5.0);
    pose q = a;
    if (deg < 0.01)
        return a;
    memset(&one, 0, sizeof one);
    one.from = a;
    one.r = r;
    one.d1 = one.d2 = d;
    one.a1 = deg;
    one.total = deg * RAD * r;
    for (i = 0; i <= n; i++) {
        q = dubins_at(&one, one.total * i / n);
        curve_add(c, q.p, q.h, v, surf);
    }
    return q;
}

static pose curve_dubins(curve *c, const dubins *d, double side, double most, int surf)
{
    double v = turn_speed(d->r, side, most);
    pose q = curve_arc(c, d->from, d->r, d->d1, d->a1, v, surf);
    curve_add(c, q.p, q.h, most, surf);
    q.p = xy_go(q.p, q.h, d->len);
    if (d->a2 >= 0.01)
        q = curve_arc(c, q, d->r, d->d2, d->a2, v, surf);
    curve_add(c, q.p, q.h, most, surf);
    return q;
}

typedef struct {
    double cut;               /* how far inside a corner it may pass, ft */
    double radius;            /* tightest */
    double side;              /* ft/s2 in turns */
    double most;              /* ft/s */
} manners;

/* Corners that are closer together than an aircraft can turn become one. */
static void tidy(corners *c, double least, long *work)
{
    size_t i, n = 0, from = 1;
    int again = 1, rounds = 0;
    /* points on top of each other, and spikes */
    for (i = 0; i < c->n; i++) {
        if (n > 0 && sbx_xy_dist(c->v[n - 1].p, c->v[i].p) < 3.0)
            c->v[n - 1].surf = c->v[i].surf;
        else
            c->v[n++] = c->v[i];
    }
    c->n = n;
    while (again && rounds++ < 200) {
        again = 0;
        if (spent(work, 1u + c->n / 4u))
            return;
        for (i = from; i + 1 < c->n; i++) { /* what is before `from` has not changed since the last round */
            double la = sbx_xy_dist(c->v[i - 1].p, c->v[i].p), lb = sbx_xy_dist(c->v[i].p, c->v[i + 1].p);
            if ((la < 150.0 || lb < 150.0) && c->n > 3 &&
                fabs(sbx_angle(xy_bearing(c->v[i - 1].p, c->v[i].p), xy_bearing(c->v[i].p, c->v[i + 1].p))) > 160.0) {
                c->v[i - 1].surf = c->v[i].surf;
                memmove(&c->v[i], &c->v[i + 1], (c->n - i - 1) * sizeof c->v[0]);
                c->n--;
                again = 1;
                break;
            }
        }
        if (again) {
            from = i > 2u ? i - 2u : 1u;
            continue;
        }
        from = 1;
        for (i = 1; i + 2 < c->n; i++) {
            corner *a = &c->v[i - 1];
            double h1, h2, h3, t1, t2, k;
            xy m;
            if (sbx_xy_dist(a[1].p, a[2].p) >= least)
                continue;
            h1 = xy_bearing(a[0].p, a[1].p);
            h2 = xy_bearing(a[1].p, a[2].p);
            h3 = xy_bearing(a[2].p, a[3].p);
            t1 = sbx_angle(h1, h2);
            t2 = sbx_angle(h2, h3);
            if (fabs(t1) + fabs(t2) < 25.0)
                continue; /* a bend that is easy to follow */
            m.x = (a[1].p.x + a[2].p.x) / 2.0;
            m.y = (a[1].p.y + a[2].p.y) / 2.0;
            if (t1 * t2 > 0.0 && fabs(t1 + t2) < 150.0) {
                xy e = xy_go(a[1].p, h1, 3.0 * least), b = xy_go(a[2].p, h3, -3.0 * least);
                if (seg_cross(a[1].p, e, b, a[2].p, &k)) {
                    m.x = a[1].p.x + k * (e.x - a[1].p.x);
                    m.y = a[1].p.y + k * (e.y - a[1].p.y);
                }
            }
            a[1].p = m;
            a[1].surf = a[2].surf;
            memmove(&c->v[i + 1], &c->v[i + 2], (c->n - i - 2) * sizeof c->v[0]);
            c->n--;
            again = 1;
            break;
        }
        from = i > 2u ? i - 2u : 1u;
    }
    /* a turn right before the end */
    while (c->n > 2 && sbx_xy_dist(c->v[c->n - 2].p, c->v[c->n - 1].p) < 0.6 * least &&
           fabs(sbx_angle(xy_bearing(c->v[c->n - 3].p, c->v[c->n - 2].p), xy_bearing(c->v[c->n - 2].p, c->v[c->n - 1].p))) > 10.0) {
        if (c->v[c->n - 1].surf < 0)
            c->v[c->n - 2] = c->v[c->n - 1]; /* a stand: it has to be there */
        c->n--;
    }
}

#define ROUND_WORK 4000u /* one round_corner, 16 us: as much as so many looks at a link */

/* The best way round a corner with turns of that radius, a little wide before
 * it, a little wide after it. */
static dubins round_corner(double radius, xy turn, double h1, double h2, double room, double *after)
{
    dubins best, d;
    double cost = FAR;
    int i, j, k;
    xy before = xy_go(turn, h1, -1e4), beyond = xy_go(turn, h2, 1e4);
    memset(&best, 0, sizeof best);
    for (i = 0; i <= 6; i++)
        for (j = 0; j <= 6; j++) {
            pose from, to;
            double off = 0.0, q;
            from.p = xy_go(turn, h1, -room * i / 6.0);
            from.h = h1;
            to.p = xy_go(turn, h2, room * j / 6.0);
            to.h = h2;
            dubins_plan(from, to, radius, &d);
            q = (d.a1 + d.a2) * RAD * radius + 0.2 * room * (i + j) / 6.0;
            if (q >= cost)
                continue;
            for (k = 1; k < 8; k++) {
                xy p = dubins_at(&d, d.total * k / 8.0).p;
                off = fmax(off, fmin(seg_dist(p, before, turn, NULL), seg_dist(p, turn, beyond, NULL)));
            }
            q += 3.0 * off;
            if (q < cost) {
                cost = q;
                best = d;
                *after = room * j / 6.0;
            }
        }
    return best;
}

/* A corner too sharp for the usual arc. room: feet of both pieces it may use.
 * Leaves in *after how far beyond the corner it ends. */
static dubins sharp_corner(const manners *m, xy turn, double h1, double h2, double room, double *after, long *work)
{
    dubins d = round_corner(m->radius, turn, h1, h2, room, after), q;
    double r, there, least = fabs(sbx_angle(h1, h2)) + 60.0;
    /* No room but for turning the other way round or in a circle: tighter. */
    for (r = 0.9; r > 0.5 && d.a1 + d.a2 > least && !spent(work, ROUND_WORK); r -= 0.1) {
        q = round_corner(r * m->radius, turn, h1, h2, room, &there);
        if (q.a1 + q.a2 < d.a1 + d.a2 - 30.0) {
            d = q;
            *after = there;
        }
    }
    return d;
}

/* The driven line along corners. */
static void curve_corners(curve *c, const corners *k, const manners *m, long *work)
{
    size_t i;
    double *t;              /* how far before and after each corner its turn may reach */
    double *least;          /* ...and must, or it is tighter than the aircraft can turn */
    unsigned char *sharp;
    if (k->n < 2) {
        if (k->n == 1)
            curve_add(c, k->v[0].p, 0.0, m->most, k->v[0].surf);
        return;
    }
    t = calloc(k->n + 1, sizeof *t);
    least = calloc(k->n + 1, sizeof *least);
    sharp = calloc(k->n + 1, 1);
    if (t == NULL || least == NULL || sharp == NULL) {
        free(t);
        free(least);
        free(sharp);
        c->err = NO_MEMORY;
        return;
    }
    for (i = 1; i + 1 < k->n; i++) {
        double a = fabs(sbx_angle(xy_bearing(k->v[i - 1].p, k->v[i].p), xy_bearing(k->v[i].p, k->v[i + 1].p)));
        if (a <= 0.05)
            continue;
        least[i] = m->radius * tan(fmin(a, 100.0) * 0.5 * RAD);
        if (a > 150.0 || corner_radius(a, m->cut) < 0.9 * m->radius) {
            sharp[i] = 1;
            t[i] = m->radius * fmin(3.0, tan(fmin(a, 150.0) * 0.5 * RAD));
        } else
            t[i] = corner_radius(a, m->cut) * tan(a * 0.5 * RAD);
    }
    for (i = 0; i + 1 < k->n; i++) {
        double l = sbx_xy_dist(k->v[i].p, k->v[i + 1].p), sum = t[i] + t[i + 1];
        if (sum > l) {
            /* both turn on this piece: what each needs at least, then the rest as each would like */
            double n1 = fmin(t[i], least[i]), n2 = fmin(t[i + 1], least[i + 1]);
            if (n1 + n2 >= l) {
                t[i] = n1 * l / (n1 + n2);
                t[i + 1] = n2 * l / (n1 + n2);
            } else {
                double q = (l - n1 - n2) / (sum - n1 - n2);
                t[i] = n1 + (t[i] - n1) * q;
                t[i + 1] = n2 + (t[i + 1] - n2) * q;
            }
        }
    }
    curve_add(c, k->v[0].p, xy_bearing(k->v[0].p, k->v[1].p), m->most, k->v[0].surf);
    for (i = 1; i + 1 < k->n; i++) {
        double h1 = xy_bearing(k->v[i - 1].p, k->v[i].p), h2 = xy_bearing(k->v[i].p, k->v[i + 1].p);
        double a = sbx_angle(h1, h2);
        if (spent(work, sharp[i] ? ROUND_WORK : 40u))
            break;
        if (fabs(a) <= 0.05) {
            curve_add(c, k->v[i].p, h2, m->most, k->v[i].surf);
        } else if (sharp[i]) {
            double after = 0.0;
            dubins d = sharp_corner(m, k->v[i].p, h1, h2, t[i], &after, work);
            curve_dubins(c, &d, m->side, m->most, k->v[i].surf);
            curve_add(c, xy_go(k->v[i].p, h2, after), h2, m->most, k->v[i].surf);
        } else if (t[i] > 0.0) {
            double r = t[i] / tan(fabs(a) * 0.5 * RAD), v = turn_speed(r, m->side, m->most);
            pose q;
            q.p = xy_go(k->v[i].p, h1, -t[i]);
            q.h = h1;
            q = curve_arc(c, q, r, a > 0.0 ? 1 : -1, fabs(a) * 0.5, v, k->v[i - 1].surf);
            q = curve_arc(c, q, r, a > 0.0 ? 1 : -1, fabs(a) * 0.5, v, k->v[i].surf);
            curve_add(c, q.p, h2, m->most, k->v[i].surf);
        }
    }
    curve_add(c, k->v[k->n - 1].p, xy_bearing(k->v[k->n - 2].p, k->v[k->n - 1].p), m->most, k->v[k->n - 1].surf);
    free(t);
    free(least);
    free(sharp);
}

static void curve_measure(curve *c)
{
    size_t i;
    double s = 0.0;
    for (i = 0; i < c->n; i++) {
        if (i > 0)
            s += sbx_xy_dist(c->p[i - 1].p, c->p[i].p);
        c->p[i].s = s;
    }
}

static pose curve_at(const curve *c, double s, size_t *seg)
{
    size_t i = 0, hi = c->n > 2u ? c->n - 2u : 0;
    pose q;
    double l, k;
    while (i < hi) { /* the last piece that begins at or before s */
        size_t mid = (i + hi + 1u) / 2u;
        if (c->p[mid].s <= s)
            i = mid;
        else
            hi = mid - 1u;
    }
    if (seg != NULL)
        *seg = i;
    if (c->n == 1) {
        q.p = c->p[0].p;
        q.h = c->p[0].h;
        return q;
    }
    l = c->p[i + 1].s - c->p[i].s;
    k = l > 0.0 ? clampd((s - c->p[i].s) / l, 0.0, 1.0) : 0.0;
    q.p.x = c->p[i].p.x + k * (c->p[i + 1].p.x - c->p[i].p.x);
    q.p.y = c->p[i].p.y + k * (c->p[i + 1].p.y - c->p[i].p.y);
    q.h = sbx_norm360(c->p[i].h + k * sbx_angle(c->p[i].h, c->p[i + 1].h));
    return q;
}

/* Part of a curve, from s0 to s1. */
static void curve_part(curve *out, const curve *c, double s0, double s1)
{
    size_t i, seg;
    pose q = curve_at(c, s0, &seg);
    curve_add(out, q.p, q.h, c->p[seg].v, c->p[seg].surf);
    for (i = seg + 1; i < c->n && c->p[i].s < s1; i++)
        curve_add(out, c->p[i].p, c->p[i].h, c->p[i].v, c->p[i].surf);
    q = curve_at(c, s1, &seg);
    curve_add(out, q.p, q.h, c->p[seg].v, c->p[seg].surf);
}

/* The best way from a pose onto a curve: where it joins, how, and what that
 * costs in feet. Each foot beside the curve costs `beside` more than one on it. */
static double join_curve(pose from, const curve *c, double r, double beside, double least_s, double most_s, dubins *best,
                         double *feet)
{
    double s, at = least_s, cost = FAR, len = c->p[c->n - 1].s, every;
    int i;
    if (most_s > len)
        most_s = len;
    every = fmax(0.33 * r, (most_s - least_s) / 150.0);
    for (i = 0; i <= 152; i++) {
        dubins d;
        double q;
        s = least_s + every * i;
        if (s > most_s) {
            if (i > 0 && least_s + every * (i - 1) >= most_s)
                break;
            s = most_s;
        }
        dubins_plan(from, curve_at(c, s, NULL), r, &d);
        q = (1.0 + beside) * d.total + 0.4 * (d.a1 + d.a2) * RAD * r - s;
        if (d.a1 + d.a2 > 330.0)
            q += 12.0 * r; /* a circle */
        if (q < cost - 0.01) {
            cost = q;
            at = s;
            *best = d;
        }
    }
    *feet = cost;
    return at;
}

/* The same with a way ahead: it joins the first taxiway it was told, unless
 * that takes a loop. It skips the first `past` feet. The way may begin
 * behind it: it looks 11 radii beyond where it is itself. */
static double join_way(pose from, const curve *d, double radius, double beside, double past, dubins *j, double *feet)
{
    double reach = fmin(d->p[d->n - 1].s, past + sbx_xy_dist(from.p, d->p[0].p) + 11.0 * radius), end = reach, at, at2, feet2;
    dubins further;
    size_t i;
    for (i = 0; i < d->n && past <= 0.0 && d->p[i].s < reach; i++)
        if (d->p[i].surf != d->p[0].surf) {
            end = d->p[i].s;
            break;
        }
    at = join_curve(from, d, radius, beside, past, end, j, feet);
    if (end < reach && j->a1 + j->a2 > 200.0) {
        at2 = join_curve(from, d, radius, beside, past, reach, &further, &feet2);
        if (further.a1 + further.a2 < j->a1 + j->a2 - 60.0) {
            *j = further;
            *feet = feet2;
            return at2;
        }
    }
    return at;
}

/* ---- where to hold --------------------------------------------------------------- */

double hold_taxiway_ft(const sbx_type *t)
{
    return 45.0 + 0.45 * t->span_ft;
}

double turn_radius_ft(const sbx_type *t)
{
    return 10.0 + 0.38 * t->length_ft;
}

/* Feet to the nearest part of a runway or taxiway, FAR when that is more than reach. */
static double group_dist(const net *g, int head, xy p, double reach, long *work)
{
    double best = FAR;
    net_iter it;
    uint32_t k;
    net_look_at(g, &it, head, p, p, reach, work);
    while (net_next(g, &it, &k)) {
        int s = g->surf[k];
        double d;
        if (k + 1u >= g->first[s + 1])
            continue;
        d = seg_dist(p, g->p[k], g->p[k + 1u], NULL);
        if (d < best) {
            best = d;
            if (d < reach)
                net_closer(&it, p, d);
        }
    }
    return best;
}

/* Where the way first meets a runway or taxiway, looking from s0 on. */
static double contact(const net *g, way *w, int head, double s0)
{
    size_t i;
    for (i = 0; i + 1 < w->n; i++) {
        double best = FAR;
        net_iter it;
        uint32_t k;
        if (w->p[i + 1].s <= s0)
            continue;
        net_look_at(g, &it, head, w->p[i].p, w->p[i + 1].p, 6.0, w->work);
        while (net_next(g, &it, &k)) {
            int s = g->surf[k];
            double t;
            if (k + 1u >= g->first[s + 1])
                continue;
            if (seg_cross(w->p[i].p, w->p[i + 1].p, g->p[k], g->p[k + 1u], &t))
                best = fmin(best, w->p[i].s + t * (w->p[i + 1].s - w->p[i].s));
            if (seg_dist(w->p[i + 1].p, g->p[k], g->p[k + 1u], NULL) < 6.0)
                best = fmin(best, w->p[i + 1].s);
        }
        if (best < FAR && best >= s0)
            return best;
    }
    return -1.0;
}

/* A surface that ends just beside the way (within SBX_JOIN_FT) also meets it. */
static double contact_near(const net *g, way *w, int head)
{
    double best = SBX_JOIN_FT, at = -1.0;
    size_t i;
    for (i = 0; i + 1 < w->n; i++) {
        net_iter it;
        uint32_t k;
        net_look_at(g, &it, head, w->p[i].p, w->p[i + 1].p, best, w->work);
        while (net_next(g, &it, &k)) {
            int s = g->surf[k], j;
            for (j = 0; j < 2 && k + (uint32_t)j < g->first[s + 1]; j++) {
                double t, d = seg_dist(g->p[k + (uint32_t)j], w->p[i].p, w->p[i + 1].p, &t);
                if (d < best) {
                    best = d;
                    at = w->p[i].s + t * (w->p[i + 1].s - w->p[i].s);
                }
            }
        }
    }
    return at;
}

static xy nose_at(const way *w, double s, double half, size_t *i)
{
    waypt q;
    way_at(w, s, i, &q);
    return xy_go(q.p, q.h, half);
}

/* The hold line the airport's file has for this runway on the way before s. */
static double drawn_hold(const net *g, way *w, int rw, double s, double half)
{
#define LINES 32
    struct {
        xy p;
        double d, at;
        int kind;
    } line[LINES];
    size_t i, wi = 0, n = 0;
    double best = -1.0, q;
    int best_kind = 99;
    xy end = nose_at(w, s, half, &wi);
    if (g->nhold == 0 || spent(w->work, g->apt->ns))
        return -1.0;
    for (i = 0; i < g->apt->ns && n < LINES; i++) {
        if (g->hold_rw[i] != rw || sbx_xy_dist(g->p[g->first[i]], end) > 2500.0 + 60.0 + 2.0 * half)
            continue;
        line[n].p = g->p[g->first[i]];
        line[n].d = 60.0;
        line[n].at = -1.0;
        line[n++].kind = g->apt->s[i].hold == SBX_HOLD_ILS ? 2 : 1;
    }
    for (q = s; n > 0 && q > fmax(w->back, s - 2500.0) && !spent(w->work, 4u + n); q -= 2.0) {
        xy nose = nose_at(w, q, half, &wi);
        for (i = 0; i < n; i++) {
            double e = sbx_xy_dist(nose, line[i].p);
            if (e < line[i].d) {
                line[i].d = e;
                line[i].at = q;
            }
        }
    }
    for (i = 0; i < n; i++)
        if (line[i].at >= 0.0 && (line[i].kind < best_kind || (line[i].kind == best_kind && line[i].at > best))) {
            best_kind = line[i].kind;
            best = line[i].at;
        }
    return best;
#undef LINES
}

static double hold_place(const net *g, way *w, int head, double s, const sbx_type *t)
{
    double half = t->length_ft / 2.0, q, clear, best = -1.0, at = s;
    int runway = g->apt->s[head].kind == SBX_RUNWAY;
    size_t wi = 0;
    if (runway) {
        q = drawn_hold(g, w, head, s, half);
        if (q >= 0.0)
            return q;
    }
    clear = runway ? HOLD_RUNWAY_FT : hold_taxiway_ft(t);
    for (q = s; q >= w->back; q -= 3.0) {
        double d = group_dist(g, head, nose_at(w, q, half, &wi), clear, w->work);
        if (d >= clear || *w->work < 0)
            return q;
        if (d > best + 0.5) {
            best = d;
            at = q;
        } else if (at - q > 120.0 && best > 60.0)
            break; /* the taxiway runs along it: this is as far away as it gets */
        if (s - q > 3000.0)
            break;
    }
    return at;
}

static void add_hold(way *w, double s, double at, int surf, unsigned flags, const char *name)
{
    unsigned i;
    if (w->nhold > SBX_MAX_HOLDS)
        return;
    for (i = w->nhold; i > 0 && w->hold[i - 1].s > s; i--)
        w->hold[i] = w->hold[i - 1];
    w->hold[i].s = s;
    w->hold[i].at = at;
    w->hold[i].surf = surf;
    w->hold[i].flags = (unsigned char)flags;
    copy_str(w->hold[i].name, sizeof w->hold[i].name, name);
    w->nhold++;
}

/* One more in a list of names. */
static void add_name(char *list, size_t cap, const char *between, const char *name)
{
    size_t n = strlen(list);
    snprintf(list + n, cap - n, "%s%s", n > 0 ? between : "", name);
}

static void place_holds(const net *g, way *w, const words *k, const sbx_type *t, text_lang lang)
{
    unsigned i;
    double half = t->length_ft / 2.0;
    char missed[SBX_MAX_HOLDS * (SBX_NAME_MAX + 2) + 1] = "";
    for (i = 0; i < k->nhs; i++) {
        const step *h = &k->hs[i];
        double at, s0 = 0.0;
        int found = 0;
        if (h->kind == SBX_HOLD) {
            double q, d = 150.0, dq = fmax(4.0, w->len / 20000.0);
            size_t wi = 0;
            xy p = g->p[g->first[h->surf]];
            at = -1.0;
            for (q = w->back; q <= w->len && !spent(w->work, 4u); q += dq) {
                double e = sbx_xy_dist(nose_at(w, q, half, &wi), p);
                if (e < d) {
                    d = e;
                    at = q;
                }
            }
            if (at >= 0.0) {
                add_hold(w, at, at + half, h->surf, H_ASKED, h->name);
                found = 1;
            }
        } else if (w->dep_surf == h->surf) {
            found = 1; /* it holds there anyway */
        } else {
            double clear = h->kind == SBX_RUNWAY ? HOLD_RUNWAY_FT * 0.6 : hold_taxiway_ft(t) * 0.6;
            int rounds = 0;
            /* On it now: hold where the way comes back to it. */
            if (group_dist(g, h->surf, w->p[0].p, clear, w->work) < clear) {
                size_t wi = 0;
                waypt q;
                for (s0 = 0.0; s0 < w->len && !spent(w->work, 4u); s0 += 10.0) {
                    way_at(w, s0, &wi, &q);
                    if (group_dist(g, h->surf, q.p, clear, w->work) >= clear)
                        break;
                }
            }
            while (rounds++ < 4) {
                at = contact(g, w, h->surf, s0);
                if (at < 0.0 && !found)
                    at = contact_near(g, w, h->surf);
                if (at < 0.0 || w->nhold >= SBX_MAX_HOLDS)
                    break;
                add_hold(w, fmax(hold_place(g, w, h->surf, at, t), fmin(s0, at)), at, h->surf, H_ASKED, h->name);
                found = 1;
                if (h->kind != SBX_RUNWAY)
                    break;
                s0 = at + 2.0 * HOLD_RUNWAY_FT; /* a runway may be crossed again */
            }
        }
        if (!found)
            add_name(missed, sizeof missed, ", ", h->name);
    }
    if (missed[0] != '\0') {
        text_snprintf(w->note, sizeof w->note, TL(lang, sweatbox_route_holds_not_crossed), missed);
        sbxt_mend(w->note, sizeof w->note);
    }
}

#define WAY_MAX_FT (100.0 * NM_FT) /* further: a point of the airport's file is wrong */

/* ---- the whole --------------------------------------------------------------------- */

way *way_keep(way *w)
{
    if (w != NULL)
        w->by.refs++;
    return w;
}

void way_drop(way *w)
{
    if (w != NULL && --w->by.refs == 0) {
        free(w->p);
        free(w);
    }
}

size_t way_bytes(const way *w)
{
    return sizeof *w + w->n * sizeof *w->p;
}

/* The piece s is on, from *i on, and how far along it (0..1): there are two points. */
static double piece_at(const way *w, double s, size_t *i)
{
    size_t k = *i;
    double l;
    if (k > w->n - 2)
        k = w->n - 2;
    while (k > 0 && w->p[k].s > s)
        k--;
    while (k + 2 < w->n && w->p[k + 1].s <= s)
        k++;
    *i = k;
    l = w->p[k + 1].s - w->p[k].s;
    return l > 0.0 ? clampd((s - w->p[k].s) / l, 0.0, 1.0) : 0.0;
}

xy way_xy(const way *w, double s, size_t *i)
{
    const waypt *a = w->p;
    double f;
    xy p;
    if (w->n < 2)
        return a->p;
    f = piece_at(w, s, i);
    a += *i;
    p.x = a->p.x + f * (a[1].p.x - a->p.x);
    p.y = a->p.y + f * (a[1].p.y - a->p.y);
    return p;
}

void way_at(const way *w, double s, size_t *i, waypt *out)
{
    const waypt *a, *b;
    double f;
    if (w->n < 2) {
        *out = w->p[0];
        out->v = 0.0;
        return;
    }
    f = piece_at(w, s, i);
    a = &w->p[*i];
    b = a + 1;
    *out = *a;
    out->p.x = a->p.x + f * (b->p.x - a->p.x);
    out->p.y = a->p.y + f * (b->p.y - a->p.y);
    out->h = sbx_norm360(a->h + f * sbx_angle(a->h, b->h));
    out->s = s;
}

/* How hard it slows down on that piece: more on the runway it has landed on. */
static double brake_of(const way *w, const waypt *p)
{
    return w->req.v > 40.0 && w->req.rw_surf >= 0 && p->surf == w->req.rw_surf ? 5.0 : TAXI_SLOW_FT;
}

static int finish(way *w, curve *c)
{
    size_t i;
    if (c->err || c->n == 0)
        return -1;
    if (c->n == 1) { /* already there */
        curve_add(c, xy_go(c->p[0].p, c->p[0].h, 0.1), c->p[0].h, c->p[0].v, c->p[0].surf);
        if (c->err)
            return -1;
    }
    w->p = c->p;
    w->n = c->n;
    w->room = c->cap;
    c->p = NULL;
    c->n = c->cap = 0;
    w->p[0].s = 0.0;
    for (i = 1; i < w->n; i++)
        w->p[i].s = w->p[i - 1].s + sbx_xy_dist(w->p[i - 1].p, w->p[i].p);
    w->len = w->p[w->n - 1].s;
    w->p[w->n - 1].e = 0.0;
    for (i = w->n - 1; i-- > 0;) {
        double e = sqrt(w->p[i + 1].e * w->p[i + 1].e + 2.0 * brake_of(w, &w->p[i]) * (w->p[i + 1].s - w->p[i].s));
        if (e > w->p[i].v)
            e = w->p[i].v;
        if (i > 0 && e > w->p[i - 1].v)
            e = w->p[i - 1].v;
        if (w->back > 0.0 && fabs(w->p[i].s - w->back) < 0.1)
            e = 0.0;
        w->p[i].e = e;
    }
    return 0;
}

#define FIRM 2.5 /* so much harder than usual it brakes and turns when it is told late */

/* It taxies onto d with speed v. Is there a turn that it cannot slow down for?
 * Returns the feet to the end of that turn, or -1. */
static double too_fast(const curve *d, double v)
{
    size_t i;
    double end = -1.0;
    if (v > 40.0) /* on the landing roll: the exits were chosen for that */
        return end;
    for (i = 0; i < d->n; i++) {
        double left = v * v - 2.0 * FIRM * TAXI_SLOW_FT * d->p[i].s, most = d->p[i].v;
        if (left > FIRM * most * most * 1.1)
            end = d->p[i + 1u < d->n ? i + 1u : i].s;
        else if (left <= 0.0)
            break;
    }
    return end;
}

/* Out of a parking space or from wherever it is onto the curve d; leaves in
 * *at how much of d it skips. Returns -1 out of memory. */
static int drive_on(way *w, curve *out, const curve *d, const manners *m, const sbx_type *t, double *at)
{
    const wayreq *r = &w->req;
    pose first = curve_at(d, 0.0, NULL);
    double off = sbx_xy_dist(r->from.p, first.p), radius = m->radius, past = 0.0, feet;
    double beside = r->v > 1.0 && r->v <= 40.0 ? 0.3 : 0.0;
    dubins j;
    *at = 0.0;
    if (r->any_heading) {
        if (off > 1.0) {
            curve_add(out, r->from.p, xy_bearing(r->from.p, first.p), m->most, -1);
            curve_add(out, first.p, first.h, m->most, d->p[0].surf);
        }
        return 0;
    }
    if (off < 3.0 && fabs(sbx_angle(r->from.h, first.h)) < 6.0) {
        past = too_fast(d, r->v);
        if (past < 0.0)
            return 0; /* on it already */
        radius = clampd(r->v * r->v / (FIRM * m->side), radius, 600.0);
    } else if (r->v > 1.0)
        radius = clampd(r->v * r->v / m->side, radius, 600.0);
    *at = join_way(r->from, d, radius, beside, past, &j, &feet);
    if (radius > 1.05 * m->radius && r->v <= 40.0) {
        /* Rather slow down straight ahead and turn there than a wide curve over the grass? */
        double v = turn_speed(m->radius, m->side, m->most), feet2, at2;
        double ahead = fmax(0.0, r->v * r->v - v * v) / (2.0 * 1.5 * TAXI_SLOW_FT);
        pose slow = r->from;
        dubins tight;
        slow.p = xy_go(slow.p, slow.h, ahead);
        at2 = join_way(slow, d, m->radius, beside, past, &tight, &feet2);
        if (ahead + feet2 < 0.8 * feet - 40.0) {
            curve_add(out, r->from.p, r->from.h, m->most, r->surf);
            *at = at2;
            j = tight;
        }
    }
    if (r->parked && j.a1 + j.a2 > 135.0 && (t->engine == 'J' || t->engine == 'T') && t->weight != 'S') {
        /* It stands nose in: pushed back onto the taxiway, tail away from where it will go. */
        pose tail = r->from, to;
        dubins b, best;
        double k, cost = FAR, kbest = 0.0, rb = 1.3 * m->radius;
        int i;
        tail.h = sbx_norm360(tail.h + 180.0);
        for (k = 1.0; k <= 5.0; k += 0.5) {
            to.p = xy_go(first.p, first.h, -k * rb);
            to.h = sbx_norm360(first.h + 180.0);
            dubins_plan(tail, to, rb, &b);
            if (b.total + 0.5 * (b.a1 + b.a2) * RAD * rb < cost) {
                cost = b.total + 0.5 * (b.a1 + b.a2) * RAD * rb;
                best = b;
                kbest = k;
            }
        }
        if (best.a1 + best.a2 < j.a1 + j.a2 - 45.0) {
            size_t n0 = out->n;
            curve_dubins(out, &best, m->side, 5.0, r->surf);
            if (out->err)
                return -1;
            curve_measure(out);
            w->back = out->p[out->n - 1].s;
            for (i = (int)n0; (size_t)i < out->n; i++) {
                out->p[i].h = sbx_norm360(out->p[i].h + 180.0);
                out->p[i].v = 5.0;
            }
            /* and forward again: the same place, but the other way */
            to.p = xy_go(first.p, first.h, -kbest * rb);
            out->p[out->n - 1].v = m->most;
            out->p[out->n - 1].surf = d->p[0].surf;
            *at = 0.0;
            return 0;
        }
    }
    curve_dubins(out, &j, m->side, fmin(m->most, r->v > 20.0 ? m->most : 17.0), r->surf);
    return out->err ? -1 : 0;
}

/* Into a parking space whose heading is known. */
static double into_stand(curve *tail, const curve *d, double s0, pose stand, const manners *m, const sbx_type *t)
{
    double len = d->p[d->n - 1].s, cost = FAR, at = len, r = m->radius, best_lead = 0.0;
    dubins best;
    int i, k;
    memset(&best, 0, sizeof best);
    for (i = 0; i <= 24; i++) {
        double s = len - 0.33 * r * i;
        if (s < s0 && i > 0)
            break;
        for (k = 0; k <= 2; k++) {
            double lead = 0.5 * k * t->length_ft, q;
            pose to;
            dubins b;
            to.p = xy_go(stand.p, stand.h, -lead);
            to.h = stand.h;
            dubins_plan(curve_at(d, fmax(s, 0.0), NULL), to, r, &b);
            q = b.total + 0.5 * (b.a1 + b.a2) * RAD * r + s + lead * 0.8;
            if (q < cost) {
                cost = q;
                at = fmax(s, 0.0);
                best = b;
                best_lead = lead;
            }
        }
    }
    curve_dubins(tail, &best, m->side, fmin(m->most, 13.0), -1);
    if (best_lead > 0.0)
        curve_add(tail, stand.p, stand.h, 8.0, -1);
    return at;
}

static void say_todo(way *w, const words *k, text_lang l)
{
    char place[SBX_NAME_MAX + 2] = "", path[200] = "", holds[SBX_MAX_HOLDS * (SBX_NAME_MAX + 1) + 1] = "";
    unsigned i, last = k->n - 1;
    char *out = w->todo;
    size_t cap = sizeof w->todo;
    if (k->st[last].kind == SBX_TAXIWAY)
        last++;
    else
        snprintf(place, sizeof place, "%s%s", k->st[last].kind == SBX_PARKING ? "@" : "", k->st[last].name);
    for (i = 0; i < last; i++)
        add_name(path, sizeof path, " ", k->st[i].name);
    for (i = 0; i < k->nhs; i++)
        add_name(holds, sizeof holds, " ", k->hs[i].name);
    if (place[0] == '\0' && holds[0] == '\0')
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_via), path);
    else if (place[0] == '\0')
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_via_hold), path, holds);
    else if (path[0] == '\0' && holds[0] == '\0')
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to), place);
    else if (path[0] == '\0')
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_hold), place, holds);
    else if (holds[0] == '\0')
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_via), place, path);
    else
        text_snprintf(out, cap, TL(l, sweatbox_todo_taxi_to_via_hold), place, path, holds);
    sbxt_mend(out, cap);
}

/* Feet of the way until the tail is clear of the runway it has landed on. */
static double clear_of(const net *g, way *w, const rwview *rv, const sbx_type *t, double s0, double upto)
{
    double half = t->length_ft / 2.0, s, line = HOLD_RUNWAY_FT;
    size_t i, wi = 0;
    waypt q;
    way_at(w, s0, &wi, &q);
    for (i = 0; g->nhold > 0 && i < g->apt->ns && !spent(w->work, 1); i++) {
        xy p, from = q.p;
        double dw;
        if (g->hold_rw[i] != rv->surf)
            continue;
        p = g->p[g->first[i]];
        dw = fabs(rw_w(rv, p));
        if (dw <= rv->half || dw >= 600.0 || sbx_xy_dist(p, from) > 2030.0)
            continue;
        for (s = s0; s < fmin(w->len, s0 + 2000.0) && !spent(w->work, 4u); s += 20.0) {
            waypt o;
            way_at(w, s, &wi, &o);
            if (sbx_xy_dist(o.p, p) < 30.0) {
                line = dw;
                break;
            }
        }
    }
    for (s = s0; s < upto && !spent(w->work, 4u); s += 3.0) {
        xy tail;
        double u;
        way_at(w, s, &wi, &q);
        tail = xy_go(q.p, q.h, -half);
        u = rw_u(rv, tail);
        if (fabs(rw_w(rv, tail)) >= line || u > rv->len + line || u < -line)
            return s;
    }
    return upto;
}

static int plan_exit(const net *g, way *w, const manners *m, const sbx_type *t, text_lang lang, char *err, size_t cap)
{
    const wayreq *r = &w->req;
    rwview rv;
    corners k;
    curve d, out;
    size_t q = r->point;
    int s, dir = r->step, hops = 0, first = 1, rc = -1;
    double end_w = 0.0, at, walked = 0.0;
    xy on, dirpt;
    memset(&k, 0, sizeof k);
    memset(&d, 0, sizeof d);
    memset(&out, 0, sizeof out);
    if (q >= g->np || (dir != 1 && dir != -1) || rw_view(g, r->rw_surf, r->rw_end, &rv) != 0) {
        copy_str(err, cap, TL(lang, sweatbox_route_invalid));
        return -1;
    }
    s = g->surf[q];
    if (g->apt->s[s].kind != SBX_TAXIWAY || (dir < 0 ? q == g->first[s] : q + 1 >= g->first[s + 1])) {
        copy_str(err, cap, TL(lang, sweatbox_route_invalid));
        return -1;
    }
    corner_add(&k, r->from.p, r->rw_surf);
    dirpt = g->p[dir < 0 ? q - 1 : q + 1];
    on = rw_at(&rv, rw_u(&rv, g->p[q]), 0.0);
    {
        xy back = xy_go(on, rv.course, -500.0);
        corner_add(&k, meeting(&back, on, g->p[q], &dirpt), s);
    }
    /* along the taxiway, and on where it ends on another before there is room */
    while (!k.err && hops < 60 && walked < 4000.0) {
        double wn;
        hops++;
        if (dir < 0 ? q == g->first[s] : q + 1 >= g->first[s + 1]) {
            size_t e;
            double best = -1.0;
            size_t bq = q;
            int bd = 0;
            if (spent(w->work, 40u * (g->lat[q + 1] - g->lat[q])))
                goto much;
            for (e = g->lat[q]; e < g->lat[q + 1]; e++) {
                uint32_t j = g->link[e].to;
                int js = g->surf[j], b;
                if (g->apt->s[js].kind != SBX_TAXIWAY)
                    continue;
                for (b = -1; b <= 1; b += 2) {
                    double turn, score;
                    if (b < 0 ? j == g->first[js] : j + 1 >= g->first[js + 1])
                        continue;
                    turn = fabs(sbx_angle(xy_bearing(k.v[k.n - 2].p, k.v[k.n - 1].p),
                                        xy_bearing(g->p[j], g->p[b < 0 ? j - 1 : j + 1])));
                    score = 200.0 - turn + (fabs(rw_w(&rv, g->p[b < 0 ? j - 1 : j + 1])) >= fabs(rw_w(&rv, g->p[j])) - 20.0 ? 100.0 : 0.0);
                    if (turn < 150.0 && score > best) {
                        best = score;
                        bq = j;
                        bd = b;
                    }
                }
            }
            if (bd == 0)
                break;
            if (first) {
                first = 0;
                end_w = fabs(rw_w(&rv, g->p[q]));
            }
            q = bq;
            dir = bd;
            s = g->surf[q];
            k.v[k.n - 1].surf = s;
            continue;
        }
        q = dir < 0 ? q - 1 : q + 1;
        walked += sbx_xy_dist(k.v[k.n - 1].p, g->p[q]);
        corner_add(&k, g->p[q], s);
        wn = fabs(rw_w(&rv, g->p[q]));
        if (wn > HOLD_RUNWAY_FT + 400.0 + t->length_ft)
            break;
    }
    if (k.err)
        goto nomem;
    tidy(&k, 0.7 * m->radius + 8.0, w->work);
    curve_corners(&d, &k, m, w->work);
    if (*w->work < 0)
        goto much;
    if (d.err || d.n < 2)
        goto nomem;
    curve_measure(&d);
    if (drive_on(w, &out, &d, m, t, &at) != 0)
        goto nomem;
    curve_part(&out, &d, at, d.p[d.n - 1].s);
    if (finish(w, &out) != 0)
        goto nomem;
    {
        double stop, sw;
        size_t i, wi = 0;
        waypt p;
        for (i = 0; i < w->n && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0; i++)
            ;
        w->s_off = i < w->n ? w->p[i].s : w->len;
        stop = clear_of(g, w, &rv, t, w->s_off, w->len);
        if (end_w > 0.0 && end_w - 45.0 - t->length_ft >= rv.half + 10.0) {
            /* room for it between the runway and the next taxiway */
            for (sw = w->s_off; sw < stop; sw += 3.0) {
                way_at(w, sw, &wi, &p);
                if (fabs(rw_w(&rv, xy_go(p.p, p.h, t->length_ft / 2.0))) >= end_w - 45.0)
                    stop = sw;
            }
        }
        if (stop < w->len - 1.0) {
            curve cut;
            memset(&cut, 0, sizeof cut);
            d.n = 0;
            free(d.p);
            d.p = w->p;
            d.n = w->n;
            d.cap = w->n;
            w->p = NULL;
            curve_part(&cut, &d, 0.0, stop);
            if (finish(w, &cut) != 0) {
                free(cut.p);
                goto nomem;
            }
        }
    }
    text_snprintf(w->todo, sizeof w->todo, TL(lang, sweatbox_todo_exiting), g->apt->s[g->surf[r->point]].name);
    sbxt_mend(w->todo, sizeof w->todo);
    rc = 0;
    goto out;
much:
    copy_str(err, cap, TL(lang, sweatbox_route_work));
    goto out;
nomem:
    say_why(lang, err, cap, k.err == TOO_LONG || d.err == TOO_LONG || out.err == TOO_LONG ? TOO_LONG : NO_MEMORY);
out:
    free(k.v);
    free(d.p);
    free(out.p);
    return rc;
}

/* The first corner is where the aircraft can first be, not where it is: too
 * near to the first turn, that turn is made from further back. */
static void room_to_turn(corners *c, const wayreq *r, const manners *m)
{
    double l, a, need, h;
    if (r->any_heading || c->n < 3)
        return;
    l = sbx_xy_dist(c->v[0].p, c->v[1].p);
    h = xy_bearing(c->v[0].p, c->v[1].p);
    a = fabs(sbx_angle(h, xy_bearing(c->v[1].p, c->v[2].p)));
    if (a < 25.0)
        return;
    if (l < 0.5 * m->radius + 8.0) { /* it turns onto the next one straight away */
        memmove(&c->v[0], &c->v[1], (c->n - 1) * sizeof c->v[0]);
        c->n--;
        return;
    }
    if (sbx_xy_dist(c->v[0].p, r->from.p) < 3.0 && fabs(sbx_angle(h, r->from.h)) < 6.0)
        return; /* that is where it is */
    need = fmax(corner_radius(a, m->cut), m->radius) * fmin(3.0, tan(fmin(a, 150.0) * 0.5 * RAD));
    if (l < need)
        c->v[0].p = xy_go(c->v[0].p, h, l - need);
}

static int plan_taxi(const net *g, way *w, const manners *m, const sbx_type *t, text_lang lang, char *err, size_t cap)
{
    const wayreq *r = &w->req;
    words k;
    search s;
    corners c;
    curve d, out, tail;
    const step *last;
    double at = 0.0, end;
    int rc = -1, stand = -1;
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    memset(&d, 0, sizeof d);
    memset(&out, 0, sizeof out);
    memset(&tail, 0, sizeof tail);
    if (read_words(g, r->path, &k, lang, err, cap) != 0)
        return -1;
    last = &k.st[k.n - 1];
    if (find_way(g, r, &k, &s, w->work, lang, err, cap) != 0)
        goto out;
    if (*w->work < 0)
        goto much;
    if (s.n > 0) {
        if (trace(g, &s, &c) != 0)
            goto nomem;
    }
    if (r->any_heading && s.n > 0 && s.from.off > 3.0) {
        corner_add(&c, r->from.p, -1); /* the preview begins where the aircraft would stand */
        if (c.err)
            goto nomem;
        memmove(&c.v[1], &c.v[0], (c.n - 1) * sizeof c.v[0]);
        c.v[0].p = r->from.p;
        c.v[0].surf = -1;
    }
    if (last->kind == SBX_RUNWAY) {
        rwview rv;
        double u, lead = 90.0 + t->length_ft;
        if (rw_view(g, last->surf, last->end, &rv) != 0) {
            copy_str(err, cap, TL(lang, sweatbox_route_invalid_runway));
            goto out;
        }
        w->dep_surf = last->surf;
        w->dep_end = last->end;
        if (s.n == 1) { /* on the runway itself, or straight to it */
            u = rw_u(&rv, r->from.p);
            c.n = 0;
            if (r->surf != last->surf) {
                foot f = nearest_foot(g, &s.l[0], -1, r->from.p);
                u = rw_u(&rv, f.q);
            }
            corner_add(&c, rw_at(&rv, clampd(u, 0.0, rv.len), 0.0), last->surf);
        } else {
            u = rw_u(&rv, c.v[c.n - 1].p);
            c.v[c.n - 1].p = rw_at(&rv, u, 0.0);
        }
        corner_add(&c, rw_at(&rv, fmax(u, 0.0) + lead, 0.0), last->surf);
    } else if (last->kind == SBX_PARKING) {
        xy p = g->p[g->first[last->surf]];
        w->park = last->surf;
        stand = last->surf;
        if (s.n == 0)
            corner_add(&c, r->from.p, -1);
        else if (!s.direct)
            corner_add(&c, s.to.q, -1);
        if (!g->apt->s[stand].have_heading || s.n == 0) {
            if (c.n > 0)
                c.v[c.n - 1].surf = -1;
            corner_add(&c, p, -1);
        }
    }
    if (c.err)
        goto nomem;
    tidy(&c, 0.7 * m->radius + 8.0, w->work);
    room_to_turn(&c, r, m);
    curve_corners(&d, &c, m, w->work);
    if (*w->work < 0)
        goto much;
    if (d.err || d.n == 0)
        goto nomem;
    curve_measure(&d);
    if (d.p[d.n - 1].s < 1.0 && sbx_xy_dist(d.p[0].p, r->from.p) < 5.0) {
        copy_str(err, cap, TL(lang, sweatbox_route_already_there));
        goto out;
    }
    if (d.n == 1) {
        curve_add(&d, xy_go(d.p[0].p, r->from.h, 0.5), r->from.h, m->most, d.p[0].surf);
        curve_measure(&d);
    }
    end = d.p[d.n - 1].s;
    if (drive_on(w, &out, &d, m, t, &at) != 0)
        goto nomem;
    if (stand >= 0 && g->apt->s[stand].have_heading && s.n > 0) {
        pose q;
        q.p = g->p[g->first[stand]];
        q.h = sbx_norm360(g->apt->s[stand].heading);
        end = into_stand(&tail, &d, at, q, m, t);
        if (tail.err)
            goto nomem;
    }
    if (end > at + 0.1)
        curve_part(&out, &d, at, end);
    {
        size_t i;
        for (i = 0; i < tail.n; i++)
            curve_add(&out, tail.p[i].p, tail.p[i].h, tail.p[i].v, tail.p[i].surf);
    }
    if (finish(w, &out) != 0)
        goto nomem;
    if (w->dep_surf >= 0) {
        double q = contact(g, w, w->dep_surf, 0.0);
        if (r->surf != w->dep_surf && q >= 0.0)
            add_hold(w, hold_place(g, w, w->dep_surf, q, t), q, w->dep_surf, H_DEPARTURE, last->name);
    }
    place_holds(g, w, &k, t, lang);
    if (r->rw_surf >= 0 && w->dep_surf != r->rw_surf) {
        /* It has landed: clear of the runway it waits for a word (`nostop` or `res`). */
        rwview rv;
        if (rw_view(g, r->rw_surf, r->rw_end, &rv) == 0) {
            size_t i;
            for (i = 0; r->surf == r->rw_surf && i < w->n && fabs(sbx_angle(w->p[i].h, rv.course)) < 3.0; i++)
                ;
            w->s_off = i < w->n ? w->p[i].s : w->len; /* 0: on its way off already */
            add_hold(w, clear_of(g, w, &rv, t, w->s_off, fmin(w->len, w->s_off + 1200.0)), w->s_off, -1, H_CLEAR, "");
        }
    }
    if (*w->work < 0)
        goto much;
    say_todo(w, &k, lang);
    rc = 0;
    goto out;
much:
    copy_str(err, cap, TL(lang, sweatbox_route_work));
    goto out;
nomem:
    say_why(lang, err, cap, c.err == TOO_LONG || d.err == TOO_LONG || out.err == TOO_LONG ? TOO_LONG : NO_MEMORY);
out:
    search_free(&s);
    free(c.v);
    free(d.p);
    free(out.p);
    free(tail.p);
    return rc;
}

way *way_plan(const net *g, const wayreq *r, long *work, text_lang lang, char *err, size_t cap)
{
    way *w = calloc(1, sizeof *w);
    const sbx_type *t = sbx_type_like(r->type, 'J', 'L');
    manners m;
    long left = *work < WAY_WORK_MAX ? *work : WAY_WORK_MAX, all = left;
    int rc;
    if (w == NULL) {
        copy_str(err, cap, TL(lang, sweatbox_load_no_memory));
        return NULL;
    }
    w->by.refs = 1;
    w->work = &left;
    w->req = *r;
    w->dep_surf = w->dep_end = w->park = -1;
    m.radius = turn_radius_ft(t);
    m.cut = 12.0 + 0.15 * t->length_ft;
    m.side = TAXI_SIDE_FT;
    m.most = t->taxi_kt * KT;
    if (r->kind == W_EXIT) {
        m.cut = 60.0;
        m.side = 4.5;
        rc = plan_exit(g, w, &m, t, lang, err, cap);
    } else
        rc = plan_taxi(g, w, &m, t, lang, err, cap);
    if (rc == 0 && w->len > WAY_MAX_FT) {
        copy_str(err, cap, TL(lang, sweatbox_route_too_far));
        rc = -1;
    }
    *work -= all - left;
    w->work = NULL;
    if (rc != 0) {
        sbxt_mend(err, cap);
        way_drop(w);
        return NULL;
    }
    if (w->n < w->room) { /* it is kept for long */
        waypt *q = realloc(w->p, w->n * sizeof *q);
        if (q != NULL)
            w->p = q;
    }
    return w;
}

int sbx_route_plan(const sbx_apt *a, sbx_pt from, const char *path, sbx_route *out, text_lang lang, char *err, size_t cap)
{
    net g;
    wayreq r;
    way *w;
    size_t i, n;
    unsigned h;
    long work = WAY_WORK_MAX;
    int rc;
    memset(out, 0, sizeof *out);
    rc = net_make(&g, a);
    if (rc != 0) {
        copy_str(err, cap, net_error(rc, lang));
        return -1;
    }
    memset(&r, 0, sizeof r);
    r.kind = W_TAXI;
    r.from.p = sbx_to_xy(&g.pl, from);
    r.surf = r.rw_surf = -1;
    r.any_heading = 1;
    copy_str(r.type, sizeof r.type, "A320");
    copy_str(r.path, sizeof r.path, path);
    w = way_plan(&g, &r, &work, lang, err, cap);
    if (w == NULL) {
        net_free(&g);
        return -1;
    }
    /* the line itself, with a point more at every hold */
    out->pt = malloc((w->n + w->nhold + 1) * sizeof *out->pt);
    if (out->pt == NULL) {
        copy_str(err, cap, TL(lang, sweatbox_load_no_memory));
        way_drop(w);
        net_free(&g);
        return -1;
    }
    for (i = 0, n = 0, h = 0; i < w->n; i++) {
        while (h < w->nhold && w->hold[h].s <= w->p[i].s) {
            size_t wi = 0;
            waypt q;
            way_at(w, w->hold[h].s, &wi, &q);
            if (out->nhold < SBX_MAX_HOLDS) {
                out->hold[out->nhold].at = n;
                copy_str(out->hold[out->nhold].name, sizeof out->hold[0].name, w->hold[h].name);
                out->nhold++;
            }
            out->pt[n++] = sbx_from_xy(&g.pl, q.p);
            h++;
        }
        out->pt[n++] = sbx_from_xy(&g.pl, w->p[i].p);
    }
    out->npt = n;
    out->length_ft = w->len;
    way_drop(w);
    net_free(&g);
    return 0;
}

void sbx_route_free(sbx_route *r)
{
    free(r->pt);
    memset(r, 0, sizeof *r);
}
