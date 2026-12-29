/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The codes of ARINC 424 (navcode.h). The numbers in the comments are the
 * chapters of ARINC 424 that define a field. */
#include "sweatbox/navcode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptdat.h" /* the magnetic model */

#define AIRPORT_LEGS 60000u    /* of one airport: the largest have a tenth of that */
#define AIRPORT_ROUTES 8000u
#define AIRPORT_RUNWAYS 200u

/* ---- whose it is ------------------------------------------------------------------ */

static int letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

/* Is it at i, in any case of letters? w: in small ones. */
static int is_at(slice s, size_t i, const char *w)
{
    for (; *w != '\0'; w++, i++)
        if (i >= s.n || (letter(s.p[i]) ? s.p[i] | 0x20 : s.p[i]) != *w)
            return 0;
    return 1;
}

const char *navc_provider(slice s)
{
    /* Who puts it together comes before whose data they use: "Navigraph, Datasource Jeppesen". */
    static const struct {
        const char *word, *name;
        int whole; /* not as a part of another word */
    } who[] = {
        {"navigraph", "Navigraph", 0}, {"jeppesen", "Jeppesen", 0}, {"lufthansa systems", "Lufthansa Systems", 0},
        {"lido", "Lido", 1}, {"honeywell", "Honeywell", 0},
    };
    size_t k, i;
    for (k = 0; k < sizeof who / sizeof *who; k++)
        for (i = 0; i < s.n; i++) {
            size_t end = i + strlen(who[k].word);
            if (is_at(s, i, who[k].word) &&
                (!who[k].whole || ((i == 0 || !letter(s.p[i - 1u])) && (end == s.n || !letter(s.p[end])))))
                return who[k].name;
        }
    return NULL;
}

void navc_source(const char *provider, const char *format, char out[48])
{
    if (provider != NULL)
        snprintf(out, 48, "%s (%s)", provider, format);
    else
        snprintf(out, 48, "%s", format);
}

int sbx_nav_may_share(const char *source) { return strcmp(source, SBX_NAV_ARINC) == 0; }

/* ---- lines -------------------------------------------------------------------- */

static int one_line(navc_line_fn fn, void *ud, const char *p, size_t n)
{
    if (n > 0 && p[n - 1u] == '\r')
        n--;
    return fn(ud, slice_make(p, n));
}

int navc_feed(navc_lines *l, const char *p, size_t n, navc_line_fn fn, void *ud)
{
    int r;
    while (n > 0) {
        const char *nl = memchr(p, '\n', n);
        size_t k = nl != NULL ? (size_t)(nl - p) : n;
        if (l->n == 0 && !l->over && nl != NULL && k < NAVC_LINE) { /* all of it is here */
            r = one_line(fn, ud, p, k);
        } else {
            if (l->over || k > NAVC_LINE - l->n) {
                l->over = 1;
            } else {
                memcpy(l->p + l->n, p, k);
                l->n += k;
            }
            r = nl != NULL ? navc_last(l, fn, ud) : 0;
        }
        if (r != 0)
            return r;
        k += nl != NULL;
        p += k;
        n -= k;
    }
    return 0;
}

int navc_last(navc_lines *l, navc_line_fn fn, void *ud)
{
    int over = l->over;
    size_t n = l->n;
    l->n = 0;
    l->over = 0;
    if (over)
        return fn(ud, slice_make(NULL, 0));
    return n > 0 ? one_line(fn, ud, l->p, n) : 0;
}

/* ---- fields ------------------------------------------------------------------- */

slice navc_trim(slice s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
        s = slice_drop(s, 1);
    while (s.n > 0 && (s.p[s.n - 1u] == ' ' || s.p[s.n - 1u] == '\t'))
        s.n--;
    return s;
}

int navc_number(slice s, double per, double *out)
{
    int v;
    s = navc_trim(s);
    if (s.n == 0)
        return 0;
    if (slice_to_int(s, -99999999, 99999999, &v) != 0)
        return -1;
    *out = v / per;
    return 1;
}

/* 5.30, 5.53, 5.127 */
int navc_altitude(slice s, int32_t *ft)
{
    static const char *const none[] = {"UNKNN", "UNLTD", "NOTSP", "NESTB", "NOTAM", "GND", "GRND", "MSL"};
    size_t i;
    int v, level;
    s = navc_trim(s);
    if (s.n == 0)
        return 0;
    for (i = 0; i < sizeof none / sizeof none[0]; i++)
        if (slice_eq_cstr(s, none[i]))
            return 0;
    level = slice_has_prefix(s, "FL");
    if (slice_to_int(level ? slice_drop(s, 2) : s, level ? 0 : -2000, level ? 999 : 99999, &v) != 0)
        return -1;
    *ft = level ? v * 100 : v;
    return 1;
}

/* 5.26, 5.58, 5.62: tenths of a degree, or whole degrees and T */
int navc_course(slice s, double *deg, int *is_true)
{
    double v;
    int r, t;
    s = navc_trim(s);
    t = s.n > 0 && s.p[s.n - 1u] == 'T';
    if (t && --s.n == 0)
        return -1;
    r = navc_number(s, t ? 1.0 : 10.0, &v);
    if (r == 1 && !(v >= 0 && v <= 360))
        r = -1;
    if (r == 1) {
        *deg = v;
        *is_true = t;
    }
    return r;
}

/* 5.27 */
int navc_distance(slice s, double *v, int *minutes)
{
    double d;
    int r, t;
    s = navc_trim(s);
    t = s.n > 0 && s.p[0] == 'T';
    if (t && (s = slice_drop(s, 1)).n == 0)
        return -1;
    r = navc_number(s, 10.0, &d);
    if (r == 1 && d < 0)
        r = -1;
    if (r == 1) {
        *v = d;
        *minutes = t;
    }
    return r;
}

/* 5.211: two digits, and how many places the point goes to the left */
int navc_rnp(slice s, double *nm)
{
    int v, i;
    s = navc_trim(s);
    if (s.n == 0)
        return 0;
    if (s.n != 3 || slice_to_int(s, 0, 999, &v) != 0)
        return -1;
    *nm = v / 10;
    for (i = v % 10; i > 0; i--)
        *nm /= 10.0;
    return 1;
}

/* 5.39, 5.66 */
int navc_variation(slice s, double *east)
{
    double v;
    char c;
    s = navc_trim(s);
    if (s.n == 0)
        return 0;
    c = s.p[0];
    if ((c != 'E' && c != 'W' && c != 'T' && c != 'G') || navc_number(slice_drop(s, 1), 10.0, &v) != 1 || !(v >= 0 && v <= 180))
        return -1;
    *east = c == 'E' ? v : c == 'W' ? -v : 0.0; /* T, G: it is set to true or grid north */
    return 1;
}

static int digits(slice s, size_t at, size_t n, int *out)
{
    return at + n <= s.n && s.p[at] >= '0' && s.p[at] <= '9' ? slice_to_int(slice_make(s.p + at, n), 0, 99999999, out) : -1;
}

/* 5.36, 5.37: degrees, minutes, seconds and their hundredths */
int navc_place(slice lat, slice lon, sbx_pt *out)
{
    int d, m, s, r = 0, i;
    double v[2];
    lat = navc_trim(lat);
    lon = navc_trim(lon);
    if (lat.n == 0 && lon.n == 0)
        return 0;
    if (lat.n != 9 || lon.n != 10 || (lat.p[0] != 'N' && lat.p[0] != 'S') || (lon.p[0] != 'E' && lon.p[0] != 'W'))
        return -1;
    for (i = 0; i < 2; i++) {
        slice t = i ? lon : lat;
        size_t w = i ? 3 : 2;
        r |= digits(t, 1, w, &d) | digits(t, 1 + w, 2, &m) | digits(t, 3 + w, 4, &s);
        if (r != 0 || m > 59 || s > 5999)
            return -1;
        v[i] = d + m / 60.0 + s / 360000.0;
        if (v[i] > (i ? 180.0 : 90.0))
            return -1;
        if (t.p[0] == 'S' || t.p[0] == 'W')
            v[i] = -v[i];
    }
    out->lat = v[0];
    out->lon = v[1];
    return 1;
}

int navc_name(slice s, char *out, size_t cap)
{
    size_t i;
    out[0] = '\0';
    s = navc_trim(s);
    if (s.n == 0)
        return 0;
    if (s.n >= cap)
        return -1;
    for (i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'))
            return -1;
    }
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 1;
}

void navc_text(slice s, char *out, size_t cap)
{
    size_t i;
    s = navc_trim(s);
    if (s.n >= cap)
        s.n = cap - 1u;
    for (i = 0; i < s.n; i++)
        out[i] = s.p[i] >= 0x20 && s.p[i] <= 0x7e ? s.p[i] : ' ';
    while (i > 0 && out[i - 1u] == ' ')
        i--;
    out[i] = '\0';
}

/* 5.46 */
int navc_runway(slice s, char out[4])
{
    int v;
    out[0] = '\0';
    s = navc_trim(s);
    if (slice_has_prefix(s, "RW"))
        s = slice_drop(s, 2);
    if (s.n < 2 || s.n > 3 || digits(s, 0, 2, &v) != 0 || v < 1 || v > 36 || (s.n == 3 && !(s.p[2] >= 'A' && s.p[2] <= 'Z')))
        return -1;
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 1;
}

void navc_opposite(const char *rwy, char out[4])
{
    int v = (rwy[0] - '0') * 10 + (rwy[1] - '0');
    char c = rwy[2];
    v = v > 18 ? v - 18 : v + 18;
    out[0] = (char)('0' + v / 10);
    out[1] = (char)('0' + v % 10);
    out[2] = c == 'L' ? 'R' : c == 'R' ? 'L' : c;
    out[3] = '\0';
}

/* 5.4, 5.5 */
int navc_ref(slice id, slice region, char sec, char sub, const char *apt, sbx_navb_ref *out)
{
    int own = 0, r;
    memset(out, 0, sizeof *out);
    if (navc_trim(id).n == 0)
        return 0;
    switch (sec) {
    case 'D':
        out->kind = sub == 'B' ? SBX_NV_NDB : SBX_NV_VOR; /* a DME alone is in the same section */
        own = sub != 'B'; /* the DME of a localizer belongs to the airport */
        if (sub != 'B' && sub != ' ')
            return -1;
        break;
    case 'E':
        if (sub != 'A')
            return -1;
        out->kind = SBX_NV_FIX;
        break;
    case 'P': case 'H':
        own = 1;
        switch (sub) {
        case 'A': out->kind = SBX_NV_AIRPORT; break;
        case 'C': out->kind = SBX_NV_FIX; break;
        case 'N': out->kind = SBX_NV_NDB; break;
        case 'G': out->kind = SBX_NV_RUNWAY; break;
        case 'I': out->kind = SBX_NV_LOC; break;
        case 'T': out->kind = SBX_NV_GLS; break;
        default: return -1;
        }
        break;
    default:
        return -1;
    }
    r = out->kind == SBX_NV_RUNWAY ? navc_runway(id, out->id) : navc_name(id, out->id, sizeof out->id);
    if (r != 1 || navc_name(region, out->region, sizeof out->region) < 0)
        return -1;
    if (own)
        memcpy(out->apt, apt, strlen(apt) + 1u); /* four characters: navc_apt_begin */
    return 1;
}

/* ---- a leg -------------------------------------------------------------------- */

static int terminator(slice s) /* 5.21, in the order of sbx_nav_term */
{
    static const char all[] = "IFTFCFDFFAFCFDFMCACDCICRRFAFVAVDVIVMVRPIHAHFHM";
    size_t i;
    if (s.n == 2)
        for (i = 0; i + 1u < sizeof all; i += 2)
            if (memcmp(s.p, all + i, 2) == 0)
                return (int)(i / 2u) + 1;
    return 0;
}

static char at(slice s, size_t i) { return i < s.n ? s.p[i] : ' '; }

/* 5.17 */
static unsigned describe(slice d)
{
    unsigned f = 0;
    char c = at(d, 1);
    if (c == 'Y' || c == 'B')
        f |= SBX_NL_OVERFLY;
    c = at(d, 2);
    if (c == 'M')
        f |= SBX_NL_MISSED;
    if (c == 'A' || c == 'B' || c == 'S')
        f |= SBX_NL_STEP;
    c = at(d, 3);
    if (c == 'A' || c == 'C' || c == 'D') /* C: with a hold, D: which is where the final approach course begins, too */
        f |= SBX_NL_IAF;
    if (c == 'B' || c == 'D' || c == 'I')
        f |= SBX_NL_IF;
    if (c == 'F')
        f |= SBX_NL_FAF;
    if (c == 'M')
        f |= SBX_NL_MAP;
    return f;
}

/* 5.29: what the two altitudes are */
static void altitudes(const navc_fields *f, sbx_nav_leg *l, sbx_nav_got *got)
{
    int32_t a = 0, b = 0;
    int ra = navc_altitude(f->alt1, &a), rb = navc_altitude(f->alt2, &b), how = SBX_ALT_NONE;
    got->left[SBX_NG_NUMBER] += (size_t)(ra < 0) + (size_t)(rb < 0);
    if (ra < 0 || rb < 0)
        return;
    switch (f->alt_code) {
    case ' ': case '@': case 'X': /* V, X, Y: the second one is where the vertical path passes, no limit */
        how = SBX_ALT_AT;
        break;
    case '+': case 'V':
        how = SBX_ALT_ABOVE;
        break;
    case '-': case 'Y':
        how = SBX_ALT_BELOW;
        break;
    case 'B':
        how = SBX_ALT_BETWEEN;
        if (ra == 1 && rb == 0)
            how = SBX_ALT_BELOW;
        if (ra == 0 && rb == 1) {
            how = SBX_ALT_ABOVE;
            a = b;
            ra = 1;
        }
        if (a < b) { /* the higher one comes first, but not everywhere */
            int32_t t = a;
            a = b;
            b = t;
        }
        break;
    case 'C': /* at or above the second */
        how = SBX_ALT_ABOVE;
        a = b;
        ra = rb;
        break;
    case 'G': case 'I': case 'H': case 'J': /* G, I: at the first; H, J: at or above it */
        how = rb == 1 ? SBX_ALT_GLIDE : f->alt_code == 'G' || f->alt_code == 'I' ? SBX_ALT_AT : SBX_ALT_ABOVE;
        break;
    default:
        got->left[SBX_NG_CODE]++;
        break;
    }
    if (ra != 1 || how == SBX_ALT_NONE)
        return;
    l->alt = (unsigned char)how;
    l->alt1 = a;
    l->alt2 = how == SBX_ALT_BETWEEN || how == SBX_ALT_GLIDE ? b : 0;
}

/* 5.72, 5.261 */
static void speed(const navc_fields *f, sbx_nav_leg *l, sbx_nav_got *got)
{
    double v = 0;
    int r = navc_number(f->speed, 1.0, &v);
    if (r < 0 || v < 0)
        got->left[SBX_NG_NUMBER]++;
    else if (r == 1 && v > 0) {
        l->spd = f->spd_code == '-' ? SBX_SPD_MOST : f->spd_code == '+' ? SBX_SPD_LEAST : SBX_SPD_AT;
        l->kt = (int32_t)v;
        if (f->spd_code != '-' && f->spd_code != '+' && f->spd_code != ' ' && f->spd_code != '@') {
            got->left[SBX_NG_CODE]++;
            l->spd = SBX_SPD_NONE;
            l->kt = 0;
        }
    }
}

/* A number that has to be there or not: < 0 when it is not. */
static float number(slice s, double per, double hi, sbx_nav_got *got)
{
    double v = -1;
    int r = navc_number(s, per, &v);
    if (r == 1 && v >= 0 && v <= hi)
        return (float)v;
    got->left[SBX_NG_NUMBER] += r != 0;
    return -1.0f;
}

/* 0, or -1: it cannot be flown as it is. */
static int leg_of(const navc_fields *f, const char *apt, sbx_navb_leg *out, sbx_nav_got *got)
{
    sbx_nav_leg *l = &out->leg;
    double v = 0;
    int r, t = 0;
    memset(out, 0, sizeof *out);
    l->fix = l->rec = l->center = SBX_NAV_NONE;
    l->term = (unsigned char)terminator(navc_trim(f->path));
    if (l->term == 0) {
        got->left[SBX_NG_CODE]++;
        return -1;
    }
    if (navc_ref(f->fix, f->fix_region, f->fix_sec, f->fix_sub, apt, &out->fix) < 0) {
        got->left[SBX_NG_NAME]++;
        return -1;
    }
    if (navc_ref(f->rec, f->rec_region, f->rec_sec, f->rec_sub, apt, &out->rec) < 0)
        got->left[SBX_NG_NAME]++;
    /* 5.144, 5.271: on other legs the field is the centre of the minimum sector altitudes, which is none of the leg's */
    if (l->term == SBX_PT_RF && navc_ref(f->center, f->center_region, f->center_sec, f->center_sub, apt, &out->center) < 0) {
        got->left[SBX_NG_NAME]++;
        return -1;
    }
    l->flags = (uint16_t)describe(f->desc);
    if (f->turn == 'L' || f->turn == 'R') /* 5.20; E is either */
        l->turn = (unsigned char)f->turn;
    else if (f->turn != ' ' && f->turn != 'E')
        got->left[SBX_NG_CODE]++;

    r = navc_rnp(f->rnp, &v);
    got->left[SBX_NG_NUMBER] += r < 0;
    l->rnp = r == 1 ? (float)v : 0.0f;
    v = number(f->radius, 1000.0, 999.0, got); /* 5.204 */
    l->radius = v > 0 ? (float)v : 0.0f;
    l->theta = number(f->theta, 10.0, 360.0, got); /* 5.24 */
    l->rho = number(f->rho, 10.0, 999.0, got);     /* 5.25 */

    r = navc_course(f->course, &v, &t);
    got->left[SBX_NG_NUMBER] += r < 0;
    l->course = r == 1 ? (float)v : -1.0f;
    if (r == 1 && t)
        l->flags |= SBX_NL_TRUE;
    r = navc_distance(f->dist, &v, &t);
    got->left[SBX_NG_NUMBER] += r < 0;
    l->dist = r == 1 ? (float)v : -1.0f;
    if (r == 1 && t)
        l->flags |= SBX_NL_MINUTES;

    v = 0;
    r = navc_number(f->vangle, 100.0, &v); /* 5.70 */
    got->left[SBX_NG_NUMBER] += r < 0;
    l->vangle = r == 1 ? (float)v : 0.0f;
    altitudes(f, l, got);
    speed(f, l, got);
    return 0;
}

/* ---- an airport ---------------------------------------------------------------- */

typedef struct {
    char id[8], trans[6];
    char type, q1;
    unsigned char kind, heli, bad;
    size_t first, n;         /* its legs */
    int seq;                 /* the last one's */
} group;

struct navc_apt {
    char icao[5], region[3];
    sbx_navb_leg *leg;
    size_t nleg, capleg;
    group *g;
    size_t ng, capg;
    navc_rwy *rwy;
    size_t nrwy, caprwy;
    int32_t trans[2];
};

navc_apt *navc_apt_new(void) { return calloc(1, sizeof(navc_apt)); }

void navc_apt_free(navc_apt *a)
{
    if (a == NULL)
        return;
    free(a->leg);
    free(a->g);
    free(a->rwy);
    free(a);
}

void navc_apt_begin(navc_apt *a, const char *icao)
{
    size_t n = strlen(icao);
    memset(a->icao, 0, sizeof a->icao);
    memcpy(a->icao, icao, n < sizeof a->icao ? n : sizeof a->icao - 1u);
    a->region[0] = '\0';
    a->nleg = a->ng = a->nrwy = 0;
    a->trans[0] = a->trans[1] = 0;
}

/* Room for one more. */
static int room(void **p, size_t n, size_t *cap, size_t each)
{
    size_t c = *cap ? *cap * 2u : 64u;
    void *q;
    if (n < *cap)
        return 0;
    q = realloc(*p, c * each);
    if (q == NULL)
        return -1;
    *p = q;
    *cap = c;
    return 0;
}

int navc_apt_leg(navc_apt *a, int kind, const navc_fields *f, sbx_nav_got *got)
{
    char id[8], trans[6], rwy[4];
    group *g = a->ng > 0 ? &a->g[a->ng - 1u] : NULL;
    int seq, heli;
    int32_t ft = 0;
    /* 5.7: approaches that only helicopters fly are H (straight in), I (circling) and L */
    heli = kind == SBX_NP_APPROACH && (f->q2 == 'H' || f->q2 == 'I' || f->q2 == 'L');
    if (navc_name(f->proc, id, sizeof id) != 1 || navc_name(f->trans, trans, sizeof trans) < 0) {
        got->left[SBX_NG_NAME]++;
        return 0;
    }
    if (slice_to_int(navc_trim(f->seq), 0, 99999, &seq) != 0) {
        got->left[SBX_NG_LINE]++;
        return 0;
    }
    if (navc_runway(f->trans, rwy) == 1 && slice_has_prefix(navc_trim(f->trans), "RW"))
        memcpy(trans, rwy, sizeof rwy);
    /* One route is one stretch of lines whose numbers grow. */
    if (g == NULL || g->kind != kind || g->type != f->type || g->heli != heli || strcmp(g->id, id) != 0 ||
        strcmp(g->trans, trans) != 0 || seq <= g->seq) {
        if (a->nleg >= AIRPORT_LEGS || a->ng >= AIRPORT_ROUTES) {
            got->left[SBX_NG_LINE]++;
            return 0;
        }
        if (room((void **)&a->g, a->ng, &a->capg, sizeof *a->g) != 0)
            return -1;
        g = &a->g[a->ng++];
        memset(g, 0, sizeof *g);
        memcpy(g->id, id, sizeof id);
        memcpy(g->trans, trans, sizeof trans);
        g->type = f->type;
        g->q1 = f->q1;
        g->kind = (unsigned char)kind;
        g->heli = (unsigned char)heli;
        g->first = a->nleg;
    }
    g->seq = seq;
    if (a->nleg >= AIRPORT_LEGS) {
        got->left[SBX_NG_LINE]++;
        g->bad = 1;
        return 0;
    }
    if (room((void **)&a->leg, a->nleg, &a->capleg, sizeof *a->leg) != 0)
        return -1;
    if (leg_of(f, a->icao, &a->leg[a->nleg], got) != 0) {
        g->bad = 1; /* with a leg missing it would be another way than the published one */
        return 0;
    }
    if (a->region[0] == '\0' && a->leg[a->nleg].fix.kind == SBX_NV_RUNWAY)
        memcpy(a->region, a->leg[a->nleg].fix.region, sizeof a->region);
    a->nleg++;
    g->n++;
    if (navc_altitude(f->trans_alt, &ft) == 1 && ft > 0 && a->trans[kind != SBX_NP_SID] == 0) /* 5.53 */
        a->trans[kind != SBX_NP_SID] = ft;
    return 0;
}

int navc_apt_runway(navc_apt *a, const navc_rwy *r)
{
    size_t i;
    for (i = 0; i < a->nrwy; i++)
        if (strcmp(a->rwy[i].id, r->id) == 0)
            return 0;
    if (a->nrwy >= AIRPORT_RUNWAYS)
        return 0;
    if (room((void **)&a->rwy, a->nrwy, &a->caprwy, sizeof *a->rwy) != 0)
        return -1;
    a->rwy[a->nrwy++] = *r;
    return 0;
}

size_t navc_apt_runways(const navc_apt *a, const navc_rwy **first)
{
    *first = a->rwy;
    return a->nrwy;
}

size_t navc_apt_legs(const navc_apt *a) { return a->nleg; }
const char *navc_apt_region(const navc_apt *a) { return a->region; }
int32_t navc_apt_trans(const navc_apt *a, int level) { return a->trans[level != 0]; }

/* ---- all of it -------------------------------------------------------------------- */

static const navc_rwy *runway(const navc_apt *a, const char *id)
{
    size_t i;
    for (i = 0; i < a->nrwy; i++)
        if (strcmp(a->rwy[i].id, id) == 0)
            return &a->rwy[i];
    return NULL;
}

/* Length and course as the source has them, else from both landing thresholds:
 * the distance between them and what they are displaced by. */
static int give_runways(navc_apt *a, sbx_navb *to, double var, sbx_nav_got *got)
{
    size_t i;
    for (i = 0; i < a->nrwy; i++) {
        const navc_rwy *r = &a->rwy[i], *o;
        sbx_nav_pt p;
        char other[4];
        double crs = r->course, ft = r->length_ft, number = 100.0 * (r->id[0] - '0') + 10.0 * (r->id[1] - '0');
        double as_drawn;
        memset(&p, 0, sizeof p);
        navc_opposite(r->id, other);
        o = runway(a, other);
        if (o != NULL && sbx_dist_ft(r->at, o->at) > 100.0) {
            as_drawn = sbx_norm360(sbx_bearing(r->at, o->at) - var);
            if (fabs(sbx_angle(as_drawn, number)) < 45.0) { /* else they are not the ends of one runway */
                if (crs < 0)
                    crs = as_drawn;
                if (ft <= 0)
                    ft = sbx_dist_ft(r->at, o->at) + r->displaced_ft + o->displaced_ft;
            }
        }
        memcpy(p.id, r->id, sizeof r->id);
        memcpy(p.region, a->region, sizeof p.region);
        memcpy(p.apt, a->icao, sizeof p.apt);
        p.kind = SBX_NV_RUNWAY;
        p.pos = r->at;
        p.var = (float)var;
        p.course = (float)(crs >= 0 ? crs : sbx_norm360(number));
        p.elev_ft = (float)r->elev_ft;
        p.length_ft = (float)ft;
        p.tch_ft = (float)r->tch_ft;
        if (sbx_navb_point(to, &p) != 0)
            return -1;
        got->runways++;
    }
    return 0;
}

/* 5.7, by the kind of procedure. 0: none of these (0 is a departure with an engine out). */
static int part_of(const group *g)
{
    static const char *const of[2][3] = {{"14FT", "25M", "36SV"}, {"369S", "258M", "147F"}};
    static const int part[3] = {SBX_NR_RUNWAY, SBX_NR_COMMON, SBX_NR_ENROUTE};
    int i;
    if (g->type == ' ' || g->type == '\0')
        return 0;
    if (g->kind == SBX_NP_APPROACH)
        return g->type == 'A' ? SBX_NR_TRANSITION : SBX_NR_FINAL;
    for (i = 0; i < 3; i++)
        if (strchr(of[g->kind == SBX_NP_STAR][i], g->type) != NULL)
            return part[i];
    return 0;
}

/* 5.10: the letter of what it is, the runway, and which of several. "" for one
 * that has no runway in its name (VORA), and for a course (R026). */
static void approach_runway(const navc_apt *a, const char *id, char out[4])
{
    size_t n = strlen(id);
    char two[4];
    int whole;
    out[0] = '\0';
    if (n < 3 || (n > 3 && id[3] >= '0' && id[3] <= '9'))
        return;
    whole = navc_runway(slice_make(id + 1, n > 3 && id[3] != '-' ? 3 : 2), out) == 1;
    if (n > 3 && (!whole || runway(a, out) == NULL) && navc_runway(slice_make(id + 1, 2), two) == 1 && (!whole || runway(a, two) != NULL))
        memcpy(out, two, sizeof two); /* the letter is not the runway's */
}

/* The final approach of that name. */
static const group *final_of(const navc_apt *a, const group *g)
{
    size_t i;
    for (i = 0; i < a->ng; i++)
        if (a->g[i].kind == SBX_NP_APPROACH && a->g[i].type != 'A' && a->g[i].type != 'Z' && a->g[i].heli == g->heli &&
            strcmp(a->g[i].id, g->id) == 0)
            return &a->g[i];
    return NULL;
}

static int same_name(const group *a, const group *b)
{
    return a->kind == b->kind && strcmp(a->id, b->id) == 0;
}

/* Is it left out? What for: SBX_NG_*, or -1. */
static int left_out(const navc_apt *a, size_t i)
{
    const group *g = &a->g[i];
    size_t k;
    int part = part_of(g);
    if (part == 0)
        return SBX_NG_CODE;
    if (g->bad)
        return SBX_NG_LEG;
    for (k = 0; k < a->ng; k++) {
        if (k == i || !same_name(&a->g[k], g))
            continue;
        if (g->heli && !a->g[k].heli) /* aeroplanes have one of the same name */
            return SBX_NG_HELICOPTER;
        if (k < i && a->g[k].heli == g->heli && !a->g[k].bad && part_of(&a->g[k]) == part && strcmp(a->g[k].trans, g->trans) == 0)
            return SBX_NG_TWICE;
    }
    return -1;
}

/* A missed approach that is a route by itself (Z) goes behind the final approach,
 * if that has none; the first of them, which is the one to fly. */
static const group *missed_of(const navc_apt *a, const group *g)
{
    size_t i;
    for (i = 0; i < g->n; i++)
        if (a->leg[g->first + i].leg.flags & SBX_NL_MISSED)
            return NULL;
    for (i = 0; i < a->ng; i++)
        if (a->g[i].type == 'Z' && !a->g[i].bad && a->g[i].heli == g->heli && same_name(&a->g[i], g))
            return &a->g[i];
    return NULL;
}

static int give_route(navc_apt *a, const group *g, sbx_navb *to, sbx_nav_got *got)
{
    const sbx_navb_leg *leg = &a->leg[g->first];
    sbx_navb_leg *both = NULL;
    size_t n = g->n;
    char rwy[4] = "", type = '\0';
    int r;
    if (g->kind == SBX_NP_APPROACH) {
        const group *f = g->type == 'A' ? final_of(a, g) : g, *z = g->type == 'A' ? NULL : missed_of(a, g);
        approach_runway(a, g->id, rwy);
        type = f != NULL ? f->type : g->id[0];
        if (type == 'R' && f != NULL && f->q1 == 'F') /* RNP AR, which has a letter of its own since ARINC 424-19 */
            type = 'H';
        if (z != NULL && (both = malloc((g->n + z->n) * sizeof *both)) == NULL)
            return -1;
        if (z != NULL) {
            memcpy(both, leg, g->n * sizeof *both);
            memcpy(both + g->n, &a->leg[z->first], z->n * sizeof *both);
            both[g->n].leg.flags |= SBX_NL_MISSED;
            leg = both;
            n += z->n;
        }
    }
    r = sbx_navb_route(to, a->icao, g->kind, g->id, part_of(g), g->trans, rwy, type, leg, n);
    free(both);
    got->routes++;
    got->legs += n;
    return r;
}

int navc_apt_give(navc_apt *a, sbx_navb *to, double var, sbx_nav_got *got)
{
    size_t i;
    if (give_runways(a, to, var, got) != 0)
        return -1;
    for (i = 0; i < a->ng; i++) {
        const group *g = &a->g[i];
        int why = g->type == 'Z' && g->kind == SBX_NP_APPROACH ? SBX_NG_COUNT : left_out(a, i);
        if (why >= 0 && why < SBX_NG_COUNT)
            got->left[why]++;
        if (why < 0 && g->n > 0 && give_route(a, g, to, got) != 0)
            return -1;
    }
    return 0;
}

/* ---- dates ----------------------------------------------------------------------- */

/* Days since 2000-03-01, a day after which months are regular. */
static int days(int y, int m, int d)
{
    y -= 2000 + (m < 3);
    m = m < 3 ? m + 9 : m - 3;
    return y * 365 + (y >= 0 ? y / 4 : -((3 - y) / 4)) + (m * 153 + 2) / 5 + d - 1; /* 2000 .. 2099 */
}

static void date(int n, char out[12])
{
    int y = (4 * n + 3) / 1461, r = n - (y * 1461) / 4, m = (5 * r + 2) / 153, d = r - (153 * m + 2) / 5 + 1;
    m = m < 10 ? m + 3 : m - 9;
    y += 2000 + (m < 3);
    out[0] = (char)('0' + y / 1000 % 10);
    out[1] = (char)('0' + y / 100 % 10);
    out[2] = (char)('0' + y / 10 % 10);
    out[3] = (char)('0' + y % 10);
    out[4] = out[7] = '-';
    out[5] = (char)('0' + m / 10);
    out[6] = (char)('0' + m % 10);
    out[8] = (char)('0' + d / 10);
    out[9] = (char)('0' + d % 10);
    out[10] = '\0';
}

/* The day the cycle begins, as days() counts; < 0 there is none. A cycle begins
 * every 28 days, the first of 2020 on 2 January; the number in a year begins at 1. */
static int begins(const char *cycle)
{
    int v, y, n, k, jan, at;
    if (strlen(cycle) != 4 || slice_to_int(slice_cstr(cycle), 101, 9999, &v) != 0)
        return -1;
    y = 2000 + v / 100;
    n = v % 100;
    jan = days(y, 1, 1);
    at = days(2020, 1, 2);
    k = (jan - at) / 28 - 1;
    while (at + k * 28 < jan)
        k++;
    at += (k + n - 1) * 28;
    return n >= 1 && at < days(y + 1, 1, 1) ? at : -1;
}

int navc_cycle(const char *cycle, char from[12], char to[12])
{
    int d = begins(cycle);
    from[0] = to[0] = '\0';
    if (d < 0)
        return -1;
    date(d, from);
    date(d + 27, to);
    return 0;
}

double navc_year(const char *cycle)
{
    int d = begins(cycle);
    return d < 0 ? 2025.0 : 2000.0 + (d + 60) / 365.25;
}

double navc_var(sbx_pt p, double year)
{
    return -sbx_magvar_west(p.lat, p.lon, 0.0, year);
}
