/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS automation's rules (starsgeo.h). */
#include "atc/starsgeo.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define EARTH_NM 3440.065
#define FT_PER_NM 6076.12

static double rad(double d) { return d * PI / 180.0; }

double nas_geo_nm(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = rad(lat1), p2 = rad(lat2), dp = rad(lat2 - lat1), dl = rad(lon2 - lon1);
    double a = sin(dp / 2.0) * sin(dp / 2.0) + cos(p1) * cos(p2) * sin(dl / 2.0) * sin(dl / 2.0);
    if (a > 1.0)
        a = 1.0;
    return 2.0 * EARTH_NM * asin(sqrt(a));
}

void nas_geo_xy(double ref_lat, double ref_lon, double lat, double lon, double *x, double *y)
{
    double dl = lon - ref_lon;
    if (dl > 180.0)
        dl -= 360.0;
    if (dl < -180.0)
        dl += 360.0;
    *x = dl * 60.0 * cos(rad((lat + ref_lat) / 2.0));
    *y = (lat - ref_lat) * 60.0;
}

void nas_auto_ahead(const nas_auto_trk *t, double s, double *lat, double *lon, int *alt_ft)
{
    double d = t->gs_kt * s / 3600.0, c = cos(rad(t->lat));
    *lat = t->lat + d * cos(rad(t->trk_deg)) / 60.0;
    *lon = t->lon + (c > 1e-6 ? d * sin(rad(t->trk_deg)) / (60.0 * c) : 0.0);
    if (*lon > 180.0)
        *lon -= 360.0;
    if (*lon < -180.0)
        *lon += 360.0;
    *alt_ft = t->alt_ft + (int)lround((double)t->vs_fpm * s / 60.0);
}

/* ---- STCA ---------------------------------------------------------------------------- */

int nas_stca_conflict(const nas_auto_trk *a, const nas_auto_trk *b)
{
    double la, oa, lb, ob, d0, d1;
    int za, zb, v0, v1;
    if (!a->has_alt || !b->has_alt)
        return 0;
    nas_auto_ahead(a, NAS_STCA_LOOKAHEAD_S, &la, &oa, &za);
    nas_auto_ahead(b, NAS_STCA_LOOKAHEAD_S, &lb, &ob, &zb);
    d0 = nas_geo_nm(a->lat, a->lon, b->lat, b->lon);
    d1 = nas_geo_nm(la, oa, lb, ob);
    v0 = abs(a->alt_ft - b->alt_ft);
    v1 = abs(za - zb);
    if (!((d0 < NAS_STCA_NM && v0 < NAS_STCA_FT) || (d1 < NAS_STCA_NM && v1 < NAS_STCA_FT)))
        return 0;
    /* increasing: neither distance closes and one of them opens */
    if (d1 >= d0 && v1 >= v0 && (d1 > d0 || v1 > v0))
        return 0;
    return 1;
}

int nas_stca_in_zone(const nas_stca_zone *z, const nas_auto_trk *t)
{
    double x, y, c = rad(z->course_deg), out, cross, top;
    if (!t->has_alt)
        return 0;
    nas_geo_xy(z->lat, z->lon, t->lat, t->lon, &x, &y);
    out = -(x * sin(c) + y * cos(c)); /* before the threshold, on the approach side */
    cross = x * cos(c) - y * sin(c);
    if (out < 0.0 || out > NAS_STCA_ZONE_LENGTH_NM || fabs(cross) > NAS_STCA_ZONE_WIDTH_NM / 2.0)
        return 0;
    top = (double)z->elev_ft + out * FT_PER_NM * tan(rad(NAS_GLIDESLOPE_DEG)) + NAS_STCA_ZONE_ABOVE_GS_FT;
    return t->alt_ft >= z->elev_ft && (double)t->alt_ft <= top;
}

/* ---- ATPA ---------------------------------------------------------------------------- */

static double angle_diff(double a, double b)
{
    double d = fmod(a - b, 360.0);
    if (d < 0.0)
        d += 360.0;
    return d > 180.0 ? 360.0 - d : d;
}

double nas_atpa_inside(const nas_atpa_geom *v, const nas_auto_trk *t)
{
    double x, y, c = rad(v->course_deg), out, cross;
    if (!t->has_alt || t->alt_ft < v->floor_ft || t->alt_ft > v->ceiling_ft)
        return -1.0;
    if (angle_diff(t->trk_deg, v->course_deg) > (double)v->max_dev)
        return -1.0;
    nas_geo_xy(v->lat, v->lon, t->lat, t->lon, &x, &y);
    out = -(x * sin(c) + y * cos(c));
    cross = x * cos(c) - y * sin(c); /* right of the course, seen on final */
    if (out < 0.0 || out > v->length_nm)
        return -1.0;
    if (cross < 0.0 ? -cross > v->left_nm : cross > v->right_nm)
        return -1.0;
    return out;
}

/* Consolidated wake turbulence minima on approach, measured at the
 * threshold (FAA JO 7110.65, TBL 5-5-4), in tenths of a nm: rows the
 * leader A..I, columns the follower; 0 radar separation. */
static const unsigned char CWT[9][9] = {
    /* A */ {0, 50, 60, 60, 70, 70, 70, 80, 80},
    /* B */ {0, 30, 40, 40, 50, 50, 50, 50, 60},
    /* C */ {0, 0, 0, 0, 35, 35, 35, 50, 60},
    /* D */ {0, 30, 40, 40, 50, 50, 50, 60, 60},
    /* E */ {0, 0, 0, 0, 0, 0, 0, 0, 40},
    /* F */ {0, 0, 0, 0, 0, 0, 0, 0, 40},
    /* G */ {0, 0, 0, 0, 0, 0, 0, 0, 0},
    /* H */ {0, 0, 0, 0, 0, 0, 0, 0, 0},
    /* I */ {0, 0, 0, 0, 0, 0, 0, 0, 0},
};

/* The older weight-class minima (JO 7110.65 5-5-4: directly behind, and
 * landing behind on the same runway at the threshold), tenths of a nm. */
static int legacy(const nas_wake *l, const nas_wake *f)
{
    char lw = l->weight, fw = f->weight;
    if (lw == 0 || fw == 0)
        return 0;
    switch (lw) {
    case 'J':
        return fw == 'H' ? 60 : fw == 'L' ? 70 : fw == 'S' ? 80 : 0;
    case 'H':
        return fw == 'H' ? 40 : fw == 'L' ? 50 : fw == 'S' ? 60 : 0;
    case 'L':
        if (fw == 'S')
            return l->b757 ? 50 : 40;
        return 0;
    default:
        return 0;
    }
}

double nas_atpa_required(int recat, const nas_wake *l, const nas_wake *f, int reduced)
{
    int t = 0;
    if (recat && l->cwt >= 'A' && l->cwt <= 'I' && f->cwt >= 'A' && f->cwt <= 'I')
        t = CWT[l->cwt - 'A'][f->cwt - 'A'];
    else
        t = legacy(l, f);
    if (t > 0)
        return (double)t / 10.0;
    return reduced ? NAS_ATPA_REDUCED_NM : NAS_ATPA_RADAR_NM;
}

double nas_atpa_least(const nas_auto_trk *f, const nas_auto_trk *l, double s)
{
    double x, y, vx, vy, vv, t;
    nas_geo_xy(f->lat, f->lon, l->lat, l->lon, &x, &y);
    vx = (l->gs_kt * sin(rad(l->trk_deg)) - f->gs_kt * sin(rad(f->trk_deg))) / 3600.0;
    vy = (l->gs_kt * cos(rad(l->trk_deg)) - f->gs_kt * cos(rad(f->trk_deg))) / 3600.0;
    vv = vx * vx + vy * vy;
    t = vv > 1e-12 ? -(x * vx + y * vy) / vv : 0.0;
    if (t < 0.0)
        t = 0.0;
    if (t > s)
        t = s;
    x += vx * t;
    y += vy * t;
    return sqrt(x * x + y * y);
}

int nas_atpa_status(const nas_auto_trk *f, const nas_auto_trk *l, double required_nm)
{
    if (nas_atpa_least(f, l, NAS_ATPA_ALERT_S) < required_nm)
        return NAS_ATPA_ALERT;
    if (nas_atpa_least(f, l, NAS_ATPA_WARNING_S) < required_nm)
        return NAS_ATPA_WARNING;
    return NAS_ATPA_MONITOR;
}

/* ---- coasting ------------------------------------------------------------------------ */

int nas_coast_phase(uint32_t start_ms, uint32_t now_ms, uint32_t list_ms, uint32_t keep_ms)
{
    uint32_t age = (int32_t)(now_ms - start_ms) > 0 ? now_ms - start_ms : 0u;
    if (list_ms == 0)
        list_ms = NAS_COAST_LIST_MS;
    if (keep_ms == 0)
        keep_ms = NAS_COAST_KEEP_MS;
    if (age < list_ms)
        return 1;
    if (age - list_ms < keep_ms)
        return 2;
    return 0;
}

/* ---- association ----------------------------------------------------------------------- */

int nas_auto_associated(int squawking, uint16_t squawk, uint16_t assigned, const char *callsign, const char *aid)
{
    return squawking && assigned <= 07777u && squawk == assigned && callsign != NULL && aid != NULL && aid[0] &&
           strcmp(callsign, aid) == 0;
}

int nas_departure_acquirer(int has_autotracker, int code_by_controller, int associated)
{
    if (has_autotracker)
        return 1;
    if (code_by_controller && associated)
        return 2;
    return 0;
}

int nas_line_alloc(const unsigned char used[NAS_LINE_MAX + 1])
{
    int n;
    for (n = 1; n <= NAS_LINE_MAX; n++)
        if (!used[n])
            return n;
    return 0;
}

/* ---- scratchpad rules ------------------------------------------------------------------ */

static int digits(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return n > 0;
}

static int num(const char *s, size_t n)
{
    int v = 0;
    size_t i;
    for (i = 0; i < n; i++)
        v = v * 10 + (s[i] - '0');
    return v;
}

int nas_cruise_100ft(const char *alt)
{
    size_t n;
    if (alt == NULL)
        return -1;
    while (*alt == ' ')
        alt++;
    if ((alt[0] == 'F' && alt[1] == 'L') || (alt[0] == 'f' && alt[1] == 'l'))
        alt += 2;
    else if (alt[0] == 'F' || alt[0] == 'A' || alt[0] == 'f' || alt[0] == 'a')
        alt += 1;
    n = strlen(alt);
    while (n > 0 && alt[n - 1u] == ' ')
        n--;
    if (!digits(alt, n) || n > 5u)
        return -1;
    if (n <= 3u)
        return num(alt, n);
    return (num(alt, n) + 50) / 100;
}

int nas_sprule_match(const nas_sp_rule *r, const char *route, int cruise_100ft)
{
    size_t i, n = strlen(r->pattern);
    const char *rt = route ? route : "";
    while (*rt == ' ' || *rt == '+')
        rt++;
    for (i = 0; i < n; i++) {
        char p = r->pattern[i], c = rt[i];
        if (c == '\0')
            return 0;
        if (p == '#' ? !(c >= '0' && c <= '9') : p != c)
            return 0;
    }
    if ((r->has_min || r->has_max || strstr(r->tmpl, "###") != NULL) && cruise_100ft < 0)
        return 0;
    if (r->has_min && !(cruise_100ft > r->min))
        return 0;
    if (r->has_max && !(cruise_100ft < r->max))
        return 0;
    return 1;
}

void nas_sprule_text(const nas_sp_rule *r, int cruise_100ft, char *out, size_t cap)
{
    const char *t = r->tmpl;
    size_t k = 0;
    if (cap == 0)
        return;
    while (*t && k + 1u < cap) {
        if (t[0] == '#' && t[1] == '#' && t[2] == '#' && cruise_100ft >= 0) {
            int v = cruise_100ft > 999 ? 999 : cruise_100ft, d;
            for (d = 100; d >= 1 && k + 1u < cap; d /= 10)
                out[k++] = (char)('0' + (v / d) % 10);
            t += 3;
        } else {
            out[k++] = *t++;
        }
    }
    out[k] = '\0';
}

/* ---- altitudes ------------------------------------------------------------------------- */

int nas_metar_altimeter(const char *metar)
{
    const char *p = metar ? metar : "";
    while (*p) {
        const char *w = p;
        size_t n = 0;
        while (w[n] && w[n] != ' ')
            n++;
        if (n == 5u && digits(w + 1, 4)) {
            int v = num(w + 1, 4);
            if (w[0] == 'A' && v >= 2500 && v <= 3200)
                return v;
            if (w[0] == 'Q' && v >= 850 && v <= 1090)
                return (v * 29530 + 5000) / 10000;
        }
        p = w + n;
        while (*p == ' ')
            p++;
    }
    return -1;
}

int nas_display_alt(int true_ft, int altim)
{
    int pa = altim > 0 ? true_ft - (altim - 2992) * 10 : true_ft; /* pressure altitude */
    int ft = pa >= NAS_TRANSITION_FT ? pa : true_ft;
    return ft >= 0 ? (ft + 50) / 100 : -((-ft + 50) / 100);
}
