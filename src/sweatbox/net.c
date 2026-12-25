/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport as aircraft use it: its points on the flat map, where the
 * surfaces meet, and its runways by direction. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"

#define NEAR_MAX 24      /* surfaces one point can meet */
#define SCAN_MAX 600     /* neighbours looked at: an airport with more is nonsense */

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

static int make_links(net *g)
{
    by_y *o = malloc((g->np + 1) * sizeof *o);
    nearest *nr = malloc((g->np + 1) * sizeof *nr);
    pairof *pr = NULL;
    size_t i, n = 0, cap = 0, m;
    int k, rc = -1;
    if (o == NULL || nr == NULL)
        goto out;
    for (i = 0; i < g->np; i++) {
        o[i].y = g->p[i].y;
        o[i].i = (uint32_t)i;
        nr[i].n = 0;
    }
    qsort(o, g->np, sizeof *o, cmp_y);
    for (i = 0; i < g->np; i++)
        if (paved(&g->apt->s[g->surf[o[i].i]]))
            find_near(g, o, i, &nr[o[i].i]);
    /* Where a surface passes close by, its nearest point is the meeting point. */
    for (i = 0; i < g->np; i++)
        for (k = 0; k < nr[i].n; k++) {
            int t = nr[i].surf[k];
            double ft = nr[i].ft[k];
            if (i > g->first[g->surf[i]] && near_ft(&nr[i - 1], t) <= ft)
                continue;
            if (i + 1 < g->first[g->surf[i] + 1] && near_ft(&nr[i + 1], t) < ft)
                continue;
            if (n + 2 > cap) {
                pairof *q;
                cap = cap ? cap * 2 : 256;
                q = realloc(pr, cap * sizeof *pr);
                if (q == NULL)
                    goto out;
                pr = q;
            }
            pr[n].a = (uint32_t)i;
            pr[n].b = nr[i].to[k];
            pr[n++].ft = ft;
            pr[n].a = nr[i].to[k];
            pr[n].b = (uint32_t)i;
            pr[n++].ft = ft;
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
    free(nr);
    free(pr);
    return rc;
}

int net_make(net *g, const sbx_apt *a)
{
    size_t i, j, n = 0;
    sbx_pt o;
    memset(g, 0, sizeof *g);
    g->apt = a;
    for (i = 0; i < a->ns; i++)
        n += a->s[i].npt;
    if (sbx_apt_centre(a, &o) != 0)
        o.lat = o.lon = 0.0;
    sbx_plane_init(&g->pl, o);
    g->np = n;
    g->p = malloc((n + 1) * sizeof *g->p);
    g->surf = malloc((n + 1) * sizeof *g->surf);
    g->hpos = malloc((n + 1) * sizeof *g->hpos);
    g->first = malloc((a->ns + 1) * sizeof *g->first);
    g->head = malloc((a->ns + 1) * sizeof *g->head);
    g->hcount = calloc(a->ns + 1, sizeof *g->hcount);
    g->rw = malloc((a->ns + 1) * sizeof *g->rw);
    if (g->p == NULL || g->surf == NULL || g->hpos == NULL || g->first == NULL || g->head == NULL || g->hcount == NULL ||
        g->rw == NULL)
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
        for (j = 0; j < s->npt; j++) {
            g->p[n] = sbx_to_xy(&g->pl, s->pt[j]);
            g->surf[n] = (int)i;
            g->hpos[n] = g->hcount[g->head[i]]++;
            n++;
        }
        if (s->kind == SBX_RUNWAY && s->npt >= 2) {
            net_rwy *r = &g->rw[g->nrw];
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
    if (make_links(g) == 0)
        return 0;
fail:
    net_free(g);
    return -1;
}

void net_free(net *g)
{
    free(g->p);
    free(g->surf);
    free(g->hpos);
    free(g->hcount);
    free(g->first);
    free(g->head);
    free(g->lat);
    free(g->link);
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

/* ---- ways off a runway ----------------------------------------------------- */

size_t net_exits(const net *g, const rwview *rv, rw_exit *out, size_t cap)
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
