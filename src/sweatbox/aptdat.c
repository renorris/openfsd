/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* One airport of an apt.dat (aptdat.h): its rows as structures. */
#include "sweatbox/aptdat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptrow.h"
#include "sweatbox/geom.h"
#include "sweatbox/text.h"

/* The largest airports have 1300 nodes and edges and 40000 points of pavement. */
#define MAX_TEXT (64u * 1024u * 1024u)
#define MAX_RUNWAYS 100u
#define MAX_NODES 50000u
#define MAX_RAMPS 10000u
#define MAX_SIGNS 20000u
#define MAX_FREQS 200u
#define MAX_RINGS 20000u
#define MAX_RING_POINTS 500000u
#define MAX_HOLDS 20000u
#define CURVE_FT 1.0         /* how far a flattened curve is off at most, about */
#define CURVE_STEPS 16
#define FT_PER_DEG 364000.0

/* ---- rows --------------------------------------------------------------------- */

static int blank(char c) { return c == ' ' || c == '\t'; }

int aptrow_word(slice *rest, slice *w)
{
    size_t i = 0, k;
    while (i < rest->n && blank(rest->p[i]))
        i++;
    for (k = i; k < rest->n && !blank(rest->p[k]); k++)
        ;
    *w = slice_make(rest->p + i, k - i);
    *rest = slice_drop(*rest, k);
    return w->n > 0;
}

size_t aptrow_words(slice s, slice *w, size_t max)
{
    size_t n = 0;
    while (n < max && aptrow_word(&s, &w[n]))
        n++;
    return n;
}

int aptrow_code(slice *s)
{
    size_t i = 0;
    int v = 0;
    while (i < s->n && blank(s->p[i]))
        i++;
    if (i == s->n || s->p[i] < '0' || s->p[i] > '9')
        return -1;
    for (; i < s->n && s->p[i] >= '0' && s->p[i] <= '9'; i++) {
        v = 10 * v + (s->p[i] - '0');
        if (v > 99999)
            return -1;
    }
    if (i < s->n && !blank(s->p[i]))
        return -1;
    *s = slice_drop(*s, i);
    return v;
}

void aptrow_text(char *dst, size_t cap, slice s)
{
    size_t n = 0;
    char *t;
    dst[0] = '\0';
    s = sbxt_trim(s);
    if (s.n > 4u * cap)
        s.n = 4u * cap;
    t = memchr(s.p, '\0', s.n) == NULL ? sbxt_load(s, SBX_FILE_MAX, &n, NULL) : NULL;
    if (t != NULL)
        sbxt_copy(dst, cap, sbxt_trim(slice_make(t, n)));
    free(t);
}

int aptrow_point(slice lat, slice lon, sbx_pt *out)
{
    sbx_pt p;
    if (slice_to_double(lat, &p.lat) != 0 || slice_to_double(lon, &p.lon) != 0 || fabs(p.lat) > 90 || fabs(p.lon) > 180)
        return -1;
    *out = p;
    return 0;
}

int aptrow_header(int code, slice s, aptdat_entry *out)
{
    slice w;
    double elev;
    int i;
    memset(out, 0, sizeof *out);
    if (!aptrow_word(&s, &w) || slice_to_double(w, &elev) != 0 || fabs(elev) > 30000)
        return -1;
    for (i = 0; i < 2; i++)
        if (!aptrow_word(&s, &w))
            return -1;
    if (!aptrow_word(&s, &w))
        return -1;
    aptrow_text(out->id, sizeof out->id, w);
    if (out->id[0] == '\0')
        return -1;
    aptrow_text(out->name, sizeof out->name, s);
    out->elev_ft = (float)elev;
    out->kind = (uint8_t)code;
    return 0;
}

void aptrow_meta(slice s, aptdat_entry *e)
{
    slice key, v;
    if (!aptrow_word(&s, &key) || !aptrow_word(&s, &v))
        return;
    if (slice_eq_cstr(key, "icao_code"))
        aptrow_text(e->icao, sizeof e->icao, v);
    else if (slice_eq_cstr(key, "faa_code") || (slice_eq_cstr(key, "local_code") && e->faa[0] == '\0'))
        aptrow_text(e->faa, sizeof e->faa, v);
}

/* ---- growing arrays ------------------------------------------------------------ */

/* Room for one more: v again, or NULL (no memory, or it would be more than max). */
static void *grow(void *v, size_t n, size_t *cap, size_t max, size_t size)
{
    size_t c;
    void *w;
    if (n < *cap)
        return v;
    if (n >= max)
        return NULL;
    c = *cap ? 2u * *cap : 32u;
    w = realloc(v, (c < max ? c : max) * size);
    if (w != NULL)
        *cap = c < max ? c : max;
    return w;
}

/* One more element at the end of an array, zeroed, or NULL. Needs `void *tmp`. */
#define ADD(array, count, capacity, max) \
    ((tmp = grow((array), (count), &(capacity), (max), sizeof *(array))) == NULL \
         ? NULL : ((array) = tmp, memset(&(array)[count], 0, sizeof *(array)), &(array)[(count)++]))

/* ---- outlines ------------------------------------------------------------------ */

typedef struct {
    sbx_pt p, c;             /* the point, and its control point */
    int curved;
    int line;                /* what is painted from it on */
} vertex;

typedef struct {
    aptdat_airport *a;
    size_t caprw, capnode, capedge, capramp, capring, capsign, capfreq, caphold;
    /* the outline or line being read */
    int kind;                /* 0 none (its points are passed over), 110 pavement, 120 line */
    int first;               /* no ring of this pavement yet */
    int started;
    vertex from, start;
    sbx_pt *pt;
    size_t npt, cappt, total;
    long last_edge;          /* the edge active zones are of, or -1 */
} parser;

static int add_point(parser *r, sbx_pt p)
{
    if (r->npt > 0 && r->pt[r->npt - 1u].lat == p.lat && r->pt[r->npt - 1u].lon == p.lon)
        return 0;
    if (r->npt == r->cappt) {
        size_t c = r->cappt ? 2u * r->cappt : 64u;
        sbx_pt *v = realloc(r->pt, c * sizeof *v);
        if (v == NULL)
            return -1;
        r->pt = v;
        r->cappt = c;
    }
    r->pt[r->npt++] = p;
    return 0;
}

static sbx_pt mirror(sbx_pt p, sbx_pt c)
{
    sbx_pt m;
    m.lat = 2 * p.lat - c.lat;
    m.lon = 2 * p.lon - c.lon;
    return m;
}

/* From a to b, without a: a control point is for the curve after its point, and
 * mirrored for the one before. 0 or -1. */
static int curve(parser *r, const vertex *a, const vertex *b)
{
    sbx_pt c1, c2;
    double bend, kx = cos(a->p.lat * (3.14159265358979323846 / 180.0));
    int k, n;
    if ((!a->curved && !b->curved) || (a->p.lat == b->p.lat && a->p.lon == b->p.lon))
        return add_point(r, b->p);
    c1 = a->curved ? a->c : mirror(b->p, b->c);
    c2 = b->curved ? mirror(b->p, b->c) : c1;
    if (!(a->curved && b->curved)) { /* one control point: the same curve with two */
        c2.lat = b->p.lat + (c1.lat - b->p.lat) * 2 / 3;
        c2.lon = b->p.lon + (c1.lon - b->p.lon) * 2 / 3;
        c1.lat = a->p.lat + (c1.lat - a->p.lat) * 2 / 3;
        c1.lon = a->p.lon + (c1.lon - a->p.lon) * 2 / 3;
    }
    bend = fabs(a->p.lat - 2 * c1.lat + c2.lat) + fabs(c1.lat - 2 * c2.lat + b->p.lat) +
           kx * (fabs(a->p.lon - 2 * c1.lon + c2.lon) + fabs(c1.lon - 2 * c2.lon + b->p.lon));
    /* the error of n straight pieces is at most 6/8 of the bend / n^2 */
    bend = sqrt(0.75 * bend * FT_PER_DEG / CURVE_FT);
    n = bend < 1 ? 1 : bend > CURVE_STEPS ? CURVE_STEPS : (int)ceil(bend);
    for (k = 1; k < n; k++) {
        double t = (double)k / n, u = 1 - t;
        double w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
        sbx_pt p;
        p.lat = w0 * a->p.lat + w1 * c1.lat + w2 * c2.lat + w3 * b->p.lat;
        p.lon = w0 * a->p.lon + w1 * c1.lon + w2 * c2.lon + w3 * b->p.lon;
        if (add_point(r, p) != 0)
            return -1;
    }
    return add_point(r, b->p);
}

static int hold_kind(int line)
{
    switch (line > 50 ? line - 50 : line) { /* 51.. are the same with a black border */
    case 4: return APTDAT_HOLD_RUNWAY;
    case 5: return APTDAT_HOLD_OTHER;
    case 6: return APTDAT_HOLD_ILS;
    default: return 0;
    }
}

/* The pieces of a line just added, from point `from` on. 0 or -1. */
static int add_holds(parser *r, size_t from, int line)
{
    int kind = hold_kind(line);
    void *tmp;
    for (; kind != 0 && from + 1u < r->npt; from++) {
        aptdat_holdline *h = r->a->nhold < MAX_HOLDS ? ADD(r->a->hold, r->a->nhold, r->caphold, MAX_HOLDS) : NULL;
        if (h == NULL)
            return r->a->nhold < MAX_HOLDS ? -1 : 0;
        h->a = r->pt[from];
        h->b = r->pt[from + 1u];
        h->kind = kind;
    }
    return 0;
}

/* A ring is whole. 0 or -1. */
static int end_ring(parser *r)
{
    aptdat_airport *a = r->a;
    aptdat_ring *g;
    void *tmp;
    size_t n = r->npt;
    if (n > 1 && r->pt[0].lat == r->pt[n - 1u].lat && r->pt[0].lon == r->pt[n - 1u].lon)
        n--;
    r->npt = 0;
    if (n < 3 || r->total + n > MAX_RING_POINTS || a->nring >= MAX_RINGS)
        return 0;
    g = ADD(a->ring, a->nring, r->capring, MAX_RINGS);
    if (g == NULL)
        return -1;
    g->pt = malloc(n * sizeof *g->pt);
    if (g->pt == NULL)
        return -1;
    memcpy(g->pt, r->pt, n * sizeof *g->pt);
    g->npt = n;
    g->hole = !r->first;
    r->first = 0;
    r->total += n;
    return 0;
}

/* Rows 111 to 116. 0 or -1. */
static int outline_row(parser *r, int code, slice s)
{
    slice w[6];
    size_t n = aptrow_words(s, w, 6), was;
    vertex v;
    int curved = code % 2 == 0, line, i;
    if (r->kind == 0)
        return 0;
    memset(&v, 0, sizeof v);
    if (n < (curved ? 4u : 2u) || aptrow_point(w[0], w[1], &v.p) != 0 || (curved && aptrow_point(w[2], w[3], &v.c) != 0))
        return 0;
    v.curved = curved;
    for (i = curved ? 4 : 2; (size_t)i < n; i++) /* the first number is a line, those from 101 on are lights */
        if (slice_to_int(w[i], 0, 99, &line) == 0 && v.line == 0)
            v.line = line;
    if (!r->started) {
        r->npt = 0;
        r->start = v;
        r->started = 1;
        if (add_point(r, v.p) != 0)
            return -1;
    } else {
        was = r->npt > 0 ? r->npt - 1u : 0;
        if (curve(r, &r->from, &v) != 0 || add_holds(r, was, r->from.line) != 0)
            return -1;
    }
    r->from = v;
    if (code == 113 || code == 114) {
        was = r->npt > 0 ? r->npt - 1u : 0;
        if (curve(r, &v, &r->start) != 0 || add_holds(r, was, v.line) != 0)
            return -1;
    }
    if (code >= 113) {
        r->started = 0;
        if (r->kind == 110 && code <= 114)
            return end_ring(r);
    }
    /* a line nobody ended does not grow for ever */
    if (r->npt > MAX_RING_POINTS)
        r->kind = r->started = 0;
    return 0;
}

/* ---- the other rows -------------------------------------------------------------- */

static float metres(slice s, double max)
{
    double v;
    return slice_to_double(s, &v) == 0 && v > 0 && v <= max ? (float)v : 0;
}

/* Rows 100 and 101. 0 or -1. */
static int runway_row(parser *r, slice s, int water)
{
    slice w[20];
    size_t n = aptrow_words(s, w, 20);
    const size_t first = water ? 2 : 7, step = water ? 3 : 9;
    aptdat_runway q, *o;
    void *tmp;
    int k;
    memset(&q, 0, sizeof q);
    q.water = water;
    if (n < first + step + 3u)
        return 0;
    q.width_m = metres(w[0], 1000);
    for (k = 0; k < 2; k++) {
        const slice *e = w + first + (size_t)k * step;
        sbxt_copy_up(q.name[k], sizeof q.name[k], e[0]);
        if (e[0].n >= sizeof q.name[k] || aptrow_point(e[1], e[2], &q.pt[k]) != 0)
            return 0;
        if (!water && first + (size_t)k * step + 3u < n)
            q.displaced_m[k] = metres(e[3], 10000);
    }
    if (r->a->nrw >= MAX_RUNWAYS)
        return 0;
    o = ADD(r->a->rw, r->a->nrw, r->caprw, MAX_RUNWAYS);
    if (o == NULL)
        return -1;
    *o = q;
    return 0;
}

static int node_row(parser *r, slice s)
{
    slice w[4];
    aptdat_node *o;
    sbx_pt p;
    uint64_t id;
    void *tmp;
    if (aptrow_words(s, w, 4) < 4 || aptrow_point(w[0], w[1], &p) != 0 || slice_to_u64(w[3], 10, &id) != 0 || id > UINT32_MAX)
        return 0;
    o = ADD(r->a->node, r->a->nnode, r->capnode, MAX_NODES);
    if (o == NULL)
        return -1;
    o->id = (uint32_t)id;
    o->pt = p;
    return 0;
}

static int edge_row(parser *r, slice s)
{
    slice w[4];
    aptdat_edge *o;
    uint64_t id[2];
    void *tmp;
    int k;
    r->last_edge = -1;
    for (k = 0; k < 4; k++)
        if (!aptrow_word(&s, &w[k]))
            return 0;
    for (k = 0; k < 2; k++)
        if (slice_to_u64(w[k], 10, &id[k]) != 0 || id[k] > UINT32_MAX)
            return 0;
    o = ADD(r->a->edge, r->a->nedge, r->capedge, MAX_NODES);
    if (o == NULL)
        return -1;
    o->a = (uint32_t)id[0];
    o->b = (uint32_t)id[1];
    o->oneway = slice_eq_cstr(w[2], "oneway") ? 1 : 0;
    o->runway = slice_eq_cstr(w[3], "runway") ? 1 : 0;
    if (slice_has_prefix(w[3], "taxiway_") && w[3].n == 9 && w[3].p[8] >= 'A' && w[3].p[8] <= 'F')
        o->width = (uint8_t)w[3].p[8];
    aptrow_text(o->name, sizeof o->name, s);
    r->last_edge = (long)r->a->nedge - 1;
    return 0;
}

/* Is it in the list already? */
static int listed(const char *list, slice name)
{
    slice rest = slice_cstr(list);
    while (rest.n > 0) {
        size_t i;
        for (i = 0; i < rest.n && rest.p[i] != ','; i++)
            ;
        if (slice_eq(slice_make(rest.p, i), name))
            return 1;
        rest = slice_drop(rest, i + 1u);
    }
    return 0;
}

static void zone_row(parser *r, slice s)
{
    slice w[2];
    aptdat_edge *o;
    size_t i, from = 0;
    if (r->last_edge < 0 || aptrow_words(s, w, 2) < 2)
        return;
    o = &r->a->edge[r->last_edge];
    for (i = 0; i <= w[1].n; i++) {
        if (i == w[1].n || w[1].p[i] == ',') {
            slice name = slice_make(w[1].p + from, i - from);
            size_t have = strlen(o->active);
            if (name.n > 0 && name.n <= 3 && !listed(o->active, name) && have + name.n + 2u <= sizeof o->active) {
                if (have > 0)
                    o->active[have++] = ',';
                sbxt_copy_up(o->active + have, sizeof o->active - have, name);
            }
            from = i + 1u;
        }
    }
}

static int ramp_row(parser *r, int code, slice s)
{
    static const char *const kinds[] = {"gate", "tie_down", "hangar"};
    slice w[3], t;
    aptdat_ramp *o;
    sbx_pt p;
    double h;
    void *tmp;
    int k;
    for (k = 0; k < 3; k++)
        if (!aptrow_word(&s, &w[k]))
            return 0;
    if (aptrow_point(w[0], w[1], &p) != 0 || slice_to_double(w[2], &h) != 0 || fabs(h) > 1000 || r->a->nramp >= MAX_RAMPS)
        return 0;
    o = ADD(r->a->ramp, r->a->nramp, r->capramp, MAX_RAMPS);
    if (o == NULL)
        return -1;
    o->pt = p;
    o->heading = sbx_norm360(h);
    o->kind = 4;
    if (code == 1300) {
        aptrow_word(&s, &t);
        for (k = 0; k < 3; k++)
            if (slice_eq_cstr(t, kinds[k]))
                o->kind = (uint8_t)(k + 1);
        aptrow_word(&s, &t);
        aptrow_text(o->types, sizeof o->types, t);
    }
    aptrow_text(o->name, sizeof o->name, s);
    return 0;
}

static void ramp_more(parser *r, slice s)
{
    slice w;
    aptdat_ramp *o;
    if (r->a->nramp == 0)
        return;
    o = &r->a->ramp[r->a->nramp - 1u];
    if (!aptrow_word(&s, &w))
        return;
    if (w.n == 1 && w.p[0] >= 'A' && w.p[0] <= 'F')
        o->width = w.p[0];
    if (aptrow_word(&s, &w))
        aptrow_text(o->operation, sizeof o->operation, w);
    sbxt_airlines(o->airlines, sizeof o->airlines, s);
}

static int sign_row(parser *r, slice s)
{
    slice w[5];
    aptdat_sign *o;
    sbx_pt p;
    double h;
    void *tmp;
    int k;
    for (k = 0; k < 5; k++)
        if (!aptrow_word(&s, &w[k]))
            return 0;
    if (aptrow_point(w[0], w[1], &p) != 0 || slice_to_double(w[2], &h) != 0 || fabs(h) > 1000 || r->a->nsign >= MAX_SIGNS)
        return 0;
    o = ADD(r->a->sign, r->a->nsign, r->capsign, MAX_SIGNS);
    if (o == NULL)
        return -1;
    o->pt = p;
    o->heading = sbx_norm360(h);
    aptrow_text(o->text, sizeof o->text, s);
    return 0;
}

static int freq_row(parser *r, int code, slice s)
{
    static const char *const kinds[] = {"ATIS", "UNICOM", "DEL", "GND", "TWR", "APP", "DEP"};
    slice w;
    aptdat_freq *o;
    int v;
    void *tmp;
    if (!aptrow_word(&s, &w) || slice_to_int(w, 1, 999999, &v) != 0 || r->a->nfreq >= MAX_FREQS)
        return 0;
    if (code < 1000) /* in units of 10 kHz, so 118.725 was 11872 */
        v = 10 * v + (v % 10 == 2 || v % 10 == 7 ? 5 : 0);
    if (v < 2000 || v > 999999)
        return 0;
    o = ADD(r->a->freq, r->a->nfreq, r->capfreq, MAX_FREQS);
    if (o == NULL)
        return -1;
    sbxt_copy(o->kind, sizeof o->kind, slice_cstr(kinds[code % 10]));
    o->khz = (uint32_t)v;
    aptrow_text(o->name, sizeof o->name, s);
    return 0;
}

/* ---- all of it --------------------------------------------------------------------- */

static int by_id(const void *a, const void *b)
{
    const aptdat_node *x = a, *y = b;
    return (x->id > y->id) - (x->id < y->id);
}

static long find_node(const aptdat_airport *a, uint32_t id)
{
    size_t lo = 0, hi = a->nnode;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (a->node[mid].id < id)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo < a->nnode && a->node[lo].id == id ? (long)lo : -1;
}

/* Edges have ids of nodes: make them indices. Those without both ends go. */
static void link_edges(aptdat_airport *a)
{
    size_t i, n = 0;
    if (a->nnode > 0)
        qsort(a->node, a->nnode, sizeof *a->node, by_id);
    for (i = 0; i < a->nedge; i++) {
        long p = find_node(a, a->edge[i].a), q = find_node(a, a->edge[i].b);
        if (p < 0 || q < 0 || p == q)
            continue;
        a->edge[n] = a->edge[i];
        a->edge[n].a = (uint32_t)p;
        a->edge[n++].b = (uint32_t)q;
    }
    a->nedge = n;
}

/* 0, 1 (the next airport begins), or -1. */
static int one_row(parser *r, slice s, int *have)
{
    aptdat_airport *a = r->a;
    int code = aptrow_code(&s);
    if (code == 1 || code == 16 || code == 17) {
        if (*have)
            return 1;
        if (aptrow_header(code, s, &a->info) == 0)
            *have = 1;
        return 0;
    }
    if (!*have || code < 0)
        return 0;
    if (code >= 111 && code <= 116)
        return outline_row(r, code, s);
    r->kind = r->started = 0;
    switch (code) {
    case 110: case 120:
        r->kind = code;
        r->first = 1;
        return 0;
    case 100: case 101:
        return runway_row(r, s, code == 101);
    case 15: case 1300:
        return ramp_row(r, code, s);
    case 1301:
        ramp_more(r, s);
        return 0;
    case 20:
        return sign_row(r, s);
    case 50: case 51: case 52: case 53: case 54: case 55: case 56:
    case 1050: case 1051: case 1052: case 1053: case 1054: case 1055: case 1056:
        if (code % 10 == 4)
            a->info.towered = 1;
        return freq_row(r, code, s);
    case 1201:
        return node_row(r, s);
    case 1202:
        return edge_row(r, s);
    case 1204:
        zone_row(r, s);
        return 0;
    case 1206: /* for trucks; zones after it are not of the last taxi route */
        r->last_edge = -1;
        return 0;
    case 1302: {
        slice w[2];
        double v;
        aptrow_meta(s, &a->info);
        if (aptrow_words(s, w, 1) == 1 && slice_eq_cstr(w[0], "gw_credits")) {
            slice names = s;
            (void)aptrow_word(&names, &w[0]);
            aptrow_text(a->credits, sizeof a->credits, names);
        }
        if (aptrow_words(s, w, 2) == 2 && slice_to_double(w[1], &v) == 0) {
            if (slice_eq_cstr(w[0], "datum_lat") && fabs(v) <= 90)
                a->info.lat = (float)v;
            else if (slice_eq_cstr(w[0], "datum_lon") && fabs(v) <= 180)
                a->info.lon = (float)v;
            else if (slice_eq_cstr(w[0], "transition_alt") && v >= 0 && v <= 60000)
                a->transition_alt_ft = (float)v;
        }
        return 0;
    }
    default:
        return 0;
    }
}

static uint16_t count16(size_t n) { return (uint16_t)(n < 65535u ? n : 65535u); }

int aptdat_parse(slice text, aptdat_airport *out)
{
    parser r;
    slice rest = text, line;
    int have = 0, rc = 0;
    memset(out, 0, sizeof *out);
    if (text.n > MAX_TEXT)
        return -1;
    memset(&r, 0, sizeof r);
    r.a = out;
    r.last_edge = -1;
    while (rc == 0 && sbxt_line(&rest, &line))
        rc = one_row(&r, line, &have);
    free(r.pt);
    if (rc < 0 || !have) {
        aptdat_free(out);
        return -1;
    }
    link_edges(out);
    out->info.len = text.n;
    out->info.runways = count16(out->nrw);
    out->info.taxi_edges = count16(out->nedge);
    out->info.ramps = count16(out->nramp);
    if (out->info.lat == 0 && out->info.lon == 0 && out->nrw > 0) {
        out->info.lat = (float)out->rw[0].pt[0].lat;
        out->info.lon = (float)out->rw[0].pt[0].lon;
    }
    return 0;
}

void aptdat_free(aptdat_airport *a)
{
    size_t i;
    for (i = 0; i < a->nring; i++)
        free(a->ring[i].pt);
    free(a->rw);
    free(a->node);
    free(a->edge);
    free(a->ramp);
    free(a->ring);
    free(a->sign);
    free(a->freq);
    free(a->hold);
    memset(a, 0, sizeof *a);
}
