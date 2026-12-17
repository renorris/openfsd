/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ERAM routes (eramroute.h). */
#include "nas/eramroute.h"

#include <math.h>
#include <string.h>

#include "atc/magvar.h"

#define PI 3.14159265358979323846
#define EARTH_NM 3440.065
#define RAD (PI / 180.0)

static void copy_cap(char *dst, size_t cap, const char *src, size_t n)
{
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_upper(char c) { return c >= 'A' && c <= 'Z'; }

static int digits(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!is_digit(s[i]))
            return 0;
    return 1;
}

static int num(const char *s, size_t n)
{
    int v = 0;
    size_t i;
    for (i = 0; i < n; i++)
        v = v * 10 + (s[i] - '0');
    return v;
}

/* ---- geometry ------------------------------------------------------------------------ */

double nas_rt_dist(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * RAD, p2 = lat2 * RAD, dp = p2 - p1, dl = (lon2 - lon1) * RAD;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    if (a > 1.0)
        a = 1.0;
    return 2.0 * EARTH_NM * atan2(sqrt(a), sqrt(1.0 - a));
}

double nas_rt_bearing(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * RAD, p2 = lat2 * RAD, dl = (lon2 - lon1) * RAD;
    double y = sin(dl) * cos(p2), x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    double b = atan2(y, x) / RAD;
    return b < 0.0 ? b + 360.0 : b;
}

nas_geo nas_rt_dest(double lat, double lon, double brg_deg, double nm)
{
    double d = nm / EARTH_NM, p1 = lat * RAD, l1 = lon * RAD, t = brg_deg * RAD;
    double p2 = asin(sin(p1) * cos(d) + cos(p1) * sin(d) * cos(t));
    double l2 = l1 + atan2(sin(t) * sin(d) * cos(p1), cos(d) - sin(p1) * sin(p2));
    nas_geo g;
    g.lat = p2 / RAD;
    g.lon = fmod(l2 / RAD + 540.0, 360.0) - 180.0;
    return g;
}

/* ---- elements -------------------------------------------------------------------------- */

static void add_el(nas_rt_text *t, const char *s, size_t n)
{
    if (n == 0)
        return;
    if (t->n == NAS_RT_MAX) {
        t->truncated = 1;
        return;
    }
    copy_cap(t->el[t->n++], NAS_RT_ELEM, s, n);
}

/* A speed and level group ("N0450F350", "M079F350", "K0830S1000"). */
static int speed_level(const char *s, size_t n)
{
    size_t i = 1;
    if (n < 5 || (s[0] != 'N' && s[0] != 'M' && s[0] != 'K'))
        return 0;
    while (i < n && is_digit(s[i]))
        i++;
    if (i < 4 || i >= n || (s[i] != 'F' && s[i] != 'S' && s[i] != 'A' && s[i] != 'M'))
        return 0;
    return i + 1 < n && digits(s + i + 1, n - i - 1u);
}

void nas_rt_split(const char *dep, const char *route, const char *dest, nas_rt_text *out)
{
    const char *p = route ? route : "";
    memset(out, 0, sizeof *out);
    if (dep && dep[0]) {
        add_el(out, dep, strlen(dep));
        out->has_dep = 1;
    }
    while (*p) {
        size_t n = 0, cut;
        const char *w;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
        w = p;
        while (w[n] && w[n] != ' ' && w[n] != '\t' && w[n] != '\n' && w[n] != '\r')
            n++;
        p += n;
        if (n == 0)
            break;
        /* "SUROX/N0450F350": the fix */
        for (cut = 0; cut < n && w[cut] != '/'; cut++)
            ;
        if (cut < n && !(cut == 5 && n >= 11 && is_digit(w[0]))) /* not latitude/longitude "5325N/00616W" */
            n = cut;
        if (n == 0 || (n == 3 && strncmp(w, "DCT", 3) == 0) || speed_level(w, n))
            continue;
        if ((dep && dep[0] && strlen(dep) == n && strncmp(w, dep, n) == 0 && out->n == 1) ||
            (dest && dest[0] && strlen(dest) == n && strncmp(w, dest, n) == 0 && *p == '\0'))
            continue; /* the airports are their own elements */
        {
            /* "SUROX2A.LAPEN": two elements */
            size_t s = 0, i;
            for (i = 0; i <= n; i++)
                if (i == n || w[i] == '.') {
                    add_el(out, w + s, i - s);
                    s = i + 1u;
                }
        }
    }
    if (dest && dest[0]) {
        if (out->n == NAS_RT_MAX)
            out->n--; /* the destination is kept */
        add_el(out, dest, strlen(dest));
        out->has_dest = 1;
    }
}

void nas_rt_join(const nas_rt_text *t, char *route, size_t cap, char *dep, size_t dcap, char *dest, size_t scap)
{
    size_t i, at = 0, first = t->has_dep ? 1u : 0u, end = t->n - (t->has_dest && t->n > first ? 1u : 0u);
    if (cap)
        route[0] = '\0';
    copy_cap(dep, dcap, t->has_dep && t->n > 0 ? t->el[0] : "", t->has_dep && t->n > 0 ? strlen(t->el[0]) : 0);
    copy_cap(dest, scap, t->has_dest && t->n > first ? t->el[t->n - 1u] : "",
             t->has_dest && t->n > first ? strlen(t->el[t->n - 1u]) : 0);
    for (i = first; i < end; i++) {
        size_t n = strlen(t->el[i]);
        if (at + (at ? 1u : 0u) + n + 1u > cap)
            break;
        if (at)
            route[at++] = ' ';
        memcpy(route + at, t->el[i], n);
        at += n;
        route[at] = '\0';
    }
}

/* ---- locations -------------------------------------------------------------------------- */

/* "5325N", "53N" (degrees and minutes, or degrees). */
static int lat_part(const char *s, size_t n, double *out)
{
    char h;
    if (n != 3 && n != 5)
        return 0;
    h = s[n - 1u];
    if ((h != 'N' && h != 'S') || !digits(s, n - 1u))
        return 0;
    *out = num(s, 2) + (n == 5 ? num(s + 2, 2) / 60.0 : 0.0);
    if (*out > 90.0)
        return 0;
    if (h == 'S')
        *out = -*out;
    return 1;
}

/* "00616W", "0616W", "7110W", "006W", "71W". */
static int lon_part(const char *s, size_t n, double *out)
{
    char h;
    size_t dn;
    if (n < 3 || n > 6)
        return 0;
    h = s[n - 1u];
    if ((h != 'E' && h != 'W') || !digits(s, n - 1u))
        return 0;
    dn = n - 1u;
    if (dn >= 4) { /* degrees and minutes */
        *out = num(s, dn - 2u) + num(s + dn - 2u, 2) / 60.0;
        if (num(s + dn - 2u, 2) >= 60)
            return 0;
    } else {
        *out = num(s, dn);
    }
    if (*out > 180.0)
        return 0;
    if (h == 'W')
        *out = -*out;
    return 1;
}

static int latlon(const char *s, nas_geo *out)
{
    size_t n = strlen(s), i;
    for (i = 0; i < n && s[i] != 'N' && s[i] != 'S'; i++)
        ;
    if (i == n || !lat_part(s, i + 1u, &out->lat))
        return 0;
    s += i + 1u;
    if (*s == '/')
        s++;
    return lon_part(s, strlen(s), &out->lon);
}

static int point_of(const nas_navdata *nav, const char *id, const nas_geo *near, nas_geo *out)
{
    const nas_fix *f = nas_navdata_fix(nav, id, near);
    const nas_airport *a;
    if (f != NULL) {
        *out = f->loc;
        return 0;
    }
    a = nas_navdata_airport(nav, id);
    if (a != NULL && a->has_loc) {
        *out = a->loc;
        return 0;
    }
    return -1;
}

int nas_rt_location(const nas_navdata *nav, const char *tok, const nas_geo *near, double year, nas_geo *out)
{
    size_t n;
    if (tok[0] == '/' && tok[1] == '/')
        tok += 2;
    n = strlen(tok);
    if (n == 0 || n >= NAS_RT_ELEM + 8u)
        return -1;
    if (is_digit(tok[0]))
        return latlon(tok, out) ? 0 : -1;
    if (point_of(nav, tok, near, out) == 0)
        return 0;
    /* FIX + radial + distance */
    if (n >= 8 && n <= 11 && digits(tok + n - 6u, 6)) {
        char fix[NAS_RT_ELEM];
        nas_geo f;
        int radial = num(tok + n - 6u, 3), dist = num(tok + n - 3u, 3);
        double brg;
        size_t i;
        copy_cap(fix, sizeof fix, tok, n - 6u);
        for (i = 0; fix[i]; i++)
            if (!is_upper(fix[i]) && !is_digit(fix[i]))
                return -1;
        if (radial > 360 || point_of(nav, fix, near, &f) != 0)
            return -1;
        brg = fmod((double)radial + nas_magvar(f.lat, f.lon, year) + 360.0, 360.0);
        *out = nas_rt_dest(f.lat, f.lon, brg, (double)dist);
        return 0;
    }
    return -1;
}

void nas_rt_latlon_text(double lat, double lon, char *out, size_t cap)
{
    char t[16];
    int la = (int)floor(fabs(lat) * 60.0 + 0.5), lo = (int)floor(fabs(lon) * 60.0 + 0.5);
    int ld = la / 60, lm = la % 60, od = lo / 60, om = lo % 60;
    t[0] = (char)('0' + ld / 10 % 10);
    t[1] = (char)('0' + ld % 10);
    t[2] = (char)('0' + lm / 10);
    t[3] = (char)('0' + lm % 10);
    t[4] = lat < 0.0 ? 'S' : 'N';
    t[5] = '/';
    t[6] = (char)('0' + od / 100 % 10);
    t[7] = (char)('0' + od / 10 % 10);
    t[8] = (char)('0' + od % 10);
    t[9] = (char)('0' + om / 10);
    t[10] = (char)('0' + om % 10);
    t[11] = lon < 0.0 ? 'W' : 'E';
    t[12] = '\0';
    copy_cap(out, cap, t, 12);
}

static void frd_from(const char *fix, nas_geo f, nas_geo p, double year, char *out, size_t cap)
{
    char t[NAS_RT_ELEM + 8];
    double b = fmod(nas_rt_bearing(f.lat, f.lon, p.lat, p.lon) - nas_magvar(f.lat, f.lon, year) + 720.0, 360.0);
    int ib = (int)floor(b + 0.5) % 360, dn = (int)floor(nas_rt_dist(f.lat, f.lon, p.lat, p.lon) + 0.5);
    size_t n = strlen(fix);
    if (ib == 0)
        ib = 360;
    if (dn > 999)
        dn = 999;
    if (n > NAS_RT_ELEM - 7u)
        n = NAS_RT_ELEM - 7u;
    memcpy(t, fix, n);
    t[n] = (char)('0' + ib / 100);
    t[n + 1] = (char)('0' + ib / 10 % 10);
    t[n + 2] = (char)('0' + ib % 10);
    t[n + 3] = (char)('0' + dn / 100);
    t[n + 4] = (char)('0' + dn / 10 % 10);
    t[n + 5] = (char)('0' + dn % 10);
    t[n + 6] = '\0';
    copy_cap(out, cap, t, n + 6u);
}

void nas_rt_frd(const nas_navdata *nav, const char *const *refs, size_t nrefs, nas_geo p, double year, char *out,
                size_t cap)
{
    const char *best = NULL;
    nas_geo bl = p;
    double bd = 1e18;
    size_t i;
    for (i = 0; i < nrefs; i++) {
        nas_geo f;
        double d;
        if (point_of(nav, refs[i], &p, &f) != 0)
            continue;
        d = nas_rt_dist(f.lat, f.lon, p.lat, p.lon);
        if (d < bd) {
            bd = d;
            best = refs[i];
            bl = f;
        }
    }
    if (best == NULL) {
        const nas_fix *f = nas_navdata_navaid_near(nav, p, 999.0);
        if (f != NULL) {
            best = f->id;
            bl = f->loc;
        }
    }
    if (best == NULL || nas_rt_dist(bl.lat, bl.lon, p.lat, p.lon) > 999.0) {
        nas_rt_latlon_text(p.lat, p.lon, out, cap);
        return;
    }
    frd_from(best, bl, p, year, out, cap);
}

/* ---- expansion ------------------------------------------------------------------------------ */

static void add_pt(nas_rt_exp *x, const char *id, nas_geo g, size_t elem)
{
    nas_rt_point *p;
    if (x->n == NAS_RT_PTS)
        return;
    if (x->n > 0 && strcmp(x->p[x->n - 1u].id, id) == 0 && x->p[x->n - 1u].lat == g.lat && x->p[x->n - 1u].lon == g.lon)
        return; /* the same fix twice in a row (a procedure's ends) */
    p = &x->p[x->n++];
    copy_cap(p->id, sizeof p->id, id, strlen(id));
    p->lat = g.lat;
    p->lon = g.lon;
    p->elem = elem;
}

static const nas_geo *last_loc(const nas_rt_exp *x, nas_geo *tmp)
{
    if (x->n == 0)
        return NULL;
    tmp->lat = x->p[x->n - 1u].lat;
    tmp->lon = x->p[x->n - 1u].lon;
    return tmp;
}

static void add_named(const nas_navdata *nav, nas_rt_exp *x, const char *id, size_t elem)
{
    nas_geo near, g;
    if (point_of(nav, id, last_loc(x, &near), &g) == 0)
        add_pt(x, id, g, elem);
}

/* The index of a name in a list of names (-1 none). */
static long find_name(const nas_navdata *nav, size_t f0, size_t nf, const char *id)
{
    size_t i;
    for (i = 0; i < nf; i++)
        if (strcmp(nav->names[f0 + i], id) == 0)
            return (long)i;
    return -1;
}

static int expand_airway(const nas_navdata *nav, const nas_rt_text *t, size_t i, nas_rt_exp *x)
{
    const nas_fixlist *w = nas_navdata_airway(nav, t->el[i]);
    long a, b, k;
    if (w == NULL || x->n == 0 || i + 1u >= t->n)
        return 0;
    a = find_name(nav, w->f0, w->nf, x->p[x->n - 1u].id);
    b = find_name(nav, w->f0, w->nf, t->el[i + 1u]);
    if (a < 0 || b < 0 || a == b)
        return 0;
    if (a < b)
        for (k = a + 1; k < b; k++)
            add_named(nav, x, nav->names[w->f0 + (size_t)k], i);
    else
        for (k = a - 1; k > b; k--)
            add_named(nav, x, nav->names[w->f0 + (size_t)k], i);
    return 1;
}

static int expand_sid(const nas_navdata *nav, const nas_rt_text *t, size_t i, nas_rt_exp *x)
{
    const nas_proc *p = nas_navdata_sid(nav, t->el[i]);
    size_t k, j;
    if (p == NULL)
        return 0;
    for (k = 0; k < p->nb; k++)
        add_named(nav, x, nav->names[p->b0 + k], i);
    if (i + 1u >= t->n)
        return 1;
    /* the transition that ends at (or passes) the next element */
    for (k = 0; k < p->nt; k++) {
        const nas_fixlist *tr = &nav->trans[p->t0 + k];
        long at = find_name(nav, tr->f0, tr->nf, t->el[i + 1u]);
        if (at < 0)
            continue;
        for (j = 0; j < (size_t)at; j++)
            add_named(nav, x, nav->names[tr->f0 + j], i);
        break;
    }
    return 1;
}

static int expand_star(const nas_navdata *nav, const nas_rt_text *t, size_t i, nas_rt_exp *x)
{
    const nas_proc *p = nas_navdata_star(nav, t->el[i]);
    size_t k, j, from = 0;
    if (p == NULL)
        return 0;
    if (x->n > 0) {
        const char *prev = x->p[x->n - 1u].id;
        long in_body = find_name(nav, p->b0, p->nb, prev);
        if (in_body >= 0) {
            from = (size_t)in_body + 1u; /* joined in the body */
        } else {
            for (k = 0; k < p->nt; k++) {
                const nas_fixlist *tr = &nav->trans[p->t0 + k];
                long at = find_name(nav, tr->f0, tr->nf, prev);
                if (at < 0)
                    continue;
                for (j = (size_t)at + 1u; j < tr->nf; j++)
                    add_named(nav, x, nav->names[tr->f0 + j], i);
                break;
            }
        }
    }
    for (k = from; k < p->nb; k++)
        add_named(nav, x, nav->names[p->b0 + k], i);
    return 1;
}

void nas_rt_expand(const nas_navdata *nav, const nas_rt_text *t, double year, nas_rt_exp *out)
{
    size_t i;
    memset(out, 0, sizeof *out);
    for (i = 0; i < t->n; i++) {
        nas_geo near, g;
        int first = t->has_dep && i == 0, last = t->has_dest && i + 1u == t->n;
        if (!first && !last &&
            (expand_airway(nav, t, i, out) || expand_sid(nav, t, i, out) || expand_star(nav, t, i, out)))
            continue;
        if (nas_rt_location(nav, t->el[i], last_loc(out, &near), year, &g) == 0)
            add_pt(out, t->el[i], g, i);
    }
}

/* ---- where the aircraft is -------------------------------------------------------------------- */

size_t nas_rt_next(const nas_rt_exp *x, nas_geo pos)
{
    double best = 1e18, kx = cos(pos.lat * RAD);
    size_t k, next = 0;
    if (x->n < 2)
        return 0;
    for (k = 0; k + 1u < x->n; k++) {
        /* a flat picture around the aircraft, nm */
        double ax = (x->p[k].lon - pos.lon) * 60.0 * kx, ay = (x->p[k].lat - pos.lat) * 60.0;
        double bx = (x->p[k + 1u].lon - pos.lon) * 60.0 * kx, by = (x->p[k + 1u].lat - pos.lat) * 60.0;
        double dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy, f, cx, cy, d;
        f = len2 > 0.0 ? -(ax * dx + ay * dy) / len2 : 0.0;
        cx = ax + (f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f) * dx;
        cy = ay + (f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f) * dy;
        d = sqrt(cx * cx + cy * cy);
        if (d < best) {
            best = d;
            next = k == 0 && f < 0.0 ? 0 : k + 2u == x->n && f >= 1.0 ? x->n : k + 1u;
        }
    }
    return next;
}

size_t nas_rt_line(const nas_rt_text *t, const nas_rt_exp *x, nas_geo pos, double gs_kt, double minutes,
                   nas_geo *out, size_t cap, int *to_term)
{
    double left = minutes > 0.0 ? gs_kt * minutes / 60.0 : 1e18;
    nas_geo cur = pos;
    size_t n = 0, j;
    *to_term = 0;
    if (cap == 0)
        return 0;
    out[n++] = pos;
    for (j = nas_rt_next(x, pos); j < x->n && n < cap; j++) {
        double leg = nas_rt_dist(cur.lat, cur.lon, x->p[j].lat, x->p[j].lon);
        if (leg >= left) {
            out[n++] = nas_rt_dest(cur.lat, cur.lon, nas_rt_bearing(cur.lat, cur.lon, x->p[j].lat, x->p[j].lon), left);
            return n;
        }
        left -= leg;
        cur.lat = x->p[j].lat;
        cur.lon = x->p[j].lon;
        out[n++] = cur;
        if (j + 1u == x->n)
            *to_term = t->has_dest && x->p[j].elem + 1u == t->n;
    }
    return n;
}

/* ---- amendments ---------------------------------------------------------------------------------- */

static void copy_text_head(const nas_rt_text *t, nas_rt_text *out)
{
    memset(out, 0, sizeof *out);
    out->has_dep = t->has_dep;
    out->has_dest = t->has_dest;
}

int nas_rt_direct(const nas_rt_text *t, const nas_rt_exp *x, nas_geo pos, const char *const *fixes, size_t nfix,
                  const char *frd, nas_rt_text *out)
{
    const char *join;
    size_t j, e, i, from;
    long hit = -1;
    if (nfix == 0)
        return -1;
    join = fixes[nfix - 1u];
    from = nas_rt_next(x, pos);
    for (j = from; j < x->n && hit < 0; j++)
        if (strcmp(x->p[j].id, join) == 0)
            hit = (long)j;
    if (hit < 0)
        return -1;
    e = x->p[hit].elem;
    if (t->has_dep && e == 0)
        return -1; /* the departure airport */
    copy_text_head(t, out);
    if (t->has_dep)
        add_el(out, t->el[0], strlen(t->el[0]));
    add_el(out, frd, strlen(frd));
    for (i = 0; i + 1u < nfix; i++)
        add_el(out, fixes[i], strlen(fixes[i]));
    if (strcmp(t->el[e], join) != 0)
        add_el(out, join, strlen(join)); /* on an airway or procedure: joined at the fix */
    for (i = e; i < t->n; i++)
        add_el(out, t->el[i], strlen(t->el[i]));
    return out->truncated ? -1 : 0;
}

/* An arrow at the end of a part: 1 up, 2 down, 0 none (its length cut). */
static int arrow(char *s)
{
    size_t n = strlen(s);
    if (n >= 1 && (s[n - 1u] == '[' || s[n - 1u] == ']')) {
        int up = s[n - 1u] == '[';
        s[n - 1u] = '\0';
        return up ? 1 : 2;
    }
    if (n >= 2 && (unsigned char)s[n - 2u] == 0xC2 && ((unsigned char)s[n - 1u] == 0x80 || (unsigned char)s[n - 1u] == 0x81)) {
        int up = (unsigned char)s[n - 1u] == 0x80;
        s[n - 2u] = '\0';
        return up ? 1 : 2;
    }
    if (n >= 3 && (unsigned char)s[n - 3u] == 0xE2 && (unsigned char)s[n - 2u] == 0x86 &&
        ((unsigned char)s[n - 1u] == 0x91 || (unsigned char)s[n - 1u] == 0x93)) {
        int up = (unsigned char)s[n - 1u] == 0x91;
        s[n - 3u] = '\0';
        return up ? 1 : 2;
    }
    return 0;
}

static int name_ok(const char *s)
{
    size_t i;
    if (s[0] == '\0' || strlen(s) >= NAS_RT_ELEM)
        return 0;
    for (i = 0; s[i]; i++)
        if (!is_upper(s[i]) && !is_digit(s[i]) && s[i] != '/')
            return 0;
    return 1;
}

int nas_rt_splice(const nas_rt_text *t, const char *amend, nas_rt_text *out)
{
    char part[NAS_RT_MAX][NAS_RT_ELEM + 4];
    int arr[NAS_RT_MAX];
    size_t np = 0, i, s = 0, n = strlen(amend), lo, hi, start, end;
    long fi = -1, li = -1;
    int down;
    for (i = 0; i <= n; i++)
        if (i == n || amend[i] == '.') {
            if (i == s || np == NAS_RT_MAX || i - s >= sizeof part[0])
                return -1;
            copy_cap(part[np], sizeof part[0], amend + s, i - s);
            arr[np] = arrow(part[np]);
            if (!name_ok(part[np]))
                return -1;
            np++;
            s = i + 1u;
        }
    if (np == 0)
        return -1;
    for (i = 0; i < np; i++)
        if ((arr[i] == 1 && np != 1) || (arr[i] == 2 && i + 1u != np))
            return -1;
    if (arr[0] == 1) {
        /* a new departure airport, alone */
        copy_text_head(t, out);
        out->has_dep = 1;
        add_el(out, part[0], strlen(part[0]));
        for (i = t->has_dep ? 1u : 0u; i < t->n; i++)
            add_el(out, t->el[i], strlen(t->el[i]));
        return out->truncated ? -1 : 0;
    }
    down = arr[np - 1u] == 2;
    lo = t->has_dep ? 1u : 0u;
    hi = t->n - (t->has_dest && t->n > lo ? 1u : 0u);
    for (i = 0; i < t->n && fi < 0; i++)
        if (strcmp(t->el[i], part[0]) == 0)
            fi = (long)i;
    if (!down)
        for (i = fi >= 0 ? (size_t)fi : 0u; i < t->n && li < 0; i++)
            if (strcmp(t->el[i], part[np - 1u]) == 0 && (np > 1 || fi >= 0))
                li = (long)i;
    start = fi >= 0 ? (size_t)fi : lo;
    end = down ? t->n : li >= 0 ? (size_t)li + 1u : hi;
    if (np == 1 && fi < 0) {
        start = lo;
        end = hi;
    }
    if (end < start)
        end = start;
    copy_text_head(t, out);
    if (down)
        out->has_dest = 1;
    for (i = 0; i < start; i++)
        add_el(out, t->el[i], strlen(t->el[i]));
    for (i = 0; i < np; i++)
        add_el(out, part[i], strlen(part[i]));
    for (i = end; i < t->n; i++)
        add_el(out, t->el[i], strlen(t->el[i]));
    return out->truncated ? -1 : 0;
}
