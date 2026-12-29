/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airspaces of a set of navigation data (navdata.h): what is true of them, where they are, and which ones go into a
 * set. Those are the ones that a speed limit needs where they are (speedlaw.h): of a class that it holds below or in, or
 * from the ground up around an airport that it holds near. Of the latter only the airport stays, if nothing else counts.
 * Outlines come with a corner for each degree or two of a circle: they are kept to some 300 feet. */
#include "sweatbox/navset.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/speedlaw.h"

#define OFF_NM 0.05          /* so far an outline may be from the one of the source */
#define FAR_NM 200.0         /* an airport farther away does not say whose land it is */

/* ---- one ------------------------------------------------------------------------------------ */

static int num_cmp(double a, double b) { return a < b ? -1 : a > b; }

int nav_space_cmp(const sbx_nav_space *a, const sbx_nav_space *b)
{
    int c = (int)a->kind - (int)b->kind;
    size_t i;
    if (c == 0)
        c = (int)a->ground - (int)b->ground;
    if (c == 0)
        c = num_cmp(a->low_ft, b->low_ft);
    if (c == 0)
        c = num_cmp(a->high_ft, b->high_ft);
    if (c == 0)
        c = a->apt < b->apt ? -1 : a->apt > b->apt;
    if (c == 0)
        c = a->n < b->n ? -1 : a->n > b->n;
    for (i = 0; c == 0 && i < a->n; i++) {
        c = num_cmp(a->p[i].lat, b->p[i].lat);
        if (c == 0)
            c = num_cmp(a->p[i].lon, b->p[i].lon);
    }
    return c;
}

int nav_space_ok(const sbx_nav *n, const sbx_nav_space *a)
{
    size_t i;
    if (a->kind < SBX_NA_A || a->kind >= SBX_NA_KINDS || a->ground > 1 || (a->ground && a->low_ft != 0) || a->low_ft < -2000 ||
        a->high_ft > 100000 || a->low_ft > a->high_ft || a->n > NAV_SPACE_CORNERS_MAX)
        return 0;
    if (a->apt != SBX_NAV_NONE && (!a->ground || a->apt >= n->npt || n->pt[a->apt].kind != SBX_NV_AIRPORT))
        return 0;
    for (i = 0; i < a->n; i++)
        if (!(a->p[i].lat >= -90 && a->p[i].lat <= 90 && a->p[i].lon > -180 && a->p[i].lon <= 180))
            return 0;
    return a->n >= 3 || (a->n == 0 && a->apt != SBX_NAV_NONE);
}

void nav_space_box(sbx_nav_space *a)
{
    double at = 0.0, lo = 0.0, hi = 0.0;
    size_t i;
    a->south = a->north = a->west = a->wide = 0.0;
    if (a->n == 0)
        return;
    a->south = a->north = a->p[0].lat;
    for (i = 1; i < a->n; i++) {
        a->south = fmin(a->south, a->p[i].lat);
        a->north = fmax(a->north, a->p[i].lat);
        at += sbx_angle(a->p[i - 1u].lon, a->p[i].lon);
        lo = fmin(lo, at);
        hi = fmax(hi, at);
    }
    a->west = sbx_norm360(a->p[0].lon + lo);
    a->wide = fmin(hi - lo, 360.0);
}

int sbx_nav_space_near(const sbx_nav_space *a, sbx_pt at, double nm)
{
    double la = nm / 59.9, most = fmax(fabs(a->south), fabs(a->north)) + la, lo;
    if (a->n == 0 || at.lat < a->south - la || at.lat > a->north + la)
        return 0;
    lo = most < 89.0 ? la / cos(most * 3.14159265358979323846 / 180.0) : 360.0;
    return a->wide + 2.0 * lo >= 360.0 || sbx_norm360(at.lon - a->west + lo) <= a->wide + 2.0 * lo;
}

int sbx_nav_space_has(const sbx_nav_space *a, sbx_pt at)
{
    size_t i, j;
    int in = 0;
    if (!sbx_nav_space_near(a, at, 0.001))
        return 0;
    for (i = 0, j = a->n - 1u; i < a->n; j = i++) {
        double yi = a->p[i].lat - at.lat, yj = a->p[j].lat - at.lat, xi, xj;
        if ((yi > 0.0) == (yj > 0.0))
            continue;
        xi = sbx_angle(at.lon, a->p[i].lon);
        xj = sbx_angle(at.lon, a->p[j].lon);
        if (xi + (xj - xi) * yi / (yi - yj) > 0.0)
            in = !in;
    }
    return in;
}

size_t sbx_nav_spaces(const sbx_nav *n, const sbx_nav_space **first)
{
    *first = n->space;
    return n->nspace;
}

/* ---- the airport nearest to a place ------------------------------------------------------------ */

typedef struct {
    const sbx_nav *n;
    const sbx_nav_space *in;     /* only those inside it, or NULL */
    sbx_pt at;
    double nm;
    uint32_t i;
} nearest_apt;

static int nearer(void *ud, uint32_t i)
{
    nearest_apt *v = ud;
    const sbx_nav_pt *p = &v->n->pt[i];
    double d = sbx_dist_nm(v->at, p->pos);
    if ((v->in == NULL ? p->region[0] != '\0' : sbx_nav_space_has(v->in, p->pos)) && (d < v->nm || (d == v->nm && i < v->i))) {
        v->nm = d;
        v->i = i;
    }
    return 0;
}

static uint32_t airport_near(const sbx_nav *n, sbx_pt at, double nm, const sbx_nav_space *in)
{
    static const double steps[] = {30.0, 90.0};  /* most are found at once */
    nearest_apt v;
    size_t i;
    v.n = n;
    v.in = in;
    v.at = at;
    for (i = 0; i <= sizeof steps / sizeof steps[0]; i++) {
        double r = i < sizeof steps / sizeof steps[0] ? fmin(steps[i], nm) : nm;
        v.nm = r;
        v.i = SBX_NAV_NONE;
        sbx_nav_around(n, at, r, 1u << SBX_NV_AIRPORT, nearer, &v);
        if (v.i != SBX_NAV_NONE || r >= nm)
            break;
    }
    return v.i;
}

void sbx_nav_region(const sbx_nav *n, sbx_pt at, double nm, char out[3])
{
    uint32_t i = airport_near(n, at, nm, NULL);
    memset(out, 0, 3);
    if (i != SBX_NAV_NONE)
        memcpy(out, n->pt[i].region, 3);
}

/* ---- the builder's -------------------------------------------------------------------------------- */

/* Which corners between a and z have to stay, so that the outline is nowhere farther off than OFF_NM. */
static void thin(const sbx_pt *p, unsigned char *stay, size_t a, size_t z)
{
    size_t todo[64][2], n = 1, i, worst;
    todo[0][0] = a;
    todo[0][1] = z;
    while (n > 0) {
        double k, bx, by, len, far = OFF_NM;
        a = todo[--n][0];
        z = todo[n][1];
        k = 60.0 * cos(p[a].lat * 3.14159265358979323846 / 180.0);
        bx = sbx_angle(p[a].lon, p[z].lon) * k;
        by = (p[z].lat - p[a].lat) * 60.0;
        len = bx * bx + by * by;
        for (i = a + 1u, worst = 0; i < z; i++) {
            double x = sbx_angle(p[a].lon, p[i].lon) * k, y = (p[i].lat - p[a].lat) * 60.0, t = len > 0.0 ? (x * bx + y * by) / len : 0.0, d;
            t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
            d = hypot(x - t * bx, y - t * by);
            if (d > far) {
                far = d;
                worst = i;
            }
        }
        if (worst == 0)
            continue;
        stay[worst] = 1;
        if (n + 2u > sizeof todo / sizeof todo[0]) { /* it cannot, with the smaller part last: but keep all rather than lose one */
            memset(stay + a, 1, z - a);
            continue;
        }
        /* the larger part first, so that the other one is done before it: the list stays short */
        i = worst - a > z - worst;
        todo[n][0] = i ? a : worst;
        todo[n++][1] = i ? worst : z;
        todo[n][0] = i ? worst : a;
        todo[n++][1] = i ? z : worst;
    }
}

static double corner(double deg) { return (double)nav_fixed(deg, NAV_PER_CORNER) / NAV_PER_CORNER; }

/* The outline as a set keeps it, into q (n corners): how many, 0: nothing is left of it. */
static size_t outline(const sbx_pt *p, size_t n, sbx_pt *q, unsigned char *stay)
{
    size_t i, m = 0, far = 0, two;
    double most = 0.0;
    for (i = 0; i < n; i++) {
        sbx_pt c;
        c.lat = corner(p[i].lat);
        c.lon = corner(sbx_angle(0.0, p[i].lon));
        c.lon = c.lon <= -180.0 ? 180.0 : c.lon;
        if (m == 0 || c.lat != q[m - 1u].lat || c.lon != q[m - 1u].lon)
            q[m++] = c;
    }
    while (m > 1u && q[m - 1u].lat == q[0].lat && q[m - 1u].lon == q[0].lon)
        m--;
    if (m < 3u)
        return 0;
    for (i = 1; i < m; i++) { /* it is closed: between two corners that are far apart, and back */
        double d = sbx_dist_nm(q[0], q[i]);
        if (d > most) {
            most = d;
            far = i;
        }
    }
    q[m] = q[0];
    memset(stay, 0, m + 1u);
    stay[0] = stay[far] = 1;
    thin(q, stay, 0, far);
    thin(q, stay, far, m);
    for (i = 0, two = 0; i < m; i++)
        if (stay[i])
            q[two++] = q[i];
    return two >= 3u ? two : 0;
}

void nav_spaces_free(nav_raw_spaces *v)
{
    free(v->v);
    free(v->p);
    memset(v, 0, sizeof *v);
}

int nav_spaces_add(nav_raw_spaces *v, int kind, sbx_navb_level low, sbx_navb_level high, const sbx_pt *p, size_t n)
{
    nav_raw_space *s;
    unsigned char *stay;
    size_t i, m;
    for (i = 0; i < n; i++)
        if (!(p[i].lat >= -90 && p[i].lat <= 90 && p[i].lon >= -180 && p[i].lon <= 180))
            return 0;
    if (kind < SBX_NA_A || kind >= SBX_NA_KINDS || n < 3u || n > 20000u || low.ft > 100000 || low.ft < -2000 || (low.ground && low.ft < 0) ||
        (high.ground == low.ground && high.ft <= low.ft) || high.ft < 0)
        return 0;
    if (v->n >= 200000u || v->np + n + 1u > 8000000u)
        return -1;
    if (v->n == v->cap) {
        size_t c = v->cap ? 2u * v->cap : 1024u;
        nav_raw_space *t = realloc(v->v, c * sizeof *t);
        if (t == NULL)
            return -1;
        v->v = t;
        v->cap = c;
    }
    if (v->np + n + 1u > v->capp) {
        size_t c = v->capp ? 2u * v->capp : 65536u;
        sbx_pt *t;
        while (c < v->np + n + 1u)
            c *= 2u;
        t = realloc(v->p, c * sizeof *t);
        if (t == NULL)
            return -1;
        v->p = t;
        v->capp = c;
    }
    stay = malloc(n + 1u);
    if (stay == NULL)
        return -1;
    m = outline(p, n, v->p + v->np, stay);
    free(stay);
    if (m == 0 || m > NAV_SPACE_CORNERS_MAX)
        return 0;
    s = &v->v[v->n++];
    s->kind = (unsigned char)kind;
    s->low = low;
    s->high = high;
    s->high.ft = high.ft > 100000 ? 100000 : high.ft;
    s->from = v->np;
    s->n = m;
    v->np += m;
    return 0;
}

static sbx_pt middle(const sbx_nav_space *a)
{
    /* of its area: a circle with a piece cut out of it is still about its airport */
    double x = 0.0, y = 0.0, sum = 0.0;
    sbx_pt q = a->p[0];
    size_t i;
    for (i = 1; i + 1u < a->n; i++) {
        double ax = sbx_angle(a->p[0].lon, a->p[i].lon), ay = a->p[i].lat - a->p[0].lat;
        double bx = sbx_angle(a->p[0].lon, a->p[i + 1u].lon), by = a->p[i + 1u].lat - a->p[0].lat, w = ax * by - bx * ay;
        x += (ax + bx) / 3.0 * w;
        y += (ay + by) / 3.0 * w;
        sum += w;
    }
    if (fabs(sum) > 1e-9) {
        q.lat += y / sum;
        q.lon += x / sum;
    }
    if (!(q.lat >= a->south && q.lat <= a->north) || !(fabs(q.lon) <= 540.0)) /* its lines cross each other */
        q = a->p[0];
    q.lon = sbx_angle(0.0, q.lon);
    return q;
}

static int by_space(const void *a, const void *b) { return nav_space_cmp(a, b); }

int nav_spaces_cut(const nav_raw_spaces *v, sbx_pt centre, double radius_nm, sbx_nav *n)
{
    size_t i, k;
    if (!v->have)
        return 0;
    n->about.have_spaces = 1;
    n->space = malloc((v->n + 1u) * sizeof *n->space);
    n->corner = malloc((v->np + 1u) * sizeof *n->corner);
    if (n->space == NULL || n->corner == NULL)
        return -1;
    for (i = 0; i < v->n; i++) {
        const nav_raw_space *r = &v->v[i];
        sbx_nav_space s;
        char region[3];
        double low = r->low.ft, high = r->high.ft;
        unsigned bit = 1u << r->kind;
        int country;
        sbx_pt mid;
        memset(&s, 0, sizeof s);
        s.kind = r->kind;
        s.p = v->p + r->from;
        s.n = r->n;
        s.apt = SBX_NAV_NONE;
        nav_space_box(&s);
        if (!sbx_nav_space_near(&s, centre, radius_nm))
            continue;
        mid = middle(&s);
        sbx_nav_region(n, mid, FAR_NM, region);
        country = speedlaw_country(region);
        s.ground = r->low.ground && r->low.ft == 0;
        if (s.ground && (speedlaw_zones(country) & bit))
            s.apt = airport_near(n, mid, 30.0, &s);
        if (!(speedlaw_spaces(country) & (bit | (s.ground ? SPEEDLAW_GROUND : 0u)))) {
            if (s.apt == SBX_NAV_NONE)
                continue;
            s.n = 0;
            nav_space_box(&s);
        }
        if (r->low.ground || r->high.ground) {
            uint32_t a = airport_near(n, mid, FAR_NM, NULL);
            double elev = a != SBX_NAV_NONE ? (double)n->pt[a].elev_ft : 0.0;
            low += r->low.ground && !s.ground ? elev : 0.0;
            high += r->high.ground ? elev : 0.0;
        }
        s.low_ft = (int32_t)low;
        s.high_ft = high > 100000.0 ? 100000 : (int32_t)high;
        if (s.low_ft > s.high_ft || s.low_ft >= speedlaw_top(country))
            continue; /* no rule asks about it */
        if (n->nspace == NAV_SPACES_MAX || n->ncorner + s.n > NAV_CORNERS_MAX)
            return SBX_TOO_LARGE;
        if (s.n > 0)
            memcpy(n->corner + n->ncorner, s.p, s.n * sizeof *n->corner);
        s.p = n->corner + n->ncorner;
        n->ncorner += s.n;
        n->space[n->nspace++] = s;
    }
    if (n->nspace > 0)
        qsort(n->space, n->nspace, sizeof *n->space, by_space);
    n->ncorner = 0;
    for (i = k = 0; i < n->nspace; i++) { /* each once */
        if (k > 0 && nav_space_cmp(&n->space[k - 1u], &n->space[i]) == 0)
            continue;
        n->ncorner += n->space[i].n;
        n->space[k++] = n->space[i];
    }
    n->nspace = k;
    return 0;
}
