/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport as aircraft use it: its points on the flat map, where the
 * surfaces meet, and its runways by direction. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define NEAR_MAX 24      /* surfaces one point can meet */
#define SCAN_MAX 600     /* neighbours looked at: an airport with more is nonsense */
#define LEAF 4u          /* pieces in a leaf of the tree */

typedef struct {
    double y;
    uint32_t i;
} by_y;

static int cmp_y(const void *a, const void *b)
{
    const by_y *p = a, *q = b;
    if (p->y != q->y)
        return p->y < q->y ? -1 : 1;
    return p->i < q->i ? -1 : p->i > q->i;
}

static int same_name(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
        if (upper(*a) != upper(*b))
            return 0;
    return *a == *b;
}

static int paved(const sbx_surface *s)
{
    return s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY;
}

typedef struct {
    uint32_t a, b;
    double ft;
} pairof;

static int cmp_pair(const void *a, const void *b)
{
    const pairof *p = a, *q = b;
    if (p->a != q->a)
        return p->a < q->a ? -1 : 1;
    return p->b < q->b ? -1 : p->b > q->b;
}

typedef struct {
    int surf[NEAR_MAX];
    uint32_t to[NEAR_MAX];
    double ft[NEAR_MAX];
    int n;
} nearest;

/* The nearest point of every other surface within SBX_JOIN_FT of point i. */
static void find_near(const net *g, const by_y *o, size_t at, nearest *r)
{
    uint32_t i = o[at].i;
    int dir, k;
    r->n = 0;
    for (dir = -1; dir <= 1; dir += 2) {
        size_t j = at;
        int seen = 0;
        while (seen++ < SCAN_MAX) {
            uint32_t q;
            double ft;
            if (dir < 0 ? j == 0 : j + 1 >= g->np)
                break;
            j = dir < 0 ? j - 1 : j + 1;
            q = o[j].i;
            if (fabs(o[j].y - o[at].y) > SBX_JOIN_FT)
                break;
            if (g->surf[q] == g->surf[i] || !paved(&g->apt->s[g->surf[q]]) || fabs(g->p[q].x - g->p[i].x) > SBX_JOIN_FT)
                continue;
            ft = sbx_xy_dist(g->p[i], g->p[q]);
            if (ft > SBX_JOIN_FT)
                continue;
            for (k = 0; k < r->n && r->surf[k] != g->surf[q]; k++)
                ;
            if (k == r->n) {
                if (r->n == NEAR_MAX)
                    continue;
                r->n++;
                r->surf[k] = g->surf[q];
                r->ft[k] = 1e9;
            }
            if (ft < r->ft[k] || (ft == r->ft[k] && q < r->to[k])) {
                r->ft[k] = ft;
                r->to[k] = q;
            }
        }
    }
}

static double near_ft(const nearest *n, int surf)
{
    int k;
    for (k = 0; k < n->n; k++)
        if (n->surf[k] == surf)
            return n->ft[k];
    return 1e9;
}

/* Where a surface passes close to another, its nearest point is the meeting
 * point. Looks at the points in order with what the one before and the one
 * after have near them. */
static int make_links(net *g)
{
    by_y *o = malloc((g->np + 1) * sizeof *o);
    size_t *at = malloc((g->np + 1) * sizeof *at); /* where each point is in o */
    pairof *pr = NULL;
    size_t i, n = 0, cap = 0, m;
    nearest three[3];
    int k, rc = NET_NO_MEMORY;
    if (o == NULL || at == NULL)
        goto out;
    for (i = 0; i < g->np; i++) {
        o[i].y = g->p[i].y;
        o[i].i = (uint32_t)i;
    }
    qsort(o, g->np, sizeof *o, cmp_y);
    for (i = 0; i < g->np; i++)
        at[o[i].i] = i;
    for (i = 0; i < g->np; i++) {
        int s = g->surf[i];
        nearest *is = &three[i % 3u], *before = &three[(i + 2u) % 3u], *after = &three[(i + 1u) % 3u];
        if (!paved(&g->apt->s[s]))
            continue;
        if (i == g->first[s])
            find_near(g, o, at[i], is);
        if (i + 1 < g->first[s + 1])
            find_near(g, o, at[i + 1], after);
        for (k = 0; k < is->n; k++) {
            int t = is->surf[k];
            double ft = is->ft[k];
            if (i > g->first[s] && near_ft(before, t) <= ft)
                continue;
            if (i + 1 < g->first[s + 1] && near_ft(after, t) < ft)
                continue;
            if (n + 2 > cap) {
                pairof *q;
                if (n >= 2u * NET_LINKS_MAX) {
                    rc = NET_TOO_MUCH;
                    goto out;
                }
                cap = cap ? cap * 2 : 256;
                q = realloc(pr, cap * sizeof *pr);
                if (q == NULL)
                    goto out;
                pr = q;
            }
            pr[n].a = (uint32_t)i;
            pr[n].b = is->to[k];
            pr[n++].ft = ft;
            pr[n].a = is->to[k];
            pr[n].b = (uint32_t)i;
            pr[n++].ft = ft;
        }
    }
    if (n > 0)
        qsort(pr, n, sizeof *pr, cmp_pair);
    for (i = 0, m = 0; i < n; i++)
        if (m == 0 || pr[i].a != pr[m - 1].a || pr[i].b != pr[m - 1].b)
            pr[m++] = pr[i];
    g->lat = calloc(g->np + 1, sizeof *g->lat);
    g->link = malloc((m + 1) * sizeof *g->link);
    if (g->lat == NULL || g->link == NULL)
        goto out;
    for (i = 0; i < m; i++) {
        g->lat[pr[i].a + 1]++;
        g->link[i].to = pr[i].b;
        g->link[i].ft = pr[i].ft;
    }
    for (i = 0; i < g->np; i++)
        g->lat[i + 1] += g->lat[i];
    rc = 0;
out:
    free(o);
    free(at);
    free(pr);
    return rc;
}

/* ---- what is near a place ---------------------------------------------------- */

/* The pieces of all surfaces, neighbours together, and a tree of the boxes
 * around them: node 0 has them all, 2k + 1 and 2k + 2 the halves of node k. */

typedef struct {
    uint32_t key, p;
} by_place;

static int cmp_place(const void *a, const void *b)
{
    const by_place *p = a, *q = b;
    if (p->key != q->key)
        return p->key < q->key ? -1 : 1;
    return p->p < q->p ? -1 : p->p > q->p;
}

static uint32_t spread_bits(uint32_t v)
{
    v = (v | (v << 8)) & 0x00ff00ffu;
    v = (v | (v << 4)) & 0x0f0f0f0fu;
    v = (v | (v << 2)) & 0x33333333u;
    return (v | (v << 1)) & 0x55555555u;
}

static net_box box_of(const net *g, uint32_t p)
{
    int s = g->surf[p];
    xy a = g->p[p], b = p + 1u < g->first[s + 1] ? g->p[p + 1u] : a;
    net_box r;
    r.x0 = fmin(a.x, b.x);
    r.x1 = fmax(a.x, b.x);
    r.y0 = fmin(a.y, b.y);
    r.y1 = fmax(a.y, b.y);
    r.kinds = 1u << g->apt->s[s].kind;
    return r;
}

static net_box box_both(net_box a, net_box b)
{
    a.x0 = fmin(a.x0, b.x0);
    a.x1 = fmax(a.x1, b.x1);
    a.y0 = fmin(a.y0, b.y0);
    a.y1 = fmax(a.y1, b.y1);
    a.kinds |= b.kinds;
    return a;
}

static net_box tree_fill(net *g, uint32_t k, uint32_t lo, uint32_t hi)
{
    net_box r;
    if (hi - lo <= LEAF) {
        r = g->pbox[lo];
        while (++lo < hi)
            r = box_both(r, g->pbox[lo]);
    } else {
        uint32_t mid = lo + (hi - lo) / 2u;
        r = tree_fill(g, 2u * k + 1u, lo, mid);
        r = box_both(r, tree_fill(g, 2u * k + 2u, mid, hi));
    }
    g->box[k] = r;
    return r;
}

static int make_tree(net *g)
{
    by_place *o = malloc((g->np + 1) * sizeof *o);
    size_t i, n = 0, nodes = 1;
    xy lo = {0, 0}, hi = {0, 0};
    double k;
    for (i = 0; i < g->np; i++) {
        lo.x = i == 0 ? g->p[i].x : fmin(lo.x, g->p[i].x);
        lo.y = i == 0 ? g->p[i].y : fmin(lo.y, g->p[i].y);
        hi.x = i == 0 ? g->p[i].x : fmax(hi.x, g->p[i].x);
        hi.y = i == 0 ? g->p[i].y : fmax(hi.y, g->p[i].y);
    }
    k = 65535.0 / fmax(fmax(hi.x - lo.x, hi.y - lo.y), 1.0);
    g->piece = malloc((g->np + 1) * sizeof *g->piece);
    g->pbox = malloc((g->np + 1) * sizeof *g->pbox);
    g->hbox = malloc((g->apt->ns + 1) * sizeof *g->hbox);
    if (o == NULL || g->piece == NULL || g->pbox == NULL || g->hbox == NULL) {
        free(o);
        return NET_NO_MEMORY;
    }
    for (i = 0; i < g->np; i++) {
        size_t a = g->first[g->surf[i]], b = g->first[g->surf[i] + 1];
        net_box x;
        if (i + 1 == b && b - a > 1u)
            continue; /* the last one: no piece begins there */
        x = box_of(g, (uint32_t)i);
        o[n].p = (uint32_t)i;
        o[n++].key = spread_bits((uint32_t)(k * ((x.x0 + x.x1) / 2.0 - lo.x))) |
                     (spread_bits((uint32_t)(k * ((x.y0 + x.y1) / 2.0 - lo.y))) << 1);
    }
    if (n > 0)
        qsort(o, n, sizeof *o, cmp_place);
    for (i = 0; i < g->apt->ns; i++) { /* nothing */
        g->hbox[i].x0 = g->hbox[i].y0 = 1e30;
        g->hbox[i].x1 = g->hbox[i].y1 = -1e30;
        g->hbox[i].kinds = 0;
    }
    for (i = 0; i < n; i++) {
        net_box *h = &g->hbox[g->head[g->surf[o[i].p]]];
        g->piece[i] = o[i].p;
        g->pbox[i] = box_of(g, o[i].p);
        *h = box_both(*h, g->pbox[i]);
    }
    free(o);
    g->npiece = (uint32_t)n;
    for (i = n; i > LEAF; i = (i + 1u) / 2u)
        nodes = 2u * nodes + 1u;
    g->box = malloc(nodes * sizeof *g->box);
    if (g->box == NULL)
        return NET_NO_MEMORY;
    if (n > 0)
        tree_fill(g, 0, 0, (uint32_t)n);
    return 0;
}

void net_look(net_iter *it, xy a, xy b, double reach, unsigned kinds, long *work)
{
    it->x0 = fmin(a.x, b.x) - reach;
    it->x1 = fmax(a.x, b.x) + reach;
    it->y0 = fmin(a.y, b.y) - reach;
    it->y1 = fmax(a.y, b.y) + reach;
    it->kinds = kinds;
    it->work = work;
    it->n = -1; /* not begun */
    it->at = it->end = 0;
    it->head = -1;
}

void net_look_at(const net *g, net_iter *it, int head, xy a, xy b, double reach, long *work)
{
    const net_box *h = &g->hbox[head];
    net_look(it, a, b, reach, NET_WAYS, work);
    it->head = head;
    if (h->x0 > it->x1 || h->x1 < it->x0 || h->y0 > it->y1 || h->y1 < it->y0)
        it->n = 0; /* nowhere near */
}

void net_closer(net_iter *it, xy p, double reach)
{
    it->x0 = p.x - reach;
    it->x1 = p.x + reach;
    it->y0 = p.y - reach;
    it->y1 = p.y + reach;
}

static int box_meets(const net_box *b, const net_iter *it)
{
    return (b->kinds & it->kinds) != 0 && b->x0 <= it->x1 && b->x1 >= it->x0 && b->y0 <= it->y1 && b->y1 >= it->y0;
}

int net_next(const net *g, net_iter *it, uint32_t *p)
{
    if (it->n < 0) {
        it->n = 0;
        if (g->npiece > 0) {
            it->todo[0].k = it->todo[0].lo = 0;
            it->todo[0].hi = g->npiece;
            it->n = 1;
        }
    }
    for (;;) {
        net_node t;
        while (it->at < it->end) {
            uint32_t i = it->at++;
            if (it->work != NULL && --*it->work < 0)
                return 0;
            if (box_meets(&g->pbox[i], it) && (it->head < 0 || g->head[g->surf[g->piece[i]]] == it->head)) {
                *p = g->piece[i];
                return 1;
            }
        }
        if (it->n == 0)
            return 0;
        t = it->todo[--it->n];
        if (it->work != NULL && --*it->work < 0)
            return 0;
        if (!box_meets(&g->box[t.k], it))
            continue;
        if (t.hi - t.lo <= LEAF) {
            it->at = t.lo;
            it->end = t.hi;
        } else {
            uint32_t mid = t.lo + (t.hi - t.lo) / 2u;
            net_node *q = &it->todo[it->n];
            q[0].k = 2u * t.k + 2u;
            q[0].lo = mid;
            q[0].hi = t.hi;
            q[1].k = 2u * t.k + 1u;
            q[1].lo = t.lo;
            q[1].hi = mid;
            it->n += 2;
        }
    }
}

/* ---- ways off a runway ----------------------------------------------------- */

/* From the point q on, that way along its taxiway: so far from the middle of the runway it comes onto another one, or 1e9. */
static double other_runway(const net *g, const rwview *rv, size_t q, int dir)
{
    int s = g->surf[q];
    for (; fabs(rw_w(rv, g->p[q])) < 800.0 && (dir < 0 ? q > g->first[s] : q + 1u < g->first[s + 1]); q = dir < 0 ? q - 1u : q + 1u) {
        xy a = g->p[q], b = g->p[dir < 0 ? q - 1u : q + 1u];
        double len = sbx_xy_dist(a, b), h = xy_bearing(a, b), d;
        size_t r;
        for (d = 0.0; d <= len; d += 25.0)
            for (r = 0; r < g->nrw; r++) {
                xy p = xy_go(a, h, d);
                rwview v;
                if (g->rw[r].surf != rv->surf && rw_view(g, g->rw[r].surf, 0, &v) == 0 && fabs(rw_w(&v, p)) <= v.half && rw_u(&v, p) >= 0.0 &&
                    rw_u(&v, p) <= v.len)
                    return fabs(rw_w(rv, p));
            }
    }
    return 1e9;
}

static size_t find_exits(const net *g, const rwview *rv, rw_exit *out, size_t cap)
{
    size_t i, k, n = 0, a, b;
    int dir;
    if (cap == 0)
        return 0;
    a = g->first[rv->surf];
    b = g->first[rv->surf + 1];
    for (i = a; i < b; i++)
        for (k = g->lat[i]; k < g->lat[i + 1]; k++) {
            uint32_t j = g->link[k].to;
            int s = g->surf[j];
            if (g->apt->s[s].kind != SBX_TAXIWAY)
                continue;
            for (dir = -1; dir <= 1; dir += 2) {
                size_t q = j;
                double w = rw_w(rv, g->p[j]), turn, r;
                rw_exit e;
                /* does the taxiway lead away from the runway that way? */
                while (fabs(w) < rv->half + 40.0) {
                    if (dir < 0 ? q == g->first[s] : q + 1 >= g->first[s + 1])
                        break;
                    q = dir < 0 ? q - 1 : q + 1;
                    w = rw_w(rv, g->p[q]);
                }
                if (fabs(w) < rv->half + 40.0 || q == j)
                    continue;
                e.point = j;
                e.step = dir;
                e.surf = s;
                e.side = w > 0.0 ? SBX_TURNOFF_RIGHT : SBX_TURNOFF_LEFT;
                e.u = rw_u(rv, g->p[j]);
                turn = fabs(sbx_angle(rv->course, xy_bearing(g->p[j], g->p[q])));
                if (turn > 150.0)
                    continue;
                e.turn = turn;
                r = corner_radius(turn, 60.0);
                e.lead = fmin(r * tan(turn * 0.5 * RAD), 700.0);
                e.v = sqrt(r * 4.5);
                if (e.v < 14.0)
                    e.v = 14.0;
                e.over = other_runway(g, rv, j, dir);
                /* in order along the runway */
                {
                    size_t at = n, m;
                    while (at > 0 && out[at - 1].u > e.u)
                        at--;
                    if (n == cap) {
                        if (at == n)
                            continue;
                        n--;
                    }
                    for (m = n; m > at; m--)
                        out[m] = out[m - 1];
                    out[at] = e;
                    n++;
                }
            }
        }
    return n;
}

static int make_exits(net *g)
{
    size_t i;
    int end;
    for (i = 0; i < g->nrw; i++)
        for (end = 0; end < 2; end++) {
            net_rwy *r = &g->rw[i];
            rw_exit e[EXITS_MAX];
            rwview rv;
            if (rw_view(g, r->surf, end, &rv) != 0)
                continue;
            r->nexit[end] = find_exits(g, &rv, e, EXITS_MAX);
            r->exit[end] = malloc((r->nexit[end] + 1u) * sizeof *e);
            if (r->exit[end] == NULL)
                return NET_NO_MEMORY;
            memcpy(r->exit[end], e, r->nexit[end] * sizeof *e);
        }
    return 0;
}

size_t net_exits(const net *g, const rwview *rv, const rw_exit **out)
{
    const net_rwy *r = net_runway(g, rv->surf);
    *out = r != NULL ? r->exit[rv->end] : NULL;
    return r != NULL ? r->nexit[rv->end] : 0;
}

/* ---- the whole ---------------------------------------------------------------- */

int net_make(net *g, const sbx_apt *a)
{
    size_t i, j, n = 0;
    int rc = NET_NO_MEMORY;
    sbx_pt o;
    memset(g, 0, sizeof *g);
    g->apt = a;
    for (i = 0; i < a->ns; i++)
        n += a->s[i].npt;
    if (n > NET_POINTS_MAX)
        return NET_TOO_MUCH;
    if (sbx_apt_centre(a, &o) != 0)
        o.lat = o.lon = 0.0;
    sbx_plane_init(&g->pl, o);
    g->np = n;
    g->p = malloc((n + 1) * sizeof *g->p);
    g->surf = malloc((n + 1) * sizeof *g->surf);
    g->hpos = malloc((n + 1) * sizeof *g->hpos);
    g->dir = malloc((n + 1) * sizeof *g->dir);
    g->first = malloc((a->ns + 1) * sizeof *g->first);
    g->head = malloc((a->ns + 1) * sizeof *g->head);
    g->hcount = calloc(a->ns + 1, sizeof *g->hcount);
    g->hold_rw = malloc((a->ns + 1) * sizeof *g->hold_rw);
    g->rw = malloc((a->ns + 1) * sizeof *g->rw);
    if (g->p == NULL || g->surf == NULL || g->hpos == NULL || g->dir == NULL || g->first == NULL || g->head == NULL || g->hcount == NULL ||
        g->hold_rw == NULL || g->rw == NULL)
        goto fail;
    n = 0;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        g->first[i] = n;
        g->head[i] = (int)i;
        if (s->kind == SBX_TAXIWAY)
            for (j = 0; j < i; j++)
                if (a->s[j].kind == SBX_TAXIWAY && same_name(a->s[j].name, s->name)) {
                    g->head[i] = g->head[j];
                    break;
                }
        g->hold_rw[i] = -1;
        if (s->kind == SBX_HOLD && s->hold_runway[0] != '\0' && s->npt > 0 && s->hold != SBX_HOLD_INTERMEDIATE) {
            g->hold_rw[i] = sbx_apt_find(a, SBX_RUNWAY, s->hold_runway, NULL);
            if (g->hold_rw[i] >= 0)
                g->nhold++;
        }
        for (j = 0; j < s->npt; j++) {
            g->p[n] = sbx_to_xy(&g->pl, s->pt[j]);
            g->surf[n] = (int)i;
            g->hpos[n] = g->hcount[g->head[i]]++;
            g->dir[n] = 0.0f;
            if (j > 0)
                g->dir[n - 1u] = (float)xy_bearing(g->p[n - 1u], g->p[n]);
            n++;
        }
        if (s->kind == SBX_RUNWAY && s->npt >= 2) {
            net_rwy *r = &g->rw[g->nrw];
            memset(r, 0, sizeof *r);
            r->surf = (int)i;
            r->a = g->p[g->first[i]];
            r->b = g->p[n - 1];
            r->len = sbx_xy_dist(r->a, r->b);
            r->course = xy_bearing(r->a, r->b);
            r->half = s->width_ft >= 20.0 && s->width_ft <= 500.0 ? s->width_ft / 2.0 : 75.0;
            r->disp[0] = s->have_displaced ? clampd(s->displaced_ft[0], 0.0, r->len * 0.8) : 0.0;
            r->disp[1] = s->have_displaced ? clampd(s->displaced_ft[1], 0.0, r->len * 0.8) : 0.0;
            if (r->len > 100.0)
                g->nrw++;
        }
    }
    g->first[a->ns] = n;
    if ((rc = make_links(g)) == 0 && (rc = make_tree(g)) == 0 && (rc = make_exits(g)) == 0)
        return 0;
fail:
    net_free(g);
    return rc;
}

const char *net_error(int rc, text_lang lang)
{
    return rc == NET_TOO_MUCH ? TL(lang, sweatbox_load_too_much) : TL(lang, sweatbox_load_no_memory);
}

void net_free(net *g)
{
    size_t i;
    for (i = 0; g->rw != NULL && i < g->nrw; i++) {
        free(g->rw[i].exit[0]);
        free(g->rw[i].exit[1]);
    }
    free(g->p);
    free(g->surf);
    free(g->hpos);
    free(g->dir);
    free(g->hcount);
    free(g->hold_rw);
    free(g->first);
    free(g->head);
    free(g->lat);
    free(g->link);
    free(g->piece);
    free(g->pbox);
    free(g->box);
    free(g->hbox);
    free(g->rw);
    memset(g, 0, sizeof *g);
}

const net_rwy *net_runway(const net *g, int surf)
{
    size_t i;
    for (i = 0; i < g->nrw; i++)
        if (g->rw[i].surf == surf)
            return &g->rw[i];
    return NULL;
}

int rw_view(const net *g, int surf, int end, rwview *v)
{
    const net_rwy *r = net_runway(g, surf);
    if (r == NULL)
        return -1;
    v->surf = surf;
    v->end = end ? 1 : 0;
    v->o = end ? r->b : r->a;
    v->course = end ? sbx_norm360(r->course + 180.0) : r->course;
    v->len = r->len;
    v->thr = r->disp[v->end];
    v->half = r->half;
    return 0;
}

int rw_find(const net *g, const char *name, rwview *v)
{
    int end = 0, i = sbx_apt_find(g->apt, SBX_RUNWAY, name, &end);
    return i < 0 ? -1 : rw_view(g, i, end, v);
}

double rw_u(const rwview *v, xy p)
{
    xy d = xy_dir(v->course);
    return (p.x - v->o.x) * d.x + (p.y - v->o.y) * d.y;
}

double rw_w(const rwview *v, xy p)
{
    xy d = xy_dir(v->course);
    return (p.x - v->o.x) * d.y - (p.y - v->o.y) * d.x;
}

xy rw_at(const rwview *v, double u, double w)
{
    xy d = xy_dir(v->course), r;
    r.x = v->o.x + d.x * u + d.y * w;
    r.y = v->o.y + d.y * u - d.x * w;
    return r;
}

const char *rw_name(const net *g, int surf, int end)
{
    if (surf < 0 || (size_t)surf >= g->apt->ns)
        return "";
    return end ? g->apt->s[surf].name2 : g->apt->s[surf].name;
}

