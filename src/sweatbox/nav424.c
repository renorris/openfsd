/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ARINC 424 records (nav424.h). Every field is at fixed columns, which are
 * written here as ARINC counts them: from 1, the last one included. What a field
 * means is in navcode.c. */
#include "sweatbox/nav424.h"

#include <stdlib.h>
#include <string.h>

#define DMES 65536u           /* room for the DMEs of localizers, a power of two; there are some thousands */

struct sbx_nav424 {
    sbx_navb *to;
    navc_lines line;
    navc_apt *one;           /* the airport being read: its records are together */
    sbx_nav_pt apt;          /* its own record; id "": none yet */
    char icao[5];            /* "" none */
    size_t records;
    const char *provider;    /* whom its header names (navc_provider), or NULL */
    char cycle[8], newest[8];
    double year;
    /* the airway being read */
    char way[8];
    sbx_navb_ref at;
    int seq, open;           /* open: a piece goes on from `at` */
    int32_t min_ft, max_ft;
    int dir;
    char (*dme)[10];         /* a hash table: "XXDBIXR", the DMEs of localizers so far */
    size_t ndme;
    sbx_nav_got got;
};

sbx_nav424 *sbx_nav424_new(sbx_navb *to)
{
    sbx_nav424 *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    x->to = to;
    x->year = navc_year("");
    x->one = navc_apt_new();
    x->dme = calloc(DMES, sizeof *x->dme);
    if (x->one == NULL || x->dme == NULL) {
        sbx_nav424_free(x);
        return NULL;
    }
    return x;
}

void sbx_nav424_free(sbx_nav424 *x)
{
    if (x == NULL)
        return;
    navc_apt_free(x->one);
    free(x->dme);
    free(x);
}

/* Is there a DME of that name at that airport? add: from now on there is. */
static int dme_there(sbx_nav424 *x, const char *icao, const char *id, int add)
{
    char key[10];
    size_t h = 2166136261u, n = strlen(icao), i;
    memset(key, 0, sizeof key);
    memcpy(key, icao, n);
    memcpy(key + n, id, strlen(id)); /* 4 and 4 */
    for (i = 0; key[i]; i++)
        h = ((h ^ (unsigned char)key[i]) * 16777619u) & 0xffffffffu;
    for (h &= DMES - 1u; x->dme[h][0] && strcmp(x->dme[h], key) != 0; h = (h + 1u) & (DMES - 1u))
        ;
    if (x->dme[h][0])
        return 1;
    if (add && x->ndme < DMES / 2u) {
        memcpy(x->dme[h], key, sizeof key);
        x->ndme++;
    }
    return 0;
}

const char *sbx_nav424_cycle(const sbx_nav424 *x) { return x->cycle[0] ? x->cycle : x->newest; }
void sbx_nav424_source(const sbx_nav424 *x, char out[48]) { navc_source(x->provider, SBX_NAV_ARINC, out); }
const sbx_nav_got *sbx_nav424_got(const sbx_nav424 *x) { return &x->got; }

/* Columns a to b; what a shorter line does not have is not there. */
static slice col(slice s, size_t a, size_t b)
{
    s = slice_drop(s, a - 1u);
    s.n = s.n > b - a + 1u ? b - a + 1u : s.n;
    return s;
}

static char at(slice s, size_t c) { return c <= s.n ? s.p[c - 1u] : ' '; }

/* A record that goes on with another one (0 or 1: the first). */
static int continues(slice s, size_t c) { return at(s, c) != '0' && at(s, c) != '1' && at(s, c) != ' '; }

static int left(sbx_nav424 *x, int why)
{
    x->got.left[why]++;
    return 0;
}

static int give(sbx_nav424 *x, const sbx_nav_pt *p)
{
    if (p->kind == SBX_NV_AIRPORT)
        x->got.airports++;
    else
        x->got.points++;
    return sbx_navb_point(x->to, p);
}

/* A number that may be missing. */
static double number(sbx_nav424 *x, slice f, double per)
{
    double v = 0;
    int r = navc_number(f, per, &v);
    x->got.left[SBX_NG_NUMBER] += r < 0;
    return r == 1 ? v : 0;
}

static double variation(sbx_nav424 *x, slice f, sbx_pt p)
{
    double v = 0;
    int r = navc_variation(f, &v);
    x->got.left[SBX_NG_NUMBER] += r < 0;
    return r == 1 ? v : navc_var(p, x->year);
}

/* The name for people, if it says more than the identifier. */
static void title(slice f, const char *id, char *out, size_t cap)
{
    navc_text(f, out, cap);
    if (strcmp(out, id) == 0)
        out[0] = '\0';
}

/* ---- points -------------------------------------------------------------------- */

/* D: VOR and DME. The DME of an ILS is one of its airport. */
static int vhf(sbx_nav424 *x, slice s)
{
    sbx_nav_pt p;
    int here;
    double khz = number(x, col(s, 23, 27), 1.0) * 10.0;
    memset(&p, 0, sizeof p);
    if (navc_name(col(s, 14, 17), p.id, sizeof p.id) != 1 || navc_name(col(s, 20, 21), p.region, sizeof p.region) < 0)
        return left(x, SBX_NG_NAME);
    here = navc_place(col(s, 33, 41), col(s, 42, 51), &p.pos);
    p.kind = SBX_NV_VOR;
    p.has_dme = navc_trim(col(s, 52, 55)).n > 0;
    if (here == 0) {
        here = navc_place(col(s, 56, 64), col(s, 65, 74), &p.pos);
        p.kind = SBX_NV_DME;
        if (at(s, 29) == 'I' && navc_name(col(s, 7, 10), p.apt, sizeof p.apt) < 0)
            return left(x, SBX_NG_NAME);
    }
    if (here != 1)
        return left(x, SBX_NG_PLACE);
    if (p.apt[0])
        (void)dme_there(x, p.apt, p.id, 1);
    p.has_dme |= p.kind == SBX_NV_DME;
    p.khz = khz > 0 ? (uint32_t)khz : 0u;
    p.var = (float)variation(x, col(s, 75, 79), p.pos);
    p.elev_ft = (float)number(x, col(s, 80, 84), 1.0);
    title(col(s, 94, 118), p.id, p.name, sizeof p.name);
    return give(x, &p);
}

static int ndb(sbx_nav424 *x, slice s, int terminal)
{
    sbx_nav_pt p;
    double khz = number(x, col(s, 23, 27), 10.0);
    memset(&p, 0, sizeof p);
    if (navc_name(col(s, 14, 17), p.id, sizeof p.id) != 1 || navc_name(col(s, 20, 21), p.region, sizeof p.region) < 0 ||
        (terminal && navc_name(col(s, 7, 10), p.apt, sizeof p.apt) != 1))
        return left(x, SBX_NG_NAME);
    if (navc_place(col(s, 33, 41), col(s, 42, 51), &p.pos) != 1)
        return left(x, SBX_NG_PLACE);
    p.kind = SBX_NV_NDB;
    p.khz = khz > 0 ? (uint32_t)(khz + 0.5) : 0u;
    p.var = (float)variation(x, col(s, 75, 79), p.pos);
    title(col(s, 94, 118), p.id, p.name, sizeof p.name);
    return give(x, &p);
}

static int waypoint(sbx_nav424 *x, slice s, int terminal)
{
    sbx_nav_pt p;
    memset(&p, 0, sizeof p);
    if (navc_name(col(s, 14, 18), p.id, sizeof p.id) != 1 || navc_name(col(s, 20, 21), p.region, sizeof p.region) < 0 ||
        (terminal && navc_name(col(s, 7, 10), p.apt, sizeof p.apt) != 1))
        return left(x, SBX_NG_NAME);
    if (navc_place(col(s, 33, 41), col(s, 42, 51), &p.pos) != 1)
        return left(x, SBX_NG_PLACE);
    p.kind = SBX_NV_FIX;
    title(col(s, 99, 123), p.id, p.name, sizeof p.name);
    return give(x, &p);
}

/* ---- airways -------------------------------------------------------------------- */

/* The altitudes and the direction in a record are those of the piece that begins there. */
static int airway(sbx_nav424 *x, slice s)
{
    char way[8];
    sbx_navb_ref r;
    int seq, back;
    int32_t lo = 0, hi = 0;
    if (navc_name(col(s, 14, 18), way, sizeof way) != 1 || slice_to_int(navc_trim(col(s, 26, 29)), 0, 9999, &seq) != 0 ||
        navc_ref(col(s, 30, 34), col(s, 35, 36), at(s, 37), at(s, 38), "", &r) != 1) {
        x->open = 0;
        return left(x, SBX_NG_NAME);
    }
    back = navc_altitude(col(s, 84, 88), &lo) < 0;
    back += navc_altitude(col(s, 94, 98), &hi) < 0;
    x->got.left[SBX_NG_NUMBER] += (size_t)back;
    if (x->open && strcmp(x->way, way) == 0 && seq > x->seq) {
        x->got.airways++;
        if (sbx_navb_airway(x->to, way, &x->at, &r, x->min_ft, x->max_ft, x->dir) != 0)
            return -1;
    }
    memcpy(x->way, way, sizeof way);
    x->at = r;
    x->seq = seq;
    x->min_ft = lo;
    x->max_ft = hi;
    x->dir = at(s, 47) == 'F' ? 1 : at(s, 47) == 'B' ? 2 : 0;
    x->open = at(s, 41) != 'E' && at(s, 41) != 'B'; /* the end of it, or of this stretch */
    return 0;
}

static int hold(sbx_nav424 *x, slice s)
{
    sbx_navb_ref r;
    sbx_nav_hold h;
    double crs = 0, var;
    int is_true = 0;
    slice apt = navc_trim(col(s, 7, 10));
    char icao[5];
    if (navc_name(apt, icao, sizeof icao) < 0 || navc_ref(col(s, 30, 34), col(s, 35, 36), at(s, 37), at(s, 38), icao, &r) != 1)
        return left(x, SBX_NG_NAME);
    memset(&h, 0, sizeof h);
    h.fix = SBX_NAV_NONE;
    h.turn = at(s, 44);
    if (h.turn != 'L' && h.turn != 'R')
        return left(x, SBX_NG_CODE);
    if (navc_course(col(s, 40, 43), &crs, &is_true) != 1 || is_true) /* true ones are at the poles, where nobody trains */
        return left(x, SBX_NG_NUMBER);
    var = number(x, col(s, 48, 49), 10.0);
    h.inbound = (float)crs;
    h.miles = (float)number(x, col(s, 45, 47), 10.0);
    h.minutes = h.miles > 0 ? 0.0f : var > 0 ? (float)var : 1.0f;
    (void)navc_altitude(col(s, 50, 54), &h.min_ft);
    (void)navc_altitude(col(s, 55, 59), &h.max_ft);
    h.min_ft = h.min_ft < 0 ? 0 : h.min_ft;
    h.max_ft = h.max_ft < 0 ? 0 : h.max_ft;
    h.kt = (int32_t)number(x, col(s, 60, 62), 1.0);
    x->got.holds++;
    return sbx_navb_hold(x->to, &r, &h);
}

/* ---- an airport ------------------------------------------------------------------- */

static int finish_airport(sbx_nav424 *x)
{
    double var = (double)x->apt.var;
    int r = 0;
    if (x->icao[0] == '\0')
        return 0;
    if (x->apt.id[0]) {
        r = give(x, &x->apt);
        if (r == 0)
            r = navc_apt_give(x->one, x->to, var, &x->got);
    } else if (navc_apt_legs(x->one) > 0) {
        left(x, SBX_NG_LINE); /* procedures of an airport that is not there */
    }
    x->icao[0] = '\0';
    memset(&x->apt, 0, sizeof x->apt);
    return r;
}

static int airport(sbx_nav424 *x, slice s)
{
    sbx_nav_pt *p = &x->apt;
    int32_t ta = 0, tl = 0;
    memset(p, 0, sizeof *p);
    if (navc_place(col(s, 33, 41), col(s, 42, 51), &p->pos) != 1)
        return left(x, SBX_NG_PLACE);
    if (navc_name(col(s, 11, 12), p->region, sizeof p->region) < 0)
        return left(x, SBX_NG_NAME);
    memcpy(p->id, x->icao, sizeof x->icao);
    memcpy(p->apt, x->icao, sizeof x->icao);
    p->kind = SBX_NV_AIRPORT;
    p->var = (float)variation(x, col(s, 52, 56), p->pos);
    p->elev_ft = (float)number(x, col(s, 57, 61), 1.0);
    x->got.left[SBX_NG_NUMBER] += navc_altitude(col(s, 71, 75), &ta) < 0;
    x->got.left[SBX_NG_NUMBER] += navc_altitude(col(s, 76, 80), &tl) < 0;
    p->trans_alt = ta > 0 ? ta : 0;
    p->trans_level = tl > 0 ? tl : 0;
    title(col(s, 94, 118), p->id, p->name, sizeof p->name);
    return 0;
}

static int runway(sbx_nav424 *x, slice s)
{
    navc_rwy r;
    double crs = -1, tch = 0;
    int is_true = 0, k;
    memset(&r, 0, sizeof r);
    if (navc_runway(col(s, 14, 18), r.id) != 1)
        return left(x, SBX_NG_NAME);
    if (navc_place(col(s, 33, 41), col(s, 42, 51), &r.at) != 1)
        return left(x, SBX_NG_PLACE);
    k = navc_course(col(s, 28, 31), &crs, &is_true);
    x->got.left[SBX_NG_NUMBER] += k < 0;
    r.course = k != 1 ? -1.0 : is_true ? sbx_norm360(crs - (double)x->apt.var) : crs;
    r.length_ft = number(x, col(s, 23, 27), 1.0);
    r.elev_ft = number(x, col(s, 67, 71), 1.0);
    r.displaced_ft = number(x, col(s, 72, 75), 1.0);
    if (navc_number(col(s, 76, 77), 1.0, &tch) != 1 || tch <= 0) /* later supplements have it at the end */
        tch = navc_number(col(s, 96, 98), 1.0, &tch) == 1 ? tch : 0;
    r.tch_ft = tch > 0 ? tch : 0;
    return navc_apt_runway(x->one, &r);
}

static int localizer(sbx_nav424 *x, slice s)
{
    static const struct {
        char cat;
        const char *name;
    } kind[] = {{'0', "LOC"}, {'1', "ILS CAT I"}, {'2', "ILS CAT II"}, {'3', "ILS CAT III"}, {'I', "IGS"},
                {'L', "LDA"}, {'A', "LDA"}, {'S', "SDF"}, {'F', "SDF"}, {' ', "LOC"}};
    sbx_nav_pt p;
    char rwy[4];
    double crs = 0, v;
    int is_true = 0;
    size_t i, n;
    memset(&p, 0, sizeof p);
    if (navc_name(col(s, 14, 17), p.id, sizeof p.id) != 1 || navc_name(col(s, 11, 12), p.region, sizeof p.region) < 0 ||
        navc_runway(col(s, 28, 32), rwy) != 1)
        return left(x, SBX_NG_NAME);
    if (navc_place(col(s, 33, 41), col(s, 42, 51), &p.pos) != 1)
        return left(x, SBX_NG_PLACE);
    if (navc_course(col(s, 52, 55), &crs, &is_true) != 1)
        return left(x, SBX_NG_NUMBER);
    memcpy(p.apt, x->icao, sizeof x->icao);
    p.kind = SBX_NV_LOC;
    p.has_dme = (unsigned char)dme_there(x, p.apt, p.id, 0);
    v = number(x, col(s, 23, 27), 10.0) * 100.0;
    p.khz = v > 0 ? (uint32_t)(v + 0.5) : 0u;
    p.var = (float)variation(x, col(s, 91, 95), p.pos);
    p.course = (float)(is_true ? sbx_norm360(crs - (double)p.var) : crs);
    v = number(x, col(s, 88, 90), 100.0);
    p.has_gs = v > 0;
    p.gs = p.has_gs ? (float)v : 0.0f;
    p.elev_ft = (float)number(x, col(s, 98, 102), 1.0);
    n = strlen(rwy);
    memcpy(p.name, rwy, n);
    for (i = 0; i < sizeof kind / sizeof kind[0]; i++)
        if (kind[i].cat == at(s, 18)) {
            p.name[n++] = ' ';
            memcpy(p.name + n, kind[i].name, strlen(kind[i].name) + 1u);
            break;
        }
    return give(x, &p);
}

static int leg(sbx_nav424 *x, slice s, int kind)
{
    navc_fields f;
    f.proc = col(s, 14, 19);
    f.type = at(s, 20);
    f.trans = col(s, 21, 25);
    f.seq = col(s, 27, 29);
    f.fix = col(s, 30, 34);
    f.fix_region = col(s, 35, 36);
    f.fix_sec = at(s, 37);
    f.fix_sub = at(s, 38);
    f.desc = col(s, 40, 43);
    f.turn = at(s, 44);
    f.rnp = col(s, 45, 47);
    f.path = col(s, 48, 49); /* 50: as in navxp.c */
    f.rec = col(s, 51, 54);
    f.rec_region = col(s, 55, 56);
    f.radius = col(s, 57, 62);
    f.theta = col(s, 63, 66);
    f.rho = col(s, 67, 70);
    f.course = col(s, 71, 74);
    f.dist = col(s, 75, 78);
    f.rec_sec = at(s, 79);
    f.rec_sub = at(s, 80);
    f.alt_code = at(s, 83);
    f.alt1 = col(s, 85, 89);
    f.alt2 = col(s, 90, 94);
    f.trans_alt = col(s, 95, 99);
    f.speed = col(s, 100, 102);
    f.vangle = col(s, 103, 106);
    f.center = col(s, 107, 111);
    f.center_region = col(s, 113, 114);
    f.center_sec = at(s, 115);
    f.center_sub = at(s, 116);
    f.spd_code = at(s, 118);
    f.q1 = at(s, 119);
    f.q2 = at(s, 120);
    return navc_apt_leg(x->one, kind, &f, &x->got);
}

/* A record of an airport's section. */
static int of_airport(sbx_nav424 *x, slice s)
{
    char icao[5];
    if (navc_name(col(s, 7, 10), icao, sizeof icao) != 1)
        return left(x, SBX_NG_NAME);
    if (strcmp(icao, x->icao) != 0) {
        if (finish_airport(x) != 0)
            return -1;
        memcpy(x->icao, icao, sizeof icao);
        navc_apt_begin(x->one, icao);
    }
    if (at(s, 6) == 'N')
        return continues(s, 22) ? 0 : ndb(x, s, 1);
    switch (at(s, 13)) {
    case 'D': return continues(s, 39) ? 0 : leg(x, s, SBX_NP_SID);
    case 'E': return continues(s, 39) ? 0 : leg(x, s, SBX_NP_STAR);
    case 'F': return continues(s, 39) ? 0 : leg(x, s, SBX_NP_APPROACH);
    default: break;
    }
    if (continues(s, 22))
        return 0;
    switch (at(s, 13)) {
    case 'A': return airport(x, s);
    case 'C': return waypoint(x, s, 1);
    case 'G': return runway(x, s);
    case 'I': return localizer(x, s);
    default: return 0; /* gates, communications, markers, path points, sector altitudes */
    }
}

/* AS: thirty squares from a corner to the east. */
static int minimum_altitudes(sbx_nav424 *x, slice s)
{
    int lat, lon, v;
    size_t i;
    if ((at(s, 14) != 'N' && at(s, 14) != 'S') || (at(s, 17) != 'E' && at(s, 17) != 'W') ||
        slice_to_int(col(s, 15, 16), 0, 90, &lat) != 0 || slice_to_int(col(s, 18, 20), 0, 180, &lon) != 0)
        return left(x, SBX_NG_PLACE);
    lat = at(s, 14) == 'S' ? -lat : lat;
    lon = at(s, 17) == 'W' ? -lon : lon;
    for (i = 0; i < 30; i++) {
        slice f = navc_trim(col(s, 31 + 3 * i, 33 + 3 * i));
        int to = lon + (int)i;
        if (f.n == 0 || slice_eq_cstr(f, "UNK") || to >= 180 || lat > 89)
            continue;
        if (slice_to_int(f, 0, 999, &v) != 0) {
            x->got.left[SBX_NG_NUMBER]++;
            continue;
        }
        x->got.squares++;
        if (sbx_navb_mora(x->to, lat, to, v * 100) != 0)
            return -1;
    }
    return 0;
}

/* ---- the file ---------------------------------------------------------------------- */

static int is_record(slice s)
{
    static const char sections[] = "ACDEHPRTU";
    size_t i;
    if (s.p == NULL || s.n < 100 || s.n > 140 || (s.p[0] != 'S' && s.p[0] != 'T') || strchr(sections, s.p[4]) == NULL || s.p[4] == '\0')
        return 0;
    for (i = 1; i < 4; i++) /* the area: "EUR", "K7 ", or blank */
        if (!((s.p[i] >= 'A' && s.p[i] <= 'Z') || (s.p[i] >= '0' && s.p[i] <= '9') || s.p[i] == ' '))
            return 0;
    return 1;
}

int sbx_nav424_is(slice s)
{
    slice line;
    int i, seen = 0;
    if (s.n > 65536u)
        s.n = 65536u;
    for (i = 0; i < 200 && slice_next_line(&s, &line); i++) {
        if (i == 0 && slice_has_prefix(line, "HDR0") && line.n >= 100)
            return 1;
        if (s.n == 0 && i > 0)
            break; /* it can be cut */
        seen += is_record(line);
    }
    return i > 0 && seen * 10 >= i * 8;
}

static int header(sbx_nav424 *x, slice s)
{
    char c[8], from[12], to[12];
    if (at(s, 5) == '1' && navc_name(col(s, 36, 39), c, sizeof c) == 1 && navc_cycle(c, from, to) == 0) {
        memcpy(x->cycle, c, sizeof c);
        x->year = navc_year(c);
    }
    return 0;
}

static int any_line(void *ud, slice s)
{
    sbx_nav424 *x = ud;
    char c[8], from[12], to[12];
    x->got.lines++;
    if (!is_record(s) && x->provider == NULL)
        x->provider = navc_provider(s); /* in any line that is none of the data's */
    if (slice_has_prefix(s, "HDR"))
        return header(x, s);
    if (!is_record(s)) {
        if (s.p == NULL || (navc_trim(s).n > 0 && (s.p[0] == 'S' || s.p[0] == 'T')))
            x->got.left[SBX_NG_LINE]++;
        return 0;
    }
    x->records++;
    if (x->cycle[0] == '\0' && navc_name(col(s, 129, 132), c, sizeof c) == 1 && strcmp(c, x->newest) > 0 &&
        c[0] < '9' && navc_cycle(c, from, to) == 0) { /* when each was changed last: the newest is about the file's */
        memcpy(x->newest, c, sizeof c);
        x->year = navc_year(c);
    }
    switch (at(s, 5)) {
    case 'A':
        return at(s, 6) == 'S' ? minimum_altitudes(x, s) : 0;
    case 'D':
        if (continues(s, 22))
            return 0;
        return at(s, 6) == 'B' ? ndb(x, s, 0) : at(s, 6) == ' ' ? vhf(x, s) : 0;
    case 'E':
        if (at(s, 6) == 'A')
            return continues(s, 22) ? 0 : waypoint(x, s, 0);
        if (at(s, 6) == 'R')
            return continues(s, 39) ? 0 : airway(x, s);
        return at(s, 6) == 'P' && !continues(s, 39) ? hold(x, s) : 0;
    case 'P':
        return of_airport(x, s);
    case 'H':
        x->got.left[SBX_NG_HELICOPTER] += at(s, 13) == 'D' || at(s, 13) == 'E' || at(s, 13) == 'F';
        return 0;
    default:
        return 0;
    }
}

int sbx_nav424_feed(sbx_nav424 *x, const char *p, size_t n) { return navc_feed(&x->line, p, n, any_line, x); }

int sbx_nav424_end(sbx_nav424 *x)
{
    char from[12], to[12], source[48];
    const char *cycle;
    if (navc_last(&x->line, any_line, x) != 0 || finish_airport(x) != 0)
        return -1;
    if (x->records == 0)
        return 1;
    cycle = sbx_nav424_cycle(x);
    (void)navc_cycle(cycle, from, to);
    sbx_nav424_source(x, source);
    sbx_navb_cycle(x->to, cycle, from, to, source);
    return 0;
}
