/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Taxi instructions drawn on the map: see sbxroute.h.
 *
 * The way is a track: corners from the aircraft on, most of them points of the airport's taxiways. A search from the end
 * of the track over all taxiways finds what a pilot would do next; its costs are those of the planner's own choices
 * (sweatbox/route.c), so that most ways need few words. Then the track is put into words, and these are tried. */
#include "gui/sbxroute.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "core/text.h"
#include "gui/model.h"
#include "gui/sbxview.h"
#include "sweatbox/types.h"
#include "text/gui.h"

#define NEVER 1e30        /* what cannot be costs that much */
#define NONE UINT32_MAX
#define BESIDE (-1)        /* in place of a surface: beside them */
#define TYPED (-2)         /* the way of what was written by hand */
#define PAST 64            /* so many things can be taken back */
#define GUIDES 24          /* places that say how a piece was drawn */
#define TRACK_MAX 20000u
#define END_FT 40.0        /* two places that are no farther apart are one */

/* What things cost, in feet: the same as when the planner chooses. */
#define OFF_COST 3.0       /* a foot beside the taxiways, across an apron */
#define FAR_OFF 500.0      /* farther than that is no apron: */
#define FAR_OFF_COST 30.0
#define FRONT_COST 1500.0  /* out of or into a stand through what is in front of it */
#define ROUND_COST 1500.0  /* the aircraft turns round where it is, */
#define WIDE_COST 30.0     /* and a foot by which that turn is wider than a taxiway */
#define TURN_FT 150.0      /* it takes so many feet to turn */
/* Into a stand with a heading: */
#define ASIDE_COST 2.0     /* a foot beside the line that leads into it, for one along that line */
#define NOT_LED_COST 4000.0 /* from a place where that line does not begin */
#define NOSE_COST 7000.0   /* from in front of it: it has to turn round there */
#define OTHERS_COST 3000.0 /* over another stand */
#define OVER_STAND 50.0    /* so near to the middle of a stand is over it, */
#define SAME_STAND 65.0    /* and two that are closer together are one place with two names */
#define STRAIGHT_ON 300.0  /* so far it goes on beyond the end of a taxiway, or where that turns away */
#define FULL_COST 3.0      /* a foot of the departure runway that is not used */
#define LINE_MOST 1200.0   /* the line behind a stand along which it is pushed back: longer, it is none */

typedef struct {
    double name;           /* another taxiway */
    double runway;         /* onto or over a runway */
    double along;          /* a foot along one */
    double round;          /* turning round on the way */
    double back0, back;    /* it turns off before the place that was clicked last: at all, and a foot of it */
    double leave;          /* and does not use that taxiway at all */
} costs;
static const costs CLICK = {250.0, 3000.0, 5.0, 20000.0, 200.0, 1.0, 1500.0};
/* The mouse says where it goes: going back along what was drawn is taking it back. */
static const costs DRAW = {0.0, 100.0, 1.0, 20000.0, 0.0, 1.0, 0.0};
#define GUESSES 8          /* ways that can be meant by how the mouse went */
#define GUESS_FT 1500.0    /* one that much worse than the best is not */
#define AGAIN 3.0          /* a foot back along the way that it came, on top of what it costs anyway */
#define LEAVE 0.05         /* a foot of the way to a taxiway that it does not use after all */

typedef struct {
    sbv_xy p;
    uint32_t surf;
    uint32_t join, njoin;  /* into sbr.join */
    double dir;            /* to the next point of its surface */
    short in;              /* on the pavement of that runway (into sbr.rw), -1 none */
    short over;            /* the line to the next point crosses that one */
} node;

typedef struct {
    int kind;
    char name[SBX_NAME_MAX + 1], name2[SBX_NAME_MAX + 1];
    uint32_t first, n;     /* its points */
    int group;             /* the first surface of the same taxiway */
    int connector;         /* it has no name of its own */
    double heading;        /* a stand's, on the plane; < 0 none */
} place;

typedef struct {
    int surf;
    sbv_xy a, b;
    double half;
} strip;

struct sbr {
    const sbx_apt *a;
    sbv_plane pl;
    node *v;
    uint32_t nv;
    place *s;
    size_t ns;
    uint32_t *join;
    size_t njoin;
    strip *rw;
    size_t nrw;
};

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int same(const char *a, const char *b)
{
    while (*a != '\0' && low(*a) == low(*b))
        a++, b++;
    return low(*a) == low(*b);
}

static double dist(sbv_xy a, sbv_xy b) { return hypot(a.x - b.x, a.y - b.y); }

static double bearing(sbv_xy a, sbv_xy b) { return sbx_norm360(atan2(b.x - a.x, b.y - a.y) * 180.0 / 3.14159265358979323846); }

static sbv_xy between(sbv_xy a, sbv_xy b, double t)
{
    sbv_xy p;
    p.x = a.x + t * (b.x - a.x);
    p.y = a.y + t * (b.y - a.y);
    return p;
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

static int is_way(const place *s) { return (s->kind == SBX_TAXIWAY || s->kind == SBX_RUNWAY) && s->n > 1u; }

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

/* LINK5, EXIT2: what an airport made from X-Plane's data calls a taxiway that has no name (sweatbox/aptconv.c). */
static int is_connector(const char *name)
{
    char z[5];
    size_t i;
    for (i = 0; i < 4u && name[i] != '\0'; i++)
        z[i] = low(name[i]);
    z[i] = '\0';
    if (strcmp(z, "link") != 0 && strcmp(z, "exit") != 0)
        return 0;
    for (name += 4; *name >= '0' && *name <= '9'; name++) {}
    return *name == '\0';
}

/* The runway whose pavement p is on, or -1. */
static int pavement_at(const sbr *g, sbv_xy p)
{
    size_t i;
    double t;
    for (i = 0; i < g->nrw; i++)
        if (sbv_dist(p, g->rw[i].a, g->rw[i].b, &t) < g->rw[i].half + 10.0)
            return (int)i;
    return -1;
}

/* Do the lines a-b and c-d cross? *t: where on a-b. */
static int cross(sbv_xy a, sbv_xy b, sbv_xy c, sbv_xy d, double *t)
{
    double ax = b.x - a.x, ay = b.y - a.y, bx = d.x - c.x, by = d.y - c.y, dx = c.x - a.x, dy = c.y - a.y, det = ax * by - ay * bx, u;
    if (fabs(det) < 1e-9)
        return 0;
    *t = (dx * by - dy * bx) / det;
    u = (dx * ay - dy * ax) / det;
    return *t >= 0.0 && *t <= 1.0 && u >= 0.0 && u <= 1.0;
}

static int crossed(const sbr *g, sbv_xy a, sbv_xy b)
{
    size_t i;
    double t;
    for (i = 0; i < g->nrw; i++)
        if (cross(a, b, g->rw[i].a, g->rw[i].b, &t))
            return (int)i;
    return -1;
}

sbr *sbr_new(const sbx_apt *a)
{
    sbr *g = calloc(1, sizeof *g);
    sbx_pt mid;
    size_t i, k, n = 0, nrw = 0;
    if (g == NULL)
        return NULL;
    g->a = a;
    if (sbx_apt_centre(a, &mid) != 0)
        mid.lat = mid.lon = 0.0;
    sbv_plane_at(&g->pl, mid);
    for (i = 0; i < a->ns; i++) {
        n += a->s[i].npt;
        nrw += a->s[i].kind == SBX_RUNWAY;
    }
    g->v = calloc(n + 1u, sizeof *g->v);
    g->s = calloc(a->ns + 1u, sizeof *g->s);
    g->rw = calloc(nrw + 1u, sizeof *g->rw);
    if (g->v == NULL || g->s == NULL || g->rw == NULL || n >= NONE / 4u || nrw > 30000u) {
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
        s->connector = s->kind == SBX_TAXIWAY && is_connector(s->name);
        s->heading = q->have_heading && q->npt > 0 ? sbx_norm360(sbv_heading(&g->pl, q->pt[0], q->heading)) : -1.0;
        for (k = 0; k < i && !(g->s[k].kind == s->kind && same(g->s[k].name, s->name)); k++) {}
        s->group = (int)k;
        for (k = 0; k < q->npt; k++) {
            g->v[g->nv].p = sbv_to(&g->pl, q->pt[k]);
            g->v[g->nv++].surf = (uint32_t)i;
        }
        for (k = 0; k + 1u < q->npt; k++)
            g->v[s->first + k].dir = bearing(g->v[s->first + k].p, g->v[s->first + k + 1u].p);
        if (s->kind == SBX_RUNWAY && s->n > 1u) {
            strip *r = &g->rw[g->nrw++];
            r->surf = (int)i;
            r->a = g->v[s->first].p;
            r->b = g->v[s->first + s->n - 1u].p;
            r->half = q->width_ft > 0.0 ? q->width_ft / 2.0 : 75.0;
        }
    }
    for (i = 0; i < g->nv; i++) {
        const place *s = &g->s[g->v[i].surf];
        g->v[i].in = (short)(is_way(s) ? pavement_at(g, g->v[i].p) : -1);
        g->v[i].over = (short)(is_way(s) && i + 1u < s->first + s->n ? crossed(g, g->v[i].p, g->v[i + 1u].p) : -1);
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
    free(g->rw);
    free(g);
}

/* ---- tracks ----------------------------------------------------------------------------- */

typedef struct {
    sbv_xy p;
    uint32_t v;            /* the point of the airport that this is, or NONE */
    uint32_t seg;          /* else the one before it on its surface, or NONE */
    int surf;              /* what it came along to here, or BESIDE, TYPED */
    int must;              /* a point that was clicked: the command has to have it */
} corner;

typedef struct {
    corner *c;
    size_t n, cap;
    int bad;               /* no memory, or too long */
    int drawn;             /* with the mouse: all of it is meant, so nothing leaves it out */
    unsigned long no;      /* another one for each track that was finished */
} track;

static void track_free(track *t)
{
    free(t->c);
    memset(t, 0, sizeof *t);
}

static corner *track_add(track *t, sbv_xy p, uint32_t v, uint32_t seg, int surf)
{
    static corner none;
    corner *c;
    if (t->n == t->cap && !t->bad) {
        size_t cap = t->cap ? 2u * t->cap : 64u;
        corner *q = t->n >= TRACK_MAX ? NULL : realloc(t->c, cap * sizeof *q);
        if (q == NULL)
            t->bad = 1;
        else {
            t->c = q;
            t->cap = cap;
        }
    }
    if (t->bad)
        return &none;
    c = &t->c[t->n++];
    c->p = p;
    c->v = v;
    c->seg = seg;
    c->surf = surf;
    c->must = 0;
    return c;
}

/* The first n corners of another one. */
static void track_begin(track *out, const track *t, size_t n)
{
    size_t i;
    out->n = 0;
    out->bad = t->bad;
    for (i = 0; i < n && i < t->n; i++)
        track_add(out, t->c[i].p, t->c[i].v, t->c[i].seg, t->c[i].surf)->must = t->c[i].must;
}

static double track_len(const track *t, size_t from)
{
    double ft = 0.0;
    size_t i;
    for (i = from + 1u; i < t->n; i++)
        ft += dist(t->c[i - 1u].p, t->c[i].p);
    return ft;
}

/* Where it was heading when it came to corner i, or -1. */
static double heading_at(const track *t, size_t i)
{
    size_t k = i;
    while (k > 0 && dist(t->c[k - 1u].p, t->c[i].p) < 1.0)
        k--;
    return k > 0 ? bearing(t->c[k - 1u].p, t->c[i].p) : -1.0;
}

/* How far two of them are the same: so many corners. */
static size_t common(const track *a, const track *b)
{
    size_t i;
    for (i = 0; i < a->n && i < b->n; i++)
        if (a->c[i].surf != b->c[i].surf || a->c[i].must != b->c[i].must || dist(a->c[i].p, b->c[i].p) >= 0.5)
            break;
    return i;
}

/* ---- the search ------------------------------------------------------------------------- */

/* A place in it is a point and how it was reached: along its surface as that is drawn, against that, or from another
 * surface. So a turn has its price. */
enum { FORTH = 0, BACK, OVER, WAYS_IN };

typedef struct {
    double d;              /* what it cost to get here */
    double h;              /* moving that way */
    uint32_t from;         /* the place before; or `seeded`: the number of a seed */
    uint32_t via;          /* the point of this surface where it came over from another one, or NONE */
    int seeded;
} spot;

typedef struct {
    double d;
    uint32_t i;
} heapent;

typedef struct {           /* where it can begin */
    sbv_xy p;
    uint32_t v, seg;       /* as in a corner */
    int surf;
    int came;              /* how it gets there from the track: along the surface, or BESIDE */
    double h;              /* moving that way, < 0: any */
    double cost;
    size_t cut;            /* so many corners of the track are before it */
} seed;

typedef struct {
    spot *v;
    unsigned char *trod;   /* for each point: the way goes along the piece after it already, 1 << FORTH, 1 << BACK */
    heapent *h;
    size_t n, cap;
    seed *seed;
    size_t nseed, capseed;
    int bad;
    const costs *k;
    double limit;
    int on_rw;             /* the runway the aircraft is on (a surface), or -1 */
    int rolls;             /* the runway it has landed on and still rolls along, or -1: there it goes only that way, */
    double rolls_h;        /* in this direction */
    double round;          /* what it costs that the aircraft turns round where it is */
    int dep, end;          /* the runway it goes to, and which end; or -1 */
    int only;              /* onto that from this taxiway alone, or -1 */
    int push;              /* a tug pushes it: onto or over no runway */
    spot last;             /* the best way onto it: a spot like the others, `via` the runway's point */
    unsigned long no;      /* what it was run for: this track, */
    int for_dep, for_end;  /* this runway */
} search;

typedef struct {
    sbv_xy p;              /* the place on the surface */
    int surf;
    uint32_t seg;
    double off, cost;      /* how far that is; and what getting from or to it costs */
    double turn[2];        /* a stand: what turning into it costs, coming FORTH and BACK */
    int led;               /* a stand: the line that leads into it begins there, or straight ahead of there: */
    sbv_xy lead;           /* where that is */
} foot;
#define FEET_MAX 48u

static double off_cost(double ft) { return OFF_COST * fmin(ft, FAR_OFF) + FAR_OFF_COST * fmax(0.0, ft - FAR_OFF); }

static double turn_cost(const costs *k, double deg)
{
    deg = fabs(deg);
    return deg <= 30.0    ? 0.0
           : deg <= 100.0 ? (deg - 30.0) * 0.5
           : deg <= 135.0 ? 35.0 + (deg - 100.0) * 5.0
           : deg <= 160.0 ? 210.0 + (deg - 135.0) * 40.0
                          : k->round;
}

static void reach(search *q, uint32_t v, int dir, double d, double h, int seeded, uint32_t from, uint32_t via)
{
    uint32_t i = v * WAYS_IN + (uint32_t)dir;
    spot *s = &q->v[i];
    size_t k;
    if (d >= s->d)
        return;
    s->d = d;
    s->h = h;
    s->from = from;
    s->via = via;
    s->seeded = seeded;
    if (q->n == q->cap) {
        size_t cap = q->cap ? 2u * q->cap : 512u;
        heapent *e = realloc(q->h, cap * sizeof *e);
        if (e == NULL) {
            q->bad = 1;
            return;
        }
        q->h = e;
        q->cap = cap;
    }
    for (k = q->n++; k > 0 && q->h[(k - 1u) / 2u].d > d; k = (k - 1u) / 2u)
        q->h[k] = q->h[(k - 1u) / 2u];
    q->h[k].d = d;
    q->h[k].i = i;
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

/* The runway it comes onto or over between two neighbours, or -1. */
static int enters(const sbr *g, uint32_t a, uint32_t b)
{
    int from = g->v[a].in, to = g->v[b].in;
    if (to >= 0)
        return to != from ? to : -1;
    return from >= 0 || g->v[a].surf != g->v[b].surf ? -1 : g->v[a < b ? a : b].over;
}

/* The same between a place on the way and a point of the piece it is on. away: from the point to the place. */
static int enters_from(const sbr *g, sbv_xy p, uint32_t v, int away)
{
    int from = pavement_at(g, p), to = g->v[v].in;
    if (from == to)
        return -1;
    if (from >= 0 || to >= 0)
        return away ? from : to;
    return crossed(g, p, g->v[v].p);
}

/* So many times a foot of that surface counts. */
static double per_foot(const sbr *g, const search *q, int surf)
{
    return g->s[surf].kind != SBX_RUNWAY ? 1.0 : surf == q->on_rw ? fmin(2.0, q->k->along) : q->k->along;
}

/* No tug goes there: only a way that ends in front of the runway is one, and `look` takes this off again. */
#define WALL 1e7
static double onto_runway(const search *q) { return q->push ? WALL : q->k->runway; }

/* What going from a to b costs beyond its length: < 0 when it cannot go there. */
static double beyond_length(const sbr *g, const search *q, uint32_t a, uint32_t b)
{
    int rw = enters(g, a, b);
    if (q->dep >= 0 && g->v[a].in >= 0 && g->rw[g->v[a].in].surf == q->dep && g->v[b].in != g->v[a].in)
        return -1.0; /* onto the departure runway, never over it */
    if (rw >= 0 && g->rw[rw].surf == q->dep)
        return g->v[b].in == rw ? 0.0 : -1.0;
    return rw >= 0 && g->rw[rw].surf != q->on_rw ? onto_runway(q) : 0.0;
}

/* Back along the runway that it rolls along: nobody turns round there after a landing. */
static int rolls_back(const search *q, int surf, double h) { return surf == q->rolls && fabs(sbx_angle(q->rolls_h, h)) > 90.0; }

/* One step along the surface of v. Over a short piece it has not turned all the way yet: so three corners close to each other
 * count as the turn round that they are. */
static void along(const sbr *g, search *q, uint32_t v, int dir, double d, double h, int seeded, uint32_t from, uint32_t via)
{
    const place *s = &g->s[g->v[v].surf];
    uint32_t w;
    double more, to, ft;
    if (dir == FORTH ? v + 1u >= s->first + s->n : v <= s->first)
        return;
    w = dir == FORTH ? v + 1u : v - 1u;
    more = beyond_length(g, q, v, w);
    if (more < 0.0)
        return;
    to = dir == FORTH ? g->v[v].dir : sbx_norm360(g->v[w].dir + 180.0);
    if (rolls_back(q, (int)g->v[v].surf, to))
        return;
    ft = dist(g->v[v].p, g->v[w].p);
    if (h >= 0.0) {
        double turn = sbx_angle(h, to);
        more += turn_cost(q->k, turn);
        to = ft < TURN_FT ? sbx_norm360(h + turn * ft / TURN_FT) : to;
    }
    if (((unsigned)q->trod[v < w ? v : w] >> !dir & 1u) != 0u)
        more += AGAIN * ft;
    reach(q, w, dir, d + more + per_foot(g, q, (int)g->v[v].surf) * ft, to, seeded, from, via);
}

/* How far a place on a runway is from the end where it takes off, along it. */
static double used(const sbr *g, const search *q, sbv_xy p)
{
    const place *s = &g->s[q->dep];
    sbv_xy a = g->v[q->end ? s->first + s->n - 1u : s->first].p, b = g->v[q->end ? s->first : s->first + s->n - 1u].p;
    double len = fmax(1.0, dist(a, b));
    return ((p.x - a.x) * (b.x - a.x) + (p.y - a.y) * (b.y - a.y)) / len;
}

/* From everything that a place at v can go on to, moving in direction h: other surfaces, and along its own if `both`. */
static void onward(const sbr *g, search *q, uint32_t v, double d, double h, int both, int seeded, uint32_t from)
{
    uint32_t i;
    if (both) {
        along(g, q, v, FORTH, d, h, seeded, from, NONE);
        along(g, q, v, BACK, d, h, seeded, from, NONE);
    }
    for (i = 0; i < g->v[v].njoin; i++) {
        uint32_t w = g->join[g->v[v].join + i];
        int f = (int)g->v[w].surf, group = g->s[g->v[v].surf].group;
        double c = d + 2.0 * dist(g->v[v].p, g->v[w].p) + 1.0, more;
        if (f == q->dep) {
            c += FULL_COST * fmax(0.0, used(g, q, g->v[w].p));
            if ((q->only < 0 || q->only == group) && c < q->last.d) {
                q->last.d = c;
                q->last.h = h;
                q->last.from = from;
                q->last.via = w;
                q->last.seeded = seeded;
            }
            continue;
        }
        more = beyond_length(g, q, v, w);
        if (more < 0.0)
            continue;
        c += more + (g->s[f].group != group ? q->k->name : 0.0);
        reach(q, w, OVER, c, h, seeded, from, NONE);
        along(g, q, w, FORTH, c, h, seeded, from, w);
        along(g, q, w, BACK, c, h, seeded, from, w);
    }
}

static void run(const sbr *g, search *q)
{
    while (q->n > 0 && !q->bad) {
        heapent e = pop(q);
        spot s = q->v[e.i];
        uint32_t v = e.i / WAYS_IN;
        int dir = (int)(e.i % WAYS_IN);
        if (e.d > s.d)
            continue;
        if (e.d > q->limit || (q->dep >= 0 && e.d >= q->last.d))
            break;
        if (dir != OVER) { /* what came over has gone on already */
            along(g, q, v, dir, s.d, s.h, 0, e.i, NONE);
            along(g, q, v, !dir, s.d + q->k->round, -1.0, 0, e.i, NONE);
        }
        onward(g, q, v, s.d, s.h, 0, 0, e.i);
    }
}

/* Ready for seeds. 0, or -1: no memory. */
static int search_begin(const sbr *g, search *q, const costs *k, int dep, int end)
{
    size_t i, n = (size_t)g->nv * WAYS_IN;
    if (q->v == NULL && (q->v = malloc((n + 1u) * sizeof *q->v)) == NULL)
        return -1;
    if (q->trod == NULL && (q->trod = malloc((size_t)g->nv + 1u)) == NULL)
        return -1;
    memset(q->trod, 0, (size_t)g->nv + 1u);
    for (i = 0; i < n; i++)
        q->v[i].d = NEVER;
    q->last.d = NEVER;
    q->n = q->nseed = 0;
    q->bad = 0;
    q->k = k;
    q->limit = NEVER;
    q->on_rw = q->rolls = -1;
    q->round = ROUND_COST;
    q->dep = dep;
    q->end = end;
    q->only = -1;
    q->push = 0;
    q->no = 0;
    return 0;
}

static void search_free(search *q)
{
    free(q->v);
    free(q->trod);
    free(q->h);
    free(q->seed);
    memset(q, 0, sizeof *q);
}

/* start: where the aircraft stands, or a point beside the taxiways: there it can turn round. */
static void plant(const sbr *g, search *q, const seed *at, int start)
{
    uint32_t no = (uint32_t)q->nseed, k;
    if (q->nseed == q->capseed) {
        size_t cap = q->capseed ? 2u * q->capseed : 64u;
        seed *s = realloc(q->seed, cap * sizeof *s);
        if (s == NULL) {
            q->bad = 1;
            return;
        }
        q->seed = s;
        q->capseed = cap;
    }
    q->seed[q->nseed++] = *at;
    if (at->surf == q->dep) { /* it is there */
        if (at->cost < q->last.d) {
            q->last.d = at->cost;
            q->last.h = at->h;
            q->last.from = no;
            q->last.via = NONE;
            q->last.seeded = 1;
        }
        return;
    }
    if (at->v != NONE) {
        onward(g, q, at->v, at->cost, at->h, 1, 1, no);
        return;
    }
    for (k = 0; k < 2u; k++) {
        uint32_t v = at->seg + k;
        double to = k ? g->v[at->seg].dir : sbx_norm360(g->v[at->seg].dir + 180.0), ft = dist(at->p, g->v[v].p), more = 0.0;
        int rw = enters_from(g, at->p, v, 0);
        if (rolls_back(q, at->surf, to))
            continue;
        if (at->h >= 0.0 && ft > 1.0)
            more = !start ? turn_cost(q->k, sbx_angle(at->h, to)) : fabs(sbx_angle(at->h, to)) > 100.0 ? q->round : 0.0;
        if (rw >= 0 && g->rw[rw].surf != q->on_rw && g->rw[rw].surf != q->dep)
            more += onto_runway(q);
        reach(q, v, k ? FORTH : BACK, at->cost + more + per_foot(g, q, at->surf) * ft, to, 1, no, NONE);
    }
}

/* The nearest place on a taxiway or runway of that name (a group), or on any taxiway (-1). off NEVER: none. */
static foot nearest(const sbr *g, int group, sbv_xy p)
{
    foot f;
    size_t i;
    uint32_t k;
    double t;
    memset(&f, 0, sizeof f);
    f.p = p;
    f.off = NEVER;
    for (i = 0; i < g->ns; i++) {
        const place *s = &g->s[i];
        if (group >= 0 ? s->group != group || !is_way(s) : s->kind != SBX_TAXIWAY)
            continue;
        for (k = s->first; k + 1u < s->first + s->n; k++) {
            double d = sbv_dist(p, g->v[k].p, g->v[k + 1u].p, &t);
            if (d < f.off) {
                f.off = d;
                f.surf = (int)i;
                f.seg = k;
                f.p = between(g->v[k].p, g->v[k + 1u].p, t);
            }
        }
    }
    return f;
}

/* The taxiways around p: every piece not much farther than the nearest one. stand: the heading of who stands or
 * will stand there, < 0 when that says nothing. */
static size_t feet_around(const sbr *g, sbv_xy p, double stand, foot *out)
{
    foot one = nearest(g, -1, p);
    size_t i, n = 0;
    uint32_t k;
    double t;
    if (one.off > 4000.0)
        return 0;
    for (i = 0; i < g->ns; i++)
        for (k = g->s[i].first; g->s[i].kind == SBX_TAXIWAY && k + 1u < g->s[i].first + g->s[i].n && n < FEET_MAX; k++) {
            foot *f = &out[n];
            memset(f, 0, sizeof *f);
            f->off = sbv_dist(p, g->v[k].p, g->v[k + 1u].p, &t);
            if (f->off > one.off + 300.0)
                continue;
            f->surf = (int)i;
            f->seg = k;
            f->p = between(g->v[k].p, g->v[k + 1u].p, t);
            f->cost = off_cost(f->off);
            if (stand >= 0.0 && f->off > 40.0 && fabs(sbx_angle(stand, bearing(p, f->p))) < 75.0)
                f->cost += FRONT_COST;
            if (crossed(g, p, f->p) >= 0)
                f->cost += CLICK.runway;
            n++;
        }
    return n;
}

/* Where to leave the piece from point k on for a stand with a heading, as the planner does it. An aircraft gets into it along
 * the line that comes from behind it, so that is where this line crosses the piece. A taxiway that ends or turns away before the
 * line: straight on from there. Else the place that is nearest to the line and to the stand. */
static foot stand_foot(const sbr *g, sbv_xy p, double h, int surf, uint32_t k)
{
    const place *s = &g->s[surf];
    sbv_xy a = g->v[k].p, b = g->v[k + 1u].p, n;
    double len = dist(a, b), course = g->v[k].dir, back[2], side[2], try[4], best = NEVER;
    int i, dir;
    foot f;
    memset(&f, 0, sizeof f);
    f.surf = surf;
    f.seg = k;
    n.x = sin(h * 3.14159265358979323846 / 180.0);
    n.y = cos(h * 3.14159265358979323846 / 180.0);
    back[0] = -((a.x - p.x) * n.x + (a.y - p.y) * n.y); /* behind the stand */
    back[1] = -((b.x - p.x) * n.x + (b.y - p.y) * n.y);
    side[0] = (a.x - p.x) * n.y - (a.y - p.y) * n.x; /* beside the line */
    side[1] = (b.x - p.x) * n.y - (b.y - p.y) * n.x;
    try[0] = side[0] * side[1] < 0.0 ? side[0] / (side[0] - side[1]) : 0.0; /* on the line */
    try[1] = 0.0;
    try[2] = 1.0;
    try[3] = back[0] * back[1] < 0.0 ? back[0] / (back[0] - back[1]) : 0.0; /* right beside the stand */
    for (i = 0; i < 4 && !(i > 0 && f.led); i++) {
        double u = back[0] + try[i] * (back[1] - back[0]), w = fabs(side[0] + try[i] * (side[1] - side[0]));
        if (fabs(u) + ASIDE_COST * w >= best)
            continue;
        best = fabs(u) + ASIDE_COST * w;
        f.off = fabs(u) + w;
        f.p = between(a, b, try[i]);
        f.led = u > 0.0 && w < 3.0;
        f.lead.x = f.led ? p.x - u * n.x : f.p.x;
        f.lead.y = f.led ? p.y - u * n.y : f.p.y;
    }
    for (dir = FORTH; dir <= BACK; dir++)
        f.turn[dir] = turn_cost(&CLICK, sbx_angle(dir == FORTH ? course : course + 180.0, h));
    if (!f.led && len > 1.0 && fabs(side[0] - side[1]) > 0.05 * len) {
        double at = side[0] / (side[0] - side[1]), u = back[0] + at * (back[1] - back[0]), on = at > 1.0 ? (at - 1.0) * len : -at * len;
        int last = at > 1.0 ? k + 2u == s->first + s->n || fabs(sbx_angle(g->v[k].dir, g->v[k + 1u].dir)) > 30.0
                            : k == s->first || fabs(sbx_angle(g->v[k - 1u].dir, g->v[k].dir)) > 30.0;
        if (last && u > 0.0 && on > 0.0 && on < STRAIGHT_ON && u + on < best) {
            f.led = 1;
            f.off = u + on;
            f.p = at > 1.0 ? b : a;
            f.lead.x = p.x - u * n.x;
            f.lead.y = p.y - u * n.y;
            f.turn[at > 1.0 ? BACK : FORTH] = CLICK.round + ROUND_COST;
        }
    }
    return f;
}

/* Other stands that it would pass over from a to stand p. */
static int stands_between(const sbr *g, sbv_xy a, sbv_xy p)
{
    size_t i;
    double u;
    int n = 0;
    for (i = 0; i < g->ns; i++)
        n += g->s[i].kind == SBX_PARKING && g->s[i].n > 0 && dist(g->v[g->s[i].first].p, p) > SAME_STAND &&
             sbv_dist(g->v[g->s[i].first].p, a, p, &u) < OVER_STAND;
    return n;
}

/* The places where the way to a stand with a heading may leave the taxiways: one on each piece that is not much farther from it
 * than the best one. The cheapest ones, when they are many. */
static size_t stand_feet(const sbr *g, sbv_xy p, double h, foot *out)
{
    double led = 4000.0, near_by = 4000.0, front = 4000.0, reach = 4000.0; /* the best one with that line, of the others, in front */
    size_t i, n = 0, m;
    uint32_t k;
    int again;
    for (again = 0; again < 2; again++) {
        for (i = 0; i < g->ns; i++)
            for (k = g->s[i].first; g->s[i].kind == SBX_TAXIWAY && k + 1u < g->s[i].first + g->s[i].n; k++) {
                foot f;
                double u;
                int ahead;
                if (sbv_dist(p, g->v[k].p, g->v[k + 1u].p, &u) > reach)
                    continue; /* no place on it can be good enough */
                f = stand_foot(g, p, h, (int)i, k);
                ahead = f.off > 40.0 && fabs(sbx_angle(h, bearing(p, f.p))) < 75.0;
                if (!again) { /* how far the best one is */
                    if (f.led)
                        reach = led = fmin(led, f.off);
                    else if (!ahead)
                        near_by = fmin(near_by, f.off);
                    else
                        front = fmin(front, f.off);
                    continue;
                }
                if (f.off > reach)
                    continue;
                f.cost = off_cost(f.off) + OTHERS_COST * stands_between(g, f.lead, p);
                if (!f.led)
                    f.cost += ahead ? NOSE_COST : NOT_LED_COST;
                if (crossed(g, p, f.p) >= 0)
                    f.cost += CLICK.runway;
                if (n < FEET_MAX)
                    out[n++] = f;
                else {
                    for (m = 0, u = f.cost; m < n; m++) /* the dearest one goes */
                        if (out[m].cost > u) {
                            foot t = out[m];
                            out[m] = f;
                            f = t;
                            u = f.cost;
                        }
                }
            }
        reach = led < 4000.0 ? led : near_by < 4000.0 ? near_by : front;
        if (reach >= 4000.0)
            break;
        reach += 300.0;
    }
    return n;
}

/* ---- a way ------------------------------------------------------------------------------ */

typedef struct {
    int refs;              /* so many states have it. It does not change */
    sbr_place at;
    track t;               /* all of the way up to there */
    int nguide;            /* > 0: it was drawn, by these places */
    struct { int surf; sbx_pt at; } guide[GUIDES];
} step;

typedef struct {
    int nosed;             /* pushed back: the nose points that way at the end. 0: as it comes there */
    double nose;           /* true */
    int onto;              /* no place was clicked yet: that taxiway, or -1 */
    int n;
    step *s[SBR_STEPS];
    int nhold;
    char hold[SBR_HOLDS][SBX_NAME_MAX + 1];
    char head[200];        /* names written by hand that it goes on from, "" */
    char said[SBX_LINE_MAX + 1]; /* all of it as a command */
    int exact;
    unsigned begun;        /* its tracks begin where all did when this was sbr_way.begun */
} state;

struct sbr_way {
    sbr_who who;
    char type[8], on[SBX_NAME_MAX + 1], then_on[SBX_NAME_MAX + 1];
    int late;              /* it is too fast for this route, and leaves the runway by itself: the way begins at who.then */
    unsigned begun;        /* another number each time the way begins somewhere else */
    state now, past[PAST];
    int npast;
    track start;           /* where all of it begins: the aircraft, or the way of start_head */
    char start_head[200];
    search q;
    unsigned long no;
    int pen, pen_n;        /* it is being drawn; -1: instead of the way there is */
    track draw, next;
    struct guess { track t; double cost; } guess[2][GUESSES];
    int nguess, side;      /* so many in guess[side], the best one first */
    sbv_xy pen_at;
    double pen_ft;         /* the mouse went so far since it was last near a taxiway */
    track try, line;
    sbx_pt *pt;
    size_t cap;
    char why[200];         /* why the last command was refused that was tried */
    char stood[SBX_LINE_MAX + 1]; /* a push back: where it stands and faces at the end of this line */
    sbv_xy stands;
    double faces;
};

static const track nothing;

static void step_drop(step *s)
{
    if (s != NULL && --s->refs == 0) {
        track_free(&s->t);
        free(s);
    }
}

static void state_drop(state *s)
{
    int i;
    for (i = 0; i < s->n; i++)
        step_drop(s->s[i]);
    memset(s, 0, sizeof *s);
}

/* The first n steps of another one, and all else. */
static void state_copy(state *to, const state *from, int n)
{
    int i;
    *to = *from;
    to->n = n;
    for (i = 0; i < SBR_STEPS; i++) {
        if (i >= n)
            to->s[i] = NULL;
        else
            to->s[i]->refs++;
    }
}

static int kind_of(const sbr *g, const sbr_place *p) { return p->surface == SBR_POINT ? SBR_POINT : g->s[p->surface].kind; }

static const char *last_word(const char *z) { return strrchr(z, ' ') != NULL ? strrchr(z, ' ') + 1 : z; }

static int named(const place *s, const char *name) { return same(s->name, name) || (s->name2[0] != '\0' && same(s->name2, name)); }

static int runway_of(const sbr *g, const char *name)
{
    size_t i;
    while (name[0] == '0' && name[1] != '\0') /* "09L" is 9L in the airport */
        name++;
    for (i = 0; i < g->ns; i++)
        if (g->s[i].kind == SBX_RUNWAY && named(&g->s[i], name))
            return (int)i;
    return -1;
}

int sbr_is_point(const char *word, size_t n, sbx_pt *at)
{
    const char *cut = memchr(word, '/', n);
    return cut != NULL && memchr(word, '.', n) != NULL && slice_to_double(slice_make(word, (size_t)(cut - word)), &at->lat) == 0 &&
           slice_to_double(slice_make(cut + 1, n - (size_t)(cut + 1 - word)), &at->lon) == 0 && fabs(at->lat) <= 89.0 &&
           fabs(at->lon) <= 180.0;
}

const char *sbr_path(const sbr_who *who, const char *path)
{
    size_t n, i;
    path += strspn(path, " ");
    n = strcspn(path, " ");
    for (i = 0; i < n && low(path[i]) == low(who->exit[i]); i++) {}
    if (n == 0 || i < n || who->exit[n] != '\0' || path[n + strspn(path + n, " ")] == '\0' || same(who->ac.on, who->exit))
        return path;
    return path + n + strspn(path + n, " ");
}

/* Where the drawn way begins. */
static sbx_pt begins(const struct sbr_way *x)
{
    return !x->who.rolls ? x->who.ac.from : x->late ? x->who.then.from : x->who.ahead;
}

/* The aircraft as it is there. */
static const sbx_route_ac *begins_as(const struct sbr_way *x) { return x->late ? &x->who.then : &x->who.ac; }

/* The planner's way, from where the drawn one begins: which of its points comes next. */
static size_t next_pt(const sbr *g, const struct sbr_way *x, const sbx_route *r)
{
    sbv_xy at = sbv_to(&g->pl, begins(x));
    double best = END_FT, u;
    size_t i, is = 1;
    for (i = 1; x->who.rolls && i < r->npt; i++) {
        double d = sbv_dist(at, sbv_to(&g->pl, r->pt[i - 1u]), sbv_to(&g->pl, r->pt[i]), &u);
        if (d < best) {
            best = d;
            is = i;
        }
    }
    return is;
}

/* Where a way begins that has these names at its front already. */
static const track *start_of(const sbr *g, struct sbr_way *x, const char *head)
{
    const char *last = last_word(head);
    sbx_route r;
    char err[200];
    sbx_pt at;
    size_t i;
    if (x->start.n > 0 && strcmp(x->start_head, head) == 0)
        return &x->start;
    track_begin(&x->start, &nothing, 0);
    track_add(&x->start, sbv_to(&g->pl, begins(x)), NONE, NONE, BESIDE);
    if (head[0] != '\0' && !x->who.push && sbr_plan(g, &x->who, head, &r, err, sizeof err) == 0) {
        for (i = next_pt(g, x, &r); i < r.npt; i++)
            track_add(&x->start, sbv_to(&g->pl, r.pt[i]), NONE, NONE, TYPED);
        sbx_route_free(&r);
    }
    if (sbr_is_point(last, strlen(last), &at))
        track_add(&x->start, sbv_to(&g->pl, at), NONE, NONE, TYPED)->must = 1;
    memcpy(x->start_head, head, sizeof x->start_head);
    x->start.no = ++x->no;
    return &x->start;
}

/* What the next step goes on from; *n: how many steps stay. Where it goes to in the end is no place on the way. */
static const track *base_of(const sbr *g, struct sbr_way *x, const state *st, int *n)
{
    *n = st->n;
    while (*n > 0 && (kind_of(g, &st->s[*n - 1]->at) == SBX_RUNWAY || kind_of(g, &st->s[*n - 1]->at) == SBX_PARKING))
        (*n)--;
    return *n > 0 ? &st->s[*n - 1]->t : start_of(g, x, st->head);
}

/* ---- where a search begins -------------------------------------------------------------- */

static seed seed_at(sbv_xy p, int surf, uint32_t seg, int came, double h, double cost, size_t cut)
{
    seed s;
    s.p = p;
    s.v = NONE;
    s.seg = seg;
    s.surf = surf;
    s.came = came;
    s.h = h;
    s.cost = cost;
    s.cut = cut;
    return s;
}

/* From a place beside the taxiways. */
static void seed_around(const sbr *g, search *q, sbv_xy p, double stand, double h, double cost, size_t cut)
{
    foot f[FEET_MAX];
    size_t i, n = feet_around(g, p, stand, f);
    for (i = 0; i < n; i++) {
        seed s = seed_at(f[i].p, f[i].surf, f[i].seg, f[i].off < 3.0 ? f[i].surf : BESIDE, h, cost + f[i].cost, cut);
        plant(g, q, &s, 1);
    }
}

/* From the aircraft. */
static void seed_start(const sbr *g, const struct sbr_way *x, search *q, double cost)
{
    const sbx_type *t = sbx_type_like(x->type, 'J', 'L');
    sbv_xy me = sbv_to(&g->pl, begins(x));
    const sbx_route_ac *as = begins_as(x);
    double h = as->hdg_true >= 0.0 ? sbx_norm360(sbv_heading(&g->pl, as->from, as->hdg_true)) : -1.0;
    foot best;
    size_t i;
    int stand = 0;
    memset(&best, 0, sizeof best);
    best.off = 200.0;
    q->push = x->who.push;
    if (q->push && as->parked && h >= 0.0) { /* out along the line behind it, tail first */
        foot f[FEET_MAX];
        size_t n = stand_feet(g, me, h, f);
        for (i = 0; i < n; i++) {
            double out = dist(me, f[i].lead);
            seed s = seed_at(f[i].p, f[i].surf, f[i].seg, BESIDE, sbx_norm360(h + 180.0), cost + f[i].cost, 1);
            if (f[i].led && dist(f[i].lead, f[i].p) > 50.0)
                s.cost += NOT_LED_COST; /* no way beyond the end of a taxiway */
            else if (f[i].led)
                s.cost += out - off_cost(f[i].off) + FAR_OFF_COST * fmax(0.0, out - LINE_MOST);
            plant(g, q, &s, 0);
        }
        return;
    }
    h = q->push && h >= 0.0 ? sbx_norm360(h + 180.0) : h; /* it moves that way */
    for (i = 0; i < g->ns && !as->parked && as->on != NULL && as->on[0] != '\0'; i++) /* what it is on, if that is known */
        if (is_way(&g->s[i]) && g->s[i].group == (int)i && named(&g->s[i], as->on)) {
            foot f = nearest(g, (int)i, me);
            best = f.off < best.off ? f : best;
        }
    if (best.off < 200.0) {
        seed s = seed_at(best.p, best.surf, best.seg, best.off < 3.0 ? best.surf : BESIDE, h, cost, 1);
        q->on_rw = g->s[best.surf].kind == SBX_RUNWAY ? best.surf : -1;
        q->rolls = x->who.rolls && !x->late ? q->on_rw : -1;
        q->rolls_h = h;
        q->round = ROUND_COST + WIDE_COST * fmax(0.0, 2.0 * (10.0 + 0.38 * t->length_ft) - 75.0); /* the circle it needs */
        plant(g, q, &s, 1);
        return;
    }
    for (i = 0; i < g->ns && !stand; i++)
        stand = g->s[i].kind == SBX_PARKING && g->s[i].n > 0 && dist(me, g->v[g->s[i].first].p) < 60.0;
    seed_around(g, q, me, stand && (t->engine == 'J' || t->engine == 'T') && t->weight != 'S' ? h : -1.0, -1.0, cost, 1);
}

/* From the way of a line written by hand: wherever it is on what was named last. per: what a foot of it costs that it leaves
 * out, 0: a foot that it goes counts as any other. */
static void seed_typed(const sbr *g, const char *name, search *q, const track *t, size_t upto, double cost, double per)
{
    uint32_t v;
    double all = 0.0;
    size_t i, had = q->nseed;
    int lost;
    for (i = 1; i <= upto; i++)
        all += dist(t->c[i - 1u].p, t->c[i].p);
    for (v = 0; v < g->nv; v++) {
        double best = 70.0, at = 0.0, s = 0.0, h = -1.0, u;
        size_t cut = 0;
        if (!is_way(&g->s[g->v[v].surf]) || !named(&g->s[g->v[v].surf], name))
            continue;
        for (i = 1; i <= upto; i++) {
            double len = dist(t->c[i - 1u].p, t->c[i].p), d = sbv_dist(g->v[v].p, t->c[i - 1u].p, t->c[i].p, &u);
            if (d < best && len > 0.5) {
                best = d;
                at = s + u * len;
                cut = i;
                h = bearing(t->c[i - 1u].p, t->c[i].p);
            }
            s += len;
        }
        if (cut > 0) {
            seed z = seed_at(g->v[v].p, (int)g->v[v].surf, NONE, TYPED, h, per > 0.0 ? cost + per * (all - at) : cost + at, cut);
            z.v = v;
            plant(g, q, &z, 0);
        }
    }
    lost = q->nseed == had;
    for (v = 0; v < g->nv && lost; v++) /* nobody knows how it gets there: it can be anywhere */
        if (is_way(&g->s[g->v[v].surf]) && named(&g->s[g->v[v].surf], name)) {
            seed z = seed_at(g->v[v].p, (int)g->v[v].surf, NONE, TYPED, -1.0, cost, upto + 1u);
            z.v = v;
            plant(g, q, &z, 0);
        }
}

/* From the end of a track; and from places before it, no more than `within` feet, which leaves out what comes after them:
 * along the taxiway it is on; with `leave` also from before that, where it was only on its way there, back to the place that
 * was clicked before; along all of it when it is drawn. */
static void seed_track(const sbr *g, const struct sbr_way *x, search *q, const track *t, const char *head, int leave, double within)
{
    int draw = q->k == &DRAW, group = -1;
    size_t i = t->n - 1u, j;
    double back = 0.0, entry = -1.0;
    for (j = 1; j <= i; j++) {
        const corner *a = &t->c[j - 1u], *b = &t->c[j];
        uint32_t v = b->v != NONE ? b->v : b->seg, u = a->v != NONE ? a->v : a->seg;
        if (b->surf < 0 || v == NONE || u == NONE || g->v[u].surf != g->v[v].surf)
            continue;
        if (b->v == NONE || a->v == NONE) { /* a part of one piece */
            const uint32_t w = b->v == NONE ? v : u;
            q->trod[w] |= (unsigned char)(1u << (fabs(sbx_angle(bearing(a->p, b->p), g->v[w].dir)) < 90.0 ? FORTH : BACK));
        } else if (u + 1u == v)
            q->trod[u] |= 1u << FORTH;
        else if (v + 1u == u)
            q->trod[v] |= 1u << BACK;
    }
    for (j = i;; j--) {
        const corner *c = &t->c[j];
        double cost = 0.0;
        if (j < i)
            cost = q->k->back0 + (entry < 0.0 ? q->k->back * back : q->k->back * entry + q->k->leave + LEAVE * (back - entry));
        if (back > within)
            return;
        if (j == 0) {
            seed_start(g, x, q, cost);
            return;
        }
        if (c->must) {
            seed_around(g, q, c->p, -1.0, heading_at(t, j), cost, j + 1u);
            if (!draw)
                return;
        } else if (c->surf == TYPED) {
            seed_typed(g, last_word(head), q, t, j, cost, draw ? q->k->back : 0.0);
            return;
        } else if (c->surf >= 0 && (c->v != NONE || c->seg != NONE)) {
            seed s = seed_at(c->p, c->surf, c->seg, c->surf, heading_at(t, j), cost, j + 1u);
            group = group < 0 ? g->s[c->surf].group : group;
            if (!draw && entry < 0.0 && g->s[c->surf].group != group) {
                if (!leave)
                    return;
                entry = back;
                s.cost += q->k->leave;
            }
            s.v = c->v;
            plant(g, q, &s, 0);
            if (!draw && j < i && c->v == NONE)
                return;
        } else if (!draw && c->surf == BESIDE && j == 1u) { /* the first taxiway: it can go the other way along that from the start */
            seed_start(g, x, q, cost);
            return;
        }
        back += dist(t->c[j - 1u].p, c->p);
    }
}

/* ---- where it ends ---------------------------------------------------------------------- */

typedef struct {
    double d;
    uint32_t i;            /* a place in the search beyond it */
    foot f;
} goal;

/* Is that place the cheapest yet? It lies between two points: on the way to either. */
static void look(const sbr *g, const search *q, const foot *f, double more, goal *best)
{
    int dir;
    for (dir = FORTH; dir <= BACK; dir++) {
        uint32_t v = f->seg + (dir == FORTH ? 1u : 0u), i = v * WAYS_IN + (uint32_t)dir;
        const spot *s = &q->v[i];
        double left = dist(f->p, g->v[v].p), cost;
        int rw;
        if (s->d >= NEVER)
            continue;
        if (s->seeded && s->via == NONE && dist(q->seed[s->from].p, g->v[v].p) < left - 0.01)
            continue; /* it begins beyond it */
        cost = s->d - per_foot(g, q, f->surf) * left + more + f->turn[dir];
        if (cost >= best->d)
            continue;
        rw = enters_from(g, f->p, v, 0); /* it does not get as far as that point, nor onto a runway between */
        cost -= rw >= 0 && g->rw[rw].surf != q->on_rw ? onto_runway(q) : 0.0;
        rw = enters_from(g, f->p, dir == FORTH ? v - 1u : v + 1u, 1);
        cost += rw >= 0 && g->rw[rw].surf != q->on_rw ? onto_runway(q) : 0.0;
        if (cost < best->d) {
            best->d = cost;
            best->i = i;
            best->f = *f;
        }
    }
}

/* The point of the airport that this place is, or NONE. */
static uint32_t point_at(const sbr *g, const foot *f)
{
    return dist(f->p, g->v[f->seg].p) < 1.0 ? f->seg : dist(f->p, g->v[f->seg + 1u].p) < 1.0 ? f->seg + 1u : NONE;
}

/* The track that the search found. i: the place in it where that ends, and f in front of that; or NONE: onto the runway. */
static size_t trace(const sbr *g, const search *q, const track *base, uint32_t i, const foot *f, track *out)
{
    const spot *s = i == NONE ? &q->last : &q->v[i];
    const seed *b;
    track r;
    size_t k;
    memset(&r, 0, sizeof r);
    for (;;) {
        uint32_t v = i == NONE ? NONE : i / WAYS_IN;
        if (f != NULL)
            track_add(&r, f->p, point_at(g, f), f->seg, f->surf);
        else if (v != NONE)
            track_add(&r, g->v[v].p, v, NONE, (int)g->v[v].surf);
        f = NULL;
        if (s->via != NONE && s->via != v)
            track_add(&r, g->v[s->via].p, s->via, NONE, (int)g->v[s->via].surf);
        if (s->seeded || r.bad)
            break;
        i = s->from;
        s = &q->v[i];
    }
    b = &q->seed[s->seeded ? s->from : 0];
    track_begin(out, base, b->cut);
    if (out->n == 0 || dist(out->c[out->n - 1u].p, b->p) > 0.5)
        track_add(out, b->p, b->v, b->seg, b->came);
    for (k = r.n; k-- > 0;)
        track_add(out, r.c[k].p, r.c[k].v, r.c[k].seg, r.c[k].surf);
    out->bad |= r.bad;
    track_free(&r);
    return b->cut;
}

/* The last piece of a track that a place is on: its second corner, or 0. *back: from there to the end. */
static size_t on_track(const track *t, sbv_xy p, double within, double *back)
{
    size_t i;
    double all = 0.0, u;
    for (i = t->n; i-- > 1u;) {
        double len = dist(t->c[i - 1u].p, t->c[i].p);
        if (t->c[i].surf != BESIDE && sbv_dist(p, t->c[i - 1u].p, t->c[i].p, &u) <= within) {
            *back = all + (1.0 - u) * len;
            return i;
        }
        all += len;
    }
    return 0;
}

/* It ends there, on the piece before corner i. */
static size_t shorten(const sbr *g, const track *t, size_t i, const foot *f, track *out)
{
    int surf = t->c[i].surf;
    while (i > 1u && t->c[i - 1u].surf == surf && dist(t->c[i - 1u].p, f->p) < 5.0) /* never a foot back */
        i--;
    track_begin(out, t, i);
    track_add(out, f->p, surf == TYPED ? NONE : point_at(g, f), surf == TYPED ? NONE : f->seg, surf == TYPED ? TYPED : f->surf);
    return i;
}

/* So many feet of its end go away, as far as they are new. */
static void cut_back(const sbr *g, track *t, size_t keep, double ft)
{
    while (t->n > keep + 1u && t->n > 1u && t->c[t->n - 1u].surf >= 0) {
        corner *c = &t->c[t->n - 1u];
        double len = dist(c[-1].p, c->p);
        if (len > ft) {
            foot f = nearest(g, g->s[c->surf].group, between(c->p, c[-1].p, ft / len));
            c->p = f.p;
            c->v = NONE;
            c->seg = f.seg;
            return;
        }
        ft -= len;
        t->n--;
    }
}

/* Which end of the runway is meant by a click there. */
static int end_of(const sbr *g, const sbr_place *to)
{
    const place *s = &g->s[to->surface];
    sbv_xy p = sbv_to(&g->pl, to->at);
    return dist(p, g->v[s->first].p) > dist(p, g->v[s->first + s->n - 1u].p);
}

static int meets(const sbr *g, int group, int surf)
{
    uint32_t v, i;
    for (v = g->s[surf].first; v < g->s[surf].first + g->s[surf].n; v++)
        for (i = 0; i < g->v[v].njoin; i++)
            if (g->s[g->v[g->join[g->v[v].join + i]].surf].group == group)
                return 1;
    return 0;
}

/* The way from the end of a track to a place, as a pilot would taxi. *cut: so many corners of the track stay.
 * 0, or -1: there is none. */
static int extend(const sbr *g, struct sbr_way *x, const track *base, const char *head, const sbr_place *to, const costs *k, track *out,
                  size_t *cut)
{
    search *q = &x->q;
    int kind = kind_of(g, to), dep = kind == SBX_RUNWAY ? to->surface : -1, end = dep >= 0 ? end_of(g, to) : 0, only = -1;
    sbv_xy p = sbv_to(&g->pl, to->at);
    foot f[FEET_MAX];
    size_t i, n = 0;
    goal best;
    double back;
    *cut = base->n;
    best.d = NEVER;
    if (kind == SBR_POINT) {
        track_begin(out, base, base->n);
        track_add(out, p, NONE, NONE, BESIDE)->must = 1;
        goto done;
    }
    if (g->s[to->surface].n == 0 || (dep >= 0 && !is_way(&g->s[dep])))
        return -1;
    if (kind == SBX_TAXIWAY || kind == SBX_HOLD) {
        f[0] = nearest(g, kind == SBX_TAXIWAY ? g->s[to->surface].group : -1, p);
        if (f[0].off > 200.0)
            return -1;
        i = k == &CLICK ? on_track(base, f[0].p, 8.0, &back) : 0;
        if (i > 0) { /* it is on the way already: no farther than there */
            *cut = shorten(g, base, i, &f[0], out);
            goto hold;
        }
        p = f[0].p;
        for (i = 0; i < g->ns && n < FEET_MAX; i++) { /* taxiways can lie on each other */
            uint32_t s;
            for (s = g->s[i].first; g->s[i].kind == SBX_TAXIWAY && s + 1u < g->s[i].first + g->s[i].n && n < FEET_MAX; s++) {
                double u;
                memset(&f[n], 0, sizeof f[n]);
                f[n].off = sbv_dist(p, g->v[s].p, g->v[s + 1u].p, &u);
                if (f[n].off > 12.0)
                    continue;
                f[n].p = between(g->v[s].p, g->v[s + 1u].p, u);
                f[n].surf = (int)i;
                f[n].seg = s;
                f[n++].cost = 0.0;
            }
        }
    } else if (kind == SBX_PARKING) {
        p = g->v[g->s[to->surface].first].p;
        if (base->n == 1u && x->who.ac.parked && dist(base->c[0].p, p) < 500.0) { /* from one stand to the next */
            track_begin(out, base, 1);
            track_add(out, p, NONE, NONE, BESIDE);
            goto done;
        }
        n = g->s[to->surface].heading >= 0.0 ? stand_feet(g, p, g->s[to->surface].heading, f) : feet_around(g, p, -1.0, f);
    }
    if (dep >= 0 && base != &x->start && base->c[base->n - 1u].surf >= 0 && meets(g, g->s[base->c[base->n - 1u].surf].group, dep))
        only = g->s[base->c[base->n - 1u].surf].group; /* the taxiway clicked right before is where it enters the runway */
    if (base->no == 0 || q->no != base->no || q->for_dep != dep || q->for_end != end || q->k != k) {
        for (;;) {
            if (search_begin(g, q, k, dep, end) != 0)
                return -1;
            q->only = only;
            seed_track(g, x, q, base, head, only < 0 && !base->drawn, NEVER);
            run(g, q);
            if (dep < 0 || only < 0 || q->last.d < NEVER || q->bad)
                break;
            only = -1;
        }
        q->no = base->no;
        q->for_dep = dep;
        q->for_end = end;
    }
    if (q->bad) {
        q->no = 0;
        return -1;
    }
    if (dep >= 0) {
        if (q->last.d >= NEVER)
            return -1;
        *cut = trace(g, q, base, NONE, NULL, out);
        goto done;
    }
    for (i = 0; i < n; i++)
        look(g, q, &f[i], f[i].cost, &best);
    if (best.d >= (q->push ? WALL / 2.0 : NEVER))
        return -1;
    *cut = trace(g, q, base, best.i, &best.f, out);
    if (kind == SBX_PARKING) {
        if (best.f.led && dist(best.f.p, best.f.lead) > 3.0)
            track_add(out, best.f.lead, NONE, NONE, BESIDE);
        if (dist(out->c[out->n - 1u].p, p) > 0.5)
            track_add(out, p, NONE, NONE, BESIDE);
    }
hold:
    if (kind == SBX_HOLD) /* its nose is there, not its middle */
        cut_back(g, out, *cut, sbx_type_like(x->type, 'J', 'L')->length_ft / 2.0);
done:
    out->no = ++x->no;
    return out->bad ? -1 : 0;
}

/* ---- the command ------------------------------------------------------------------------ */

#define SAMPLE 25.0        /* two ways are compared at places so many feet apart */
#define NEAR_FT 60.0       /* they are the same as long as they are no farther apart */
#define SHARP 100.0        /* degrees */
#define SHARP_FT 170.0
#define NEAR_BY_FT 800.0   /* so near to where it begins, and to a stand, they can differ: it turns round, or into its stand, */
#define ALONG_FT 900.0     /* where the planner's way can be so long; */
#define ROUND_FT 900.0     /* and so much more where it turns round to begin with */
#define KEPT_FT 40.0       /* a place that was clicked is on the way when that is so near to it: */
#define KEEP_FT 60.0       /* then the planner's way passes it there no farther than that */
#define LINE_UP 300.0      /* and so near to a runway: it turns onto that */
#define SHORT_RUN 60.0     /* a taxiway used for less than that is not worth a word */
#define VIAS 6             /* so many points are tried, */
#define VIAS_ALL (VIAS + SBR_STEPS) /* besides those that were clicked */
#define POINT_FT 400.0     /* one more point has to be good for so many feet */
#define RUNS 128

typedef struct {
    int group;             /* the taxiway or runway, or -1: beside them */
    int point;             /* a point that was clicked is at its end */
    double from, to;       /* along the track, in feet */
    sbv_xy end;
} leg;

/* The pieces of a track after what was written by hand, one for each taxiway. */
static size_t legs_of(const sbr *g, const track *t, leg *out)
{
    size_t i, n = 0, first = 1;
    double s = 0.0;
    int fresh = 1;
    for (i = 1; i < t->n; i++)
        first = t->c[i].surf == TYPED ? i + 1u : first;
    for (i = 1; i < t->n; i++) {
        const corner *c = &t->c[i];
        double len = dist(t->c[i - 1u].p, c->p);
        int group = c->surf >= 0 ? g->s[c->surf].group : -1;
        s += len;
        if (i < first)
            continue;
        if (fresh || out[n - 1u].group != group) {
            if (n == RUNS)
                return n;
            out[n].group = group;
            out[n].from = s - len;
            out[n++].point = 0;
        }
        out[n - 1u].to = s;
        out[n - 1u].end = c->p;
        out[n - 1u].point = fresh = c->must;
    }
    return n;
}

typedef struct {
    char z[SBX_LINE_MAX + 1];
    size_t n;
    int full;
} words;

static void word(words *w, const char *before, const char *z)
{
    size_t a = strlen(before), b = strlen(z), i, gap = w->n > 0 && w->z[w->n - 1u] != ' ';
    if (w->n + gap + a + b >= sizeof w->z) {
        w->full = 1;
        return;
    }
    if (gap)
        w->z[w->n++] = ' ';
    memcpy(w->z + w->n, before, a);
    w->n += a;
    for (i = 0; i < b; i++)
        w->z[w->n++] = low(z[i]);
    w->z[w->n] = '\0';
}

static void word_point(const sbr *g, words *w, sbv_xy p)
{
    sbx_pt at = sbv_from(&g->pl, p);
    char z[64];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_fixed(&s, at.lat, 5);
    gm_str_putc(&s, '/');
    gm_str_fixed(&s, at.lon, 5);
    word(w, "", z);
}

static sbv_xy along_track(const track *t, double ft)
{
    size_t i;
    for (i = 1; i < t->n; i++) {
        double len = dist(t->c[i - 1u].p, t->c[i].p);
        if (ft <= len || i + 1u == t->n)
            return between(t->c[i - 1u].p, t->c[i].p, len > 0.0 ? fmax(0.0, fmin(1.0, ft / len)) : 0.0);
        ft -= len;
    }
    return t->c[0].p;
}

typedef struct {
    const track *t;
    const sbr_place *to;   /* what it ends at, NULL: what was written by hand */
    const leg *l;
    size_t nl;
    size_t head;           /* so much of what was written by hand */
    int all;               /* also the taxiways without a name of their own, and those used for a few feet */
    int again;             /* behind a point the name of the taxiway that it goes on along */
    int end;               /* it says where on the last taxiway it ends */
    int only;              /* no taxiway but those that were clicked */
    int bare;              /* no taxiway at all: points */
    double direct;         /* > 0: straight to that place on the way, in feet from its start, and nothing before it is named */
    double via[VIAS_ALL];  /* points on the way, the same */
    int nvia, ntry;        /* so many, and so many of them only to see whether that helps */
} draft;

/* Was that taxiway clicked, or drawn along? */
static int was_clicked(const sbr *g, const state *st, int group)
{
    int i, k;
    for (i = 0; i < st->n; i++) {
        const step *s = st->s[i];
        if (s->at.surface >= 0 && g->s[s->at.surface].group == group)
            return 1;
        for (k = 0; k < s->nguide; k++)
            if (s->guide[k].surf >= 0 && g->s[s->guide[k].surf].group == group)
                return 1;
    }
    return 0;
}

static int magnetic(const sbr *g, double true_deg)
{
    int hdg = (int)floor(sbx_norm360(true_deg + g->a->magvar) + 0.5);
    return hdg <= 0 ? 360 : hdg;
}

/* "taxi f1 e1 28l", without what it holds short of. exit: the taxiway it begins with, "": as it comes. */
static void draft_from(const sbr *g, const struct sbr_way *x, const state *st, const draft *d, const char *exit, words *w)
{
    char last[SBX_NAME_MAX + 1] = "", head[sizeof st->head];
    int v = 0, kind = d->to != NULL ? kind_of(g, d->to) : SBR_POINT, point = 0;
    size_t i;
    w->n = 0;
    w->full = 0;
    word(w, "", x->who.push ? "push " : "taxi ");
    if (exit[0] != '\0') {
        word(w, "", exit);
        memcpy(last, exit, strlen(exit) + 1u);
    }
    memcpy(head, st->head, sizeof head);
    head[d->head] = '\0';
    if (head[0] != '\0') {
        if (d->head + w->n >= sizeof w->z)
            w->full = 1;
        else {
            memcpy(w->z + w->n, head, d->head + 1u); /* as it was written */
            w->n += d->head;
        }
        if (strlen(last_word(head)) <= SBX_NAME_MAX)
            memcpy(last, last_word(head), strlen(last_word(head)) + 1u);
    }
    for (i = 0; i < d->nl; i++) {
        const leg *l = &d->l[i];
        const place *s = l->group >= 0 ? &g->s[l->group] : NULL;
        if (d->direct > 0.0 && l->from <= d->direct) {
            if (l->to < d->direct && i + 1u < d->nl)
                continue;
            word_point(g, w, along_track(d->t, d->direct));
            if (l->to - d->direct < SHORT_RUN) {
                point = l->point;
                continue;
            }
        }
        if (s != NULL && s->kind == SBX_TAXIWAY && !d->bare && !same(last, s->name) &&
            (d->only ? was_clicked(g, st, l->group) : d->all ? l->to - l->from > 1.0 : !s->connector && l->to - l->from >= SHORT_RUN)) {
            word(w, "", s->name);
            memcpy(last, s->name, sizeof last);
        }
        for (; v < d->nvia && d->via[v] <= l->to; v++) {
            word_point(g, w, along_track(d->t, d->via[v]));
            last[0] = d->again ? '\0' : last[0];
            if (d->again && s != NULL && s->kind == SBX_TAXIWAY && l->to - d->via[v] > 1.0 && (!d->only || was_clicked(g, st, l->group))) {
                word(w, "", s->name);
                memcpy(last, s->name, sizeof last);
            }
        }
        point = l->point;
        if (point) {
            word_point(g, w, l->end);
            last[0] = '\0';
        }
    }
    if (kind == SBX_RUNWAY)
        word(w, "", end_of(g, d->to) ? g->s[d->to->surface].name2 : g->s[d->to->surface].name);
    else if (kind == SBX_PARKING)
        word(w, "@", g->s[d->to->surface].name);
    else if (d->end && d->to != NULL && !point)
        word_point(g, w, d->t->c[d->t->n - 1u].p);
    if (st->nosed) { /* onto a taxiway alone as it always was, for servers that know only that: push b 280 */
        char z[8];
        gm_str s;
        if (st->n == 0 && st->onto >= 0 && !g->s[st->onto].connector)
            word(w, "", g->s[st->onto].name);
        else if (st->n > 0)
            word(w, "", "facing");
        gm_str_init(&s, z, sizeof z);
        gm_str_zpad(&s, (uint64_t)magnetic(g, st->nose), 3);
        word(w, "", z);
    }
}

/* Is it the first word of z? */
static int leads(const char *z, const char *name)
{
    while (*name != '\0' && low(*z) == low(*name))
        z++, name++;
    return *name == '\0' && (*z == ' ' || *z == '\0');
}

/* The taxiway that is the first word of z, -1: that is none. */
static int first_group(const sbr *g, const char *z)
{
    size_t i;
    for (i = 0; i < g->ns; i++)
        if (g->s[i].kind == SBX_TAXIWAY && leads(z, g->s[i].name))
            return g->s[i].group;
    return -1;
}

/* Is the first word of z a taxiway that meets that runway? */
static int leads_off(const sbr *g, const char *z, int rw)
{
    int at = first_group(g, z);
    return at >= 0 && meets(g, at, rw);
}

int sbr_plan(const sbr *g, const sbr_who *who, const char *path, sbx_route *out, char *err, size_t cap)
{
    int rc, rw = runway_of(g, who->runway), off;
    path += strspn(path, " ");
    if (who->push)
        return sbx_route_plan(g->a, who->ac.from, &who->ac, 1, path, out, text_lang_now, err, cap);
    off = rw >= 0 && leads_off(g, path, rw);
    if (off && who->latest.type != NULL) { /* it is refused at once when it may be too fast for that way off */
        rc = sbx_route_plan(g->a, who->latest.from, &who->latest, 0, path, out, text_lang_now, err, cap);
        if (rc != 0)
            return rc;
        sbx_route_free(out);
    }
    rc = sbx_route_plan(g->a, who->ac.from, &who->ac, 0, sbr_path(who, path), out, text_lang_now, err, cap);
    if (rc == 0 || off || !who->rolls || who->then.type == NULL)
        return rc;
    return sbx_route_plan(g->a, who->then.from, &who->then, 0, path, out, text_lang_now, err, cap);
}

/* The same as the simulation has to hear it. A taxiway that meets the runway, or a point, as the first word is where the aircraft
 * goes at once, instead of off the runway where it does that now: then that comes first. */
static void draft_words(const sbr *g, const struct sbr_way *x, const state *st, const draft *d, words *w)
{
    int rw = runway_of(g, x->who.runway), named;
    const char *next;
    sbx_pt p;
    draft_from(g, x, st, d, "", w);
    if (x->who.exit[0] == '\0' || rw < 0 || d->head > 0)
        return;
    named = leads(w->z + 5, x->who.exit);
    next = w->z + 5 + strcspn(w->z + 5, " ");
    if (named && x->who.told && next[0] == ' ' && !leads_off(g, next + 1, rw) && !was_clicked(g, st, first_group(g, x->who.exit))) {
        w->n -= (size_t)(next + 1 - (w->z + 5));
        memmove(w->z + 5, next + 1, strlen(next + 1) + 1u);
    } else if (!named && (x->who.say_exit || leads_off(g, w->z + 5, rw) ||
                          (!x->who.told && sbr_is_point(w->z + 5, strcspn(w->z + 5, " "), &p))))
        draft_from(g, x, st, d, x->who.exit, w);
}

typedef struct {
    sbv_xy *p;
    unsigned char *sharp;  /* near a sharp corner, where an aircraft does not get to */
    size_t n;
    double step;
} samples;

static void samples_free(samples *s)
{
    free(s->p);
    free(s->sharp);
}

static int sample(samples *s, const sbv_xy *p, size_t n)
{
    double all = 0.0, at = 0.0, done = 0.0;
    size_t i, k;
    for (i = 1; i < n; i++)
        all += dist(p[i - 1u], p[i]);
    s->n = (size_t)(all / SAMPLE) + 2u;
    s->step = all / (double)(s->n - 1u);
    s->p = malloc(s->n * sizeof *s->p);
    s->sharp = calloc(s->n, 1);
    if (s->p == NULL || s->sharp == NULL) {
        samples_free(s);
        return -1;
    }
    for (i = 1, at = 0.0; i + 1u < n; i++) {
        size_t m = i;
        at += dist(p[i - 1u], p[i]);
        while (m + 2u < n && dist(p[i], p[m + 1u]) < 1.0)
            m++;
        if (dist(p[i - 1u], p[i]) < 1.0 || fabs(sbx_angle(bearing(p[i - 1u], p[i]), bearing(p[m], p[m + 1u]))) < SHARP)
            continue;
        for (k = 0; k < s->n; k++)
            s->sharp[k] |= fabs(s->step * (double)k - at) < SHARP_FT;
    }
    at = 0.0;
    for (i = 1, k = 0; k + 1u < s->n; k++, at += s->step) {
        double len = i < n ? dist(p[i - 1u], p[i]) : 0.0;
        while (i + 1u < n && at > done + len) {
            done += len;
            i++;
            len = dist(p[i - 1u], p[i]);
        }
        s->p[k] = i < n ? between(p[i - 1u], p[i], len > 0.0 ? fmin(1.0, (at - done) / len) : 0.0) : p[0];
    }
    s->p[k] = p[n - 1u];
    return 0;
}

/* How far the planner's way b goes along the drawn one a, both from their start: NEVER: all of it, and to its end. How it gets
 * away from where it is, is the planner's business: pushed back, or with a turn that takes room.
 * round: so much more of that. into: a stand, the same there. onto: a runway, b can go on along that, to line up. */
static double follows(const samples *a, const samples *b, double round, int into, int onto)
{
    unsigned char *mem = calloc(b->n, 2), *now = mem, *was = mem + b->n, *swap;
    double all = a->step * (double)(a->n - 1u), all_b = b->step * (double)(b->n - 1u), gone = 0.0;
    size_t i, j, lo = 0, hi = 0;                 /* the places on b that go with the last one on a */
    int going = 0, ok = 0;
    if (mem == NULL)
        return 0.0;
    for (i = 0; i < a->n && !ok; i++) {
        double s = a->step * (double)i;
        size_t first = b->n, last = 0;
        int begin = s <= NEAR_BY_FT + round;
        memset(now, 0, b->n);
        for (j = begin ? 0 : lo; j < b->n; j++) {
            int early = begin && b->step * (double)j <= ALONG_FT + round;
            int from = early || (going && was[j]) || (j > 0 && ((going && was[j - 1u]) || now[j - 1u]));
            if (from && dist(a->p[i], b->p[j]) <= (a->sharp[i] ? SHARP_FT : NEAR_FT)) {
                now[j] = 1;
                first = first == b->n ? j : first;
                last = j;
            } else if (j > hi + 1u && !early)
                break;
        }
        if (first < b->n) {
            gone = s;
            going = 1;
            lo = first;
            hi = last;
            ok = (into && all - s <= NEAR_BY_FT && all_b - b->step * (double)last <= ALONG_FT) || (onto && all - s <= LINE_UP);
        } else if (!begin)
            break;
        swap = now;
        now = was;
        was = swap;
        if (i + 1u == a->n && first < b->n)
            ok = ok || (!into && !onto && last + 1u == b->n && dist(a->p[i], b->p[last]) <= END_FT);
    }
    free(mem);
    return ok ? NEVER : gone;
}

/* A place that was clicked, and that the way passes. */
typedef struct {
    double at;             /* in feet from its start */
    sbv_xy p;
    int must;              /* a point that the command has in any case */
} keep;

/* Where a track passes the end of another one, no farther from it than that: in feet from its start, or < 0: it does not. */
static double passes(const track *t, const track *end, double within)
{
    const corner *c = &end->c[end->n - 1u];
    double back = 0.0, s = 0.0;
    size_t i;
    for (i = 1; c->must && i < t->n; i++) {
        s += dist(t->c[i - 1u].p, t->c[i].p);
        if (t->c[i].must && dist(t->c[i].p, c->p) < 0.5)
            return s;
    }
    return on_track(t, c->p, within, &back) > 0 ? track_len(t, 0) - back : -1.0;
}

/* Those of a state, one after the other along its way. */
static int keeps_of(const state *st, const track *t, keep out[SBR_STEPS])
{
    int i, k, n = 0;
    for (i = 0; i + 1 < st->n; i++) {
        double at = passes(t, &st->s[i]->t, KEPT_FT);
        if (at < 0.0)
            continue;
        for (k = n++; k > 0 && out[k - 1].at > at; k--)
            out[k] = out[k - 1];
        out[k].at = at;
        out[k].p = along_track(t, at);
        out[k].must = st->s[i]->t.c[st->s[i]->t.n - 1u].must;
    }
    return n;
}

#define APRON_FT 500.0      /* the way to a stand and from it can be so long, beside the taxiways */
#define GRASS_FT 75.0      /* so far from the middle of every taxiway and runway */

typedef struct {
    double along;          /* so far it goes along the way that was drawn, NEVER: all of it; < 0: there is no such way */
    double off;            /* so much longer or shorter it is */
    int ends;              /* it ends where that does */
    int grass;             /* it is another way, and a part of that is far from all taxiways: points are joined by straight lines */
    int miss;              /* the first place it does not pass, 1..; 0: it passes all of them */
    int lost;              /* the same, but where the command has the place itself, it may turn before it: no aircraft turns on
                            * the spot */
} result;

static int has_via(const draft *d, double at)
{
    int k;
    for (k = 0; k < d->nvia; k++)
        if (fabs(d->via[k] - at) < 2.0 * SAMPLE)
            return 1;
    return d->direct > 0.0 && fabs(d->direct - at) < 2.0 * SAMPLE;
}

/* Does it begin with turning round? A stand is left as it can be. */
static int turns_round(const sbr *g, const struct sbr_way *x, const track *t)
{
    const sbx_route_ac *as = begins_as(x);
    double h = sbx_norm360(sbv_heading(&g->pl, as->from, as->hdg_true) + (x->who.push ? 180.0 : 0.0));
    size_t i = 1;
    while (i + 1u < t->n && dist(t->c[0].p, t->c[i].p) < END_FT)
        i++;
    return !as->parked && as->hdg_true >= 0.0 && i < t->n && fabs(sbx_angle(h, bearing(t->c[0].p, t->c[i].p))) > SHARP;
}

/* Is a part of the way far from every taxiway and runway? Not near its ends, where the stands are. */
static int over_grass(const sbr *g, const samples *a)
{
    const size_t end = (size_t)(APRON_FT / a->step) + 1u, by = (size_t)(GRASS_FT / a->step) + 1u;
    size_t i, k;
    double t;
    int n = 0;
    for (i = end; i + end < a->n && n < 3; i += by) {
        int on = 0;
        for (k = 0; k < g->ns && !on; k++) {
            uint32_t v;
            for (v = g->s[k].first; is_way(&g->s[k]) && v + 1u < g->s[k].first + g->s[k].n && !on; v++)
                on = sbv_dist(a->p[i], g->v[v].p, g->v[v + 1u].p, &t) < GRASS_FT;
        }
        n = on ? 0 : n + 1;
    }
    return n >= 3;
}

/* A push back that goes past the place and then forward to it, without the piece that it goes back and forth: how many of its
 * points are left. back: the one where it stops to go forward. */
static size_t without_loop(sbv_xy *p, size_t n, size_t back)
{
    size_t i, k, from = back, to = back;
    double u;
    for (i = back + 1u; i < n; i++) /* as far as it goes forward along the way that it came */
        for (k = back; k > 0; k--)
            if (sbv_dist(p[i], p[k - 1u], p[k], &u) < 15.0) {
                from = k - 1u;
                to = i;
                break;
            }
    if (to > back) {
        memmove(&p[from + 1u], &p[to], (n - to) * sizeof *p);
        n -= to - from - 1u;
    }
    return n;
}

/* Plan it, and see how far that goes along the way that was drawn. */
static result tried_at(const sbr *g, struct sbr_way *x, const draft *d, const samples *a, const keep *kept, int nkept,
                       const char *path)
{
    result o = {-1.0, 0.0, 0, 0, 0, 0};
    sbx_route r;
    samples b;
    sbv_xy *p;
    char err[200] = "";
    size_t i, j = 0;
    int kind = d->to != NULL ? kind_of(g, d->to) : SBR_POINT, into = kind == SBX_PARKING, onto = kind == SBX_RUNWAY, k;
    if (sbr_plan(g, &x->who, path, &r, err, sizeof err) != 0) {
        if (x->why[0] == '\0')
            memcpy(x->why, err, sizeof err);
        return o;
    }
    p = malloc((r.npt + 1u) * sizeof *p);
    if (p != NULL && r.npt > 1u) {
        size_t back = x->who.rolls ? next_pt(g, x, &r) - 1u : r.back + 1u < r.npt && !x->who.push ? r.back : 0; /* it is pushed back first */
        size_t np = r.npt - back;
        for (i = back; i < r.npt; i++)
            p[i - back] = sbv_to(&g->pl, r.pt[i]);
        p[0] = x->who.rolls ? sbv_to(&g->pl, begins(x)) : p[0];
        if (x->who.push)
            np = without_loop(p, np, r.back);
        if (sample(&b, p, np) == 0) {
            o.along = follows(a, &b, turns_round(g, x, d->t) ? ROUND_FT : 0.0, into, onto);
            o.off = fabs(b.step * (double)(b.n - 1u) - a->step * (double)(a->n - 1u));
            o.ends = into || onto || dist(a->p[a->n - 1u], b.p[b.n - 1u]) <= END_FT;
            o.grass = o.ends && o.along < NEVER && over_grass(g, &b);
            for (k = 0; k < nkept && o.lost == 0; k++) {
                size_t was = j, m = j;
                while (j < b.n && dist(b.p[j], kept[k].p) > KEEP_FT)
                    j++;
                if (j < b.n)
                    continue;
                for (j = was; j < b.n; j++)
                    m = dist(b.p[j], kept[k].p) < dist(b.p[m], kept[k].p) ? j : m;
                j = m;
                o.miss = o.miss == 0 ? k + 1 : o.miss;
                o.lost = dist(b.p[m], kept[k].p) > SHARP_FT || !(kept[k].must || has_via(d, kept[k].at)) ? k + 1 : 0;
            }
            samples_free(&b);
        }
    }
    free(p);
    sbx_route_free(&r);
    return o;
}

/* The same, and for an aircraft that moves also with half a knot more and less: nobody knows its speed better than that, and it
 * may be what decides whether it can still take the next turn. */
static result tried(const sbr *g, struct sbr_way *x, const draft *d, const samples *a, const keep *kept, int nkept,
                    const char *path)
{
    static const double KNOTS[] = {-0.5, 0.5};
    result o = tried_at(g, x, d, a, kept, nkept, path);
    double v = x->who.ac.gs_kt;
    size_t i;
    for (i = 0; i < sizeof KNOTS / sizeof KNOTS[0] && o.along >= NEVER && o.ends && v >= 1.0 && !x->who.rolls; i++) {
        x->who.ac.gs_kt = v + KNOTS[i];
        o = tried_at(g, x, d, a, kept, nkept, path);
        x->who.ac.gs_kt = v;
    }
    return o;
}

static int put_via(draft *d, double at)
{
    int k;
    if (d->nvia == VIAS_ALL || has_via(d, at))
        return -1;
    for (k = d->nvia++; k > 0 && d->via[k - 1] > at; k--)
        d->via[k] = d->via[k - 1];
    d->via[k] = at;
    return 0;
}

/* One more point for a command that leaves the way after so many feet: in the middle of the taxiway it misses, or at the
 * next corner. */
static int add_via(draft *d, double after)
{
    size_t i;
    double s = 0.0;
    if (d->ntry++ == VIAS)
        return -1;
    for (i = 0; i < d->nl; i++) {
        double from = fmax(d->l[i].from, after + SAMPLE);
        if (d->l[i].group < 0 || d->l[i].to - from < 2.0 * SAMPLE)
            continue;
        if (put_via(d, (from + d->l[i].to) / 2.0) == 0)
            return 0;
        break;
    }
    for (i = 1; i + 1u < d->t->n; i++) {
        s += dist(d->t->c[i - 1u].p, d->t->c[i].p);
        if (s > after + SAMPLE && d->t->c[i].surf >= 0 && put_via(d, s) == 0)
            return 0;
    }
    return -1;
}

static const track *way_of(const sbr *g, struct sbr_way *x, const state *st)
{
    return st->n > 0 ? &st->s[st->n - 1]->t : start_of(g, x, st->head);
}

/* Is it where a taxiway with a name ends? */
static int at_end(const sbr *g, const corner *c)
{
    const place *s = c->surf >= 0 ? &g->s[c->surf] : NULL;
    return s != NULL && s->kind == SBX_TAXIWAY && !s->connector && s->n > 0 &&
           (dist(c->p, g->v[s->first].p) < END_FT || dist(c->p, g->v[s->first + s->n - 1u].p) < END_FT);
}

/* The piece of a track that the aircraft is on by now: its second corner; 0: the track begins there. It is not on it at all: < 0. */
static long here_on(const sbr *g, const struct sbr_way *x, const track *t)
{
    sbv_xy me = sbv_to(&g->pl, begins(x));
    double best = 150.0, u;
    size_t i;
    long at = -1;
    if (t->n < 2u || dist(t->c[0].p, me) < END_FT)
        return 0;
    for (i = 1; i < t->n; i++) {
        double d = sbv_dist(me, t->c[i - 1u].p, t->c[i].p, &u);
        if (d < best) {
            best = d;
            at = (long)i;
        }
    }
    return at;
}

/* A track from there on. */
static const track *from_here(const sbr *g, struct sbr_way *x, const track *t)
{
    sbv_xy me = sbv_to(&g->pl, begins(x));
    long at = here_on(g, x, t);
    size_t i;
    if (at <= 0)
        return t;
    track_begin(&x->line, &nothing, 0);
    track_add(&x->line, me, NONE, NONE, BESIDE);
    for (i = (size_t)at; i < t->n; i++)
        track_add(&x->line, t->c[i].p, t->c[i].v, t->c[i].seg, t->c[i].surf)->must = t->c[i].must;
    return x->line.bad ? t : &x->line;
}

/* What is tried, one after the other: the shortest commands first. */
static const struct try {
    unsigned char end;     /* the names, and where on the last taxiway it ends */
    unsigned char again;   /* names again behind points */
    unsigned char direct;  /* the first piece by a point instead of names */
    unsigned char all;     /* also the taxiways without a name of their own */
    unsigned char more;    /* more and more points */
    unsigned char bare;    /* no names, only the places that were clicked */
} TRY[] = {{0, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0}, {1, 1, 0, 0, 0, 0}, {1, 0, 1, 0, 0, 0},
           {1, 0, 0, 1, 0, 0}, {1, 0, 0, 0, 1, 0}, {1, 1, 0, 1, 1, 0}, {1, 0, 0, 0, 0, 1}};
#define TRIES ((int)(sizeof TRY / sizeof TRY[0]))
/* How good a command is. */
enum { NOT_THERE, ON_GRASS, NOT_ALL /* it turns before a place that was clicked */, ELSEWHERE, ALONG };

/* The way of a state in words: as few as lead along it, past every place that was clicked and to its end. 0, or what a click
 * gives: SBR_TOO_LONG, SBR_LEFT_OUT. */
static int say(const sbr *g, struct sbr_way *x, state *st, char line[SBX_LINE_MAX + 1], int *exact)
{
    const track *t = from_here(g, x, way_of(g, x, st));
    leg l[RUNS];
    keep kept[SBR_STEPS];
    samples a;
    sbv_xy *p;
    words w, best;
    draft d;
    double most = 0.0, begin = 0.0;
    size_t i, head = strlen(st->head), had = head;
    int k, pass, typed = 0, nkept, good = 0, more;
    memset(&d, 0, sizeof d);
    memset(&best, 0, sizeof best);
    best.full = 1;
    d.t = t;
    d.head = head;
    d.to = st->n > 0 ? &st->s[st->n - 1]->at : NULL;
    *exact = 1;
    x->why[0] = '\0';
    if (st->n == 0) {
        draft_words(g, x, st, &d, &best);
        if (st->nosed) {
            sbx_route r;
            double was = st->nose;
            if (sbr_plan(g, &x->who, best.z + 5, &r, x->why, sizeof x->why) != 0)
                return SBR_NO_WAY;
            st->nose = r.nose; /* the heading that it has there, not the one from where the mouse was */
            sbx_route_free(&r);
            draft_words(g, x, st, &d, &best);
            if (sbr_plan(g, &x->who, best.z + 5, &r, x->why, sizeof x->why) == 0)
                sbx_route_free(&r);
            else {
                st->nose = was;
                draft_words(g, x, st, &d, &best);
            }
        }
        goto holds;
    }
    d.l = l;
    d.nl = legs_of(g, t, l);
    d.end = 1;
    nkept = keeps_of(st, t, kept);
    p = malloc((t->n + 1u) * sizeof *p);
    for (i = 0; p != NULL && i < t->n; i++) {
        p[i] = t->c[i].p;
        typed += t->c[i].surf == TYPED;
    }
    if (p == NULL || t->n < 2u || sample(&a, p, t->n) != 0) {
        free(p);
        return SBR_NO_WAY;
    }
    for (pass = x->who.rolls ? -TRIES : 0; pass < TRIES && good < (pass < 1 && x->who.rolls ? ELSEWHERE : ALONG); pass++) {
        const struct try *y = &TRY[pass < 0 ? pass + TRIES : pass];
        d.only = pass < 0;
        d.all = y->all;
        d.again = y->again;
        d.end = y->end;
        d.nvia = d.ntry = 0;
        d.direct = 0.0;
        if (x->who.rolls && (y->direct || (d.only && (y->all || y->more || y->bare))))
            continue; /* nobody knows how it gets off the runway */
        if (y->bare && (good > 0 || head > 0))
            break;
        for (k = 0, d.bare = y->bare; k < nkept && d.bare; k++)
            if (!kept[k].must)
                (void)put_via(&d, kept[k].at);
        if ((!y->end && (x->who.push || !at_end(g, &t->c[t->n - 1u]))) || /* with the names alone it goes to the end of the last one */
            (y->again && !y->more && nkept == 0) || (y->direct && ((d.direct = begin) <= 0.0 || head > 0)))
            continue;
        do {
            result o;
            double got;
            int ok;
            more = 0;
            draft_words(g, x, st, &d, &w);
            if (w.full)
                break;
            o = tried(g, x, &d, &a, kept, nkept, w.z + 5);
            ok = o.along < 0.0 || !o.ends || o.lost > 0 ? NOT_THERE
                 : o.along >= NEVER                     ? ALONG
                 : o.grass                              ? ON_GRASS
                 : o.miss > 0                           ? NOT_ALL
                                                        : ELSEWHERE;
            /* when nothing leads along all of it: past every place and to the end; and of that what is about as long, and simple */
            got = fmin(o.along, 1e6) - fmax(0.0, o.off - ROUND_FT) - POINT_FT * (double)d.nvia;
            if (best.full || ok > good || (ok == good && got > most + 1.0)) {
                good = ok;
                most = got;
                best = w;
                had = d.head;
            }
            if (good == ALONG)
                break;
            if (y == &TRY[1] && o.along >= 0.0 && o.along < NEVER && o.along <= NEAR_BY_FT + ROUND_FT) /* it goes another way at once */
                begin = fmin(ROUND_FT, track_len(t, 0) / 2.0);
            if (o.lost == 1 && kept[0].at <= NEAR_BY_FT + ROUND_FT && pass > 0) /* or it is too near for its turn, and leaves it out */
                begin = kept[0].at;
            if (y->all && !y->more && (typed > 0 || x->who.push) && d.head > 0) { /* it turns off before the end of what was written */
                while (d.head > 0 && st->head[d.head - 1u] != ' ')
                    d.head--;
                while (d.head > 0 && st->head[d.head - 1u] == ' ')
                    d.head--;
                more = 1;
            } else if (o.along >= 0.0 && o.miss > 0 && y->end)
                more = put_via(&d, kept[o.miss - 1].at) == 0 || (y->more && add_via(&d, fmax(o.along, 0.0)) == 0);
            else if (y->more)
                more = add_via(&d, fmax(o.along, 0.0)) == 0;
        } while (more);
        d.head = had;
    }
    samples_free(&a);
    free(p);
    *exact = good == ALONG;
    if (!good)
        return best.full ? SBR_TOO_LONG : nkept > 0 ? SBR_LEFT_OUT : SBR_NO_WAY;
    if (had < head)
        memset(st->head + had, 0, sizeof st->head - had);
holds:
    if (st->nhold > 0)
        word(&best, "", "hs");
    for (k = 0; k < st->nhold; k++)
        word(&best, "", st->hold[k]);
    if (best.full)
        return SBR_TOO_LONG;
    memcpy(line, best.z, best.n + 1u);
    return 0;
}

/* ---- what is done with it --------------------------------------------------------------- */

/* That is how it is from now on, if it can be said. Takes st over. 0, or as for a click. */
static int commit(const sbr *g, sbr_route *r, state *st)
{
    struct sbr_way *x = r->x;
    char line[SBX_LINE_MAX + 1] = "";
    int exact, rc = say(g, x, st, line, &exact);
    if (rc != 0) {
        state_drop(st);
        return rc;
    }
    if (x->npast == PAST) {
        state_drop(&x->past[0]);
        memmove(&x->past[0], &x->past[1], (PAST - 1u) * sizeof x->past[0]);
        x->npast--;
    }
    x->past[x->npast++] = x->now;
    x->now = *st;
    memcpy(x->now.said, line, sizeof line);
    x->now.exact = exact;
    memcpy(r->line, line, sizeof line);
    r->exact = exact;
    r->n = x->now.n;
    return 0;
}

static int moved(const sbr *g, struct sbr_way *x, const state *was, state *st, int i, const sbr_place *to);

/* The same places from where the way begins by now, when it begins somewhere else since. 0, or -1: it stays as it was. */
static int begin_anew(const sbr *g, struct sbr_way *x, state *s)
{
    state st;
    if (s->begun == x->begun)
        return 0;
    if (moved(g, x, s, &st, 0, NULL) != 0)
        return -1;
    state_drop(s);
    *s = st;
    s->begun = x->begun;
    return 0;
}

void sbr_begin(sbr_route *r, const sbr_who *who, const char *line)
{
    struct sbr_way *x;
    int hs = 0;
    size_t n, h = 0;
    gm_str o;
    sbr_end(r);
    x = calloc(1, sizeof *x);
    if (x == NULL)
        return;
    r->x = x;
    r->exact = 1;
    gm_str_init(&o, r->line, sizeof r->line);
    gm_str_puts(&o, line);
    memcpy(x->now.said, r->line, sizeof r->line);
    x->now.exact = 1;
    x->now.onto = -1;
    sbr_moved(NULL, r, who);
    line += strspn(line, " ");
    line += strcspn(line, " "); /* "taxi" */
    for (;; line += n) {
        line += strspn(line, " ");
        n = strcspn(line, " ");
        if (n == 0)
            break;
        if (n == 2u && low(line[0]) == 'h' && low(line[1]) == 's')
            hs = !who->push;
        else if (hs) {
            if (x->now.nhold < SBR_HOLDS && n <= SBX_NAME_MAX)
                memcpy(x->now.hold[x->now.nhold++], line, n);
        } else if (h + n + 2u < sizeof x->now.head) {
            if (h > 0)
                x->now.head[h++] = ' ';
            memcpy(x->now.head + h, line, n);
            h += n;
        }
    }
}

void sbr_end(sbr_route *r)
{
    struct sbr_way *x = r->x;
    int n;
    if (x != NULL) {
        state_drop(&x->now);
        while (x->npast > 0)
            state_drop(&x->past[--x->npast]);
        track_free(&x->start);
        track_free(&x->draw);
        track_free(&x->next);
        for (n = 0; n < 2 * GUESSES; n++)
            track_free(&x->guess[n / GUESSES][n % GUESSES].t);
        track_free(&x->try);
        track_free(&x->line);
        search_free(&x->q);
        free(x->pt);
        free(x);
    }
    memset(r, 0, sizeof *r);
}

void sbr_moved(const sbr *g, sbr_route *r, const sbr_who *who)
{
    struct sbr_way *x = r->x;
    char line[SBX_LINE_MAX + 1] = "";
    int exact;
    gm_str o;
    if (x == NULL)
        return;
    x->who = *who;
    gm_str_init(&o, x->type, sizeof x->type);
    gm_str_puts(&o, who->ac.type != NULL ? who->ac.type : "");
    gm_str_init(&o, x->on, sizeof x->on);
    gm_str_puts(&o, who->ac.on != NULL ? who->ac.on : "");
    x->who.ac.type = x->type;
    x->who.ac.on = x->on;
    if (who->then.type != NULL) {
        gm_str_init(&o, x->then_on, sizeof x->then_on);
        gm_str_puts(&o, who->then.on);
        x->who.then.type = x->type;
        x->who.then.on = x->then_on;
    }
    x->who.latest.type = who->latest.type != NULL ? x->type : NULL;
    x->who.latest.on = x->who.runway;
    x->late = x->late && who->rolls && who->then.type != NULL;
    x->start.n = 0;
    x->stood[0] = '\0';
    if (g == NULL || x->pen || x->now.n == 0 || here_on(g, x, way_of(g, x, &x->now)) >= 0)
        return;
    x->begun++;
    if (begin_anew(g, x, &x->now) != 0 || say(g, x, &x->now, line, &exact) != 0)
        return;
    memcpy(x->now.said, line, sizeof line);
    memcpy(r->line, line, sizeof line);
    r->exact = x->now.exact = exact;
}

/* What was written behind push: only the taxiways and points in front. The rest says how it ends. */
static void names_only(const sbr *g, char *head)
{
    size_t n = 0, k;
    sbx_pt at;
    while (head[n] != '\0') {
        size_t b = n + strspn(head + n, " ");
        k = strcspn(head + b, " ");
        if (k == 0 || (!sbr_is_point(head + b, k, &at) && first_group(g, head + b) < 0))
            break;
        n = b + k;
    }
    for (; head[n] != '\0'; n++)
        head[n] = '\0';
}

/* The same without the runway or stand that it ends at: what is new comes instead. */
static void open_end(const sbr *g, struct sbr_way *x, state *st)
{
    int n;
    if (x->who.push) {
        st->nosed = 0; /* it faces another way by then */
        names_only(g, st->head);
        return;
    }
    (void)base_of(g, x, st, &n);
    while (st->n > n) {
        step_drop(st->s[--st->n]);
        st->s[st->n] = NULL;
    }
    if (n == 0 && st->head[0] != '\0') {
        const char *name = last_word(st->head);
        size_t at = (size_t)(name - st->head);
        if (name[0] == '@' || runway_of(g, name) >= 0)
            memset(st->head + (at > 0 ? at - 1u : 0u), 0, sizeof st->head - (at > 0 ? at - 1u : 0u));
    }
}

/* Another step at the end of a state. It takes the track. */
static int add_step(state *st, const sbr_place *to, track *t)
{
    step *s = st->n < SBR_STEPS ? calloc(1, sizeof *s) : NULL;
    if (s == NULL)
        return -1;
    s->refs = 1;
    s->at = *to;
    s->t = *t;
    memset(t, 0, sizeof *t);
    st->s[st->n++] = s;
    return 0;
}

static int valid(const sbr *g, const sbr_route *r, const sbr_place *to)
{
    if (r->x != NULL && r->x->who.push && (to->surface < 0 || (size_t)to->surface >= g->ns || g->s[to->surface].kind != SBX_TAXIWAY))
        return 0; /* a tug pushes it along taxiways */
    return r->x != NULL && (to->surface == SBR_POINT || (to->surface >= 0 && (size_t)to->surface < g->ns));
}

/* The state with a click there. 0, or what sbr_click gives. */
static int clicked(const sbr *g, struct sbr_way *x, state *st, const sbr_place *to)
{
    size_t cut;
    int n;
    open_end(g, x, st);
    if (st->n == SBR_STEPS)
        return SBR_TOO_LONG;
    if (extend(g, x, base_of(g, x, st, &n), st->head, to, &CLICK, &x->next, &cut) != 0 || add_step(st, to, &x->next) != 0)
        return SBR_NO_WAY;
    return 0;
}

/* Is that step another click on the same place? */
static int ends_there(const sbr *g, const step *was, const step *s)
{
    int a = kind_of(g, &was->at), b = kind_of(g, &s->at);
    const corner *p = &was->t.c[was->t.n - 1u], *q = &s->t.c[s->t.n - 1u];
    if (a == SBX_RUNWAY || a == SBX_PARKING || b == SBX_RUNWAY || b == SBX_PARKING)
        return was->at.surface == s->at.surface && dist(p->p, q->p) < 1.0;
    return p->must == q->must && dist(p->p, q->p) < 5.0 && fabs(track_len(&was->t, 0) - track_len(&s->t, 0)) < 5.0;
}

static int click(const sbr *g, sbr_route *r, const sbr_place *to)
{
    state st;
    int why;
    state_copy(&st, &r->x->now, r->x->now.n);
    why = clicked(g, r->x, &st, to);
    if (why != 0) {
        state_drop(&st);
        return why;
    }
    if (r->n > 0 && ends_there(g, r->x->now.s[r->n - 1], st.s[st.n - 1])) {
        state_drop(&st);
        return 0;
    }
    return commit(g, r, &st);
}

/* It rolls along the runway, and is too fast for this route or not. */
static void leaves_late(struct sbr_way *x, int late)
{
    x->begun += x->late != late;
    x->start.n = x->late != late ? 0 : x->start.n;
    x->late = late;
}

/* May it still be too fast, so that the way can begin where it leaves the runway by itself? */
static int can_be_late(const struct sbr_way *x) { return x->who.rolls && !x->late && x->who.then.type != NULL && x->now.head[0] == '\0'; }

/* A tug cannot push it there from where the line ends: what the simulation says to that. */
static void ask_why(const sbr *g, struct sbr_way *x, const char *line, const sbr_place *to)
{
    char z[SBX_LINE_MAX + 40];
    sbx_route plan;
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, line + 5);
    gm_str_puts(&s, " ");
    gm_str_fixed(&s, to->at.lat, 5);
    gm_str_puts(&s, "/");
    gm_str_fixed(&s, to->at.lon, 5);
    x->why[0] = '\0';
    if (sbr_plan(g, &x->who, z, &plan, x->why, sizeof x->why) == 0) {
        x->why[0] = '\0';
        sbx_route_free(&plan);
    }
}

/* A push back cannot be put together to that place, and the simulation did not say why yet. line: what the place comes behind,
 * NULL: not at the end. */
static int no_push(const sbr *g, struct sbr_way *x, const char *line, const sbr_place *to, int why)
{
    if (why != SBR_NO_WAY || !x->who.push || x->why[0] != '\0')
        return why;
    if (line != NULL)
        ask_why(g, x, line, to);
    if (x->why[0] == '\0') /* it can be pushed about there, but ends too far from the place that was clicked */
        (void)text_snprintf(x->why, sizeof x->why, "%s", T(gui_sweatbox_map_push_spot));
    return why;
}

int sbr_click(const sbr *g, sbr_route *r, const sbr_place *to)
{
    struct sbr_way *x = r->x;
    int why, had;
    if (!valid(g, r, to))
        return -1;
    had = x->npast;
    why = click(g, r, to);
    if ((why == 0 && (r->exact || x->npast == had)) || !can_be_late(x))
        return no_push(g, x, r->line, to, why);
    if (why == 0) /* it goes there, but not as it is drawn: perhaps because it is too fast for that */
        (void)sbr_undo(g, r);
    leaves_late(x, 1);
    if (begin_anew(g, x, &x->now) == 0 && click(g, r, to) == 0) {
        if (r->exact || why != 0)
            return 0;
        (void)sbr_undo(g, r);
    }
    leaves_late(x, 0);
    (void)begin_anew(g, x, &x->now);
    return why == 0 ? click(g, r, to) : why;
}

int sbr_undo(const sbr *g, sbr_route *r)
{
    struct sbr_way *x = r->x;
    int exact;
    if (x == NULL || x->npast == 0)
        return -1;
    state_drop(&x->now);
    x->now = x->past[--x->npast];
    r->n = x->now.n;
    if (x->now.n == 0)
        leaves_late(x, 0);
    (void)begin_anew(g, x, &x->now);
    if (say(g, x, &x->now, r->line, &exact) != 0) { /* it is somewhere else by now, but it could be said before */
        memcpy(r->line, x->now.said, sizeof r->line);
        exact = x->now.exact;
    }
    r->exact = exact;
    return 0;
}

int sbr_hold(const sbr *g, sbr_route *r, const char *name)
{
    state st;
    size_t i;
    int k, a, runway = runway_of(g, name);
    if (r->x == NULL)
        return -1;
    state_copy(&st, &r->x->now, r->x->now.n);
    for (k = 0; k < st.nhold; k++) {
        a = runway_of(g, st.hold[k]);
        if (same(st.hold[k], name) || (a >= 0 && a == runway)) {
            memmove(st.hold[k], st.hold[k + 1], (size_t)(st.nhold - k - 1) * sizeof st.hold[0]);
            memset(st.hold[--st.nhold], 0, sizeof st.hold[0]);
            return commit(g, r, &st);
        }
    }
    if (st.nhold == SBR_HOLDS) {
        state_drop(&st);
        return SBR_HOLDS_FULL;
    }
    memset(st.hold[st.nhold], 0, sizeof st.hold[0]);
    for (i = 0; name[i] != '\0' && i < SBX_NAME_MAX; i++)
        st.hold[st.nhold][i] = low(name[i]);
    st.nhold++;
    return commit(g, r, &st);
}

/* ---- what is drawn ---------------------------------------------------------------------- */

static int put_pt(const sbr *g, struct sbr_way *x, size_t *n, sbv_xy p)
{
    if (*n == x->cap) {
        size_t cap = x->cap ? 2u * x->cap : 256u;
        sbx_pt *q = realloc(x->pt, cap * sizeof *q);
        if (q == NULL)
            return -1;
        x->pt = q;
        x->cap = cap;
    }
    x->pt[(*n)++] = sbv_from(&g->pl, p);
    return 0;
}

/* A track as the aircraft goes: its corners are round. split: the corner where what is new begins. */
static int show(const sbr *g, struct sbr_way *x, const track *t, size_t split, sbr_piece *out)
{
    size_t i, n = 0;
    sbv_xy at;
    if (t->n < 2u)
        return -1;
    at = t->c[0].p;
    out->from = 0;
    if (put_pt(g, x, &n, at) != 0)
        return -1;
    for (i = 1; i < t->n; i++) {
        sbv_xy c = t->c[i].p;
        size_t k = i + 1u;
        double in, on, cut;
        if (i == split) {
            if (put_pt(g, x, &n, c) != 0)
                return -1;
            out->from = n - 1u;
            at = c;
            continue;
        }
        while (k < t->n && dist(t->c[k].p, c) < 1.0 && k != split)
            k++;
        in = dist(at, c);
        if (in < 1.0 && k < t->n)
            continue;
        on = k < t->n ? dist(c, t->c[k].p) : 0.0;
        cut = fmin(40.0, fmin(in, on) / 2.0);
        if (cut < 3.0 || fabs(sbx_angle(bearing(at, c), bearing(c, t->c[k].p))) < 5.0) {
            if (put_pt(g, x, &n, c) != 0)
                return -1;
            at = c;
        } else {
            sbv_xy a = between(c, at, cut / in), b = between(c, t->c[k].p, cut / on);
            int j;
            for (j = 0; j <= 5; j++) {
                double u = (double)j / 5.0;
                if (put_pt(g, x, &n, between(between(a, c, u), between(c, b, u), u)) != 0)
                    return -1;
            }
            at = b;
        }
    }
    out->pt = x->pt;
    out->npt = n;
    return 0;
}

/* The piece in which t is not what the way was before. */
static int piece(const sbr *g, struct sbr_way *x, const track *was, const track *t, const sbr_place *to, sbr_piece *out)
{
    leg l[RUNS];
    size_t i, n, same_n = common(was, t), split = same_n > 0 ? same_n - 1u : 0;
    double s = 0.0, u, end = 0.0;
    gm_str names;
    const char *last = "";
    memset(out, 0, sizeof *out);
    if (t->n < 2u)
        return -1;
    if (split + 1u < was->n && split + 2u == t->n && t->c[t->n - 1u].surf != BESIDE &&
        sbv_dist(t->c[t->n - 1u].p, was->c[split].p, was->c[split + 1u].p, &u) < 1.0)
        split = t->n - 1u; /* a part of what there was */
    if (split + 1u == t->n)
        out->less_ft = fmax(0.0, track_len(was, 0) - track_len(t, 0));
    out->ft = track_len(t, split);
    end = track_len(t, 0) - out->ft;
    gm_str_init(&names, out->names, sizeof out->names);
    n = legs_of(g, t, l);
    for (i = 0; i < n; i++) {
        const place *p = l[i].group >= 0 ? &g->s[l[i].group] : NULL;
        s = l[i].to - fmax(l[i].from, end);
        if (p == NULL || p->kind != SBX_TAXIWAY || p->connector || s < SHORT_RUN || same(last, p->name) ||
            names.n + strlen(p->name) + 2u > names.cap)
            continue;
        if (names.n > 0)
            gm_str_putc(&names, ' ');
        gm_str_puts(&names, p->name);
        last = p->name;
    }
    if (to != NULL && to->surface != SBR_POINT && g->s[to->surface].kind != SBX_TAXIWAY)
        memcpy(out->to, g->s[to->surface].kind == SBX_RUNWAY && end_of(g, to) ? g->s[to->surface].name2 : g->s[to->surface].name,
               sizeof out->to);
    return show(g, x, t, split, out);
}

/* The same for a push back: all of it, and the nose points to where it came from. */
static void tail_first(const struct sbr_way *x, sbr_piece *out)
{
    if (!x->who.push || out->npt < 2u)
        return;
    out->back = out->npt - 1u;
    out->nose = sbx_bearing(out->pt[out->npt - 1u], out->pt[out->npt - 2u]);
}

/* A line as the simulation takes it: all of its way. */
static int planned(const sbr *g, struct sbr_way *x, const char *line, sbr_piece *out)
{
    sbx_route plan;
    size_t i, n = 0;
    int bad = 0;
    memset(out, 0, sizeof *out);
    if (sbr_plan(g, &x->who, line + 5, &plan, x->why, sizeof x->why) != 0)
        return SBR_NO_WAY;
    for (i = 0; i < plan.npt && !bad; i++)
        bad = put_pt(g, x, &n, sbv_to(&g->pl, plan.pt[i])) != 0;
    out->back = plan.back;
    out->ft = plan.length_ft;
    out->nose = plan.nose;
    sbx_route_free(&plan);
    out->pt = x->pt;
    out->npt = n;
    return bad || n < 2u ? SBR_NO_WAY : 0;
}

int sbr_shown(const sbr *g, sbr_route *r, sbr_piece *out)
{
    int bad;
    memset(out, 0, sizeof *out);
    if (r->x == NULL)
        return -1;
    if (r->x->who.push && r->x->now.nosed)
        return planned(g, r->x, r->line, out);
    bad = piece(g, r->x, &nothing, way_of(g, r->x, &r->x->now), r->n > 0 ? &r->x->now.s[r->n - 1]->at : NULL, out) != 0;
    tail_first(r->x, out);
    return bad ? -1 : 0;
}

int sbr_try(const sbr *g, sbr_route *r, const sbr_place *to, sbr_piece *out)
{
    struct sbr_way *x = r->x;
    const track *base;
    state st;
    size_t cut;
    int n, bad;
    memset(out, 0, sizeof *out);
    if (!valid(g, r, to))
        return -1;
    state_copy(&st, &x->now, x->now.n);
    open_end(g, x, &st);
    base = base_of(g, x, &st, &n);
    bad = extend(g, x, base, st.head, to, &CLICK, &x->try, &cut) != 0 || piece(g, x, base, &x->try, to, out) != 0;
    tail_first(x, out);
    state_drop(&st);
    if (bad && x->now.n == 0 && can_be_late(x)) { /* there is no way off the runway from where it is slow enough */
        leaves_late(x, 1);
        bad = sbr_try(g, r, to, out) != 0;
        leaves_late(x, 0);
    }
    if (bad && x->who.push)
        ask_why(g, x, r->line, to);
    return bad ? -1 : 0;
}

/* What a click there would make of the line, and whether that leads along the way in `out`. */
static int would_say(const sbr *g, sbr_route *r, const sbr_place *to, sbr_piece *out, char line[SBX_LINE_MAX + 1], int *exact)
{
    struct sbr_way *x = r->x;
    state st;
    int why;
    *exact = 0;
    if (sbr_try(g, r, to, out) != 0)
        return SBR_NO_WAY;
    state_copy(&st, &x->now, x->now.n);
    why = clicked(g, x, &st, to);
    why = why == 0 ? say(g, x, &st, line, exact) : why;
    state_drop(&st);
    return why;
}

/* The taxiways that have a name along points of a way. */
static void names_along(const sbr *g, const sbx_pt *pt, size_t n, char *z, size_t cap)
{
    const char *last = "";
    double run = 0.0;
    size_t i, k;
    int on = -1;
    gm_str o;
    gm_str_init(&o, z, cap);
    for (i = 1; i < n; i++) {
        sbv_xy a = sbv_to(&g->pl, pt[i - 1u]), b = sbv_to(&g->pl, pt[i]);
        double len = dist(a, b);
        size_t steps = (size_t)(len / SAMPLE) + 1u;
        for (k = 0; k < steps; k++) {
            foot f = nearest(g, -1, between(a, b, ((double)k + 0.5) / (double)steps));
            int group = f.off < 15.0 ? g->s[f.surf].group : -1;
            run = group == on ? run + len / (double)steps : 0.0;
            on = group;
            if (group < 0 || run < SHORT_RUN || g->s[f.surf].connector || same(last, g->s[group].name) ||
                o.n + strlen(g->s[group].name) + 2u > cap)
                continue;
            if (o.n > 0)
                gm_str_putc(&o, ' ');
            last = g->s[group].name;
            gm_str_puts(&o, last);
        }
    }
}

int sbr_settle(const sbr *g, sbr_route *r, const sbr_place *to, sbr_piece *out)
{
    struct sbr_way *x = r->x;
    char line[SBX_LINE_MAX + 1], err[200];
    sbx_route plan;
    sbv_xy at;
    size_t i, n = 0, first;
    double least = NEVER;
    int exact, why = would_say(g, r, to, out, line, &exact), bad;
    if ((why != 0 || !exact) && x != NULL && x->now.n == 0 && can_be_late(x)) { /* as sbr_click */
        int late;
        leaves_late(x, 1);
        late = would_say(g, r, to, out, line, &exact) == 0 && (exact || why != 0);
        leaves_late(x, 0);
        why = late ? 0 : why == 0 ? would_say(g, r, to, out, line, &exact) : why;
    }
    if (why != 0)
        return no_push(g, x, r->line, to, why);
    at = sbv_to(&g->pl, out->pt[out->from]);
    if (sbr_plan(g, &x->who, line + 5, &plan, err, sizeof err) != 0)
        return -1;
    if (out->from > 0) /* where it leaves the way there is */
        for (i = x->who.push ? 0 : plan.back; i < plan.npt; i++) {
            double d = dist(sbv_to(&g->pl, plan.pt[i]), at);
            if (d < least) {
                least = d;
                out->from = i;
            }
        }
    out->back = plan.back;
    out->nose = plan.nose;
    first = out->from > 0 ? out->from : next_pt(g, x, &plan) - 1u;
    for (i = 0, bad = 0; i < plan.npt && !bad; i++)
        bad = put_pt(g, x, &n, sbv_to(&g->pl, plan.pt[i])) != 0;
    sbx_route_free(&plan);
    out->pt = x->pt;
    out->npt = n;
    if (!bad && !exact) { /* what is said of it is what is drawn now */
        names_along(g, x->pt + first, n - first, out->names, sizeof out->names);
        for (out->ft = out->less_ft = 0.0, i = first + 1u; i < n; i++)
            out->ft += sbx_dist_ft(x->pt[i - 1u], x->pt[i]);
    }
    return bad ? -1 : 0;
}

/* ---- where the nose points after a push back --------------------------------------------- */

/* Where it stands at the end of the line as it is, and which way it faces. 0, or -1: it does not get there. */
static int stands(const sbr *g, sbr_route *r, sbv_xy *at, double *faces)
{
    struct sbr_way *x = r->x;
    sbx_route plan;
    char err[200];
    if (strcmp(x->stood, r->line) != 0 || r->line[0] == '\0') {
        size_t n;
        if (sbr_plan(g, &x->who, r->line + strcspn(r->line, " "), &plan, err, sizeof err) != 0)
            return -1;
        n = plan.npt;
        if (n < 2u) {
            sbx_route_free(&plan);
            return -1;
        }
        x->stands = sbv_to(&g->pl, plan.pt[n - 1u]);
        x->faces = sbx_norm360(sbv_heading(&g->pl, plan.pt[n - 1u], plan.nose));
        sbx_route_free(&plan);
        memcpy(x->stood, r->line, sizeof x->stood);
    }
    *at = x->stands;
    *faces = x->faces;
    return 0;
}

#define NOSE_FT 250.0      /* so near to where a push back ends, before a place was clicked, a click says where the nose points */

#define SIDE_DEG 60.0      /* so far from the line in which it stands it is still clear which side of it is meant */

int sbr_by_nose(const sbr *g, sbr_route *r, const sbr_place *to, double reach_ft)
{
    sbv_xy at, p = sbv_to(&g->pl, to->at);
    double faces, off, near_ft;
    const int point = to->surface == SBR_POINT;
    int group;
    if (r->x == NULL || !r->x->who.push || (!point && !valid(g, r, to)) || stands(g, r, &at, &faces) != 0)
        return 0;
    near_ft = r->n == 0 || point ? fmax(NOSE_FT, 1.5 * sbx_type_like(r->x->type, 'J', 'L')->length_ft) : reach_ft;
    group = nearest(g, -1, at).surf;
    group = group >= 0 ? g->s[group].group : -1;
    off = fabs(sbx_angle(faces, bearing(at, p)));
    if (point)
        return dist(at, p) <= near_ft && (off < SIDE_DEG || off > 180.0 - SIDE_DEG);
    return dist(at, p) <= near_ft && (g->s[to->surface].group == group || (off < 35.0 || off > 145.0));
}

/* The state in which the nose points to that side. 1: it does already. */
static int nosed(const sbr *g, sbr_route *r, sbx_pt toward, int surface, state *st)
{
    struct sbr_way *x = r->x;
    sbv_xy at, p = sbv_to(&g->pl, toward), q;
    double faces;
    int there;
    if (x == NULL || !x->who.push || stands(g, r, &at, &faces) != 0)
        return SBR_NO_WAY;
    there = dist(at, p) < 1.0 || fabs(sbx_angle(faces, bearing(at, p))) <= 90.0;
    if (there && r->n > 0)
        return 1;
    faces = there ? faces : sbx_norm360(faces + 180.0);
    q.x = at.x + 100.0 * sin(faces * 3.14159265358979323846 / 180.0);
    q.y = at.y + 100.0 * cos(faces * 3.14159265358979323846 / 180.0);
    state_copy(st, &x->now, x->now.n);
    if (st->n == 0)
        memset(st->head, 0, sizeof st->head);
    st->nosed = 1;
    st->nose = sbx_bearing(sbv_from(&g->pl, at), sbv_from(&g->pl, q));
    st->onto = surface >= 0 ? g->s[surface].group : -1;
    return 0;
}

int sbr_nose_try(const sbr *g, sbr_route *r, sbx_pt toward, int surface, sbr_piece *out, int *heading)
{
    char line[SBX_LINE_MAX + 1];
    int exact, why;
    state st;
    memset(out, 0, sizeof *out);
    why = nosed(g, r, toward, surface, &st);
    if (why < 0)
        return why;
    if (why > 0)
        memcpy(line, r->line, sizeof line);
    else {
        why = say(g, r->x, &st, line, &exact);
        state_drop(&st);
        if (why != 0)
            return why;
    }
    why = planned(g, r->x, line, out);
    *heading = magnetic(g, out->nose);
    return why;
}

int sbr_nose(const sbr *g, sbr_route *r, sbx_pt toward, int surface)
{
    state st;
    int why = nosed(g, r, toward, surface, &st);
    return why != 0 ? (why > 0 ? 0 : why) : commit(g, r, &st);
}

int sbr_can_undo(const sbr_route *r) { return r->x != NULL && r->x->npast > 0; }

const char *sbr_why(const sbr_route *r) { return r->x != NULL ? r->x->why : ""; }

/* ---- places that are moved --------------------------------------------------------------- */

int sbr_mark(const sbr *g, const sbr_route *r, int i, sbx_pt *at)
{
    const track *t, *all;
    if (r->x == NULL || i < 0 || i >= r->n)
        return 0;
    t = &r->x->now.s[i]->t;
    all = &r->x->now.s[r->n - 1]->t;
    *at = sbv_from(&g->pl, t->c[t->n - 1u].p);
    return i + 1 == r->n || passes(all, t, 8.0) >= 0.0;
}

static sbr_place guide_of(const step *s, int k)
{
    sbr_place p;
    p.surface = s->guide[k].surf;
    p.at = s->guide[k].at;
    return p;
}

/* The state in which step i goes there instead, and those after it on from there. to NULL: from step i on the same places again. */
static int moved(const sbr *g, struct sbr_way *x, const state *was, state *st, int i, const sbr_place *to)
{
    size_t cut;
    int k, j;
    state_copy(st, was, i);
    for (k = i; k < was->n; k++) {
        const step *s = was->s[k];
        int here = to != NULL && k == i, n;
        const sbr_place *p = here ? to : &s->at;
        int kind = kind_of(g, p);
        const track *base = base_of(g, x, st, &n);
        track t;
        memset(&t, 0, sizeof t);
        if (k > i && n < st->n)
            goto bad;
        if (here && s->nguide > 0)
            base = &s->t; /* what was drawn stays; its end is somewhere else */
        for (j = 0; !here && j < s->nguide; j++) {
            sbr_place one = guide_of(s, j);
            if (extend(g, x, base, st->head, &one, &CLICK, &x->next, &cut) != 0)
                goto bad_t;
            track_free(&t);
            t = x->next;
            memset(&x->next, 0, sizeof x->next);
            base = &t;
        }
        if (s->nguide == 0 || here) {
            if (extend(g, x, base, st->head, p, &CLICK, &x->next, &cut) != 0)
                goto bad_t;
            track_free(&t);
            t = x->next;
            memset(&x->next, 0, sizeof x->next);
        }
        if (add_step(st, p, &t) != 0)
            goto bad_t;
        if (s->nguide > 0 && kind != SBX_RUNWAY && kind != SBX_PARKING) {
            step *made = st->s[st->n - 1];
            made->nguide = s->nguide;
            made->t.drawn = 1;
            memcpy(made->guide, s->guide, sizeof made->guide);
            if (here) {
                made->guide[made->nguide - 1].surf = p->surface;
                made->guide[made->nguide - 1].at = p->at;
            }
        }
        continue;
    bad_t:
        track_free(&t);
        goto bad;
    }
    return 0;
bad:
    state_drop(st);
    return -1;
}

int sbr_move_try(const sbr *g, sbr_route *r, int i, const sbr_place *to, sbr_piece *out)
{
    struct sbr_way *x = r->x;
    state st;
    int bad;
    memset(out, 0, sizeof *out);
    if (!valid(g, r, to) || i < 0 || i >= r->n || moved(g, x, &x->now, &st, i, to) != 0)
        return -1;
    track_begin(&x->try, &st.s[st.n - 1]->t, st.s[st.n - 1]->t.n);
    bad = piece(g, x, &x->now.s[r->n - 1]->t, &x->try, &st.s[st.n - 1]->at, out) != 0;
    tail_first(x, out);
    state_drop(&st);
    return bad ? -1 : 0;
}

int sbr_move(const sbr *g, sbr_route *r, int i, const sbr_place *to)
{
    state st;
    if (!valid(g, r, to) || i < 0 || i >= r->n || moved(g, r->x, &r->x->now, &st, i, to) != 0)
        return -1;
    return no_push(g, r->x, NULL, to, commit(g, r, &st));
}

/* ---- drawing with the button held -------------------------------------------------------- */

int sbr_pen_down(const sbr *g, sbr_route *r, const sbr_place *from, int anew)
{
    struct sbr_way *x = r->x;
    const track *base;
    state st;
    size_t cut;
    int n, bad = 0;
    if (x == NULL || (from != NULL && !valid(g, r, from)))
        return -1;
    state_copy(&st, &x->now, anew ? 0 : x->now.n);
    if (anew)
        memset(st.head, 0, sizeof st.head);
    open_end(g, x, &st);
    base = base_of(g, x, &st, &n);
    if (from != NULL)
        bad = extend(g, x, base, st.head, from, &CLICK, &x->draw, &cut) != 0;
    else
        track_begin(&x->draw, base, base->n);
    x->pen_ft = 0.0;
    x->side = 0;
    x->nguess = 1;
    x->guess[0][0].cost = 0.0;
    track_begin(&x->guess[0][0].t, &x->draw, x->draw.n);
    x->pen_at = x->draw.n > 0 ? x->draw.c[x->draw.n - 1u].p : sbv_to(&g->pl, begins(x));
    x->pen = !bad;
    x->pen_n = anew ? -1 : 0;
    state_drop(&st);
    return bad ? -1 : 0;
}

/* Where one step of the pen ended is no corner, when the next one goes straight on. */
static void straighten(track *t, size_t i)
{
    if (i == 0 || i + 1u >= t->n || t->c[i].v != NONE || t->c[i].must || t->c[i].surf < 0 || t->c[i].surf != t->c[i + 1u].surf ||
        t->c[i - 1u].surf != t->c[i].surf || fabs(sbx_angle(bearing(t->c[i - 1u].p, t->c[i].p), bearing(t->c[i].p, t->c[i + 1u].p))) > 2.0)
        return;
    memmove(&t->c[i], &t->c[i + 1u], (t->n - i - 1u) * sizeof t->c[0]);
    t->n--;
}

/* The places on taxiways that a place of the mouse can mean: one for each taxiway near it. */
static size_t meant(const sbr *g, sbv_xy p, double reach_ft, int push, foot out[GUESSES])
{
    size_t i, k, n = 0;
    uint32_t v;
    double t;
    for (i = 0; i < g->ns; i++) {
        foot f;
        memset(&f, 0, sizeof f);
        f.off = reach_ft * (g->s[i].kind == SBX_RUNWAY ? 0.5 : 1.0);
        f.surf = -1;
        for (v = g->s[i].first; is_way(&g->s[i]) && !(push && g->s[i].kind == SBX_RUNWAY) && v + 1u < g->s[i].first + g->s[i].n; v++) {
            double d = sbv_dist(p, g->v[v].p, g->v[v + 1u].p, &t);
            if (d >= f.off)
                continue;
            f.off = d;
            f.p = between(g->v[v].p, g->v[v + 1u].p, t);
            f.surf = (int)i;
            f.seg = v;
        }
        if (f.surf < 0 || (n == GUESSES && f.off >= out[n - 1u].off))
            continue;
        for (k = n < GUESSES ? n++ : n - 1u; k > 0 && out[k - 1u].off > f.off; k--)
            out[k] = out[k - 1u];
        out[k] = f;
    }
    return n;
}

/* The pen is there now, a short way from where it was. Each way that can be meant goes on to each of the places that can be
 * meant now; for each of these the best one stays. A way is worse the farther it is from where the mouse went, and by what it is
 * longer than that. all: on from the best one alone, however far it is. 1, or 0: there is no way. */
static int pen_step(const sbr *g, struct sbr_way *x, const foot *f, size_t n, double reach_ft, int all)
{
    search *q = &x->q;
    const char *head = x->pen_n < 0 ? "" : x->now.head;
    struct guess *from = x->guess[x->side], *to = x->guess[!x->side], one;
    double least;
    size_t i, m;
    int k;
    for (i = 0; i < n; i++)
        to[i].cost = NEVER;
    for (k = 0; k < (all ? 1 : x->nguess); k++) {
        track *t = &from[k].t;
        double most = 3.0 * x->pen_ft + 2.0 * reach_ft;
        if (search_begin(g, q, &DRAW, -1, 0) != 0)
            return 0;
        q->limit = all ? NEVER : most;
        seed_track(g, x, q, t, head, 1, q->limit);
        run(g, q);
        if (q->bad)
            return 0;
        for (i = 0; i < n; i++) {
            double back = NEVER, c;
            size_t on = on_track(t, f[i].p, 3.0, &back);
            goal best;
            best.d = NEVER;
            look(g, q, &f[i], 0.0, &best);
            c = fmin(back, best.d);
            if (c >= DRAW.round)
                continue;
            c = from[k].cost + fmax(0.0, c - x->pen_ft) + x->pen_ft * f[i].off / reach_ft;
            if (c >= to[i].cost)
                continue;
            if (on > 0 && back <= best.d)
                (void)shorten(g, t, on, &f[i], &to[i].t);
            else
                straighten(&to[i].t, trace(g, q, t, best.i, &best.f, &to[i].t) - 1u);
            to[i].cost = to[i].t.bad ? NEVER : c;
            to[i].t.bad = 0;
        }
    }
    for (i = 0; i < n; i++) { /* the best one first */
        one = to[i];
        for (m = i; m > 0 && to[m - 1u].cost > one.cost; m--)
            to[m] = to[m - 1u];
        to[m] = one;
    }
    least = to[0].cost;
    if (least >= NEVER)
        return 0;
    for (i = 0; i < n && to[i].cost <= least + GUESS_FT; i++)
        to[i].cost -= least;
    x->nguess = (int)i;
    x->side = !x->side;
    x->pen_ft = 0.0;
    return 1;
}

void sbr_pen_to(const sbr *g, sbr_route *r, sbx_pt at, double reach_ft)
{
    struct sbr_way *x = r->x;
    sbv_xy to = sbv_to(&g->pl, at), from;
    double least = 0.0;
    int i, n;
    if (x == NULL || !x->pen || reach_ft <= 0.0)
        return;
    from = x->pen_at;
    n = (int)fmin(12.0, 1.0 + dist(from, to) / fmax(reach_ft / 2.0, 30.0));
    for (i = 1; i <= n; i++) {
        foot f[GUESSES];
        size_t m = meant(g, between(from, to, (double)i / (double)n), reach_ft, x->who.push, f);
        x->pen_ft += dist(from, to) / (double)n;
        if (m > 0 && !pen_step(g, x, f, m, reach_ft, 0))
            (void)pen_step(g, x, f, m, reach_ft, 1);
    }
    x->pen_at = to;
    x->q.no = 0;
    for (i = 0, n = 0; i < x->nguess; i++) { /* shown is the one that also ends where the mouse is */
        const struct guess *m = &x->guess[x->side][i];
        double c = m->cost + (m->t.n > 0 ? dist(m->t.c[m->t.n - 1u].p, to) : 0.0);
        if (i == 0 || c < least) {
            least = c;
            n = i;
        }
    }
    track_begin(&x->draw, &x->guess[x->side][n].t, x->guess[x->side][n].t.n);
}

int sbr_pen_shown(const sbr *g, sbr_route *r, sbr_piece *out)
{
    memset(out, 0, sizeof *out);
    if (r->x == NULL || !r->x->pen || piece(g, r->x, r->x->pen_n < 0 ? &nothing : way_of(g, r->x, &r->x->now), &r->x->draw, NULL, out) != 0)
        return -1;
    tail_first(r->x, out);
    return 0;
}

int sbr_pen_up(const sbr *g, sbr_route *r, const sbr_place *to)
{
    struct sbr_way *x = r->x;
    const track *base;
    const corner *c;
    sbr_place end;
    leg l[RUNS];
    state st;
    size_t i, nl, cut = 0;
    double from;
    step *s;
    int n;
    if (x == NULL || !x->pen)
        return -1;
    x->pen = 0;
    state_copy(&st, &x->now, x->pen_n < 0 ? 0 : x->now.n);
    if (x->pen_n < 0)
        memset(st.head, 0, sizeof st.head);
    open_end(g, x, &st);
    base = base_of(g, x, &st, &n);
    while (to != NULL && x->draw.n > 1u && x->draw.c[x->draw.n - 1u].surf >= 0 && g->s[x->draw.c[x->draw.n - 1u].surf].kind == SBX_RUNWAY)
        x->draw.n--; /* that is where it goes to: how, is found as after a click */
    c = x->draw.n > 0 ? &x->draw.c[x->draw.n - 1u] : NULL;
    cut = common(base, &x->draw);
    if (c != NULL && c->surf != BESIDE && !(cut == x->draw.n && cut == base->n)) {
        from = 0.0;
        for (i = 1; i < cut; i++)
            from += dist(x->draw.c[i - 1u].p, x->draw.c[i].p);
        nl = legs_of(g, &x->draw, l);
        end.at = sbv_from(&g->pl, c->p);
        end.surface = c->surf >= 0 ? c->surf : nearest(g, -1, c->p).surf;
        track_begin(&x->next, &x->draw, x->draw.n);
        if (x->next.bad || add_step(&st, &end, &x->next) != 0)
            goto bad;
        s = st.s[st.n - 1];
        s->t.no = ++x->no;
        s->t.drawn = 1;
        for (i = 0; i < nl && s->nguide + 1 < GUIDES; i++) {
            double a = fmax(l[i].from, from);
            if (l[i].group < 0 || l[i].to - a < SHORT_RUN || g->s[l[i].group].kind != SBX_TAXIWAY)
                continue;
            s->guide[s->nguide].surf = l[i].group;
            s->guide[s->nguide++].at = sbv_from(&g->pl, along_track(&x->draw, (a + l[i].to) / 2.0));
        }
        s->guide[s->nguide].surf = end.surface;
        s->guide[s->nguide++].at = end.at;
    } else if (to == NULL) {
        state_drop(&st);
        return SBR_NOTHING;
    }
    if (to != NULL && (!valid(g, r, to) || clicked(g, x, &st, to) != 0))
        goto bad;
    return commit(g, r, &st);
bad:
    state_drop(&st);
    return -1;
}

void sbr_pen_cancel(sbr_route *r)
{
    if (r->x != NULL)
        r->x->pen = 0;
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
