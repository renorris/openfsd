/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's navigation data (navxp.h). earth_*.dat are lines of words with
 * blanks between them, CIFP/ICAO.dat the fields of ARINC 424 with commas
 * between them (navcode.c knows what they mean). */
#include "sweatbox/navxp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/navair.h"

const char *const sbx_navxp_name[SBX_NAVXP_FILES] = {
    "earth_fix.dat", "earth_nav.dat", "earth_awy.dat", "earth_hold.dat", "earth_mora.dat", "earth_aptmeta.dat",
    "airspaces/airspace.txt",
};

#define WORDS 40
#define FIELDS 40
#define NAVAIDS_MAX 400000u     /* there are 40000 */
#define AIRPORTS_MAX 400000u    /* there are 45000 */

typedef struct {                /* a line of earth_nav.dat */
    sbx_nav_pt p;
    char rwy[4];
    int row;                    /* its code */
    double v;                   /* its seventh number */
} navaid;

typedef struct {                /* a landing threshold, as somebody else than the runway knows it */
    char icao[5], rwy[4];
    unsigned char told;         /* by the caller */
    sbx_pt at;
    double elev_ft, displaced_ft;
    double cross_ft;            /* the height of a path there, 0: not known */
} threshold;

typedef struct {
    char icao[5], region[3];
    unsigned char known;        /* pos is the reference point, and what follows it is known */
    unsigned char ifr;          /* it can have procedures */
    unsigned char given;        /* its point went to the builder */
    unsigned char fed;
    sbx_pt pos;                 /* else the middle of its terminal points */
    unsigned n;                 /* how many of those */
    float elev_ft;
    int32_t trans_alt, trans_level;
} airport;

struct sbx_navxp {
    sbx_navb *to;
    navc_lines line;
    int file;                   /* the one being fed, -1: none */
    size_t row;                 /* lines of it so far */
    int ended;                  /* its last line has been */
    int version[SBX_NAVXP_FILES];
    navaid *nav;
    size_t nnav, capnav;
    threshold *thr;
    size_t nthr, capthr;
    airport *apt;               /* a hash table by name, half empty */
    size_t napt, capapt;
    navc_apt *one;              /* the airport being read */
    navair *air;                /* the airspaces, while their file is read; or NULL */
    char cycle[8], from[12], to_day[12];
    const char *provider;       /* whom a file names (navc_provider), or NULL */
    double year;
    sbx_nav_got got;
};

sbx_navxp *sbx_navxp_new(sbx_navb *to)
{
    sbx_navxp *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    x->to = to;
    x->file = -1;
    x->year = navc_year("");
    x->one = navc_apt_new();
    if (x->one == NULL) {
        free(x);
        return NULL;
    }
    return x;
}

void sbx_navxp_free(sbx_navxp *x)
{
    if (x == NULL)
        return;
    navc_apt_free(x->one);
    navair_free(x->air);
    free(x->nav);
    free(x->thr);
    free(x->apt);
    free(x);
}

const sbx_nav_got *sbx_navxp_got(const sbx_navxp *x) { return &x->got; }

/* ---- the airports ------------------------------------------------------------ */

static size_t slot(const airport *t, size_t cap, const char *icao)
{
    size_t h = 2166136261u;
    const char *c;
    for (c = icao; *c; c++)
        h = ((h ^ (unsigned char)*c) * 16777619u) & 0xffffffffu;
    for (h &= cap - 1u; t[h].icao[0] && strcmp(t[h].icao, icao) != 0; h = (h + 1u) & (cap - 1u))
        ;
    return h;
}

static airport *find(const sbx_navxp *x, const char *icao)
{
    airport *a = x->capapt > 0 ? &x->apt[slot(x->apt, x->capapt, icao)] : NULL;
    return a != NULL && a->icao[0] ? a : NULL;
}

/* The one with that name, a new one if there is none. NULL: no memory. */
static airport *find_or_add(sbx_navxp *x, const char *icao)
{
    airport *a = find(x, icao);
    if (a != NULL)
        return a;
    if (2u * (x->napt + 1u) > x->capapt) {
        size_t cap = x->capapt ? x->capapt * 2u : 1024u, i;
        airport *t = x->napt < AIRPORTS_MAX ? calloc(cap, sizeof *t) : NULL;
        if (t == NULL)
            return NULL;
        for (i = 0; i < x->capapt; i++)
            if (x->apt[i].icao[0])
                t[slot(t, cap, x->apt[i].icao)] = x->apt[i];
        free(x->apt);
        x->apt = t;
        x->capapt = cap;
    }
    a = &x->apt[slot(x->apt, x->capapt, icao)];
    memcpy(a->icao, icao, strlen(icao) + 1u);
    x->napt++;
    return a;
}

/* One of its fixes or navaids is there: that is about where it is. */
static int seen_near(sbx_navxp *x, const char *icao, const char *region, sbx_pt at)
{
    airport *a = find_or_add(x, icao);
    double lon;
    if (a == NULL)
        return -1;
    if (a->region[0] == '\0')
        memcpy(a->region, region, sizeof a->region);
    a->ifr = 1;
    if (a->known)
        return 0;
    lon = a->n > 0 ? a->pos.lon + sbx_angle(a->pos.lon, at.lon) : at.lon; /* some are on both sides of 180 degrees */
    a->pos.lat = (a->pos.lat * a->n + at.lat) / (a->n + 1u);
    a->pos.lon = (a->pos.lon * a->n + lon) / (a->n + 1u);
    a->pos.lon = a->pos.lon > 180 ? a->pos.lon - 360 : a->pos.lon < -180 ? a->pos.lon + 360 : a->pos.lon;
    a->n++;
    return 0;
}

static int give_airport(sbx_navxp *x, airport *a)
{
    sbx_nav_pt p;
    if (a->given || !a->known)
        return 0;
    memset(&p, 0, sizeof p);
    memcpy(p.id, a->icao, sizeof a->icao);
    memcpy(p.apt, a->icao, sizeof a->icao);
    memcpy(p.region, a->region, sizeof a->region);
    p.kind = SBX_NV_AIRPORT;
    p.pos = a->pos;
    p.var = (float)navc_var(a->pos, x->year);
    p.elev_ft = a->elev_ft;
    p.trans_alt = a->trans_alt;
    p.trans_level = a->trans_level;
    a->given = 1;
    x->got.airports++;
    return sbx_navb_point(x->to, &p);
}

/* ---- words -------------------------------------------------------------------- */

static int blank(char c) { return c == ' ' || c == '\t'; }

/* Up to max words of a line; *rest is what follows the last of them. */
static size_t split(slice s, slice *w, size_t max, slice *rest)
{
    size_t n = 0, i = 0, k;
    while (n < max) {
        while (i < s.n && blank(s.p[i]))
            i++;
        if (i == s.n)
            break;
        for (k = i; i < s.n && !blank(s.p[i]); i++)
            ;
        w[n++] = slice_make(s.p + k, i - k);
    }
    if (rest != NULL)
        *rest = navc_trim(slice_drop(s, i));
    return n;
}

static int place(slice lat, slice lon, sbx_pt *p)
{
    return slice_to_double(lat, &p->lat) == 0 && slice_to_double(lon, &p->lon) == 0 && p->lat >= -90 && p->lat <= 90 &&
           p->lon >= -180 && p->lon <= 180;
}

/* "ENRT" is no airport: "". 0, or -1. */
static int airport_name(slice w, char out[5])
{
    out[0] = '\0';
    return slice_eq_cstr(w, "ENRT") || navc_name(w, out, 5) == 1 ? 0 : -1;
}

/* ---- earth_fix.dat ---------------------------------------------------------------- */

static int fix_line(sbx_navxp *x, slice s)
{
    slice w[6], name;
    size_t n = split(s, w, 6, &name);
    sbx_nav_pt p;
    if (n < 5) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    memset(&p, 0, sizeof p);
    p.kind = SBX_NV_FIX;
    if (!place(w[0], w[1], &p.pos)) {
        x->got.left[SBX_NG_PLACE]++;
        return 0;
    }
    if (navc_name(w[2], p.id, sizeof p.id) != 1 || airport_name(w[3], p.apt) != 0 || navc_name(w[4], p.region, sizeof p.region) != 1) {
        x->got.left[SBX_NG_NAME]++;
        return 0;
    }
    if (!slice_eq_cstr(name, p.id)) /* for most the name is the identifier again; in version 11 there is none */
        navc_text(name, p.name, sizeof p.name);
    x->got.points++;
    if (p.apt[0] && seen_near(x, p.apt, p.region, p.pos) != 0)
        return SBX_NAVXP_MEMORY;
    return sbx_navb_point(x->to, &p) != 0 ? SBX_NAVXP_MEMORY : 0;
}

/* ---- earth_nav.dat: kept to its end, because one thing can be in two or three lines ------- */

/* Without what sort of a station it is. */
static void station_name(slice s, char *out, size_t cap)
{
    static const char *const tail[] = {"DME-ILS", "VOR/DME", "NDB/DME", "NDB-DME", "VORTAC", "TACAN", "DME", "VOR", "NDB"};
    size_t i, k;
    for (k = 0; k < 2; k++)
        for (i = 0; i < sizeof tail / sizeof tail[0]; i++) {
            size_t n = strlen(tail[i]);
            if (s.n > n + 1u && s.p[s.n - n - 1u] == ' ' && memcmp(s.p + s.n - n, tail[i], n) == 0) {
                s = navc_trim(slice_make(s.p, s.n - n));
                break;
            }
        }
    navc_text(s, out, cap);
}

static int ends_in(slice s, const char *word)
{
    size_t n = strlen(word);
    return s.n >= n && memcmp(s.p + s.n - n, word, n) == 0;
}

static int thr_cmp(const void *pa, const void *pb)
{
    const threshold *a = pa, *b = pb;
    int c = strcmp(a->icao, b->icao);
    return c != 0 ? c : strcmp(a->rwy, b->rwy);
}

static int add_threshold(sbx_navxp *x, const threshold *t)
{
    if (x->nthr >= x->capthr) {
        size_t cap = x->capthr ? x->capthr * 2u : 1024u;
        threshold *q = x->nthr < NAVAIDS_MAX ? realloc(x->thr, cap * sizeof *q) : NULL;
        if (q == NULL)
            return SBX_NAVXP_MEMORY;
        x->thr = q;
        x->capthr = cap;
    }
    x->thr[x->nthr++] = *t;
    return 0;
}

/* Where the path of a satellite approach meets the ground. */
static int nav_threshold(sbx_navxp *x, const slice *w)
{
    threshold t;
    memset(&t, 0, sizeof t);
    if (!place(w[1], w[2], &t.at) || slice_to_double(w[3], &t.elev_ft) != 0 || slice_to_double(w[5], &t.cross_ft) != 0 ||
        navc_name(w[8], t.icao, sizeof t.icao) != 1 || navc_runway(w[10], t.rwy) != 1)
        return 0; /* it only adds to what the runway says itself */
    if (!(t.cross_ft > 0 && t.cross_ft < 200))
        t.cross_ft = 0;
    return add_threshold(x, &t);
}

static int nav_line(sbx_navxp *x, slice s)
{
    slice w[11], rest;
    size_t n = split(s, w, 10, &rest);
    int row = 0, freq = 0;
    double elev = 0;
    navaid v;
    if (n < 10 || slice_to_int(w[0], 2, 99, &row) != 0) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    if ((row >= 7 && row <= 9) || row == 14) /* marker beacons, and the far ends of paths */
        return 0;
    if (row > 16 || row == 10 || row == 11) {
        x->got.left[SBX_NG_CODE]++;
        return 0;
    }
    if (row == 16) {
        w[10] = slice_make(rest.p, 0);
        (void)split(rest, w + 10, 1, NULL);
        return nav_threshold(x, w);
    }
    memset(&v, 0, sizeof v);
    v.row = row;
    if (!place(w[1], w[2], &v.p.pos)) {
        x->got.left[SBX_NG_PLACE]++;
        return 0;
    }
    if (slice_to_double(w[3], &elev) != 0 || slice_to_int(w[4], 0, 999999, &freq) != 0 || slice_to_double(w[6], &v.v) != 0) {
        x->got.left[SBX_NG_NUMBER]++;
        return 0;
    }
    if (navc_name(w[7], v.p.id, sizeof v.p.id) != 1 || airport_name(w[8], v.p.apt) != 0 ||
        navc_name(w[9], v.p.region, sizeof v.p.region) != 1) {
        x->got.left[SBX_NG_NAME]++;
        return 0;
    }
    v.p.elev_ft = (float)elev;
    v.p.khz = (uint32_t)freq * (row == 2 ? 1u : 10u);
    if (row == 4 || row == 5 || row == 6 || row == 15) {
        slice r[1];
        slice what;
        if (split(rest, r, 1, &what) != 1 || navc_runway(r[0], v.rwy) != 1) {
            x->got.left[SBX_NG_NAME]++;
            return 0;
        }
        v.p.kind = row == 15 ? SBX_NV_GLS : SBX_NV_LOC;
        navc_text(what, v.p.name, sizeof v.p.name);
    } else {
        station_name(rest, v.p.name, sizeof v.p.name);
        v.p.kind = row == 2 ? SBX_NV_NDB : row == 3 && !ends_in(rest, "TACAN") ? SBX_NV_VOR : SBX_NV_DME;
        v.p.has_dme = v.p.kind == SBX_NV_DME;
    }
    if (x->nnav >= x->capnav) {
        size_t cap = x->capnav ? x->capnav * 2u : 4096u;
        navaid *q = x->nnav < NAVAIDS_MAX ? realloc(x->nav, cap * sizeof *q) : NULL;
        if (q == NULL)
            return SBX_NAVXP_MEMORY;
        x->nav = q;
        x->capnav = cap;
    }
    x->nav[x->nnav++] = v;
    if (v.p.apt[0] && seen_near(x, v.p.apt, v.p.region, v.p.pos) != 0)
        return SBX_NAVXP_MEMORY;
    return 0;
}

/* Whatever belongs together is next to each other: by airport, region and name,
 * and then in the order of their codes. */
static int nav_cmp(const void *pa, const void *pb)
{
    const navaid *a = pa, *b = pb;
    int c = strcmp(a->p.apt, b->p.apt);
    if (c == 0)
        c = strcmp(a->p.region, b->p.region);
    if (c == 0)
        c = strcmp(a->p.id, b->p.id);
    return c != 0 ? c : a->row - b->row;
}

/* "ILS-cat-III" and the runway 28L: "28L ILS CAT III". */
static void localizer_name(navaid *v)
{
    char kind[sizeof v->p.name];
    size_t i, k = strlen(v->rwy);
    memcpy(kind, v->p.name, sizeof kind);
    memcpy(v->p.name, v->rwy, k);
    v->p.name[k++] = ' ';
    for (i = 0; kind[i] && k + 1u < sizeof v->p.name; i++)
        v->p.name[k++] = kind[i] == '-' ? ' ' : kind[i] >= 'a' && kind[i] <= 'z' ? (char)(kind[i] - 'a' + 'A') : kind[i];
    v->p.name[k] = '\0';
}

/* The navaids of one name: the first of them has the VOR or localizer. */
static int give_station(sbx_navxp *x, navaid *v, size_t n)
{
    size_t i, k;
    int vor = 0, loc = 0;
    for (i = 0; i < n; i++) {
        vor |= v[i].row == 3;
        loc |= v[i].row == 4 || v[i].row == 5;
    }
    for (i = 0; i < n; i++) {
        sbx_nav_pt *p = &v[i].p;
        double course = fmod(fabs(v[i].v), 360.0);
        switch (v[i].row) {
        case 2:
            p->var = (float)navc_var(p->pos, x->year);
            break;
        case 3: /* the direction of its radial 360 */
            p->var = v[i].v > -180 && v[i].v < 180 ? (float)v[i].v : 0.0f;
            for (k = 0; k < n; k++)
                p->has_dme |= v[k].row == 12 || v[k].row == 13;
            break;
        case 4: case 5: /* the true course, and 360 times the magnetic one in whole degrees; before 1150 only the true one */
            p->course = v[i].v >= 360.0 ? (float)floor(v[i].v / 360.0) : (float)sbx_norm360(course - navc_var(p->pos, x->year));
            p->course = p->course >= 360.0f ? 0.0f : p->course;
            p->var = (float)sbx_angle((double)p->course, course);
            for (k = 0; k < n; k++) {
                p->has_dme |= v[k].row == 12 || v[k].row == 13;
                if (v[k].row == 6 && strcmp(v[k].rwy, v[i].rwy) == 0 && !p->has_gs) {
                    p->has_gs = 1;
                    p->gs = (float)(floor(v[k].v / 1000.0) / 100.0);
                }
            }
            localizer_name(&v[i]);
            break;
        case 6:
            if (loc)
                continue;
            x->got.left[SBX_NG_LINE]++; /* a glide slope alone */
            continue;
        case 15:
            p->has_gs = 1;
            p->gs = (float)(floor(v[i].v / 1000.0) / 100.0);
            p->var = (float)navc_var(p->pos, x->year);
            p->course = (float)sbx_norm360(fmod(fabs(v[i].v), 1000.0) - (double)p->var); /* behind the slope: 300095.5 */
            localizer_name(&v[i]);
            break;
        default: /* 12, 13: the DME of a VOR is a part of it */
            if (vor && p->apt[0] == '\0')
                continue;
            break;
        }
        x->got.points++;
        if (sbx_navb_point(x->to, p) != 0)
            return SBX_NAVXP_MEMORY;
    }
    return 0;
}

static int nav_end(sbx_navxp *x)
{
    size_t i, k;
    int r = 0;
    if (x->nnav > 0)
        qsort(x->nav, x->nnav, sizeof *x->nav, nav_cmp);
    for (i = 0; i < x->nnav && r == 0; i = k) {
        const sbx_nav_pt *a = &x->nav[i].p;
        for (k = i + 1u; k < x->nnav; k++) {
            const sbx_nav_pt *b = &x->nav[k].p;
            if (strcmp(a->id, b->id) != 0 || strcmp(a->region, b->region) != 0 || strcmp(a->apt, b->apt) != 0)
                break;
        }
        r = give_station(x, &x->nav[i], k - i);
    }
    free(x->nav);
    x->nav = NULL;
    x->nnav = x->capnav = 0;
    if (x->nthr > 0)
        qsort(x->thr, x->nthr, sizeof *x->thr, thr_cmp);
    return r;
}

/* ---- the other files of the world --------------------------------------------------- */

/* The numbers that airways and holds have for what a point is. */
static int point_ref(slice id, slice region, slice code, slice apt, sbx_navb_ref *out)
{
    memset(out, 0, sizeof *out);
    if (slice_eq_cstr(code, "11"))
        out->kind = SBX_NV_FIX;
    else if (slice_eq_cstr(code, "2"))
        out->kind = SBX_NV_NDB;
    else if (slice_eq_cstr(code, "3"))
        out->kind = SBX_NV_VOR; /* or a DME alone */
    else
        return SBX_NG_CODE;
    return navc_name(id, out->id, sizeof out->id) == 1 && navc_name(region, out->region, sizeof out->region) == 1 &&
                   airport_name(apt, out->apt) == 0
               ? -1
               : SBX_NG_NAME;
}

static int airway_line(sbx_navxp *x, slice s)
{
    const slice route = slice_make("ENRT", 4);
    slice w[11], id;
    size_t n = split(s, w, 11, NULL), i;
    sbx_navb_ref a, z;
    int lo, hi, dir, why;
    if (n < 11) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    why = point_ref(w[0], w[1], w[2], route, &a);
    if (why < 0)
        why = point_ref(w[3], w[4], w[5], route, &z);
    dir = slice_eq_cstr(w[6], "N") ? 0 : slice_eq_cstr(w[6], "F") ? 1 : slice_eq_cstr(w[6], "B") ? 2 : -1;
    if (why < 0 && dir < 0)
        why = SBX_NG_CODE;
    if (why < 0 && (slice_to_int(w[8], 0, 999, &lo) != 0 || slice_to_int(w[9], 0, 999, &hi) != 0))
        why = SBX_NG_NUMBER;
    if (why >= 0) {
        x->got.left[why]++;
        return 0;
    }
    for (id = w[10]; id.n > 0; id = slice_drop(id, i + 1u)) { /* "J13-J14": it is a piece of each */
        char name[8];
        for (i = 0; i < id.n && id.p[i] != '-'; i++)
            ;
        if (navc_name(slice_make(id.p, i), name, sizeof name) != 1) {
            x->got.left[SBX_NG_NAME]++;
            continue;
        }
        x->got.airways++;
        if (sbx_navb_airway(x->to, name, &a, &z, lo * 100, hi * 100, dir) != 0)
            return SBX_NAVXP_MEMORY;
    }
    return 0;
}

static int hold_line(sbx_navxp *x, slice s)
{
    slice w[11];
    size_t n = split(s, w, 11, NULL);
    sbx_navb_ref fix;
    sbx_nav_hold h;
    double v[3];
    int k[3], i, why;
    if (n < 11) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    why = point_ref(w[0], w[1], w[3], w[2], &fix);
    if (why < 0 && !slice_eq_cstr(w[7], "L") && !slice_eq_cstr(w[7], "R"))
        why = SBX_NG_CODE;
    for (i = 0; i < 3 && why < 0; i++)
        if (slice_to_double(w[4 + i], &v[i]) != 0 || v[i] < 0 || v[i] > 360 || slice_to_int(w[8 + i], 0, 99999, &k[i]) != 0)
            why = SBX_NG_NUMBER;
    if (why < 0 && (v[1] > 0) == (v[2] > 0)) /* minutes or miles */
        why = SBX_NG_NUMBER;
    if (why >= 0) {
        x->got.left[why]++;
        return 0;
    }
    memset(&h, 0, sizeof h);
    h.fix = SBX_NAV_NONE;
    h.turn = w[7].p[0];
    h.inbound = (float)v[0];
    h.minutes = (float)v[1];
    h.miles = (float)v[2];
    h.min_ft = k[0];
    h.max_ft = k[1];
    h.kt = k[2];
    x->got.holds++;
    return sbx_navb_hold(x->to, &fix, &h) != 0 ? SBX_NAVXP_MEMORY : 0;
}

static int mora_line(sbx_navxp *x, slice s)
{
    slice w[32];
    size_t n = split(s, w, 32, NULL), i;
    int lat, lon, v;
    if (n < 3 || slice_to_int(w[0], -90, 89, &lat) != 0 || slice_to_int(w[1], -180, 179, &lon) != 0) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    for (i = 2; i < n && lon + (int)i - 2 < 180; i++) {
        if (slice_eq_cstr(w[i], "UNK"))
            continue;
        if (slice_to_int(w[i], 0, 999, &v) != 0) {
            x->got.left[SBX_NG_NUMBER]++;
            continue;
        }
        x->got.squares++;
        if (sbx_navb_mora(x->to, lat, lon + (int)i - 2, v * 100) != 0)
            return SBX_NAVXP_MEMORY;
    }
    return 0;
}

/* A number, "FL180" or -1 for none. */
static int32_t transition(slice w)
{
    int32_t ft = 0;
    return navc_altitude(w, &ft) == 1 && ft > 0 ? ft : 0;
}

static int airport_line(sbx_navxp *x, slice s)
{
    slice w[10];
    size_t n = split(s, w, 10, NULL);
    char icao[5], region[3];
    sbx_pt at;
    double elev;
    int runway_ft;
    airport *a;
    if (n < 10) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    if (navc_name(w[0], icao, sizeof icao) != 1 || navc_name(w[1], region, sizeof region) != 1) {
        x->got.left[SBX_NG_NAME]++;
        return 0;
    }
    if (!place(w[2], w[3], &at)) {
        x->got.left[SBX_NG_PLACE]++;
        return 0;
    }
    if (slice_to_double(w[4], &elev) != 0 || slice_to_int(w[6], 0, 99999, &runway_ft) != 0) {
        x->got.left[SBX_NG_NUMBER]++;
        return 0;
    }
    a = find_or_add(x, icao);
    if (a == NULL)
        return SBX_NAVXP_MEMORY;
    memcpy(a->region, region, sizeof region);
    a->pos = at;
    a->known = 1;
    a->elev_ft = (float)elev;
    a->trans_alt = transition(w[8]);
    a->trans_level = transition(w[9]);
    /* w[7]: its best approach, 0 none. Some without any have departures, but no short private strip has. */
    if (slice_eq_cstr(w[7], "0")) {
        a->ifr |= !slice_eq_cstr(w[5], "P") || runway_ft >= 4000;
        return 0;
    }
    a->ifr = 1;
    return give_airport(x, a) != 0 ? SBX_NAVXP_MEMORY : 0;
}

/* ---- a file ------------------------------------------------------------------------ */

/* "1200 Version - data cycle 2601, build ..." */
static int version_line(sbx_navxp *x, slice s)
{
    static const char mark[] = "data cycle ";
    slice w[2];
    int v = 0;
    size_t i;
    if (split(s, w, 2, NULL) < 2 || slice_to_int(w[0], 1, 99999, &v) != 0 || !slice_has_prefix(w[1], "Version"))
        return SBX_NAVXP_OTHER;
    if (v < 1100)
        return SBX_NAVXP_OLD;
    x->version[x->file] = v;
    if (x->provider == NULL)
        x->provider = navc_provider(s);
    for (i = 0; i < s.n; i++) {
        if (x->cycle[0] == '\0' && i + sizeof mark - 1u + 4u <= s.n && memcmp(s.p + i, mark, sizeof mark - 1u) == 0) {
            char c[8], from[12], to[12];
            if (navc_name(slice_make(s.p + i + sizeof mark - 1u, 4), c, sizeof c) == 1 && navc_cycle(c, from, to) == 0) {
                memcpy(x->cycle, c, sizeof c);
                memcpy(x->from, from, sizeof from);
                memcpy(x->to_day, to, sizeof to);
                x->year = navc_year(c);
            }
        }
    }
    return 0;
}

static int any_line(void *ud, slice s)
{
    static int (*const of[SBX_NAVXP_FILES])(sbx_navxp *, slice) = {
        fix_line, nav_line, airway_line, hold_line, mora_line, airport_line, NULL,
    };
    sbx_navxp *x = ud;
    size_t row = x->row++;
    x->got.lines++;
    if (x->file == SBX_NAVXP_AIRSPACE)
        return navair_line(x->air, s, &x->got) == 0 ? 0 : SBX_NAVXP_MEMORY;
    if (row == 0) {
        s = navc_trim(s);
        if (s.n >= 3 && memcmp(s.p, "\xef\xbb\xbf", 3) == 0)
            s = slice_drop(s, 3);
        return slice_eq_cstr(s, "I") || slice_eq_cstr(s, "A") ? 0 : SBX_NAVXP_OTHER;
    }
    if (row == 1)
        return s.p == NULL ? SBX_NAVXP_OTHER : version_line(x, s);
    if (s.p == NULL) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    s = navc_trim(s);
    if (s.n == 0 || x->ended)
        return 0;
    if (slice_eq_cstr(s, "99")) {
        x->ended = 1;
        return 0;
    }
    return of[x->file](x, s);
}

int sbx_navxp_feed(sbx_navxp *x, int file, const char *p, size_t n)
{
    if (file < 0 || file >= SBX_NAVXP_FILES)
        return SBX_NAVXP_OTHER;
    if (x->file != file) {
        memset(&x->line, 0, sizeof x->line);
        x->file = file;
        x->row = 0;
        x->ended = 0;
        navair_free(x->air);
        x->air = file == SBX_NAVXP_AIRSPACE ? navair_new(x->to) : NULL;
        if (x->air == NULL && file == SBX_NAVXP_AIRSPACE) {
            x->file = -1;
            return SBX_NAVXP_MEMORY;
        }
    }
    return navc_feed(&x->line, p, n, any_line, x);
}

int sbx_navxp_end(sbx_navxp *x, int file)
{
    int r;
    if (x->file != file)
        return file == SBX_NAVXP_AIRSPACE ? 0 : SBX_NAVXP_OTHER; /* it is empty */
    r = navc_last(&x->line, any_line, x);
    if (file == SBX_NAVXP_AIRSPACE) {
        if (r == 0 && navair_end(x->air, &x->got) != 0)
            r = SBX_NAVXP_MEMORY;
        navair_free(x->air);
        x->air = NULL;
        x->file = -1;
        return r;
    }
    if (r == 0 && x->row < 2)
        r = SBX_NAVXP_OTHER;
    if (r == 0 && file == SBX_NAVXP_NAV)
        r = nav_end(x);
    x->file = -1;
    return r;
}

/* The first four digits behind the word "cycle", whatever is between them. */
void sbx_navxp_info(sbx_navxp *x, slice s)
{
    size_t i, k;
    if (s.n > 65536u)
        s.n = 65536u;
    if (x->provider == NULL)
        x->provider = navc_provider(s);
    if (x->cycle[0])
        return;
    for (i = 0; i + 5u < s.n && x->cycle[0] == '\0'; i++) {
        char c[8], from[12], to[12];
        if (memcmp(s.p + i, "cycle", 5) != 0)
            continue;
        for (k = i + 5u; k < s.n && s.p[k] != '\n' && !(s.p[k] >= '0' && s.p[k] <= '9'); k++)
            ;
        if (k + 4u <= s.n && navc_name(slice_make(s.p + k, 4), c, sizeof c) == 1 && navc_cycle(c, from, to) == 0) {
            memcpy(x->cycle, c, sizeof c);
            memcpy(x->from, from, sizeof from);
            memcpy(x->to_day, to, sizeof to);
            x->year = navc_year(c);
        }
    }
}

void sbx_navxp_get_about(const sbx_navxp *x, sbx_navxp_about *out)
{
    memset(out, 0, sizeof *out);
    memcpy(out->cycle, x->cycle, sizeof out->cycle);
    memcpy(out->from, x->from, sizeof out->from);
    memcpy(out->to, x->to_day, sizeof out->to);
    out->version = x->version[SBX_NAVXP_FIX] >= 1200 ? 12 : 11;
    navc_source(x->provider, out->version == 12 ? "X-Plane 12" : "X-Plane 11", out->source);
}

int sbx_navxp_done(sbx_navxp *x)
{
    sbx_navxp_about a;
    sbx_navxp_get_about(x, &a);
    sbx_navb_cycle(x->to, a.cycle, a.from, a.to, a.source);
    return 0;
}

/* ---- an airport ---------------------------------------------------------------------- */

typedef struct {
    double nm;
    const airport *a;
} near_one;

static int near_cmp(const void *pa, const void *pb)
{
    const near_one *a = pa, *b = pb;
    return a->nm < b->nm ? -1 : a->nm > b->nm ? 1 : strcmp(a->a->icao, b->a->icao);
}

size_t sbx_navxp_near(const sbx_navxp *x, const char *icao, double nm, char (*names)[5], size_t max)
{
    const airport *own = find(x, icao);
    near_one *v;
    size_t i, n = 0;
    if (own == NULL || (!own->known && own->n == 0) || x->napt == 0 || (v = malloc(x->napt * sizeof *v)) == NULL)
        return 0;
    for (i = 0; i < x->capapt; i++) {
        const airport *a = &x->apt[i];
        double d;
        if (a->icao[0] == '\0' || a == own || !a->ifr || fabs(a->pos.lat - own->pos.lat) > (nm + 120.0) / 60.0)
            continue;
        d = sbx_dist_nm(own->pos, a->pos);
        if (d <= nm + (a->known ? 0.0 : 60.0) + (own->known ? 0.0 : 60.0)) {
            v[n].nm = d;
            v[n++].a = a;
        }
    }
    if (n > 0)
        qsort(v, n, sizeof *v, near_cmp);
    n = n < max ? n : max;
    for (i = 0; i < n; i++)
        memcpy(names[i], v[i].a->icao, 5);
    free(v);
    return n;
}

int sbx_navxp_has(const sbx_navxp *x, const char *icao)
{
    const airport *a = find(x, icao);
    return a != NULL && a->fed;
}

/* The fields of a line up to a semicolon, blanks and all. */
static size_t fields(slice *s, slice *f, size_t max)
{
    size_t n = 0, i = 0, k = 0;
    for (;; i++) {
        int end = i == s->n || s->p[i] == ';';
        if (!end && s->p[i] != ',')
            continue;
        if (n < max)
            f[n++] = slice_make(s->p + k, i - k);
        k = i + 1u;
        if (end)
            break;
    }
    *s = slice_drop(*s, k);
    return n;
}

static char letter(slice f) { return f.n > 0 ? f.p[0] : ' '; }

static int leg_line(sbx_navxp *x, int kind, slice s)
{
    slice f[FIELDS];
    navc_fields l;
    if (fields(&s, f, FIELDS) < 38) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    l.seq = f[0];
    l.type = letter(f[1]);
    l.proc = f[2];
    l.trans = f[3];
    l.fix = f[4];
    l.fix_region = f[5];
    l.fix_sec = letter(f[6]);
    l.fix_sub = letter(f[7]);
    l.desc = f[8];
    l.turn = letter(f[9]);
    l.rnp = f[10];
    l.path = f[11]; /* f[12] says that the turn comes before the path is joined: so it does for every leg with a turn */
    l.rec = f[13];
    l.rec_region = f[14];
    l.rec_sec = letter(f[15]);
    l.rec_sub = letter(f[16]);
    l.radius = f[17];
    l.theta = f[18];
    l.rho = f[19];
    l.course = f[20];
    l.dist = f[21];
    l.alt_code = letter(f[22]);
    l.alt1 = f[23];
    l.alt2 = f[24];
    l.trans_alt = f[25];
    l.spd_code = letter(f[26]);
    l.speed = f[27];
    l.vangle = f[28];
    l.center = f[30];
    l.center_region = f[31];
    l.center_sec = letter(f[32]);
    l.center_sub = letter(f[33]);
    l.q1 = letter(f[36]);
    l.q2 = letter(f[37]);
    return navc_apt_leg(x->one, kind, &l, &x->got) != 0 ? SBX_NAVXP_MEMORY : 0;
}

int sbx_navxp_runway(sbx_navxp *x, const char *icao, const char *rwy, sbx_pt at, double displaced_ft, double elev_ft)
{
    threshold t;
    int r;
    memset(&t, 0, sizeof t);
    if (navc_name(slice_cstr(icao), t.icao, sizeof t.icao) != 1 || navc_runway(slice_cstr(rwy), t.rwy) != 1)
        return 0;
    t.told = 1;
    t.at = at;
    t.elev_ft = elev_ft;
    t.displaced_ft = displaced_ft;
    r = add_threshold(x, &t);
    if (r == 0)
        qsort(x->thr, x->nthr, sizeof *x->thr, thr_cmp);
    return r;
}

/* What others say of a runway: where it is (*t, 0: nobody does), and *ft. */
static int other_threshold(const sbx_navxp *x, const char *icao, const char *rwy, threshold *t, double *ft)
{
    size_t lo = 0, hi = x->nthr;
    threshold key;
    int found = 0;
    memset(&key, 0, sizeof key);
    memcpy(key.icao, icao, strlen(icao) + 1u);
    memcpy(key.rwy, rwy, strlen(rwy) + 1u);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (thr_cmp(&x->thr[mid], &key) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *ft = 0;
    for (; lo < x->nthr && thr_cmp(&x->thr[lo], &key) == 0; lo++) {
        const threshold *o = &x->thr[lo];
        if (*ft <= 0)
            *ft = o->cross_ft;
        if (!found || (!t->told && o->told))
            *t = *o;
        found = 1;
    }
    return found;
}

/* RWY:RW09 ,gradient,height over the ellipsoid,elevation,,localizer,category,height of the path;latitude,longitude,displaced; */
static int runway_line(sbx_navxp *x, const char *icao, slice s)
{
    slice f[9], g[4];
    navc_rwy r;
    threshold t;
    double v = 0, cross;
    int k, other;
    memset(g, 0, sizeof g);
    memset(&r, 0, sizeof r);
    memset(&t, 0, sizeof t);
    if (fields(&s, f, 9) < 8 || fields(&s, g, 4) == 0) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    r.course = -1;
    if (navc_runway(f[0], r.id) != 1) {
        x->got.left[SBX_NG_NAME]++;
        return 0;
    }
    k = navc_number(f[3], 1.0, &v);
    x->got.left[SBX_NG_NUMBER] += k < 0;
    r.elev_ft = k == 1 ? v : 0;
    k = navc_number(g[2], 1.0, &v);
    r.displaced_ft = k == 1 && v > 0 ? v : 0;
    other = other_threshold(x, icao, r.id, &t, &cross);
    if (navc_place(g[0], g[1], &r.at) != 1) { /* a few have none */
        if (!other) {
            x->got.left[SBX_NG_PLACE]++;
            return 0;
        }
        r.at = t.at;
        r.displaced_ft = t.displaced_ft;
        r.elev_ft = r.elev_ft != 0 ? r.elev_ft : t.elev_ft;
    }
    k = navc_number(f[7], 1.0, &v);
    x->got.left[SBX_NG_NUMBER] += k < 0;
    r.tch_ft = k == 1 && v > 0 ? v : cross;
    return navc_apt_runway(x->one, &r) != 0 ? SBX_NAVXP_MEMORY : 0;
}

typedef struct {
    sbx_navxp *x;
    const char *icao;
} reading;

static int airport_text(void *ud, slice s)
{
    static const struct {
        const char *is;
        int kind;
    } of[] = {{"SID:", SBX_NP_SID}, {"STAR:", SBX_NP_STAR}, {"APPCH:", SBX_NP_APPROACH}};
    static const char *const helicopter[] = {"HSID:", "HSTAR:", "HAPPCH:"};
    reading *r = ud;
    sbx_navxp *x = r->x;
    size_t i;
    x->got.lines++;
    if (s.p == NULL) {
        x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    for (i = 0; i < 3; i++) {
        if (slice_has_prefix(s, of[i].is))
            return leg_line(x, of[i].kind, slice_drop(s, strlen(of[i].is)));
        if (slice_has_prefix(s, helicopter[i])) {
            x->got.left[SBX_NG_HELICOPTER]++;
            return 0;
        }
    }
    if (slice_has_prefix(s, "RWY:"))
        return runway_line(x, r->icao, slice_drop(s, 4));
    if (!slice_has_prefix(s, "PRDAT:") && !slice_has_prefix(s, "HPRDAT:") && navc_trim(s).n > 0)
        x->got.left[SBX_NG_LINE]++;
    return 0;
}

/* Where it is, when no file of the world says so: the middle of its thresholds,
 * or, without any, of its fixes. */
static void locate(sbx_navxp *x, airport *a)
{
    const navc_rwy *r;
    size_t i, n = navc_apt_runways(x->one, &r);
    double lat = 0, lon = 0, elev = 0;
    if (a->known)
        return;
    if (n == 0) {
        a->known = a->n > 0;
        return;
    }
    for (i = 0; i < n; i++) {
        lat += (r[i].at.lat - r[0].at.lat) / (double)n;
        lon += sbx_angle(r[0].at.lon, r[i].at.lon) / (double)n;
        elev += r[i].elev_ft / (double)n;
    }
    a->pos.lat = r[0].at.lat + lat;
    a->pos.lon = sbx_angle(0.0, r[0].at.lon + lon);
    a->elev_ft = (float)floor(elev + 0.5);
    a->known = 1;
}

int sbx_navxp_airport(sbx_navxp *x, const char *name, slice text)
{
    char icao[5];
    navc_lines *l = &x->line;
    reading r;
    airport *a;
    if (navc_name(slice_cstr(name), icao, sizeof icao) != 1)
        return 0;
    a = find(x, icao);
    if (a != NULL && a->fed)
        return 1;
    navc_apt_begin(x->one, icao);
    r.x = x;
    r.icao = icao;
    x->file = -1;
    memset(l, 0, sizeof *l);
    if (navc_feed(l, text.p, text.n, airport_text, &r) != 0 || navc_last(l, airport_text, &r) != 0)
        return SBX_NAVXP_MEMORY;
    if (a == NULL) {
        const navc_rwy *w;
        if (navc_apt_runways(x->one, &w) == 0 && navc_apt_legs(x->one) == 0)
            return 0;
        if ((a = find_or_add(x, icao)) == NULL)
            return SBX_NAVXP_MEMORY;
    }
    a->fed = 1;
    a->ifr = 1;
    if (!a->known && navc_apt_region(x->one)[0]) /* its fixes can be over the border */
        memcpy(a->region, navc_apt_region(x->one), sizeof a->region);
    locate(x, a);
    if (!a->known)
        return 0; /* its procedures would be nowhere */
    if (a->trans_alt == 0 && !a->given)
        a->trans_alt = navc_apt_trans(x->one, 0);
    if (a->trans_level == 0 && !a->given)
        a->trans_level = navc_apt_trans(x->one, 1);
    if (give_airport(x, a) != 0 || navc_apt_give(x->one, x->to, navc_var(a->pos, x->year), &x->got) != 0)
        return SBX_NAVXP_MEMORY;
    return 1;
}
