/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/*     AC B                          an airspace begins: its class
 *     AN, AT, AY ...                a name, places for it, a type
 *     AL GND   AH 3000 MSL          from where to where
 *     DP 53:25:00 N 006:16:00 W     a corner
 *     V X=53:25:00 N 006:16:00 W    the centre of what follows
 *     V D=+                         and the way round: + clockwise, - the other way
 *     DC 5                          a circle of so many miles
 *     DA 5,270,90                   a piece of one, from a bearing to a bearing
 *     DB place, place               a piece of one between two places
 *     * ...                         a remark
 */
#include "sweatbox/navair.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/text.h"

#define CORNERS 20000u       /* of one airspace, arcs taken apart; the most in X-Plane's file are 712 */
#define MOST_NM 1000.0       /* a radius */
#define STEP 5.0             /* degrees of a circle for each corner */

struct navair {
    sbx_navb *to;
    int kind;                /* SBX_NA_*, 0: nobody asks for this one */
    int bad;                 /* it cannot be read */
    int have_low, have_high;
    sbx_navb_level low, high;
    int have_mid, way;       /* 1 clockwise, -1 */
    sbx_pt mid;
    size_t n;
    sbx_pt p[CORNERS];
};

navair *navair_new(sbx_navb *to)
{
    navair *a = calloc(1, sizeof *a);
    if (a != NULL) {
        a->to = to;
        a->way = 1;
    }
    return a;
}

void navair_free(navair *a) { free(a); }

/* ---- fields ---------------------------------------------------------------------------------- */

static int word_is(slice w, const char *z)
{
    size_t i;
    for (i = 0; i < w.n && z[i] != '\0'; i++)
        if (sbxt_up(w.p[i]) != z[i])
            return 0;
    return i == w.n && z[i] == '\0';
}

static slice blanks(slice s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
        s = slice_drop(s, 1);
    return s;
}

/* Digits with a point in them, at the beginning of *s: 1, or 0: none. */
static int number(slice *s, double *v)
{
    size_t n = 0;
    while (n < s->n && ((s->p[n] >= '0' && s->p[n] <= '9') || s->p[n] == '.'))
        n++;
    if (n == 0 || n > 16 || slice_to_double(slice_make(s->p, n), v) != 0)
        return 0;
    *s = slice_drop(*s, n);
    return 1;
}

/* "53:25:12.5 N", "53:25.2N", "53.42 N" */
static int coordinate(slice *s, double most, char plus, char minus, double *out)
{
    double v = 0.0, unit = 1.0, x;
    int i;
    *s = blanks(*s);
    for (i = 0; i < 3; i++) {
        if (!number(s, &x) || (i > 0 && !(x < 60.0 + 1e-9)))
            return 0;
        v += x * unit;
        unit /= 60.0;
        if (s->n == 0 || s->p[0] != ':')
            break;
        *s = slice_drop(*s, 1);
    }
    *s = blanks(*s);
    if (i == 3 || s->n == 0 || !(v <= most) || (sbxt_up(s->p[0]) != plus && sbxt_up(s->p[0]) != minus))
        return 0;
    *out = sbxt_up(s->p[0]) == minus ? -v : v;
    *s = slice_drop(*s, 1);
    return 1;
}

static int place(slice *s, sbx_pt *p)
{
    return coordinate(s, 90.0, 'N', 'S', &p->lat) && coordinate(s, 180.0, 'E', 'W', &p->lon);
}

/* Nothing more is on the line, but for a comment. */
static int ends(slice s)
{
    s = blanks(s);
    return s.n == 0 || s.p[0] == '*';
}

static int separator(slice *s)
{
    *s = blanks(*s);
    if (s->n == 0 || s->p[0] != ',')
        return 0;
    *s = slice_drop(*s, 1);
    *s = blanks(*s);
    return 1;
}

/* "GND", "SFC", "2500 MSL", "2500ft AMSL", "1500 AGL", "FL 95", "UNL". 1, or 0: it is none of these. */
static int level(slice s, sbx_navb_level *out)
{
    double v = 0.0;
    int fl = 0;
    out->ft = 0;
    out->ground = 1;
    s = navc_trim(s);
    if (word_is(s, "GND") || word_is(s, "SFC") || word_is(s, "SURFACE"))
        return 1;
    out->ground = 0;
    out->ft = 100000;
    if (word_is(s, "UNL") || word_is(s, "UNLIM") || word_is(s, "UNLIMITED"))
        return 1;
    if (s.n > 2 && sbxt_up(s.p[0]) == 'F' && sbxt_up(s.p[1]) == 'L') {
        fl = 1;
        s = blanks(slice_drop(s, 2));
    }
    if (!number(&s, &v))
        return 0;
    v *= fl ? 100.0 : 1.0;
    if (!(v <= 100000.0))
        return 0;
    out->ft = (int32_t)(v + 0.5);
    s = blanks(s);
    if (s.n >= 2 && sbxt_up(s.p[0]) == 'F' && sbxt_up(s.p[1]) == 'T')
        s = blanks(slice_drop(s, 2));
    if (s.n == 0 || word_is(s, "MSL") || word_is(s, "AMSL") || word_is(s, "ALT"))
        return 1;
    out->ground = 1;
    return !fl && (word_is(s, "AGL") || word_is(s, "GND") || word_is(s, "SFC") || word_is(s, "ASFC"));
}

/* ---- outlines ---------------------------------------------------------------------------------- */

static int corner(navair *a, sbx_pt p)
{
    if (a->n == CORNERS)
        return 0;
    a->p[a->n++] = p;
    return 1;
}

/* Round a->mid from one bearing over so many degrees (< 0: to the left), while the radius goes from r to r2. */
static int arc(navair *a, double from, double turn, double r, double r2)
{
    int i, n = (int)ceil(fabs(turn) / STEP);
    n = n < 1 ? 1 : n;
    for (i = 0; i <= n; i++) {
        double k = (double)i / n;
        if (!corner(a, sbx_offset(a->mid, sbx_norm360(from + turn * k), r + (r2 - r) * k)))
            return 0;
    }
    return 1;
}

static double round_to(const navair *a, double from, double to)
{
    double t = sbx_norm360(a->way > 0 ? to - from : from - to);
    return a->way * (t > 0.0 ? t : 360.0);
}

static int outline(navair *a, char what, slice s)
{
    double r, from, to;
    sbx_pt p, q;
    if (what == 'P')
        return place(&s, &p) && ends(s) && corner(a, p);
    if (!a->have_mid)
        return 0;
    if (what == 'B')
        return place(&s, &p) && separator(&s) && place(&s, &q) && ends(s) && sbx_dist_nm(a->mid, p) < MOST_NM && sbx_dist_nm(a->mid, q) < MOST_NM &&
               arc(a, sbx_bearing(a->mid, p), round_to(a, sbx_bearing(a->mid, p), sbx_bearing(a->mid, q)), sbx_dist_nm(a->mid, p), sbx_dist_nm(a->mid, q));
    s = blanks(s);
    if (!number(&s, &r) || !(r > 0.0 && r < MOST_NM))
        return 0;
    if (what == 'C')
        return ends(s) && arc(a, 0.0, 360.0, r, r);
    return separator(&s) && number(&s, &from) && separator(&s) && number(&s, &to) && ends(s) && from <= 360.0 && to <= 360.0 &&
           arc(a, from, round_to(a, from, to), r, r);
}

/* "X=place", "D=-" */
static int variable(navair *a, slice s)
{
    char what;
    s = blanks(s);
    if (s.n < 2)
        return 0;
    what = sbxt_up(s.p[0]);
    s = blanks(slice_drop(s, 1));
    if (s.n == 0 || s.p[0] != '=')
        return 0;
    s = blanks(slice_drop(s, 1));
    if (what == 'X') {
        a->have_mid = place(&s, &a->mid);
        return a->have_mid;
    }
    if (what == 'D') {
        a->way = s.n > 0 && s.p[0] == '-' ? -1 : 1;
        return s.n > 0 && (s.p[0] == '-' || s.p[0] == '+');
    }
    return 1; /* how it is drawn */
}

/* ---- lines ---------------------------------------------------------------------------------------- */

/* The one before is complete. */
static int finish(navair *a, sbx_nav_got *got)
{
    int rc = 0;
    if (a->kind != 0) {
        sbx_navb_have_spaces(a->to);
        if (a->bad || !a->have_low || !a->have_high || a->n < 3)
            got->left[SBX_NG_LINE]++;
        else {
            rc = sbx_navb_space(a->to, a->kind, a->low, a->high, a->p, a->n);
            got->spaces++;
        }
    }
    a->kind = a->bad = a->have_low = a->have_high = a->have_mid = 0;
    a->way = 1;
    a->n = 0;
    return rc;
}

static int kind_of(slice s)
{
    static const struct {
        const char *z;
        int kind;
    } v[] = {{"A", SBX_NA_A}, {"B", SBX_NA_B}, {"C", SBX_NA_C}, {"D", SBX_NA_D}, {"CTR", SBX_NA_ZONE}};
    size_t i;
    s = navc_trim(s);
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        if (word_is(s, v[i].z))
            return v[i].kind;
    return 0;
}

int navair_line(navair *a, slice s, sbx_nav_got *got)
{
    char c, d;
    int ok = 1;
    if (s.p == NULL) {
        a->bad = 1;
        return 0;
    }
    s = navc_trim(s);
    if (s.n < 2 || s.p[0] == '*')
        return 0;
    c = sbxt_up(s.p[0]);
    d = sbxt_up(s.p[1]);
    if (c == 'V' && (d == ' ' || d == '\t')) {
        ok = a->kind == 0 || variable(a, slice_drop(s, 2));
    } else if (s.n > 2 && s.p[2] != ' ' && s.p[2] != '\t') {
        return 0;
    } else if (c == 'A' && d == 'C') {
        int rc = finish(a, got);
        a->kind = kind_of(slice_drop(s, 2));
        return rc;
    } else if (a->kind == 0) {
        return 0;
    } else if (c == 'A' && d == 'L') {
        ok = a->have_low = level(slice_drop(s, 2), &a->low);
    } else if (c == 'A' && d == 'H') {
        ok = a->have_high = level(slice_drop(s, 2), &a->high);
    } else if (c == 'D' && (d == 'P' || d == 'A' || d == 'B' || d == 'C')) {
        ok = outline(a, d, slice_drop(s, 2));
    }
    a->bad |= !ok;
    return 0;
}

int navair_end(navair *a, sbx_nav_got *got) { return finish(a, got); }
