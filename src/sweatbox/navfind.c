/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reading a set of navigation data (navdata.h): by name, by place, by what an
 * operator types. Nothing here allocates. */
#include "sweatbox/navset.h"

#include <math.h>
#include <string.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/text.h"

#define USUAL (1u << SBX_NV_FIX | 1u << SBX_NV_VOR | 1u << SBX_NV_DME | 1u << SBX_NV_NDB)
#define SAME_NM 0.2          /* two points of one name this close are at one place */
#define DEG_NM 59.9          /* a degree of latitude is no less */

void sbx_nav_get_about(const sbx_nav *n, sbx_nav_about *out) { *out = n->about; }

const sbx_nav_pt *sbx_nav_point(const sbx_nav *n, uint32_t i) { return i < n->npt ? &n->pt[i] : NULL; }

size_t sbx_nav_points(const sbx_nav *n) { return n->npt; }

/* ---- by name ------------------------------------------------------------------ */

/* Capitals; 0, or -1 when no name in a set is that long. */
static int upper(char *dst, size_t cap, const char *s)
{
    size_t i;
    for (i = 0; s[i] != '\0'; i++) {
        if (i + 1u >= cap)
            return -1;
        dst[i] = sbxt_up(s[i]);
    }
    dst[i] = '\0';
    return 0;
}

size_t sbx_nav_named(const sbx_nav *n, const char *name)
{
    char id[6];
    size_t i = upper(id, sizeof id, name) == 0 ? nav_first(n, id) : n->npt;
    return i < n->npt ? nav_behind(n, id) - i : 0;
}

uint32_t sbx_nav_first(const sbx_nav *n, const char *name)
{
    char id[6];
    size_t i = upper(id, sizeof id, name) == 0 ? nav_first(n, id) : n->npt;
    return i < n->npt ? (uint32_t)i : SBX_NAV_NONE;
}

/* Which of two points at one place is meant: the navaid. */
static int rank(const sbx_nav_pt *p)
{
    return p->kind == SBX_NV_VOR ? 0 : p->kind == SBX_NV_DME ? 1 : p->kind == SBX_NV_NDB ? 2 : 3;
}

static uint32_t find(const sbx_nav *n, const char *id, sbx_pt near, const char *apt, unsigned kinds)
{
    uint32_t best = SBX_NAV_NONE;
    double least = 0;
    size_t i;
    for (i = nav_first(n, id); i < n->npt && strcmp(n->pt[i].id, id) == 0; i++) {
        const sbx_nav_pt *p = &n->pt[i];
        double d;
        if (!(kinds >> p->kind & 1u) || (best != SBX_NAV_NONE && fabs(p->pos.lat - near.lat) * DEG_NM > least + SAME_NM) || strcmp(p->apt, apt) != 0)
            continue;
        d = sbx_dist_nm(near, p->pos);
        if (best == SBX_NAV_NONE || d < least - SAME_NM || (d < least + SAME_NM && rank(p) < rank(&n->pt[best]))) {
            best = (uint32_t)i;
            least = d;
        }
    }
    return best;
}

uint32_t sbx_nav_find(const sbx_nav *n, const char *name, sbx_pt near, const char *apt, unsigned kinds)
{
    char id[6], own[5], rw[4];
    uint32_t i = SBX_NAV_NONE;
    if (upper(id, sizeof id, name) != 0 || id[0] == '\0')
        return SBX_NAV_NONE;
    kinds = kinds != 0 ? kinds : USUAL;
    if (apt != NULL && apt[0] != '\0' && upper(own, sizeof own, apt) == 0) {
        i = find(n, id, near, own, kinds);
        if (i == SBX_NAV_NONE && (kinds >> SBX_NV_RUNWAY & 1u) && nav_runway(id, rw) == 0) /* "9" */
            i = find(n, rw, near, own, 1u << SBX_NV_RUNWAY);
    }
    return i != SBX_NAV_NONE ? i : find(n, id, near, "", kinds);
}

typedef struct {
    const sbx_nav *n;
    sbx_pt near;
    const char *apt;
    uint32_t *out;
    double far[64];
    size_t m, max;
} nearest;

/* Point i, d away, into its place among those that are out: a name once, the nearest of it. */
static void offer(nearest *q, uint32_t i, double d)
{
    size_t j, k;
    if (q->m == q->max && !(d < q->far[q->m - 1u]))
        return;
    for (j = 0; j < q->m && strcmp(q->n->pt[q->out[j]].id, q->n->pt[i].id) != 0; j++)
        ;
    if (j < q->m && !(d < q->far[j]))
        return;
    k = j < q->m ? j : q->m < q->max ? q->m++ : q->m - 1u; /* the place that is free now */
    for (; k > 0 && d < q->far[k - 1u]; k--) {
        q->far[k] = q->far[k - 1u];
        q->out[k] = q->out[k - 1u];
    }
    q->far[k] = d;
    q->out[k] = i;
}

static int offer_near(void *ud, uint32_t i)
{
    nearest *q = ud;
    const sbx_nav_pt *p = &q->n->pt[i];
    if (p->apt[0] == '\0' || strcmp(p->apt, q->apt) == 0)
        offer(q, i, sbx_dist_nm(q->near, p->pos));
    return 0;
}

size_t sbx_nav_complete(const sbx_nav *n, const char *begin, sbx_pt near, const char *apt, unsigned kinds, uint32_t *out, size_t max)
{
    nearest q;
    char id[6], own[5] = "";
    size_t len, i, lo = 0, hi = n->npt;
    double r;
    q.n = n;
    q.near = near;
    q.apt = own;
    q.out = out;
    q.m = 0;
    q.max = max > sizeof q.far / sizeof q.far[0] ? sizeof q.far / sizeof q.far[0] : max;
    if (q.max == 0 || upper(id, sizeof id, begin) != 0)
        return 0;
    if (apt != NULL && upper(own, sizeof own, apt) != 0)
        own[0] = '\0';
    kinds = kinds != 0 ? kinds : USUAL;
    len = strlen(id);
    for (r = 50.0; len == 0 && r < 11000.0; r *= 3.0) { /* any name: the whole world has very many, and these are around here */
        q.m = 0;
        sbx_nav_around(n, near, r, kinds, offer_near, &q);
        if (q.m == q.max && q.far[q.m - 1u] <= r)
            return q.m;
    }
    q.m = 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (strncmp(n->pt[mid].id, id, len) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    for (i = lo; i < n->npt && strncmp(n->pt[i].id, id, len) == 0; i++)
        if (kinds >> n->pt[i].kind & 1u)
            (void)offer_near(&q, (uint32_t)i);
    return q.m;
}

/* ---- by place ------------------------------------------------------------------- */

void sbx_nav_around(const sbx_nav *n, sbx_pt at, double nm, unsigned kinds, int (*fn)(void *ud, uint32_t i), void *ud)
{
    double la, lo = 360.0, c;
    int r, r0, r1, a, b, k;
    if (!(nm >= 0 && fabs(at.lat) <= 90 && fabs(at.lon) <= 360))
        return;
    kinds = kinds != 0 ? kinds : USUAL;
    la = nm / 60.0 + 1e-6;
    if (la < 90.0 && fabs(at.lat) + la < 89.0) {
        c = sin(la * 3.14159265358979323846 / 180.0) / cos(at.lat * 3.14159265358979323846 / 180.0);
        lo = c < 1.0 ? asin(c) * 180.0 / 3.14159265358979323846 + 1e-6 : 360.0;
    }
    at.lon = sbx_angle(0, at.lon);
    r0 = (int)floor(at.lat - la > -90.0 ? at.lat - la : -90.0) + 90;
    r1 = (int)floor(at.lat + la < 90.0 ? at.lat + la : 90.0) + 90;
    r1 = r1 > 179 ? 179 : r1;
    a = lo < 179.0 ? (int)floor(at.lon - lo) + 180 : 0;
    b = lo < 179.0 ? (int)floor(at.lon + lo) + 180 : 359;
    for (r = r0; r <= r1; r++) {
        for (k = -1; k <= 1; k++) { /* the part before 180 W, the middle, the part behind 180 E */
            int from = a + k * 360 > 0 ? a + k * 360 : 0, to = b + k * 360 < 359 ? b + k * 360 : 359;
            uint32_t want = (uint32_t)(r * 360 + from), last = (uint32_t)(r * 360 + to);
            size_t l = 0, h = n->nkey, j;
            if (from > to)
                continue;
            while (l < h) {
                size_t mid = l + (h - l) / 2u;
                if (n->key[mid] < want)
                    l = mid + 1u;
                else
                    h = mid;
            }
            for (; l < n->nkey && n->key[l] <= last; l++) {
                for (j = n->first[l]; j < n->first[l + 1u]; j++) {
                    const sbx_nav_pt *p = &n->pt[n->cell[j]];
                    if ((kinds >> p->kind & 1u) && fabs(p->pos.lat - at.lat) <= la &&
                        fabs(sbx_angle(at.lon, p->pos.lon)) <= lo && fn(ud, n->cell[j]) != 0)
                        return;
                }
            }
        }
    }
}

int sbx_nav_mora_ft(const sbx_nav *n, sbx_pt at)
{
    int la, lo;
    if (n->mora == NULL || !(fabs(at.lat) <= 90 && fabs(at.lon) <= 360))
        return 0;
    la = (int)(nav_square(at) / 360u) - 90 - n->mora_lat;
    at.lon = sbx_angle(0, at.lon);
    lo = (int)(nav_square(at) % 360u) - 180 - n->mora_lon;
    lo += lo < 0 ? 360 : 0;
    if (la < 0 || la >= n->mora_nlat || lo >= n->mora_nlon)
        return 0;
    return 100 * n->mora[(size_t)la * (size_t)n->mora_nlon + (size_t)lo];
}

/* ---- what an operator types ------------------------------------------------------- */

static int digits(const char *s, size_t n, int *v)
{
    size_t i;
    *v = 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        *v = *v * 10 + (s[i] - '0');
    }
    return 0;
}

/* One half of a position: "53.42", "-6.27", "5325N", "N5325.2", "532512N", "W00616.1". Digits before the point are degrees
 * (up to three), then two for minutes, then two for seconds. Moves *s behind it. letter: with N, S (E, W for a
 * longitude) it must be 1, without 0. */
static int half(const char **s, int lon, int letter, double *out)
{
    const char *p = *s, *num;
    char plus = lon ? 'E' : 'N', minus = lon ? 'W' : 'S', c = 0;
    size_t n, f;
    double frac = 0, v, unit = 0.1;
    int deg, min = 0, sec = 0;
    if (letter && (sbxt_up(*p) == plus || sbxt_up(*p) == minus))
        c = sbxt_up(*p++);
    else if (!letter && (*p == '-' || *p == '+'))
        c = *p++ == '-' ? minus : plus;
    num = p;
    n = strspn(p, "0123456789");
    p += n;
    if (*p == '.') {
        f = strspn(++p, "0123456789");
        for (; f > 0; f--, unit /= 10)
            frac += (*p++ - '0') * unit;
    }
    if (letter && c == 0) {
        c = sbxt_up(*p);
        if (c != plus && c != minus)
            return -1;
        p++;
    }
    if (n >= 1 && n <= 3) {
        if (digits(num, n, &deg) != 0)
            return -1;
        v = deg + frac;
    } else if (letter && (n == 4 || n == 5)) {
        if (digits(num, n - 2u, &deg) != 0 || digits(num + n - 2u, 2, &min) != 0 || min > 59)
            return -1;
        v = deg + (min + frac) / 60.0;
    } else if (letter && (n == 6 || n == 7)) {
        if (digits(num, n - 4u, &deg) != 0 || digits(num + n - 4u, 2, &min) != 0 || digits(num + n - 2u, 2, &sec) != 0 ||
            min > 59 || sec > 59)
            return -1;
        v = deg + min / 60.0 + (sec + frac) / 3600.0;
    } else {
        return -1;
    }
    if (!(v <= (lon ? 180.0 : 90.0)))
        return -1;
    *out = c == minus ? -v : v;
    *s = p;
    return 0;
}

static int coordinates(const char *s, sbx_pt *out)
{
    int letter;
    for (letter = 1; letter >= 0; letter--) {
        const char *p = s;
        if (half(&p, 0, letter, &out->lat) != 0)
            continue;
        if (*p == '/' || *p == ',')
            p++;
        else if (!letter)
            continue; /* "53.42-6.27" could be anything */
        if (half(&p, 1, letter, &out->lon) == 0 && *p == '\0')
            return 0;
    }
    return -1;
}

/* A number like "20" or "12.5" up to its end. */
static int number(slice s, double most, double *v)
{
    return s.n > 0 && s.p[0] != '-' && s.p[0] != '+' && slice_to_double(s, v) == 0 && *v <= most ? 0 : -1;
}

/* "DUB/090/20", "DUB090020": the name's length, or 0. */
static size_t from_fix(const char *s, double *deg, double *nm)
{
    slice all = slice_cstr(s);
    const char *a = strchr(s, '/'), *b = a != NULL ? strchr(a + 1, '/') : NULL;
    int d, m;
    if (b != NULL)
        return number(slice_make(a + 1, (size_t)(b - a) - 1u), 360, deg) == 0 && number(slice_cstr(b + 1), 999, nm) == 0
                   ? (size_t)(a - s) : 0;
    if (a != NULL || all.n < 7 || all.n > 11 || digits(s + all.n - 6u, 3, &d) != 0 || digits(s + all.n - 3u, 3, &m) != 0 || d > 360)
        return 0;
    *deg = d;
    *nm = m;
    return all.n - 6u;
}

double nav_var(const sbx_nav *n, sbx_pt at)
{
    int year, month = 1;
    if (slice_to_int(slice_make(n->about.from, strlen(n->about.from) < 4 ? 0 : 4), 2015, 2040, &year) != 0)
        year = 2026;
    else if (strlen(n->about.from) >= 7)
        (void)slice_to_int(slice_make(n->about.from + 5, 2), 1, 12, &month);
    return (double)nav_fixed(-sbx_magvar_west(at.lat, at.lon, 0, year + (month - 1) / 12.0), NAV_PER_ANGLE) / NAV_PER_ANGLE;
}

static uint32_t any_find(const sbx_nav *n, const char *name, sbx_pt near, const char *apt)
{
    static const unsigned kinds[] = {USUAL, 1u << SBX_NV_LOC | 1u << SBX_NV_GLS, 1u << SBX_NV_AIRPORT};
    uint32_t i = SBX_NAV_NONE;
    size_t k;
    for (k = 0; k < sizeof kinds / sizeof kinds[0] && i == SBX_NAV_NONE; k++)
        i = sbx_nav_find(n, name, near, apt, kinds[k]);
    return i;
}

int sbx_nav_place(const sbx_nav *n, const char *name, sbx_pt near, const char *apt, sbx_nav_pt *out, uint32_t *i)
{
    char rw[4], id[6];
    sbx_pt at;
    double deg, nm;
    size_t len;
    uint32_t k = SBX_NAV_NONE;
    if (apt != NULL && nav_runway(name, rw) == 0)
        k = sbx_nav_find(n, rw, near, apt, 1u << SBX_NV_RUNWAY);
    if (k == SBX_NAV_NONE)
        k = any_find(n, name, near, apt);
    if (k != SBX_NAV_NONE) {
        *out = n->pt[k];
        *i = k;
        return 0;
    }
    if (coordinates(name, &at) != 0) {
        const sbx_nav_pt *p;
        len = from_fix(name, &deg, &nm);
        if (len == 0 || len >= sizeof id)
            return -1;
        memcpy(id, name, len);
        id[len] = '\0';
        k = any_find(n, id, near, apt);
        if (k == SBX_NAV_NONE)
            return -1;
        p = &n->pt[k];
        at = sbx_offset(p->pos, deg + p->var, nm); /* a radial is the station's */
    }
    memset(out, 0, sizeof *out);
    out->kind = SBX_NV_FIX;
    memcpy(out->id, SBX_NAV_PLACE, sizeof SBX_NAV_PLACE);
    sbxt_copy_up(out->name, sizeof out->name, slice_cstr(name));
    out->pos = at;
    out->var = (float)nav_var(n, at);
    *i = SBX_NAV_NONE;
    return 0;
}

/* ---- airways, routes, holds --------------------------------------------------------- */

size_t sbx_nav_airways(const sbx_nav *n) { return n->naw; }

const sbx_nav_airway *sbx_nav_airway_at(const sbx_nav *n, size_t i) { return i < n->naw ? &n->aw[i] : NULL; }

const sbx_nav_airway *sbx_nav_airway_find(const sbx_nav *n, const char *id)
{
    char up[8];
    size_t lo = 0, hi = n->naw;
    if (upper(up, sizeof up, id) != 0)
        return NULL;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int c = strcmp(n->aw[mid].id, up);
        if (c == 0)
            return &n->aw[mid];
        if (c < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

/* The first route that comes behind (or not before) that airport, kind and name. id "": before all names. */
static size_t route_at(const sbx_nav *n, uint32_t apt, int kind, const char *id, int behind)
{
    size_t lo = 0, hi = n->nrt;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const sbx_nav_route *r = &n->rt[mid];
        int c = r->apt < apt ? -1 : r->apt > apt;
        if (c == 0)
            c = (int)r->kind - kind;
        if (c == 0)
            c = strcmp(r->id, id);
        if (c < 0 || (c == 0 && behind))
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

/* The routes from i to k (without that one). */
static size_t some(const sbx_nav *n, size_t i, size_t k, const sbx_nav_route **first)
{
    *first = k > i ? &n->rt[i] : NULL;
    return k > i ? k - i : 0;
}

uint32_t sbx_nav_airport(const sbx_nav *n, const char *apt)
{
    char icao[6];
    return upper(icao, sizeof icao, apt) == 0 ? nav_airport(n, icao) : SBX_NAV_NONE;
}

size_t sbx_nav_routes(const sbx_nav *n, const char *apt, const sbx_nav_route **first)
{
    uint32_t a = sbx_nav_airport(n, apt);
    return a == SBX_NAV_NONE ? some(n, 0, 0, first) : some(n, route_at(n, a, 0, "", 0), route_at(n, a + 1u, 0, "", 0), first);
}

size_t sbx_nav_routes_from(const sbx_nav *n, const char *apt, int kind, const char *begin, const sbx_nav_route **first)
{
    uint32_t a = sbx_nav_airport(n, apt);
    return a == SBX_NAV_NONE ? some(n, 0, 0, first) : some(n, route_at(n, a, kind, begin, 0), route_at(n, a, kind + 1, "", 0), first);
}

size_t sbx_nav_procedure(const sbx_nav *n, const char *apt, int kind, const char *id, const sbx_nav_route **first)
{
    char up[8];
    uint32_t a = upper(up, sizeof up, id) == 0 ? sbx_nav_airport(n, apt) : SBX_NAV_NONE;
    return a == SBX_NAV_NONE ? some(n, 0, 0, first) : some(n, route_at(n, a, kind, up, 0), route_at(n, a, kind, up, 1), first);
}

const sbx_nav_route *sbx_nav_route_find(const sbx_nav *n, const char *apt, int kind, const char *id, int part, const char *trans)
{
    const sbx_nav_route *r, *serves = NULL;
    size_t k = sbx_nav_procedure(n, apt, kind, id, &r);
    char rw[4];
    int runway = trans != NULL && nav_runway(trans, rw) == 0;
    for (; k > 0; k--, r++) {
        if (part != 0 && r->part != part)
            continue;
        if (trans == NULL || sbxt_icmp(r->trans, trans) == 0)
            return r;
        if (!runway || (r->part != SBX_NR_RUNWAY && r->part != SBX_NR_COMMON) || !sbx_nav_serves(r->trans, rw))
            continue;
        if (strcmp(r->trans, rw) == 0) /* "9" for "09" */
            return r;
        if (serves == NULL || (serves->trans[0] == '\0' && r->trans[0] != '\0'))
            serves = r;
    }
    return serves;
}

int sbx_nav_serves(const char *trans, const char *runway)
{
    char t[4], r[4];
    if (trans[0] == '\0' || sbxt_icmp(trans, "ALL") == 0)
        return 1;
    if (nav_runway(trans, t) != 0 || nav_runway(runway, r) != 0 || t[0] != r[0] || t[1] != r[1])
        return 0;
    return t[2] == r[2] || t[2] == 'B';
}

size_t sbx_nav_holds(const sbx_nav *n, const sbx_nav_hold **first)
{
    *first = n->hold;
    return n->nhold;
}

const sbx_nav_hold *sbx_nav_hold_at(const sbx_nav *n, uint32_t fix)
{
    size_t lo = 0, hi = n->nhold;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (n->hold[mid].fix < fix)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo < n->nhold && n->hold[lo].fix == fix ? &n->hold[lo] : NULL;
}
