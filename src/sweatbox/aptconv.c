/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An airport of ours from one of an apt.dat (aptdat.h).
 *
 * The data has a network of taxi routes: nodes, and edges with a name each. We
 * need lines with a name, which is mostly a matter of putting the edges of one
 * name together again:
 *   1. Runways, with names that are valid and there once.
 *   2. The network without what is not one: edges along the runways (the runway
 *      is a line itself), edges to somewhere far away, twice the same.
 *   3. Edges without a name: the short ones into a stand go, what connects
 *      something gets a name.
 *   4. Lines: at every node the edges of one name that go straight on belong
 *      together. A line that comes back to itself is cut there, so that the
 *      shortest way over the parts is the shortest way on the ground.
 *   5. Lines that end near a runway are led to its centreline.
 *   6. Points that change nothing go, but never one where lines meet.
 *   7. Holds at the painted hold lines, or where the data says the runway's
 *      zone begins; stands from the ramp starts; pavement as far as it fits.
 * sbx_apt_join then puts the points of the intersections in. */
#include "sweatbox/aptdat.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptname.h"
#include "sweatbox/geom.h"
#include "sweatbox/native.h"
#include "sweatbox/nformat.h"
#include "sweatbox/text.h"

#define MAX_RUNWAYS 64u          /* one bit each */
#define FT_PER_M 3.280839895
#define RAD (3.14159265358979323846 / 180.0)
#define FAR_FT 60000.0           /* nothing of an airport is further from its middle */
#define RUNWAY_MAX_FT 30000.0
#define WIDTH_MAX_FT 2000.0          /* what a file can say; seaplane bases have more */
#define LEAD_IN_FT 500.0         /* a dead end without a name that is shorter leads to a stand */
#define REACH_FT 60.0            /* a line that ends closer to the centreline meets it (SBX_JOIN_FT, and some room) */
#define NEAR_FT 75.0             /* a line that ends this close to the runway's edge was meant to reach it */
#define PART_MAX 800u            /* points of a line; sbx_apt_join puts more in */
#define PAIR_MAX 16u             /* edges of a node that are looked at for the one straight on */
#define STRAIGHT_COS 0.25        /* up to 75 degrees is still straight on, where there is a choice */
#define NONE UINT32_MAX
#define HOLD_LINE_FT 1000.0      /* a longer piece of paint is something else */
#define MAX_POINTS 20000u        /* of runways and taxiways; the largest airports have 1200, */
#define MAX_JOINED 100000u       /* and 1700 with those where they meet */
#define MAX_HOLDS 1000u          /* no airport has as many */
#define CHAIN_MAX 64u            /* edges of a dead end */
#define PAVEMENT_BYTES 450000u   /* of the file, at most */
#define POINT_BYTES 25u          /* a point of an outline in the file */

typedef struct {
    sbx_xy a, b;
    sbx_pt pt[2];
    char name[2][SBX_NAME_MAX + 1];
    double len, half;
    int displaced[2];
    size_t src;                  /* index into the data's runways */
} way;                           /* a runway */

typedef struct {
    uint32_t u, v;               /* nodes */
    int name;                    /* index into names, -1: none */
    int on;                      /* along this runway, or -1 */
    int dead;
    const char *active;          /* runways whose zone it is in: "10L,28R" */
} edge;

typedef struct {
    char name[SBX_NAME_MAX + 1];
    double ft;                   /* of all its edges */
    int made_up;
} taxi;

typedef struct {
    sbx_xy p;
    uint32_t node;               /* or NONE */
    uint32_t edge;               /* to the next point, or NONE */
} pnt;

typedef struct {
    size_t from, n;              /* its points in the pool */
    int name;
    double ft;
} part;

typedef struct {
    const aptdat_airport *in;
    const aptdat_options *o;
    sbx_apt *out;
    sbx_issues *notes;
    sbx_plane pl;
    way *rw;
    size_t nrw;
    sbx_xy *node;
    uint64_t *at;                /* of each node: the runways it is on */
    uint8_t *att;                /* of each node: mark_attached */
    uint32_t *uses;              /* of each node: how many lines go through it */
    size_t nnode;
    edge *e;
    size_t ne;
    uint32_t *adj, *adjat;       /* edges of each node: adj[adjat[i]] .. */
    taxi *name;
    size_t nname, capname;
    pnt *pool;
    size_t npool, cappool;
    part *part;
    size_t npart, cappart;
    aptname_set used;            /* names of taxiways and holds */
    double magvar;
} conv;

static double dot(sbx_xy a, sbx_xy b) { return a.x * b.x + a.y * b.y; }

static sbx_xy minus(sbx_xy a, sbx_xy b)
{
    sbx_xy d;
    d.x = a.x - b.x;
    d.y = a.y - b.y;
    return d;
}

/* 1e-6 degrees are 4 inches. The same place stays the same place. */
static sbx_pt place(sbx_pt p)
{
    p.lat = sbxt_round(p.lat, 6);
    p.lon = sbxt_round(p.lon, 6);
    return p;
}

static double course(sbx_xy a, sbx_xy b) { return sbx_norm360(atan2(b.x - a.x, b.y - a.y) / RAD); }

/* ---- runways ----------------------------------------------------------------------- */

/* "09L": 9, 'L'. 0, or -1: not a runway's number. */
static int runway_name(const char *s, int *number, char *side)
{
    int n = 0, k = 0;
    for (; s[k] >= '0' && s[k] <= '9' && k < 2; k++)
        n = 10 * n + (s[k] - '0');
    *number = n;
    *side = s[k];
    return k > 0 && n >= 1 && n <= 36 && (s[k] == '\0' || (strchr("LRC", s[k]) != NULL && s[k + 1] == '\0')) ? 0 : -1;
}

static void put_runway_name(char *out, int number, char side)
{
    size_t n = 0;
    if (number >= 10)
        out[n++] = (char)('0' + number / 10);
    out[n++] = (char)('0' + number % 10);
    if (side != '\0')
        out[n++] = side;
    out[n] = '\0';
}

static int runway_taken(const conv *c, const char *name)
{
    size_t i;
    for (i = 0; i < c->nrw; i++)
        if (strcmp(c->rw[i].name[0], name) == 0 || strcmp(c->rw[i].name[1], name) == 0)
            return 1;
    return 0;
}

static char other_side(char s) { return s == 'L' ? 'R' : s == 'R' ? 'L' : s; }
static int other_end(int n) { return n > 18 ? n - 18 : n + 18; }

/* Its names: those of the data if they can be, else by its course. */
static void name_runway(conv *c, way *w)
{
    static const char sides[] = {'\0', 'L', 'R', 'C'};
    const aptdat_runway *q = &c->in->rw[w->src];
    int n[2], k, tries;
    char side[2];
    if (runway_name(q->name[0], &n[0], &side[0]) == 0 && runway_name(q->name[1], &n[1], &side[1]) == 0 &&
        (n[0] != n[1] || side[0] != side[1])) {
        put_runway_name(w->name[0], n[0], side[0]);
        put_runway_name(w->name[1], n[1], side[1]);
        if (!runway_taken(c, w->name[0]) && !runway_taken(c, w->name[1]))
            return;
    } else {
        n[0] = (int)floor(sbx_norm360(course(w->a, w->b) + c->magvar) / 10 + 0.5);
        n[0] = n[0] < 1 ? 36 : n[0];
    }
    for (tries = 0; tries < 36; tries++, n[0] = n[0] % 36 + 1) {
        for (k = 0; k < 4; k++) {
            put_runway_name(w->name[0], n[0], sides[k]);
            put_runway_name(w->name[1], other_end(n[0]), other_side(sides[k]));
            if (!runway_taken(c, w->name[0]) && !runway_taken(c, w->name[1])) {
                sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "The runway %s/%s of the data is called %s/%s.", q->name[0], q->name[1],
                              w->name[0], w->name[1]);
                return;
            }
        }
    }
}

static int by_runway(const void *a, const void *b)
{
    const way *x = a, *y = b;
    int c = aptname_cmp(x->name[0], y->name[0]);
    return c != 0 ? c : (x->src > y->src) - (x->src < y->src);
}

static int make_runways(conv *c)
{
    size_t i, land = 0;
    int bad = 0;
    for (i = 0; i < c->in->nrw; i++)
        land += !c->in->rw[i].water;
    c->rw = calloc(MAX_RUNWAYS, sizeof *c->rw);
    if (c->rw == NULL)
        return -1;
    for (i = 0; i < c->in->nrw; i++) {
        const aptdat_runway *q = &c->in->rw[i];
        way w;
        int k;
        if (q->water && land > 0)
            continue;
        memset(&w, 0, sizeof w);
        w.src = i;
        for (k = 0; k < 2; k++) {
            w.pt[k] = place(q->pt[k]);
            w.displaced[k] = (int)floor((double)q->displaced_m[k] * FT_PER_M + 0.5);
        }
        w.a = sbx_to_xy(&c->pl, w.pt[0]);
        w.b = sbx_to_xy(&c->pl, w.pt[1]);
        w.len = sbx_xy_dist(w.a, w.b);
        w.half = (double)q->width_m * FT_PER_M / 2;
        if (!(w.len >= 50 && w.len <= RUNWAY_MAX_FT) || !(sqrt(dot(w.a, w.a)) <= FAR_FT) || c->nrw == MAX_RUNWAYS) {
            bad++;
            continue;
        }
        if (w.displaced[0] + w.displaced[1] > 0.8 * w.len) {
            w.displaced[0] = w.displaced[1] = 0;
            sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "Runway %s/%s: thresholds displaced by most of its length were taken as not displaced.",
                          q->name[0], q->name[1]);
        }
        name_runway(c, &w);
        c->rw[c->nrw++] = w;
    }
    if (bad > 0)
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "%d runways that cannot be right were left out.", bad);
    if (land == 0 && c->nrw > 0)
        sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "It has runways on water only.");
    qsort(c->rw, c->nrw, sizeof *c->rw, by_runway);
    return 0;
}

/* How far p is from the centreline; *q the place there, *along its way from a. */
static double from_runway(const way *w, sbx_xy p, sbx_xy *q, double *along)
{
    double t, d = sbx_seg_near(w->a, w->b, p, &t, q);
    *along = t * w->len;
    return d;
}

/* ---- the network --------------------------------------------------------------------- */

/* The runway the data means by "10L/28R", if the edge is near it at all. */
static int runway_of(const conv *c, const char *name, sbx_xy mid)
{
    size_t i, k, n = strcspn(name, "/");
    sbx_xy q;
    double along;
    for (i = 0; i < c->nrw; i++) {
        const aptdat_runway *r = &c->in->rw[c->rw[i].src];
        for (k = 0; k < 2; k++)
            if (slice_eq(slice_cstr(r->name[k]), slice_make(name, n)) &&
                from_runway(&c->rw[i], mid, &q, &along) <= c->rw[i].half + 200)
                return (int)i;
    }
    return -1;
}

/* The runway an edge lies along, by where it is. */
static int along_runway(const conv *c, sbx_xy u, sbx_xy v, double room)
{
    size_t i;
    sbx_xy q, d = minus(v, u);
    double along, len = sqrt(dot(d, d));
    for (i = 0; i < c->nrw; i++) {
        const way *w = &c->rw[i];
        if (from_runway(w, u, &q, &along) <= w->half + room && from_runway(w, v, &q, &along) <= w->half + room &&
            fabs(dot(d, minus(w->b, w->a))) >= 0.95 * len * w->len)
            return (int)i;
    }
    return -1;
}

static int add_name(conv *c, const char *name, int made_up)
{
    if (c->nname == c->capname) {
        size_t cap = c->capname ? 2u * c->capname : 64u;
        taxi *v = realloc(c->name, cap * sizeof *v);
        if (v == NULL)
            return -1;
        c->name = v;
        c->capname = cap;
    }
    memset(&c->name[c->nname], 0, sizeof *c->name);
    sbxt_copy(c->name[c->nname].name, sizeof c->name->name, slice_cstr(name));
    c->name[c->nname].made_up = made_up;
    if (aptname_add(&c->used, name) != 0)
        return -1;
    *aptname_id(&c->used, name) = (int)c->nname;
    return (int)c->nname++;
}

typedef struct {
    char raw[sizeof ((aptdat_edge *)0)->name];
    uint32_t i;
} rawname;

static int by_raw(const void *a, const void *b)
{
    const rawname *x = a, *y = b;
    int c = strcmp(x->raw, y->raw);
    return c != 0 ? c : (x->i > y->i) - (x->i < y->i);
}

/* Names of the taxiways: each of the data's once. 0 or -1. */
static int name_edges(conv *c)
{
    rawname *v = malloc((c->ne + 1u) * sizeof *v);
    size_t i, k, n = 0, renamed = 0;
    int pass, rc = -1;
    if (v == NULL)
        return -1;
    for (i = 0; i < c->ne; i++) {
        c->e[i].name = -1;
        if (c->e[i].dead || c->e[i].on >= 0 || c->in->edge[i].runway)
            continue;
        memcpy(v[n].raw, c->in->edge[i].name, sizeof v[n].raw);
        v[n++].i = (uint32_t)i;
    }
    qsort(v, n, sizeof *v, by_raw);
    /* those that can be as they are first, so that nobody else takes their name */
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < n; i = k) {
            char name[SBX_NAME_MAX + 1], was[SBX_NAME_MAX + 1];
            int id, ok, *at;
            for (k = i + 1u; k < n && strcmp(v[k].raw, v[i].raw) == 0; k++)
                ;
            aptname_taxiway(v[i].raw, name);
            ok = name[0] != '\0' && sbx_name_ok(SBX_TAXIWAY, name, 0);
            if (name[0] == '\0' || ok != (pass == 0))
                continue;
            if (!ok) { /* "28": a command would take it for the runway */
                memcpy(was, name, sizeof was);
                name[0] = 'T';
                sbxt_copy(name + 1, sizeof name - 1u, slice_cstr(was));
                if (aptname_new(&c->used, name, 0, name) != 0)
                    goto done;
                if (renamed++ < 20)
                    sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "Taxiway %s is called %s: its own name is a runway's.", was, name);
            } else if (sbxt_icmp(name, v[i].raw) != 0 && renamed++ < 20) {
                sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "The taxi route \"%s\" is called %s.", v[i].raw, name);
            }
            at = aptname_id(&c->used, name);
            id = at != NULL ? *at : -1;
            if (id < 0 && (id = add_name(c, name, 0)) < 0)
                goto done;
            for (; i < k; i++)
                c->e[v[i].i].name = id;
        }
    }
    rc = 0;
done:
    free(v);
    return rc;
}

typedef struct {
    uint32_t u, v, i;
    int name;
} same;

static int by_same(const void *a, const void *b)
{
    const same *x = a, *y = b;
    if (x->u != y->u)
        return x->u < y->u ? -1 : 1;
    if (x->v != y->v)
        return x->v < y->v ? -1 : 1;
    if (x->name != y->name) /* the one without a name last */
        return x->name > y->name ? -1 : 1;
    return (x->i > y->i) - (x->i < y->i);
}

/* Edges between the same two nodes: one of each name, and none without a name
 * beside one that has one. */
static int drop_doubles(conv *c)
{
    same *v = malloc((c->ne + 1u) * sizeof *v);
    size_t i, n = 0;
    if (v == NULL)
        return -1;
    for (i = 0; i < c->ne; i++) {
        const edge *e = &c->e[i];
        if (e->dead)
            continue;
        v[n].u = e->u < e->v ? e->u : e->v;
        v[n].v = e->u < e->v ? e->v : e->u;
        v[n].name = e->on >= 0 ? -2 : e->name;
        v[n++].i = (uint32_t)i;
    }
    qsort(v, n, sizeof *v, by_same);
    for (i = 1; i < n; i++)
        if (v[i].u == v[i - 1u].u && v[i].v == v[i - 1u].v && (v[i].name == v[i - 1u].name || v[i].name == -1))
            c->e[v[i].i].dead = 1;
    free(v);
    return 0;
}

/* Which nodes are on a runway, or on a taxiway that has a name. */
static void mark_attached(conv *c)
{
    size_t i;
    for (i = 0; i < c->nnode; i++)
        c->att[i] = c->at[i] != 0;
    for (i = 0; i < c->ne; i++)
        if (!c->e[i].dead && c->e[i].on < 0 && c->e[i].name >= 0)
            c->att[c->e[i].u] = c->att[c->e[i].v] = 1;
}

/* Which edges each node has, those along runways not counted. 0 or -1. */
static int make_adj(conv *c)
{
    size_t i;
    memset(c->adjat, 0, (c->nnode + 2u) * sizeof *c->adjat);
    for (i = 0; i < c->ne; i++) {
        if (c->e[i].dead || c->e[i].on >= 0)
            continue;
        c->adjat[c->e[i].u + 2u]++;
        c->adjat[c->e[i].v + 2u]++;
    }
    for (i = 2; i < c->nnode + 2u; i++)
        c->adjat[i] += c->adjat[i - 1u];
    for (i = 0; i < c->ne; i++) {
        if (c->e[i].dead || c->e[i].on >= 0)
            continue;
        c->adj[c->adjat[c->e[i].u + 1u]++] = (uint32_t)i;
        c->adj[c->adjat[c->e[i].v + 1u]++] = (uint32_t)i;
    }
    mark_attached(c);
    return 0;
}

static uint32_t degree(const conv *c, uint32_t n) { return c->adjat[n + 1u] - c->adjat[n]; }
static uint32_t far_end(const edge *e, uint32_t n) { return e->u == n ? e->v : e->u; }
static double edge_ft(const conv *c, const edge *e) { return sbx_xy_dist(c->node[e->u], c->node[e->v]); }

/* The nodes that are on runways: those of edges along one, those that lie on
 * the pavement, and ends that were meant to reach it. */
static void mark_runways(conv *c)
{
    size_t i, k;
    for (i = 0; i < c->ne; i++) {
        if (!c->e[i].dead && c->e[i].on >= 0) {
            c->at[c->e[i].u] |= (uint64_t)1 << c->e[i].on;
            c->at[c->e[i].v] |= (uint64_t)1 << c->e[i].on;
        }
    }
    for (i = 0; i < c->nnode; i++) {
        uint32_t d = degree(c, (uint32_t)i);
        for (k = 0; d > 0 && k < c->nrw; k++) {
            const way *w = &c->rw[k];
            sbx_xy q, p = c->node[i], dir;
            double along, ft = from_runway(w, p, &q, &along);
            if (ft <= w->half) {
                c->at[i] |= (uint64_t)1 << k;
            } else if (d == 1 && ft <= w->half + NEAR_FT) {
                /* only when it was on its way there */
                dir = minus(p, c->node[far_end(&c->e[c->adj[c->adjat[i]]], (uint32_t)i)]);
                if (dot(dir, minus(q, p)) >= 0.5 * sqrt(dot(dir, dir)) * ft)
                    c->at[i] |= (uint64_t)1 << k;
            }
        }
    }
}

static int read_network(conv *c)
{
    const aptdat_airport *in = c->in;
    size_t i, far = 0;
    c->nnode = in->nnode;
    c->ne = in->nedge;
    c->node = malloc((c->nnode + 1u) * sizeof *c->node);
    c->at = calloc(c->nnode + 1u, sizeof *c->at);
    c->att = calloc(c->nnode + 1u, 1);
    c->uses = calloc(c->nnode + 1u, sizeof *c->uses);
    c->e = calloc(c->ne + 1u, sizeof *c->e);
    c->adj = malloc((2u * c->ne + 1u) * sizeof *c->adj);
    c->adjat = malloc((c->nnode + 3u) * sizeof *c->adjat);
    if (c->node == NULL || c->at == NULL || c->att == NULL || c->uses == NULL || c->e == NULL || c->adj == NULL || c->adjat == NULL)
        return -1;
    for (i = 0; i < c->nnode; i++)
        c->node[i] = sbx_to_xy(&c->pl, place(in->node[i].pt));
    for (i = 0; i < c->ne; i++) {
        const aptdat_edge *q = &in->edge[i];
        edge *e = &c->e[i];
        sbx_xy u = c->node[q->a], v = c->node[q->b], mid;
        e->u = q->a;
        e->v = q->b;
        e->on = -1;
        e->active = q->active;
        mid.x = (u.x + v.x) / 2;
        mid.y = (u.y + v.y) / 2;
        if (dot(u, u) > FAR_FT * FAR_FT || dot(v, v) > FAR_FT * FAR_FT) {
            e->dead = 1;
            far++;
            continue;
        }
        if (q->runway) {
            e->on = runway_of(c, q->name, mid);
            if (e->on < 0)
                e->on = along_runway(c, u, v, 50);
        } else if (q->name[0] == '\0') {
            e->on = along_runway(c, u, v, 0);
        }
        /* two nodes on one spot */
        if (e->on < 0 && sbx_xy_dist(u, v) <= 0)
            e->dead = 1;
    }
    if (far > 0)
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "%u taxi routes more than %.0f miles away were left out.", (unsigned)far,
                      FAR_FT / 6076.1);
    if (name_edges(c) != 0 || drop_doubles(c) != 0 || make_adj(c) != 0)
        return -1;
    mark_runways(c);
    mark_attached(c);
    return 0;
}

/* ---- edges without a name --------------------------------------------------------------- */

/* Something of the airport is at the node: a runway, or a taxiway with a name. */
static int attached(const conv *c, uint32_t n) { return c->att[n]; }

/* Take out dead ends that are short: ways into a stand. Returns how many edges. */
static size_t prune(conv *c)
{
    size_t i, gone = 0;
    for (i = 0; i < c->nnode; i++) {
        uint32_t chain[CHAIN_MAX], n = (uint32_t)i, k = 0;
        double ft = 0;
        if (degree(c, n) != 1 || attached(c, n))
            continue;
        for (;;) {
            uint32_t e = c->adj[c->adjat[n]];
            if (k > 0 && e == chain[k - 1u])
                e = c->adj[c->adjat[n] + 1u];
            if (k == CHAIN_MAX || c->e[e].dead)
                break;
            chain[k++] = e;
            ft += edge_ft(c, &c->e[e]);
            n = far_end(&c->e[e], n);
            if (attached(c, n) || degree(c, n) != 2)
                break;
        }
        if (ft > LEAD_IN_FT || c->at[n] != 0)
            continue;
        while (k > 0) {
            c->e[chain[--k]].dead = 1;
            gone++;
        }
    }
    return gone;
}

static uint32_t root(uint32_t *up, uint32_t i)
{
    while (up[i] != i) {
        up[i] = up[up[i]];
        i = up[i];
    }
    return i;
}

typedef struct {
    uint32_t root, first;        /* its first edge in the data */
    double ft;
    int touches, runway;         /* places where it meets something; one of them is a runway */
} piece;

static int by_length(const void *a, const void *b)
{
    const piece *x = a, *y = b;
    if (x->ft != y->ft)
        return x->ft > y->ft ? -1 : 1;
    return (x->first > y->first) - (x->first < y->first);
}

/* A, B... without those that look like a number; then AA, AB... */
static void letters(unsigned i, char out[SBX_NAME_MAX + 1])
{
    static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWYZ";
    const unsigned n = sizeof abc - 1u;
    size_t k = 0;
    if (i >= n)
        out[k++] = abc[(i / n - 1u) % n];
    out[k++] = abc[i % n];
    out[k] = '\0';
}

/* Between two ends of one taxiway, edges somebody forgot to name: they are part
 * of it. Returns how many edges. */
static size_t bridge(conv *c)
{
    size_t i, named = 0;
    for (i = 0; i < c->nnode; i++) {
        uint32_t chain[CHAIN_MAX], n = (uint32_t)i, k = 0;
        int name;
        if (degree(c, n) != 2 || c->at[n] != 0)
            continue;
        name = c->e[c->adj[c->adjat[n]]].name;
        if ((name < 0) == (c->e[c->adj[c->adjat[n] + 1u]].name < 0))
            continue;
        chain[k++] = c->adj[c->adjat[n] + (name < 0 ? 0u : 1u)];
        name = name < 0 ? c->e[c->adj[c->adjat[n] + 1u]].name : name;
        for (;;) {
            uint32_t e = chain[k - 1u], next;
            n = far_end(&c->e[e], n);
            if (degree(c, n) != 2 || c->at[n] != 0 || n == (uint32_t)i)
                break;
            next = c->adj[c->adjat[n]] == e ? c->adj[c->adjat[n] + 1u] : c->adj[c->adjat[n]];
            if (c->e[next].name == name)
                for (; k > 0; named++)
                    c->e[chain[--k]].name = name;
            if (k == 0 || c->e[next].name >= 0 || k == CHAIN_MAX)
                break;
            chain[k++] = next;
        }
    }
    return named;
}

/* Edges without a name: those that hang together, without going through
 * anything that has one, are a taxiway. 0 or -1. */
static int name_the_rest(conv *c)
{
    const int alone = c->nname == 0;
    size_t i, np = 0, left = 0, made = 0, next = 0, round;
    uint32_t *up, k;
    piece *v;
    int *id, rc = -1;
    if (c->o->name_unnamed && bridge(c) > 0 && make_adj(c) != 0)
        return -1;
    for (round = 0; round < 6; round++) {
        size_t n = prune(c);
        left += n;
        if (n == 0)
            break;
        make_adj(c);
    }
    up = malloc((c->ne + 1u) * sizeof *up);
    id = malloc((c->ne + 1u) * sizeof *id); /* the name of a piece, by its root */
    v = calloc(c->ne + 1u, sizeof *v);
    if (up == NULL || v == NULL || id == NULL)
        goto done;
    for (i = 0; i < c->ne; i++) {
        up[i] = (uint32_t)i;
        id[i] = -1;
    }
    for (i = 0; i < c->nnode; i++) {
        if (degree(c, (uint32_t)i) < 2 || attached(c, (uint32_t)i))
            continue;
        for (k = c->adjat[i] + 1u; k < c->adjat[i + 1u]; k++)
            up[root(up, c->adj[k])] = root(up, c->adj[c->adjat[i]]);
    }
    for (i = 0; i < c->ne; i++) {
        const edge *e = &c->e[i];
        piece *p;
        if (e->dead || e->on >= 0 || e->name >= 0)
            continue;
        p = &v[root(up, (uint32_t)i)];
        if (p->ft <= 0)
            p->first = (uint32_t)i;
        p->root = root(up, (uint32_t)i);
        p->ft += edge_ft(c, e) + 1e-6;
        p->touches |= attached(c, e->u) || attached(c, e->v);
        p->runway |= c->at[e->u] != 0 || c->at[e->v] != 0;
    }
    for (i = 0; i < c->ne; i++)
        if (v[i].ft > 0)
            v[np++] = v[i];
    qsort(v, np, sizeof *v, by_length);
    for (i = 0; i < np; i++) {
        char name[SBX_NAME_MAX + 1];
        if (!c->o->name_unnamed || !v[i].touches)
            continue;
        name[0] = '\0';
        while (alone && next < 23u * 24u && (name[0] == '\0' || !sbx_name_ok(SBX_TAXIWAY, name, 0)))
            letters((unsigned)next++, name);
        if ((name[0] == '\0' || !sbx_name_ok(SBX_TAXIWAY, name, 0)) &&
            aptname_new(&c->used, v[i].runway ? "EXIT" : "LINK", 1, name) != 0)
            goto done;
        if ((id[v[i].root] = add_name(c, name, 1)) < 0)
            goto done;
        made++;
    }
    for (i = 0; i < c->ne; i++) {
        edge *e = &c->e[i];
        if (e->dead || e->on >= 0 || e->name >= 0)
            continue;
        e->name = id[root(up, (uint32_t)i)];
        if (e->name < 0) {
            e->dead = 1;
            left++;
        }
    }
    if (made > 0 && alone)
        sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "The taxiways have no names in the data: %u were made up.", (unsigned)made);
    else if (made > 0)
        sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "%u taxi routes without a name are called LINK or EXIT and a number.",
                      (unsigned)made);
    if (left > 0)
        sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "%u pieces of taxi routes without a name were left out%s", (unsigned)left,
                      c->o->name_unnamed ? ": short ways into a stand, or to nowhere." : ".");
    make_adj(c);
    rc = 0;
done:
    free(up);
    free(id);
    free(v);
    return rc;
}

/* ---- lines -------------------------------------------------------------------------------- */

static int add_pnt(conv *c, sbx_xy p, uint32_t node, uint32_t via)
{
    if (c->npool == c->cappool) {
        size_t cap = c->cappool ? 2u * c->cappool : 1024u;
        pnt *v = realloc(c->pool, cap * sizeof *v);
        if (v == NULL)
            return -1;
        c->pool = v;
        c->cappool = cap;
    }
    c->pool[c->npool].p = p;
    c->pool[c->npool].node = node;
    c->pool[c->npool++].edge = via;
    return 0;
}

/* A line from points of the pool. 0 or -1. */
static int add_part(conv *c, int name, size_t from, size_t n)
{
    part *q;
    size_t i;
    if (n < 2)
        return 0;
    if (c->npart == c->cappart) {
        size_t cap = c->cappart ? 2u * c->cappart : 256u;
        q = realloc(c->part, cap * sizeof *q);
        if (q == NULL)
            return -1;
        c->part = q;
        c->cappart = cap;
    }
    q = &c->part[c->npart++];
    q->from = from;
    q->n = n;
    q->name = name;
    q->ft = 0;
    for (i = 0; i < n; i++) {
        const pnt *p = &c->pool[from + i];
        if (i > 0)
            q->ft += sbx_xy_dist(p[-1].p, p->p);
        if (p->node != NONE)
            c->uses[p->node]++;
    }
    c->name[name].ft += q->ft;
    return 0;
}

/* The same, in pieces of a size that leaves room for intersections. The point
 * between two is in both. */
static int add_long(conv *c, int name, size_t from, size_t n)
{
    while (n > PART_MAX) {
        if (add_part(c, name, from, PART_MAX) != 0)
            return -1;
        from += PART_MAX - 1u;
        n -= PART_MAX - 1u;
    }
    return add_part(c, name, from, n);
}

/* A line that ends where it began, as two: both ways round it can be the
 * shorter one. */
static int add_ring(conv *c, int name, size_t from, size_t n)
{
    size_t i;
    double all = 0, half = 0;
    for (i = 1; i < n; i++)
        all += sbx_xy_dist(c->pool[from + i - 1u].p, c->pool[from + i].p);
    for (i = 1; i + 2u < n && half < all / 2; i++)
        half += sbx_xy_dist(c->pool[from + i - 1u].p, c->pool[from + i].p);
    if (n < 4) /* there and back */
        return add_long(c, name, from, 2);
    return add_long(c, name, from, i) != 0 || add_long(c, name, from + i - 1u, n - i + 1u) != 0 ? -1 : 0;
}

/* At a node, which edge goes on where which one ends: those of one name in
 * pairs, the straightest first. mate has two entries for each edge, by end. */
static void pair_edges(const conv *c, uint32_t n, uint32_t *mate)
{
    struct {
        double straight;
        uint8_t a, b;
    } best;
    uint32_t v[PAIR_MAX], m = degree(c, n), i, k;
    sbx_xy d[PAIR_MAX];
    uint8_t taken[PAIR_MAX] = {0};
    if (m > PAIR_MAX)
        m = PAIR_MAX;
    for (i = 0; i < m; i++) {
        double len;
        v[i] = c->adj[c->adjat[n] + i];
        d[i] = minus(c->node[far_end(&c->e[v[i]], n)], c->node[n]);
        len = sqrt(dot(d[i], d[i]));
        d[i].x /= len;
        d[i].y /= len;
    }
    for (;;) {
        best.straight = -2;
        best.a = best.b = 0;
        for (i = 0; i < m; i++) {
            uint32_t same_name = 0;
            for (k = 0; k < m; k++)
                same_name += k != i && !taken[k] && c->e[v[k]].name == c->e[v[i]].name;
            for (k = i + 1u; k < m && !taken[i]; k++) {
                double s = -dot(d[i], d[k]);
                if (taken[k] || c->e[v[k]].name != c->e[v[i]].name || s <= best.straight)
                    continue;
                if (s < STRAIGHT_COS && (same_name > 1 || c->at[n] != 0))
                    continue; /* there is a choice, or it ends at the runway */
                best.straight = s;
                best.a = (uint8_t)i;
                best.b = (uint8_t)k;
            }
        }
        if (best.straight < -1.5)
            return;
        taken[best.a] = taken[best.b] = 1;
        mate[2u * v[best.a] + (c->e[v[best.a]].v == n)] = v[best.b];
        mate[2u * v[best.b] + (c->e[v[best.b]].v == n)] = v[best.a];
    }
}

/* Follow a line from node n over edge e to its end. 0 or -1. */
static int follow(conv *c, uint32_t n, uint32_t e, const uint32_t *mate, unsigned char *done, size_t *seen)
{
    size_t from = c->npool;
    const int name = c->e[e].name;
    if (add_pnt(c, c->node[n], n, e) != 0)
        return -1;
    seen[n] = from + 1u;
    while (e != NONE && !done[e]) {
        done[e] = 1;
        n = far_end(&c->e[e], n);
        e = mate[2u * e + (c->e[e].v == n)];
        if (add_pnt(c, c->node[n], n, e) != 0)
            return -1;
        if (seen[n] > from) { /* been here: what is between is a ring */
            size_t at = seen[n] - 1u, i;
            if (add_long(c, name, from, at - from + 1u) != 0 || add_ring(c, name, at, c->npool - at) != 0)
                return -1;
            for (i = from; i < c->npool; i++)
                seen[c->pool[i].node] = 0;
            from = c->npool;
            if (add_pnt(c, c->node[n], n, e) != 0)
                return -1;
        }
        seen[n] = c->npool;
    }
    return add_long(c, name, from, c->npool - from);
}

static int make_lines(conv *c)
{
    uint32_t *mate = malloc((2u * c->ne + 1u) * sizeof *mate);
    unsigned char *done = calloc(c->ne + 1u, 1);
    size_t *seen = calloc(c->nnode + 1u, sizeof *seen);
    size_t i;
    int pass, end, rc = -1;
    if (mate == NULL || done == NULL || seen == NULL)
        goto out;
    for (i = 0; i < 2u * c->ne; i++)
        mate[i] = NONE;
    for (i = 0; i < c->nnode; i++)
        if (degree(c, (uint32_t)i) > 1)
            pair_edges(c, (uint32_t)i, mate);
    /* from every end of a line, then the rings that have none */
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < c->ne; i++) {
            const edge *e = &c->e[i];
            if (e->dead || e->on >= 0)
                continue;
            for (end = 0; end < 2 && !done[i]; end++)
                if (pass == 1 || mate[2u * i + (unsigned)end] == NONE)
                    if (follow(c, end ? e->v : e->u, (uint32_t)i, mate, done, seen) != 0)
                        goto out;
        }
    }
    rc = 0;
out:
    free(mate);
    free(done);
    free(seen);
    return rc;
}

/* ---- to the runways --------------------------------------------------------------------------- */

static int crosses(const way *w, sbx_xy a, sbx_xy b)
{
    double t, u;
    return sbx_seg_seg(w->a, w->b, a, b, &t, &u) <= SBX_SAME_FT;
}

/* Lines that have a node on a runway get as far as its centreline. 0 or -1. */
static int reach_runways(conv *c)
{
    size_t i, k, r;
    const size_t npart = c->npart;
    for (i = 0; i < npart; i++) {
        part q = c->part[i];
        size_t from = c->npool;
        sbx_xy lead[2];
        int have[2] = {0, 0};
        for (k = 0; k < q.n; k++) {
            const pnt p = c->pool[q.from + k];
            for (r = 0; r < c->nrw && p.node != NONE && c->at[p.node] != 0; r++) {
                const way *w = &c->rw[r];
                const int end = k == 0 ? 0 : k + 1u == q.n ? 1 : -1;
                double along, ft;
                sbx_xy to;
                if (!(c->at[p.node] >> r & 1))
                    continue;
                ft = from_runway(w, p.p, &to, &along);
                if (ft <= (end >= 0 ? REACH_FT / 2 : REACH_FT) || (k > 0 && crosses(w, c->pool[q.from + k - 1u].p, p.p)) ||
                    (k + 1u < q.n && crosses(w, p.p, c->pool[q.from + k + 1u].p)))
                    continue;
                if (end >= 0 && !have[end]) {
                    lead[end] = to;
                    have[end] = 1;
                } else { /* a line of its own */
                    size_t at = c->npool;
                    if (add_pnt(c, p.p, p.node, NONE) != 0 || add_pnt(c, to, NONE, NONE) != 0 || add_part(c, q.name, at, 2) != 0)
                        return -1;
                    from = c->npool;
                }
            }
        }
        if (!have[0] && !have[1])
            continue;
        /* the line again, with its new ends */
        if (have[0] && add_pnt(c, lead[0], NONE, NONE) != 0)
            return -1;
        for (k = 0; k < q.n; k++) {
            const pnt p = c->pool[q.from + k];
            if (add_pnt(c, p.p, p.node, p.edge) != 0)
                return -1;
        }
        if (have[1] && add_pnt(c, lead[1], NONE, NONE) != 0)
            return -1;
        c->part[i].from = from;
        c->part[i].n = c->npool - from;
    }
    return 0;
}

/* ---- holds ------------------------------------------------------------------------------------- */

typedef struct {
    sbx_xy p;
    int name, rw, kind;
} hold;

typedef struct {
    conv *c;
    const uint32_t *partof;      /* of each segment: its line */
    hold *v;
    size_t n, cap;
    int err;
} holds;

static int in_list(const char *list, const char *name)
{
    size_t n = strlen(name);
    const char *p;
    for (p = list; p != NULL && *p != '\0'; p = strchr(p, ','), p = p != NULL ? p + 1 : p)
        if (strncmp(p, name, n) == 0 && (p[n] == ',' || p[n] == '\0'))
            return 1;
    return 0;
}

static int active_for(const conv *c, const char *list, size_t r)
{
    const aptdat_runway *q = &c->in->rw[c->rw[r].src];
    return in_list(list, q->name[0]) || in_list(list, q->name[1]);
}

static int add_hold(holds *h, sbx_xy p, int name, int rw, int kind)
{
    size_t i;
    for (i = h->n; i > 0 && i + 200u > h->n; i--) { /* twice painted, or on two lines that meet there */
        const hold *o = &h->v[i - 1u];
        if (o->rw == rw && o->kind == kind && sbx_xy_dist(o->p, p) < (o->name == name ? 120 : 15))
            return 0;
    }
    if (h->n == MAX_HOLDS)
        return 0;
    if (h->n == h->cap) {
        size_t cap = h->cap ? 2u * h->cap : 128u;
        hold *v = realloc(h->v, cap * sizeof *v);
        if (v == NULL) {
            h->err = 1;
            return -1;
        }
        h->v = v;
        h->cap = cap;
    }
    h->v[h->n].p = p;
    h->v[h->n].name = name;
    h->v[h->n].rw = rw;
    h->v[h->n++].kind = kind;
    return 0;
}

/* A painted hold line and a line of ours that cross. */
static int on_hold_line(void *ctx, const sbx_seg *a, const sbx_seg *b)
{
    holds *h = ctx;
    const conv *c = h->c;
    const sbx_seg *line = a->group == 0 ? a : b, *paint = a->group == 0 ? b : a;
    const part *q = &c->part[line->s];
    const pnt *p = &c->pool[q->from + (size_t)line->i];
    const char *active = p->edge != NONE ? c->e[p->edge].active : "";
    double t, u, best = 0;
    int k, rw = -1;
    sbx_xy at;
    if (sbx_seg_seg(line->a, line->b, paint->a, paint->b, &t, &u) > SBX_SAME_FT)
        return 0;
    at.x = line->a.x + t * (line->b.x - line->a.x);
    at.y = line->a.y + t * (line->b.y - line->a.y);
    /* the nearest runway, one whose zone it is if the data says so */
    for (k = 0; k < (int)c->nrw; k++) {
        sbx_xy to;
        double along, ft = from_runway(&c->rw[k], at, &to, &along);
        if (ft < c->rw[k].half + 20 || ft > (paint->i == APTDAT_HOLD_ILS ? 1500 : 900))
            continue;
        if (active_for(c, active, (size_t)k))
            ft /= 4;
        if (rw < 0 || ft < best) {
            rw = k;
            best = ft;
        }
    }
    return rw < 0 ? 0 : add_hold(h, at, q->name, rw, paint->i == APTDAT_HOLD_ILS ? SBX_HOLD_ILS : SBX_HOLD_RUNWAY);
}

/* Where nothing is painted: the node where the zone of a runway begins, if it
 * is where a hold line would be. */
static int zone_holds(holds *h)
{
    const conv *c = h->c;
    size_t i, r, j;
    for (i = 0; i < c->nnode; i++) {
        const edge *e[2];
        int k;
        if (degree(c, (uint32_t)i) != 2)
            continue;
        for (k = 0; k < 2; k++)
            e[k] = &c->e[c->adj[c->adjat[i] + (uint32_t)k]];
        if (strcmp(e[0]->active, e[1]->active) == 0)
            continue;
        for (r = 0; r < c->nrw; r++) {
            sbx_xy to;
            double along, ft, in;
            const int one = active_for(c, e[0]->active, r), other = active_for(c, e[1]->active, r);
            const edge *inner = one ? e[0] : e[1];
            int near = 0;
            if (one == other)
                continue;
            ft = from_runway(&c->rw[r], c->node[i], &to, &along);
            in = from_runway(&c->rw[r], c->node[far_end(inner, (uint32_t)i)], &to, &along);
            if (ft < c->rw[r].half + 50 || ft > 500 || in >= ft)
                continue;
            for (j = 0; j < h->n && !near; j++)
                near = h->v[j].rw == (int)r && sbx_xy_dist(h->v[j].p, c->node[i]) < 300;
            if (!near && add_hold(h, c->node[i], inner->name, (int)r, SBX_HOLD_RUNWAY) != 0)
                return -1;
        }
    }
    return 0;
}

static int by_hold(const void *a, const void *b)
{
    const hold *x = a, *y = b;
    if (x->name != y->name)
        return x->name < y->name ? -1 : 1;
    if (x->rw != y->rw)
        return x->rw < y->rw ? -1 : 1;
    if (x->kind != y->kind)
        return x->kind < y->kind ? -1 : 1;
    if (x->p.y != y->p.y)
        return x->p.y > y->p.y ? -1 : 1;
    return (x->p.x > y->p.x) - (x->p.x < y->p.x);
}

static int find_holds(conv *c, holds *h)
{
    size_t i, k, n = 0;
    sbx_seg *v;
    memset(h, 0, sizeof *h);
    h->c = c;
    if (!c->o->hold_points || c->nrw == 0)
        return 0;
    for (i = 0; i < c->npart; i++)
        n += c->part[i].n;
    v = malloc((n + c->in->nhold + 1u) * sizeof *v);
    if (v == NULL)
        return -1;
    n = 0;
    for (i = 0; i < c->npart; i++) {
        for (k = 0; k + 1u < c->part[i].n; k++, n++) {
            v[n].a = c->pool[c->part[i].from + k].p;
            v[n].b = c->pool[c->part[i].from + k + 1u].p;
            v[n].s = (int)i;
            v[n].i = (int)k;
            v[n].group = 0;
            sbx_seg_box(&v[n]);
        }
    }
    for (i = 0; i < c->in->nhold; i++) {
        const aptdat_holdline *q = &c->in->hold[i];
        if (q->kind != APTDAT_HOLD_RUNWAY && q->kind != APTDAT_HOLD_ILS)
            continue;
        v[n].a = sbx_to_xy(&c->pl, q->a);
        v[n].b = sbx_to_xy(&c->pl, q->b);
        if (sbx_xy_dist(v[n].a, v[n].b) > HOLD_LINE_FT)
            continue;
        v[n].s = (int)c->npart; /* another surface than all of ours */
        v[n].i = q->kind;
        v[n].group = 1;
        sbx_seg_box(&v[n++]);
    }
    /* -1 is too much to look at: what was found is good */
    sbx_seg_pairs(v, n, SBX_SAME_FT, 0, on_hold_line, h);
    free(v);
    if (h->err || zone_holds(h) != 0)
        return -1;
    if (h->n > 1)
        qsort(h->v, h->n, sizeof *h->v, by_hold);
    return 0;
}

/* ---- what is written ------------------------------------------------------------------------------ */

#define MAX_LINES 1400u          /* the rest of SBX_APT_MAX_SURFACES is for stands and holds */

typedef struct {
    const char *name;            /* made up ones last */
    double ft;
    size_t part;
    int made_up;
} order;

static int by_order(const void *a, const void *b)
{
    const order *x = a, *y = b;
    int c = x->made_up - y->made_up;
    if (c == 0)
        c = aptname_cmp(x->name, y->name);
    if (c != 0)
        return c;
    if (x->ft != y->ft)
        return x->ft > y->ft ? -1 : 1;
    return (x->part > y->part) - (x->part < y->part);
}

static int by_ft(const void *a, const void *b)
{
    const order *x = a, *y = b;
    if (x->ft != y->ft)
        return x->ft > y->ft ? -1 : 1;
    return (x->part > y->part) - (x->part < y->part);
}

static int put_runways(conv *c)
{
    size_t i;
    for (i = 0; i < c->nrw; i++) {
        const way *w = &c->rw[i];
        sbx_surface *s = sbx_apt_add(c->out, SBX_RUNWAY, w->name[0], w->name[1]);
        double side = 0, taxi_side = 0;
        const sbx_xy d = minus(w->b, w->a);
        size_t k;
        if (s == NULL || sbx_surface_insert(s, 0, w->pt[0]) != 0 || sbx_surface_insert(s, 1, w->pt[1]) != 0)
            return -1;
        s->displaced_ft[0] = w->displaced[0];
        s->displaced_ft[1] = w->displaced[1];
        s->have_displaced = w->displaced[0] > 0 || w->displaced[1] > 0;
        s->width_ft = sbxt_round(2 * w->half < WIDTH_MAX_FT ? 2 * w->half : WIDTH_MAX_FT, 0);
        /* aircraft leave it to where the stands are, else to where the taxiways are */
        for (k = 0; k < c->in->nramp; k++) {
            sbx_xy p = minus(sbx_to_xy(&c->pl, c->in->ramp[k].pt), w->a);
            double ft = (p.x * d.y - p.y * d.x) / w->len;
            if (fabs(ft) > w->half && fabs(ft) < 10000)
                side += ft > 0 ? 1 : -1;
        }
        for (k = 0; k < c->npart; k++) {
            const part *q = &c->part[k];
            sbx_xy p = minus(c->pool[q->from + q->n / 2u].p, w->a);
            double ft = (p.x * d.y - p.y * d.x) / w->len;
            if (fabs(ft) > w->half)
                taxi_side += ft > 0 ? q->ft : -q->ft;
        }
        if (side == 0)
            side = taxi_side;
        s->turnoff = side > 0 ? SBX_TURNOFF_RIGHT : side < 0 ? SBX_TURNOFF_LEFT : SBX_TURNOFF_NONE;
    }
    return 0;
}

static sbx_pt point_of(const conv *c, const pnt *p)
{
    return p->node != NONE ? place(c->in->node[p->node].pt) : place(sbx_from_xy(&c->pl, p->p));
}

static int put_line(conv *c, const part *q)
{
    const pnt *p = &c->pool[q->from];
    sbx_xy xy[PART_MAX + 2u];
    unsigned char keep[PART_MAX + 2u], drop[PART_MAX + 2u];
    sbx_surface *s = sbx_apt_add(c->out, SBX_TAXIWAY, c->name[q->name].name, "");
    size_t i;
    if (s == NULL || q->n > PART_MAX + 2u)
        return -1;
    for (i = 0; i < q->n; i++) {
        xy[i] = p[i].p;
        keep[i] = p[i].node == NONE || c->uses[p[i].node] > 1 || c->at[p[i].node] != 0;
    }
    if (sbx_simplify(xy, q->n, keep, c->o->simplify_ft > 0 ? c->o->simplify_ft : 0.01, drop) != 0)
        return -1;
    for (i = 0; i < q->n; i++)
        if (!drop[i] && sbx_surface_insert(s, s->npt, point_of(c, &p[i])) != 0)
            return -1;
    return 0;
}

static int put_lines(conv *c)
{
    order *v = malloc((c->npart + 1u) * sizeof *v);
    size_t i, n = c->npart;
    int rc = -1;
    if (v == NULL)
        return -1;
    for (i = 0; i < n; i++) {
        v[i].name = c->name[c->part[i].name].name;
        v[i].made_up = c->name[c->part[i].name].made_up;
        v[i].ft = c->part[i].ft;
        v[i].part = i;
    }
    if (n > MAX_LINES) {
        qsort(v, n, sizeof *v, by_ft);
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "There are %u pieces of taxiways: the %u shortest were left out.", (unsigned)n,
                      (unsigned)(n - MAX_LINES));
        n = MAX_LINES;
    }
    qsort(v, n, sizeof *v, by_order);
    for (i = 0; i < n; i++)
        if (put_line(c, &c->part[v[i].part]) != 0)
            goto done;
    rc = 0;
done:
    free(v);
    return rc;
}

/* ---- stands --------------------------------------------------------------------------------------- */

typedef struct {
    char base[SBX_NAME_MAX + 1], name[SBX_NAME_MAX + 1];
    uint32_t i;                  /* the data's */
} stand;

static int by_base(const void *a, const void *b)
{
    const stand *x = a, *y = b;
    int c = strcmp(x->base, y->base);
    return c != 0 ? c : (x->i > y->i) - (x->i < y->i);
}

static int by_stand(const void *a, const void *b)
{
    const stand *x = a, *y = b;
    int c = aptname_cmp(x->name, y->name);
    return c != 0 ? c : (x->i > y->i) - (x->i < y->i);
}

static int wanted(const aptdat_ramp *r, const aptdat_options *o)
{
    if (r->kind == 3)
        return o->hangars;
    if (r->kind == 2 || strcmp(r->operation, "general_aviation") == 0)
        return o->ga_parking;
    return o->gates;
}

static int use_of(const aptdat_ramp *r)
{
    if (strcmp(r->types, "helos") == 0)
        return SBX_USE_HELICOPTER;
    if (strcmp(r->operation, "airline") == 0)
        return SBX_USE_AIRLINE;
    if (strcmp(r->operation, "cargo") == 0)
        return SBX_USE_CARGO;
    if (strcmp(r->operation, "general_aviation") == 0)
        return SBX_USE_GA;
    if (strcmp(r->operation, "military") == 0)
        return SBX_USE_MILITARY;
    return 0;
}

static int put_stands(conv *c, size_t nholds)
{
    const aptdat_airport *in = c->in;
    stand *v = malloc((in->nramp + 1u) * sizeof *v);
    aptname_set used;
    size_t i, k, n = 0, room, left = 0;
    int rc = -1, digits;
    memset(&used, 0, sizeof used);
    if (v == NULL)
        return -1;
    for (i = 0; i < in->nramp; i++) {
        sbx_xy p = sbx_to_xy(&c->pl, in->ramp[i].pt);
        if (!wanted(&in->ramp[i], c->o) || dot(p, p) > FAR_FT * FAR_FT)
            continue;
        aptname_stand(&in->ramp[i], v[n].base);
        v[n].name[0] = '\0';
        v[n++].i = (uint32_t)i;
    }
    room = SBX_APT_MAX_SURFACES - c->out->ns;
    if (n > room) {
        left = n - room;
        n = room;
    }
    if (n + nholds > room) /* put_holds */
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "There is no room for %u of the holds.", (unsigned)(n + nholds - room));
    if (left > 0)
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "There is no room for %u of the stands.", (unsigned)left);
    qsort(v, n, sizeof *v, by_base);
    /* names that are there once are theirs; then the others get what is left */
    for (i = 0; i < n; i = k) {
        for (k = i + 1u; k < n && strcmp(v[k].base, v[i].base) == 0; k++)
            ;
        digits = v[i].base[strlen(v[i].base) - 1u] >= '0' && v[i].base[strlen(v[i].base) - 1u] <= '9';
        if (k - i == 1u || digits)
            if (aptname_new(&used, v[i].base, 0, v[i].name) != 0)
                goto done;
    }
    for (i = 0; i < n; i++)
        if (v[i].name[0] == '\0' && aptname_new(&used, v[i].base, 1, v[i].name) != 0)
            goto done;
    qsort(v, n, sizeof *v, by_stand);
    for (i = 0; i < n; i++) {
        const aptdat_ramp *r = &in->ramp[v[i].i];
        sbx_surface *s = sbx_apt_add(c->out, SBX_PARKING, v[i].name, "");
        if (s == NULL || sbx_surface_insert(s, 0, place(r->pt)) != 0)
            goto done;
        s->have_heading = 1;
        s->heading = sbxt_round(r->heading, 0);
        s->size = r->width;
        s->use = use_of(r);
        sbxt_airlines(s->airlines, sizeof s->airlines, slice_cstr(r->airlines));
    }
    rc = 0;
done:
    aptname_free(&used);
    free(v);
    return rc;
}

static int put_holds(conv *c, const holds *h)
{
    size_t i;
    for (i = 0; i < h->n && c->out->ns < SBX_APT_MAX_SURFACES; i++) {
        const hold *o = &h->v[i];
        char base[SBX_NAME_MAX + 1], name[SBX_NAME_MAX + 1];
        sbx_surface *s;
        base[0] = 'H';
        sbxt_copy(base + 1, sizeof base - 1u, slice_cstr(c->name[o->name].name));
        if (sbxt_icmp(base, "HS") == 0) /* that is a word of the taxi command */
            sbxt_copy(base, sizeof base, slice_cstr("HOLDS"));
        if (aptname_new(&c->used, base, 0, name) != 0 || (s = sbx_apt_add(c->out, SBX_HOLD, name, "")) == NULL ||
            sbx_surface_insert(s, 0, place(sbx_from_xy(&c->pl, o->p))) != 0)
            return -1;
        s->hold = o->kind;
        sbxt_copy(s->hold_runway, sizeof s->hold_runway, slice_cstr(c->rw[o->rw].name[0]));
    }
    return 0;
}

/* ---- pavement ------------------------------------------------------------------------------------------ */

typedef struct {
    sbx_xy *p;                   /* closed: the last is the first */
    unsigned char *drop;
    size_t n;                    /* without the last */
    int hole, tiny;
} ring;

static double area(const sbx_xy *p, size_t n)
{
    double a = 0;
    size_t i;
    for (i = 0; i < n; i++)
        a += p[i].x * p[i + 1u].y - p[i + 1u].x * p[i].y;
    return fabs(a) / 2;
}

/* Leave out points that move the outline by less than ft. How many stay. */
static size_t thin(ring *r, double ft)
{
    size_t i, left = 0, from = 0;
    unsigned char part_drop[260];
    while (from < r->n) { /* in pieces: the work grows with the square of the size */
        size_t to = r->n > 256u && from + 256u < r->n ? from + 256u : r->n <= 256u && from == 0 ? r->n / 2u : r->n;
        if (sbx_simplify(r->p + from, to - from + 1u, NULL, ft, part_drop) != 0)
            return SIZE_MAX;
        memcpy(r->drop + from, part_drop, to - from);
        from = to;
    }
    for (i = 0; i < r->n; i++)
        left += !r->drop[i];
    return left;
}

static int put_ring(sbx_apt *out, size_t *cap, const sbx_plane *pl, const ring *r)
{
    sbx_ring *g;
    size_t i;
    if (out->nring == *cap) {
        size_t n = *cap ? 2u * *cap : 64u;
        g = realloc(out->ring, n * sizeof *g);
        if (g == NULL)
            return -1;
        out->ring = g;
        *cap = n;
    }
    g = &out->ring[out->nring];
    memset(g, 0, sizeof *g);
    g->pt = malloc(r->n * sizeof *g->pt);
    if (g->pt == NULL)
        return -1;
    out->nring++;
    g->hole = r->hole;
    for (i = 0; i < r->n; i++)
        if (!r->drop[i])
            g->pt[g->npt++] = place(sbx_from_xy(pl, r->p[i]));
    return 0;
}

static int put_pavement(conv *c, size_t max_points)
{
    const aptdat_airport *in = c->in;
    ring *v = calloc(in->nring + 1u, sizeof *v);
    size_t i, k, cap = 0, points, rings;
    double ft = 2;
    int round, outer = 0, rc = -1;
    if (v == NULL)
        return -1;
    for (i = 0; i < in->nring; i++) {
        const aptdat_ring *q = &in->ring[i];
        v[i].n = q->npt;
        v[i].hole = q->hole;
        v[i].p = malloc((q->npt + 1u) * sizeof *v[i].p);
        v[i].drop = malloc(q->npt + 1u);
        if (v[i].p == NULL || v[i].drop == NULL)
            goto done;
        for (k = 0; k < q->npt; k++) {
            v[i].p[k] = sbx_to_xy(&c->pl, q->pt[k]);
            v[i].tiny |= dot(v[i].p[k], v[i].p[k]) > FAR_FT * FAR_FT;
        }
        v[i].p[q->npt] = v[i].p[0];
    }
    for (round = 0;; round++, ft *= 1.7) {
        points = rings = 0;
        for (i = 0; i < in->nring; i++) {
            size_t n = v[i].tiny ? 0 : thin(&v[i], ft);
            if (n == SIZE_MAX)
                goto done;
            if (n < 3 || area(v[i].p, v[i].n) < 100 * ft * ft)
                v[i].tiny = 1;
            if (!v[i].tiny) {
                points += n + 3u;
                rings++;
            }
        }
        if ((points <= max_points && rings <= SBX_APT_MAX_RINGS) || round == 14)
            break;
    }
    if (points > max_points || rings > SBX_APT_MAX_RINGS) {
        sbx_issue_add(c->notes, SBX_WARN, 0, -1, -1, "There is no room for the outlines of the pavement.");
        rc = 0;
        goto done;
    }
    for (i = 0; i < in->nring; i++) {
        if (!v[i].hole)
            outer = !v[i].tiny;
        if (!v[i].tiny && outer && put_ring(c->out, &cap, &c->pl, &v[i]) != 0)
            goto done;
    }
    if (round > 1)
        sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "The outlines of the pavement are exact to about %.0f ft, so that they fit in the file.", ft);
    rc = 0;
done:
    for (i = 0; i < in->nring; i++) {
        free(v[i].p);
        free(v[i].drop);
    }
    free(v);
    return rc;
}

/* ---- the airport's own values -------------------------------------------------------------------------------- */

typedef struct {
    char code[4];
    unsigned n;
} airline;

static int by_count(const void *a, const void *b)
{
    const airline *x = a, *y = b;
    if (x->n != y->n)
        return x->n > y->n ? -1 : 1;
    return strcmp(x->code, y->code);
}

/* Those of the stands, the ones at most of them first. */
static int put_airlines(conv *c, int props, char *out, size_t cap)
{
    airline *v = NULL;
    size_t i, k, n = 0, m = 0, max = 0;
    buf b;
    for (i = 0; i < c->in->nramp; i++) {
        const aptdat_ramp *r = &c->in->ramp[i];
        slice rest = slice_cstr(r->airlines);
        const int big = strstr(r->types, "jets") != NULL || strstr(r->types, "heavy") != NULL;
        while (rest.n > 0) {
            slice code = slice_make(rest.p, strcspn(rest.p, ","));
            rest = slice_drop(rest, code.n + 1u);
            if (code.n != 3)
                continue;
            if (n == max) {
                size_t want = max ? 2u * max : 256u;
                airline *w = realloc(v, want * sizeof *w);
                if (w == NULL) {
                    free(v);
                    return -1;
                }
                v = w;
                max = want;
            }
            memcpy(v[n].code, code.p, 3);
            v[n].code[3] = '\0';
            v[n].n = 0;
            if (props ? aptname_flies_props(v[n].code) || !big : big && !aptname_flies_props(v[n].code))
                n++;
        }
    }
    if (n > 0) {
        qsort(v, n, sizeof *v, by_count); /* all counts are 0: by code */
        for (i = 0; i < n; i = k) {
            for (k = i + 1u; k < n && strcmp(v[k].code, v[i].code) == 0; k++)
                ;
            v[m] = v[i];
            v[m++].n = (unsigned)(k - i);
        }
        qsort(v, m, sizeof *v, by_count);
        buf_init(&b, cap);
        for (i = 0; i < m && i < 40u; i++) {
            if (i > 0)
                buf_putc(&b, ',');
            buf_puts(&b, v[i].code);
        }
        if (!b.err)
            sbxt_airlines(out, cap, buf_slice(&b));
        buf_free(&b);
    }
    free(v);
    return 0;
}

static int put_header(conv *c)
{
    /* as the packs of the Scenery Gateway, where the data comes from, say it */
    static const char origin[] = "Made from X-Plane's airport data, which is free software under the GNU General Public License, "
                                 "version 2 or later.";
    static const char *const kinds[][2] = {{"ATIS", "ATIS"}, {"UNICOM", "Unicom"}, {"DEL", "Delivery"}, {"GND", "Ground"},
                                           {"TWR", "Tower"}, {"APP", "Approach"}, {"DEP", "Departure"}};
    const aptdat_airport *in = c->in;
    sbx_apt *a = c->out;
    double field = sbxt_round((double)in->info.elev_ft, 0), longest = 0;
    size_t i, k, n = 0;
    char code[sizeof in->info.id];
    const char *id = in->info.icao[0] != '\0' ? in->info.icao : in->info.id;
    for (i = 0; id[i] != '\0' && n + 1u < sizeof code; i++)
        if (sbxt_up(id[i]) != ' ' && (unsigned char)id[i] < 0x80)
            code[n++] = sbxt_up(id[i]);
    code[n] = '\0';
    if (n > 0)
        sbxt_copy(a->icao, sizeof a->icao, slice_cstr(code));
    sbxt_copy(a->name, sizeof a->name, slice_cstr(in->info.name));
    a->magvar = c->magvar;
    a->field_ft = field;
    for (i = 0; i < c->nrw; i++)
        longest = c->rw[i].len > longest ? c->rw[i].len : longest;
    /* as such altitudes are published: in hundreds of feet */
    a->pattern_ft = floor((field + (longest >= 8000 ? 1500 : 1000)) / 100 + 0.5) * 100;
    sbx_issue_add(c->notes, SBX_INFO, 0, -1, -1, "The altitude of the traffic pattern is not in the data: %.0f ft is about %d ft above the field.",
                  a->pattern_ft, longest >= 8000 ? 1500 : 1000);
    a->climb_props_ft = ceil((field + 2500) / 1000) * 1000;
    a->climb_jets_ft = ceil((field + 4500) / 1000) * 1000;
    sbxt_copy(a->registration, sizeof a->registration, slice_cstr(aptname_registration(a->icao)));
    if (put_airlines(c, 0, a->jets, sizeof a->jets) != 0 || put_airlines(c, 1, a->turboprops, sizeof a->turboprops) != 0)
        return -1;
    for (i = 0; i < in->nfreq && a->nfreq < sizeof a->freq / sizeof a->freq[0]; i++) {
        const aptdat_freq *q = &in->freq[i];
        sbx_freq *f = &a->freq[a->nfreq];
        const char *name = q->name;
        if (q->khz >= 137000) /* the military's UHF */
            continue;
        for (k = 0; name[0] == '\0' && k < sizeof kinds / sizeof kinds[0]; k++)
            if (strcmp(q->kind, kinds[k][0]) == 0)
                name = kinds[k][1];
        for (k = 0; k < a->nfreq && !(a->freq[k].khz == q->khz && strcmp(a->freq[k].name, name) == 0); k++)
            ;
        if (k < a->nfreq)
            continue;
        sbxt_copy(f->name, sizeof f->name, slice_cstr(name));
        for (k = strlen(f->name); k > 0 && f->name[k - 1u] == ' '; k--) /* where it was cut */
            f->name[k - 1u] = '\0';
        f->khz = q->khz;
        a->nfreq++;
    }
    a->lead = sbxt_dup(origin, sizeof origin - 1u);
    return a->lead != NULL ? 0 : -1;
}

/* ---- all of it ----------------------------------------------------------------------------------------------- */

void aptdat_options_init(aptdat_options *o)
{
    memset(o, 0, sizeof *o);
    o->name_unnamed = o->hold_points = o->ga_parking = o->gates = o->hangars = o->pavement = 1;
    o->simplify_ft = 3;
    o->magvar_west = APTDAT_MAGVAR_MODEL;
}

static int by_value(const void *a, const void *b)
{
    const double *x = a, *y = b;
    return (*x > *y) - (*x < *y);
}

/* The middle of the runways, or of the network: the median, so that one that is
 * wrong does not move it. 0, or -1: there is neither. */
static int middle(const aptdat_airport *a, sbx_pt *out)
{
    size_t n = 0, i, k;
    const size_t max = 2u * a->nrw + a->nnode;
    double *v = malloc((2u * max + 1u) * sizeof *v);
    int land = 0;
    if (v == NULL)
        return -1;
    for (i = 0; i < a->nrw; i++)
        land |= !a->rw[i].water;
    for (i = 0; i < a->nrw; i++) {
        for (k = 0; k < 2 && !(land && a->rw[i].water); k++, n++) {
            v[n] = a->rw[i].pt[k].lat;
            v[max + n] = a->rw[i].pt[k].lon;
        }
    }
    for (i = 0; a->nrw == 0 && i < a->nnode; i++, n++) {
        v[n] = a->node[i].pt.lat;
        v[max + n] = a->node[i].pt.lon;
    }
    if (n > 0) {
        qsort(v, n, sizeof *v, by_value);
        qsort(v + max, n, sizeof *v, by_value);
        out->lat = v[n / 2u];
        out->lon = v[max + n / 2u];
    }
    free(v);
    return n > 0 ? 0 : -1;
}

static size_t count_points(const sbx_apt *a)
{
    size_t i, n = 0;
    for (i = 0; i < a->ns; i++)
        n += a->s[i].npt;
    return n;
}

/* How large it is as a file; more than SBX_FILE_MAX when it does not fit in one. */
static size_t file_bytes(const sbx_apt *a)
{
    buf b;
    size_t n;
    buf_init(&b, SBX_FILE_MAX);
    n = sbx_airport_write(a, &b) == 0 ? b.len : SBX_FILE_MAX + 1u;
    buf_free(&b);
    return n;
}

int aptdat_convert(const aptdat_airport *a, const aptdat_options *o, sbx_apt *out, sbx_issues *notes)
{
    conv c;
    holds h;
    sbx_pt mid;
    size_t bytes, i;
    int rc = -1;
    sbx_apt_init(out);
    memset(&h, 0, sizeof h);
    memset(&c, 0, sizeof c);
    if (middle(a, &mid) != 0) {
        sbx_issue_add(notes, SBX_ERROR, 0, -1, -1, "There is no runway and no taxiway in the data.");
        return -1;
    }
    c.in = a;
    c.o = o;
    c.out = out;
    c.notes = notes;
    c.magvar = sbxt_round(fabs(o->magvar_west) <= 180 ? o->magvar_west :
                          sbx_magvar_west(mid.lat, mid.lon, (double)a->info.elev_ft, NF_MODEL_YEAR), 1);
    sbx_plane_init(&c.pl, mid);
    if (make_runways(&c) != 0 || read_network(&c) != 0 || name_the_rest(&c) != 0 || make_lines(&c) != 0 ||
        reach_runways(&c) != 0 || find_holds(&c, &h) != 0 || put_header(&c) != 0 || put_runways(&c) != 0 || put_lines(&c) != 0)
        goto done;
    if (count_points(out) > MAX_POINTS) { /* before the time it takes to find where they all meet */
        sbx_issue_add(notes, SBX_ERROR, 0, -1, -1, "The airport is larger than a file can be.");
        goto done;
    }
    if (put_stands(&c, h.n) != 0 || put_holds(&c, &h) != 0 || sbx_apt_join(out, -1) < 0)
        goto done;
    if (out->ns == 0) {
        sbx_issue_add(notes, SBX_ERROR, 0, -1, -1, "There is no runway and no taxiway in the data that could be used.");
        goto done;
    }
    bytes = count_points(out) <= MAX_JOINED ? file_bytes(out) : SBX_FILE_MAX + 1u;
    if (bytes > SBX_FILE_MAX) {
        sbx_issue_add(notes, SBX_ERROR, 0, -1, -1, "The airport is larger than a file can be.");
        goto done;
    }
    if (o->pavement && a->nring > 0) {
        size_t room = SBX_FILE_MAX - bytes;
        if (put_pavement(&c, (room < PAVEMENT_BYTES ? room / 2u : PAVEMENT_BYTES) / POINT_BYTES) != 0)
            goto done;
        if (file_bytes(out) > SBX_FILE_MAX) {
            for (i = 0; i < out->nring; i++)
                free(out->ring[i].pt);
            free(out->ring);
            out->ring = NULL;
            out->nring = 0;
            sbx_issue_add(notes, SBX_WARN, 0, -1, -1, "There is no room for the outlines of the pavement.");
        }
    }
    rc = 0;
done:
    if (rc != 0)
        sbx_apt_free(out);
    aptname_free(&c.used);
    free(c.rw);
    free(c.node);
    free(c.at);
    free(c.att);
    free(c.uses);
    free(c.e);
    free(c.adj);
    free(c.adjat);
    free(c.name);
    free(c.pool);
    free(c.part);
    free(h.v);
    return rc;
}
