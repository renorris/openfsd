/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ASDE-X safety logic (surface.h). */
#include "atc/surface.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "core/msgpack.h"

#define PI 3.14159265358979323846
#define M_PER_DEG 111120.0 /* a degree of latitude: 60 NM */
#define M_PER_NM 1852.0
#define M_PER_FT 0.3048
#define MS_PER_KT 0.514444

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

/* s without spaces into out. */
static void key_of(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    for (; s && *s && n + 1u < cap; s++)
        if (*s != ' ')
            out[n++] = *s;
    out[n] = '\0';
}

/* s with leading and trailing spaces dropped, into out. */
static void trim(const char *s, size_t len, char *out, size_t cap)
{
    while (len > 0 && *s == ' ') {
        s++;
        len--;
    }
    while (len > 0 && s[len - 1u] == ' ')
        len--;
    if (len >= cap)
        len = cap - 1u;
    memcpy(out, s, len);
    out[len] = '\0';
}

static double angle_diff(double a, double b)
{
    double d = fmod(fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

static double norm360(double a)
{
    a = fmod(a, 360.0);
    return a < 0.0 ? a + 360.0 : a;
}

/* ---- the local plane --------------------------------------------------------------- */

static void set_ref(nas_sl_airport *ap, double lat, double lon)
{
    ap->ref.lat = lat;
    ap->ref.lon = lon;
    ap->kx = M_PER_DEG * cos(lat * (PI / 180.0));
    if (ap->kx < 1.0)
        ap->kx = 1.0;
}

nas_sl_xy nas_sl_xy_of(const nas_sl_airport *ap, double lat, double lon)
{
    nas_sl_xy p;
    double dlon = lon - ap->ref.lon;
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    p.x = dlon * ap->kx;
    p.y = (lat - ap->ref.lat) * M_PER_DEG;
    return p;
}

nas_point nas_sl_point_of(const nas_sl_airport *ap, nas_sl_xy p)
{
    nas_point g;
    g.lat = ap->ref.lat + p.y / M_PER_DEG;
    g.lon = ap->ref.lon + p.x / ap->kx;
    return g;
}

static nas_sl_xy sub(nas_sl_xy a, nas_sl_xy b)
{
    nas_sl_xy r;
    r.x = a.x - b.x;
    r.y = a.y - b.y;
    return r;
}

static nas_sl_xy mid(nas_sl_xy a, nas_sl_xy b)
{
    nas_sl_xy r;
    r.x = (a.x + b.x) * 0.5;
    r.y = (a.y + b.y) * 0.5;
    return r;
}

static double dot(nas_sl_xy a, double ux, double uy) { return a.x * ux + a.y * uy; }
/* a across u: positive to the right of the course. */
static double across(nas_sl_xy a, double ux, double uy) { return a.x * uy - a.y * ux; }
static double len2(nas_sl_xy a) { return sqrt(a.x * a.x + a.y * a.y); }

/* The derived values of a surface whose corners are set. */
static int surface_init(nas_sl_airport *ap, nas_sl_surface *s)
{
    nas_sl_xy d;
    int i;
    for (i = 0; i < 4; i++)
        s->p[i] = nas_sl_xy_of(ap, s->c[i].lat, s->c[i].lon);
    s->thr[0] = mid(s->p[0], s->p[1]);
    s->thr[1] = mid(s->p[2], s->p[3]);
    d = sub(s->thr[1], s->thr[0]);
    s->len_m = len2(d);
    s->width_m = len2(sub(s->p[0], s->p[1]));
    if (s->len_m < 1.0)
        return -1;
    s->ux[0] = d.x / s->len_m;
    s->uy[0] = d.y / s->len_m;
    s->ux[1] = -s->ux[0];
    s->uy[1] = -s->uy[0];
    s->dir[0] = norm360(atan2(s->ux[0], s->uy[0]) * (180.0 / PI));
    s->dir[1] = norm360(s->dir[0] + 180.0);
    return 0;
}

int nas_sl_inside(const nas_sl_surface *s, nas_sl_xy p)
{
    int i, j, in = 0;
    for (i = 0, j = 3; i < 4; j = i++) {
        const nas_sl_xy *a = &s->p[i], *b = &s->p[j];
        if ((a->y > p.y) != (b->y > p.y) && p.x < (b->x - a->x) * (p.y - a->y) / (b->y - a->y) + a->x)
            in = !in;
    }
    return in;
}

/* Segments ab and cd: 1 and the point where they cross, or 0. */
static int seg_cross(nas_sl_xy a, nas_sl_xy b, nas_sl_xy c, nas_sl_xy d, nas_sl_xy *x)
{
    double r_x = b.x - a.x, r_y = b.y - a.y, s_x = d.x - c.x, s_y = d.y - c.y;
    double den = r_x * s_y - r_y * s_x, t, u;
    if (fabs(den) < 1e-9)
        return 0;
    t = ((c.x - a.x) * s_y - (c.y - a.y) * s_x) / den;
    u = ((c.x - a.x) * r_y - (c.y - a.y) * r_x) / den;
    if (t < 0.0 || t > 1.0 || u < 0.0 || u > 1.0)
        return 0;
    x->x = a.x + t * r_x;
    x->y = a.y + t * r_y;
    return 1;
}

/* Do two runways overlap, and where (the middle of their common area)? */
static int overlap(const nas_sl_surface *a, const nas_sl_surface *b, nas_sl_xy *at)
{
    nas_sl_xy sum = {0.0, 0.0}, x;
    int n = 0, i, j;
    for (i = 0; i < 4; i++) {
        if (nas_sl_inside(b, a->p[i])) {
            sum.x += a->p[i].x;
            sum.y += a->p[i].y;
            n++;
        }
        if (nas_sl_inside(a, b->p[i])) {
            sum.x += b->p[i].x;
            sum.y += b->p[i].y;
            n++;
        }
        for (j = 0; j < 4; j++)
            if (seg_cross(a->p[i], a->p[(i + 1) % 4], b->p[j], b->p[(j + 1) % 4], &x)) {
                sum.x += x.x;
                sum.y += x.y;
                n++;
            }
    }
    if (n == 0)
        return 0;
    at->x = sum.x / n;
    at->y = sum.y / n;
    return 1;
}

static void find_crossings(nas_sl_airport *ap)
{
    size_t i, j;
    memset(ap->cross, 0, sizeof ap->cross);
    for (i = 0; i < ap->nrwy; i++)
        for (j = i + 1; j < ap->nrwy; j++) {
            nas_sl_xy at;
            if (overlap(&ap->rwy[i], &ap->rwy[j], &at)) {
                ap->cross[i][j] = ap->cross[j][i] = 1;
                ap->xpt[i][j] = ap->xpt[j][i] = at;
            }
        }
}

void nas_sl_free(nas_sl_airport *ap)
{
    free(ap->bar);
    ap->bar = NULL;
    ap->nbar = 0;
}

static nas_sl_bar *bar_add(nas_sl_airport *ap)
{
    nas_sl_bar *b;
    if (ap->nbar >= NAS_SL_MAX_BAR)
        return NULL;
    if (ap->nbar % 16u == 0) {
        nas_sl_bar *q = realloc(ap->bar, (ap->nbar + 16u) * sizeof *q);
        if (q == NULL)
            return NULL;
        ap->bar = q;
    }
    b = &ap->bar[ap->nbar++];
    memset(b, 0, sizeof *b);
    b->rwy = b->cross = -1;
    return b;
}

/* "10R - 28L" split into its ends (one end: end[1] ""). */
static void split_ends(nas_sl_surface *s)
{
    const char *dash = strchr(s->id, '-');
    if (dash == NULL) {
        trim(s->id, strlen(s->id), s->end[0], sizeof s->end[0]);
        s->end[1][0] = '\0';
        return;
    }
    trim(s->id, (size_t)(dash - s->id), s->end[0], sizeof s->end[0]);
    trim(dash + 1, strlen(dash + 1), s->end[1], sizeof s->end[1]);
}

int nas_sl_runway(const nas_sl_airport *ap, const char *id, int *end)
{
    char k[NAS_SL_ID_MAX + 1];
    size_t i;
    if (end)
        *end = -1;
    if (id == NULL || id[0] == '\0')
        return -1;
    key_of(id, k, sizeof k);
    for (i = 0; i < ap->nrwy; i++) {
        if (strcmp(ap->rwy[i].key, k) == 0)
            return (int)i;
        if (strcmp(ap->rwy[i].end[0], k) == 0 || (ap->rwy[i].end[1][0] && strcmp(ap->rwy[i].end[1], k) == 0)) {
            if (end)
                *end = strcmp(ap->rwy[i].end[0], k) == 0 ? 0 : 1;
            return (int)i;
        }
    }
    return -1;
}

static int taxiway_of(const nas_sl_airport *ap, const char *id)
{
    size_t i;
    for (i = 0; id != NULL && i < ap->ntwy; i++)
        if (strcmp(ap->twy[i].key, id) == 0)
            return (int)i;
    return -1;
}

/* ---- GeoJSON ------------------------------------------------------------------------- */

static int prop_str(const json_tok *t, int obj, const char *key, char *out, size_t cap)
{
    int i = obj >= 0 ? json_get(t, obj, key) : -1;
    out[0] = '\0';
    if (i < 0 || t[i].kind != JSON_STRING || json_string(&t[i], out, cap) != 0) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

/* A [lon, lat] position. */
static int position(const json_tok *t, int i, nas_point *p)
{
    double lon, lat;
    int a, b;
    if (i < 0 || t[i].kind != JSON_ARRAY || t[i].size < 2)
        return -1;
    a = i + 1;
    b = t[a].end;
    if (t[a].kind != JSON_NUMBER || t[b].kind != JSON_NUMBER || slice_to_double(t[a].raw, &lon) != 0 ||
        slice_to_double(t[b].raw, &lat) != 0 || lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0)
        return -1;
    p->lat = lat;
    p->lon = lon;
    return 0;
}

/* Up to cap positions of an array of positions. */
static size_t positions(const json_tok *t, int arr, nas_point *out, size_t cap)
{
    size_t n = 0;
    int k, e;
    if (arr < 0 || t[arr].kind != JSON_ARRAY)
        return 0;
    for (k = 0, e = arr + 1; k < t[arr].size && n < cap; k++, e = t[e].end)
        if (position(t, e, &out[n]) == 0)
            n++;
    return n;
}

int nas_sl_from_geojson(nas_sl_airport *ap, const char *doc, size_t n, double elev_ft, char *err, size_t cap)
{
    json_tok *t;
    int nt, tcap, feats, k, e, have_ref = 0;
    size_t nbars = 0;
    memset(ap, 0, sizeof *ap);
    ap->elev_ft = elev_ft;
    if (err && cap)
        err[0] = '\0';
    if (n > (16u << 20)) {
        copy_str(err, cap, "safety logic file too large");
        return -1;
    }
    tcap = (int)(n / 2u + 16u);
    if ((t = malloc((size_t)tcap * sizeof *t)) == NULL)
        return -1;
    nt = json_parse(slice_make(doc, n), t, tcap);
    feats = nt > 0 && t[0].kind == JSON_OBJECT ? json_get(t, 0, "features") : -1;
    if (feats < 0 || t[feats].kind != JSON_ARRAY) {
        free(t);
        copy_str(err, cap, "not a GeoJSON FeatureCollection");
        return -1;
    }
    /* runways and taxiways first: hold bars name them */
    for (k = 0, e = feats + 1; k < t[feats].size; k++, e = t[e].end) {
        int props = json_get(t, e, "properties"), geo = json_get(t, e, "geometry"), ty, co;
        char gtype[16], id[NAS_SL_ID_MAX + 1];
        nas_point ring[NAS_SL_TWY_PTS];
        nas_sl_surface s;
        size_t np;
        if (t[e].kind != JSON_OBJECT || geo < 0 || t[geo].kind != JSON_OBJECT)
            continue;
        ty = json_get(t, geo, "type");
        co = json_get(t, geo, "coordinates");
        if (ty < 0 || json_string(&t[ty], gtype, sizeof gtype) != 0 || strcmp(gtype, "Polygon") != 0 || co < 0 ||
            t[co].kind != JSON_ARRAY || t[co].size < 1)
            continue;
        if (prop_str(t, props, "id", id, sizeof id) != 0 || id[0] == '\0')
            continue;
        np = positions(t, co + 1, ring, NAS_SL_TWY_PTS);
        if (np < 4)
            continue;
        if (!have_ref) {
            set_ref(ap, ring[0].lat, ring[0].lon);
            have_ref = 1;
        }
        memset(&s, 0, sizeof s);
        copy_str(s.id, sizeof s.id, id);
        key_of(id, s.key, sizeof s.key);
        memcpy(s.c, ring, sizeof s.c);
        if (surface_init(ap, &s) != 0)
            continue;
        if (strchr(id, '-') != NULL) {
            split_ends(&s);
            if (ap->nrwy < NAS_SL_MAX_RWY && nas_sl_runway(ap, s.key, NULL) < 0)
                ap->rwy[ap->nrwy++] = s;
        } else if (ap->ntwy < NAS_SL_MAX_TWY && taxiway_of(ap, s.key) < 0) {
            ap->twy[ap->ntwy++] = s;
        }
    }
    for (k = 0, e = feats + 1; k < t[feats].size; k++, e = t[e].end) {
        int props = json_get(t, e, "properties"), geo = json_get(t, e, "geometry"), ty, co;
        char gtype[16], rw[NAS_SL_ID_MAX + 1], cr[NAS_SL_ID_MAX + 1], tw[NAS_SL_ID_MAX + 1], num[12];
        nas_sl_bar *b;
        if (t[e].kind != JSON_OBJECT || geo < 0 || t[geo].kind != JSON_OBJECT)
            continue;
        ty = json_get(t, geo, "type");
        co = json_get(t, geo, "coordinates");
        if (ty < 0 || json_string(&t[ty], gtype, sizeof gtype) != 0 || strcmp(gtype, "LineString") != 0)
            continue;
        nbars++;
        (void)prop_str(t, props, "runwayId", rw, sizeof rw);
        (void)prop_str(t, props, "crossRunwayId", cr, sizeof cr);
        (void)prop_str(t, props, "taxiwayId", tw, sizeof tw);
        if ((b = bar_add(ap)) == NULL)
            break;
        b->npts = positions(t, co, b->pts, NAS_SL_BAR_PTS);
        /* "hb" and the bar's number in the file: the same at every engine */
        (void)nas_dec(num, sizeof num, (long long)nbars, 0);
        nas_cat(b->id, sizeof b->id, "hb", num, (const char *)NULL);
        b->rwy = nas_sl_runway(ap, rw, NULL);
        b->cross = cr[0] ? nas_sl_runway(ap, cr, NULL) : -1;
        key_of(tw, b->taxiway, sizeof b->taxiway);
        if (tw[0] && b->cross >= 0)
            b->kind = NAS_HB_TAXIWAY_LAHSO;
        else if (b->rwy >= 0 && b->cross >= 0)
            b->kind = NAS_HB_RUNWAY;
        else if (b->rwy >= 0 && cr[0] == '\0' && tw[0] == '\0')
            b->kind = NAS_HB_STANDARD;
        else
            b->npts = 0; /* names a runway the file does not have */
        if (b->npts < 2)
            ap->nbar--;
    }
    free(t);
    if (ap->nrwy == 0) {
        copy_str(err, cap, "no runway polygons");
        return -1;
    }
    find_crossings(ap);
    return 0;
}

/* ---- NavData -------------------------------------------------------------------------- */

/* A runway end's number (1..36) and side letter; 0 when not one. */
static int end_num(const char *id, char *side)
{
    int n = 0, k = 0;
    while (id[k] >= '0' && id[k] <= '9' && k < 2)
        n = n * 10 + (id[k++] - '0');
    *side = id[k];
    if (k == 0 || n < 1 || n > 36 || (id[k] && id[k + 1]))
        return 0;
    return n;
}

/* The reciprocal of end id ("10R" -> "28L"). */
static void recip(const char *id, char out[8])
{
    char side, num[4];
    int n = end_num(id, &side), r, k = 0;
    out[0] = '\0';
    if (n == 0)
        return;
    r = n > 18 ? n - 18 : n + 18;
    if (r >= 10)
        num[k++] = (char)('0' + r / 10);
    num[k++] = (char)('0' + r % 10);
    num[k] = '\0';
    copy_str(out, 8, num);
    k = (int)strlen(out);
    if (side == 'L')
        out[k++] = 'R';
    else if (side == 'R')
        out[k++] = 'L';
    else if (side)
        out[k++] = side;
    out[k] = '\0';
}

static const nas_runway *rwy_named(const nas_navdata *nav, const nas_airport *apt, const char *id)
{
    size_t i;
    char want_side, side;
    int want = end_num(id, &want_side);
    for (i = 0; i < apt->nrw; i++) {
        const nas_runway *r = &nav->rw[apt->rw0 + i];
        if (strcmp(r->id, id) == 0 || (want && end_num(r->id, &side) == want && side == want_side))
            return r;
    }
    return NULL;
}

/* Runway/runway bars on runway c holding short of runway r. */
static void navdata_bars(nas_sl_airport *ap, int r, int c)
{
    const nas_sl_surface *R = &ap->rwy[r], *C = &ap->rwy[c];
    double sinx = C->ux[0] * R->uy[0] - C->uy[0] * R->ux[0];
    double d0 = across(sub(C->thr[0], R->thr[0]), R->ux[0], R->uy[0]);
    double hold = NAS_SL_HOLD_FT * M_PER_FT, side;
    int k = 0;
    if (R->width_m * 0.5 + 15.0 > hold)
        hold = R->width_m * 0.5 + 15.0;
    if (fabs(sinx) < 0.1)
        return; /* nearly parallel: they do not cross */
    for (side = -1.0; side <= 1.0; side += 2.0) {
        /* along C from its first threshold to where it is hold metres from R's centreline */
        double s = (side * hold - d0) / sinx, lx = -C->uy[0], ly = C->ux[0];
        nas_sl_xy at, a, b;
        nas_sl_bar *bar;
        char num[4];
        if (s < 0.0 || s > C->len_m)
            continue;
        at.x = C->thr[0].x + C->ux[0] * s;
        at.y = C->thr[0].y + C->uy[0] * s;
        a.x = at.x + lx * C->width_m * 0.5;
        a.y = at.y + ly * C->width_m * 0.5;
        b.x = at.x - lx * C->width_m * 0.5;
        b.y = at.y - ly * C->width_m * 0.5;
        if ((bar = bar_add(ap)) == NULL)
            return;
        bar->kind = NAS_HB_RUNWAY;
        bar->rwy = r;
        bar->cross = c;
        bar->pts[0] = nas_sl_point_of(ap, a);
        bar->pts[1] = nas_sl_point_of(ap, b);
        bar->npts = 2;
        num[0] = '/';
        num[1] = (char)('1' + k++);
        num[2] = '\0';
        bar->id[0] = '\0';
        {
            char id[NAS_SL_ID_MAX * 3];
            size_t n1 = strlen(C->key), n2 = strlen(R->key);
            memcpy(id, C->key, n1);
            id[n1] = '@';
            memcpy(id + n1 + 1u, R->key, n2);
            memcpy(id + n1 + 1u + n2, num, 3);
            copy_str(bar->id, sizeof bar->id, id);
        }
    }
}

int nas_sl_from_navdata(nas_sl_airport *ap, const nas_navdata *nav, const nas_airport *apt)
{
    size_t i, j;
    int have_ref = 0;
    memset(ap, 0, sizeof *ap);
    if (nav == NULL || apt == NULL)
        return -1;
    copy_str(ap->airport, sizeof ap->airport, apt->icao[0] ? apt->icao : apt->faa);
    ap->elev_ft = apt->elevation_ft;
    if (apt->has_loc) {
        set_ref(ap, apt->loc.lat, apt->loc.lon);
        have_ref = 1;
    }
    for (i = 0; i < apt->nrw && ap->nrwy < NAS_SL_MAX_RWY; i++) {
        const nas_runway *lo = &nav->rw[apt->rw0 + i], *hi;
        char other[8], side, oside;
        int n = end_num(lo->id, &side), m;
        nas_sl_surface s;
        nas_geo far;
        double w, ux, uy, lx, ly, d;
        nas_sl_xy p0, p1;
        if (n == 0 || !lo->has_start)
            continue;
        recip(lo->id, other);
        hi = rwy_named(nav, apt, other);
        m = hi ? end_num(hi->id, &oside) : 0;
        if (hi != NULL && (m < n || (m == n && strcmp(hi->id, lo->id) < 0)))
            continue; /* the pair is built from its lower end */
        if (lo->has_end)
            far = lo->end;
        else if (hi != NULL && hi->has_start)
            far = hi->start;
        else
            continue;
        if (!have_ref) {
            set_ref(ap, lo->start.lat, lo->start.lon);
            have_ref = 1;
        }
        memset(&s, 0, sizeof s);
        copy_str(s.end[0], sizeof s.end[0], lo->id);
        copy_str(s.end[1], sizeof s.end[1], hi ? hi->id : other);
        {
            char id[NAS_SL_ID_MAX * 2];
            size_t a = strlen(s.end[0]), b = strlen(s.end[1]);
            memcpy(id, s.end[0], a);
            memcpy(id + a, " - ", 3);
            memcpy(id + a + 3u, s.end[1], b + 1u);
            copy_str(s.id, sizeof s.id, id);
        }
        key_of(s.id, s.key, sizeof s.key);
        p0 = nas_sl_xy_of(ap, lo->start.lat, lo->start.lon);
        p1 = nas_sl_xy_of(ap, far.lat, far.lon);
        d = len2(sub(p1, p0));
        if (d < 1.0)
            continue;
        ux = (p1.x - p0.x) / d;
        uy = (p1.y - p0.y) / d;
        lx = -uy; /* left of the course */
        ly = ux;
        w = (lo->width_ft > 0 ? (double)lo->width_ft : NAS_SL_WIDTH_FT) * M_PER_FT * 0.5;
        {
            nas_sl_xy c[4];
            int k;
            c[0].x = p0.x + lx * w, c[0].y = p0.y + ly * w;
            c[1].x = p0.x - lx * w, c[1].y = p0.y - ly * w;
            c[2].x = p1.x - lx * w, c[2].y = p1.y - ly * w;
            c[3].x = p1.x + lx * w, c[3].y = p1.y + ly * w;
            for (k = 0; k < 4; k++)
                s.c[k] = nas_sl_point_of(ap, c[k]);
        }
        if (surface_init(ap, &s) == 0)
            ap->rwy[ap->nrwy++] = s;
    }
    if (ap->nrwy == 0)
        return -1;
    find_crossings(ap);
    for (i = 0; i < ap->nrwy; i++)
        for (j = 0; j < ap->nrwy; j++)
            if (i != j && ap->cross[i][j])
                navdata_bars(ap, (int)i, (int)j);
    return 0;
}

/* ---- classification ------------------------------------------------------------------- */

void nas_sl_classify(const nas_sl_airport *ap, const nas_sl_target *t, nas_sl_class *out)
{
    nas_sl_xy p = nas_sl_xy_of(ap, t->lat, t->lon);
    double h = t->on_ground ? 0.0 : t->alt_ft - ap->elev_ft, best = 1e18;
    size_t i;
    int e;
    memset(out, 0, sizeof *out);
    out->rwy = out->end = -1;
    for (i = 0; i < ap->nrwy; i++)
        out->on_rwy[i] = (t->on_ground || h < 50.0) && nas_sl_inside(&ap->rwy[i], p);
    if (!t->on_ground && h <= NAS_SL_ARR_AGL_FT && t->vs_fpm <= 500.0 && t->gs_kt >= NAS_SL_ROLL_KT) {
        /* the runway end (or alert taxiway) it is lined up with, nearest the centreline */
        size_t k, ns = ap->nrwy + ap->ntwy;
        for (k = 0; k < ns; k++) {
            const nas_sl_surface *s = k < ap->nrwy ? &ap->rwy[k] : &ap->twy[k - ap->nrwy];
            for (e = 0; e < 2; e++) {
                nas_sl_xy d;
                double along, off, lim;
                if (k < ap->nrwy && s->end[e][0] == '\0')
                    continue;
                if (angle_diff(t->trk_deg, s->dir[e]) > NAS_SL_ALIGN_DEG)
                    continue;
                d = sub(p, s->thr[e]);
                along = dot(d, s->ux[e], s->uy[e]);
                off = fabs(across(d, s->ux[e], s->uy[e]));
                if (along < -NAS_SL_ARR_NM * M_PER_NM || along > s->len_m)
                    continue;
                lim = along >= 0.0 ? s->width_m * 0.5 + 30.0 : NAS_SL_ARR_OFFSET_NM * M_PER_NM;
                if (off > lim || off >= best)
                    continue;
                best = off;
                out->phase = k < ap->nrwy ? NAS_SL_ARRIVAL : NAS_SL_TWY_ARRIVAL;
                out->rwy = (int)(k < ap->nrwy ? k : k - ap->nrwy);
                out->end = e;
                out->along_m = along;
                out->to_thr_s = along >= 0.0 ? 0.0 : -along / (t->gs_kt * MS_PER_KT);
            }
        }
        return;
    }
    for (i = 0; i < ap->nrwy; i++) {
        const nas_sl_surface *s = &ap->rwy[i];
        int aligned = -1;
        if (!out->on_rwy[i])
            continue;
        for (e = 0; e < 2; e++)
            if (s->end[e][0] && angle_diff(t->trk_deg, s->dir[e]) <= NAS_SL_ALIGN_DEG)
                aligned = e;
        if (aligned >= 0 && t->gs_kt >= NAS_SL_ROLL_KT) {
            out->rolling = 1;
            out->along_m = dot(sub(p, s->thr[aligned]), s->ux[aligned], s->uy[aligned]);
            if (!t->landed && out->phase == NAS_SL_NONE) {
                out->phase = NAS_SL_DEPARTURE;
                out->rwy = (int)i;
                out->end = aligned;
            } else if (out->rwy < 0) {
                out->rwy = (int)i; /* landing: still on its runway */
                out->end = aligned;
            }
        } else if (aligned < 0 && t->gs_kt >= NAS_SL_TAXI_KT) {
            out->crossing = 1;
        }
    }
}

/* ---- the configuration ----------------------------------------------------------------- */

/* Is runway end name e of the airport's runway r? */
static int names_runway(const nas_sl_airport *ap, int r, const char *e)
{
    char k[NAS_SL_ID_MAX + 1];
    if (r < 0 || (size_t)r >= ap->nrwy || e == NULL)
        return 0;
    key_of(e, k, sizeof k);
    return strcmp(k, ap->rwy[r].key) == 0 || strcmp(k, ap->rwy[r].end[0]) == 0 ||
           (ap->rwy[r].end[1][0] && strcmp(k, ap->rwy[r].end[1]) == 0);
}

int nas_sl_active(const nas_sl_airport *ap, const nas_sl_rules *r, int rwy)
{
    size_t i;
    if (r == NULL || r->cfg == NULL || r->a == NULL)
        return 0;
    for (i = 0; i < r->cfg->narr; i++)
        if (names_runway(ap, rwy, r->a->ids[r->cfg->arr0 + i]))
            return 1;
    for (i = 0; i < r->cfg->ndep; i++)
        if (names_runway(ap, rwy, r->a->ids[r->cfg->dep0 + i]))
            return 1;
    return 0;
}

int nas_sl_lahso(const nas_sl_airport *ap, const nas_sl_rules *r, int rwy, int end, int hold_rwy, const char *twy)
{
    size_t i;
    char k[NAS_SL_ID_MAX + 1];
    if (r == NULL || r->cfg == NULL || r->a == NULL || rwy < 0 || (size_t)rwy >= ap->nrwy || end < 0 || end > 1)
        return 0;
    for (i = 0; i < r->cfg->nlahso; i++) {
        const nas_lahso *l = &r->a->lahso[r->cfg->lahso0 + i];
        key_of(l->arr, k, sizeof k);
        if (strcmp(k, ap->rwy[rwy].end[end]) != 0)
            continue;
        if (hold_rwy >= 0 ? names_runway(ap, hold_rwy, l->hold) : twy != NULL && strcmp(l->hold, twy) == 0)
            return 1;
    }
    return 0;
}

void nas_sl_state_init(nas_sl_state *s)
{
    memset(s, 0, sizeof *s);
    copy_str(s->config, sizeof s->config, "limited");
}

#define STATE_VERSION 2

void nas_put_sl_state(buf *b, const nas_sl_state *s)
{
    size_t i;
    mp_array(b, 4);
    mp_int(b, STATE_VERSION);
    mp_str(b, s->config);
    mp_array(b, (uint32_t)s->nclosed);
    for (i = 0; i < s->nclosed; i++)
        mp_str(b, s->closed[i]);
    mp_array(b, (uint32_t)s->ninhib);
    for (i = 0; i < s->ninhib; i++) {
        mp_array(b, 2);
        mp_str(b, s->inhib[i]);
        mp_uint(b, s->inhib_ms[i]);
    }
}

int nas_sl_closed(const nas_sl_state *s, const char *key)
{
    size_t i;
    char k[NAS_SL_ID_MAX + 1];
    key_of(key, k, sizeof k);
    for (i = 0; i < s->nclosed; i++)
        if (strcmp(s->closed[i], k) == 0)
            return 1;
    return 0;
}

static int inhib_at(const nas_sl_state *s, const char *pos)
{
    size_t i;
    for (i = 0; i < s->ninhib; i++)
        if (strcmp(s->inhib[i], pos) == 0)
            return (int)i;
    return -1;
}

/* The client's DTO: runways (id, area, closed), configuration, inhibited
 * positions. Into s; new inhibits get now_ms, kept ones their time. */
static int read_dto(mp_reader *r, nas_sl_state *s, uint32_t now_ms, int (*known)(void *, const char *), void *ud,
                    int legacy)
{
    uint32_t n, k, i;
    nas_sl_state o = *s;
    char cfg[NAS_ID_MAX + 1];
    if (mp_read_array(r, &n) != 0 || n < 3 || mp_read_array(r, &k) != 0)
        return -1;
    s->nclosed = 0;
    for (i = 0; i < k; i++) {
        uint32_t m, j;
        char id[NAS_SL_ID_MAX + 1];
        int closed = 0;
        if (mp_read_array(r, &m) != 0 || m < 3 || mp_read_cstr(r, id, sizeof id) != 0 || mp_skip(r) != 0 ||
            mp_read_bool(r, &closed) != 0)
            return -1;
        for (j = 3; j < m; j++)
            if (mp_skip(r) != 0)
                return -1;
        if (closed && s->nclosed < NAS_SL_MAX_CLOSED && !nas_sl_closed(s, id))
            key_of(id, s->closed[s->nclosed++], NAS_SL_ID_MAX + 1);
    }
    if (mp_read_cstr(r, cfg, sizeof cfg) != 0)
        return -1;
    if (cfg[0] == '\0')
        copy_str(cfg, sizeof cfg, "limited");
    if (strcmp(cfg, s->config) != 0 && (legacy || strcmp(cfg, "limited") == 0 || known == NULL || known(ud, cfg))) {
        copy_str(s->config, sizeof s->config, cfg);
        o.ninhib = 0; /* a new configuration ends every inhibit */
        if (!legacy) {
            s->ninhib = 0;
            for (i = 2; i < n; i++) /* the inhibits it sends are the old configuration's */
                if (mp_skip(r) != 0)
                    return -1;
            return 0;
        }
    }
    if (mp_read_array(r, &k) != 0)
        return -1;
    s->ninhib = 0;
    for (i = 0; i < k; i++) {
        char pos[NAS_ID_MAX + 1];
        int was;
        if (mp_read_cstr(r, pos, sizeof pos) != 0)
            return -1;
        if (pos[0] == '\0' || inhib_at(s, pos) >= 0 || s->ninhib >= NAS_SL_MAX_INHIB)
            continue;
        was = inhib_at(&o, pos);
        copy_str(s->inhib[s->ninhib], sizeof s->inhib[0], pos);
        s->inhib_ms[s->ninhib++] = was >= 0 ? o.inhib_ms[was] : now_ms;
    }
    for (i = 3; i < n; i++)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

int nas_sl_apply_dto(nas_sl_state *s, slice dto, uint32_t now_ms, int (*known_config)(void *ud, const char *id),
                     void *ud)
{
    mp_reader r;
    nas_sl_state t = *s;
    mp_reader_init(&r, (const uint8_t *)dto.p, dto.n);
    if (read_dto(&r, &t, now_ms, known_config, ud, 0) != 0)
        return -1;
    *s = t;
    return 0;
}

int nas_read_sl_state(slice v, uint32_t now_ms, nas_sl_state *s)
{
    mp_reader r, c;
    uint32_t n, k, i;
    int64_t ver;
    nas_sl_state_init(s);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    c = r;
    if (mp_read_array(&c, &n) != 0 || n < 3)
        return -1;
    if (mp_peek(&c) == MP_T_ARRAY) { /* the client's form, as stored before */
        nas_sl_state t;
        nas_sl_state_init(&t);
        if (read_dto(&r, &t, now_ms, NULL, NULL, 1) != 0)
            return -1;
        *s = t;
        return 0;
    }
    if (mp_read_int(&c, 0, 255, &ver) != 0 || ver != STATE_VERSION || n < 4 ||
        mp_read_cstr(&c, s->config, sizeof s->config) != 0 || mp_read_array(&c, &k) != 0)
        goto bad;
    if (s->config[0] == '\0')
        copy_str(s->config, sizeof s->config, "limited");
    for (i = 0; i < k; i++) {
        char id[NAS_SL_ID_MAX + 1];
        if (mp_read_cstr(&c, id, sizeof id) != 0)
            goto bad;
        if (s->nclosed < NAS_SL_MAX_CLOSED)
            key_of(id, s->closed[s->nclosed++], NAS_SL_ID_MAX + 1);
    }
    if (mp_read_array(&c, &k) != 0)
        goto bad;
    for (i = 0; i < k; i++) {
        uint32_t m, j;
        uint64_t ms;
        char pos[NAS_ID_MAX + 1];
        if (mp_read_array(&c, &m) != 0 || m < 2 || mp_read_cstr(&c, pos, sizeof pos) != 0 ||
            mp_read_u64(&c, &ms) != 0 || ms > 0xffffffffu)
            goto bad;
        for (j = 2; j < m; j++)
            if (mp_skip(&c) != 0)
                goto bad;
        if (s->ninhib < NAS_SL_MAX_INHIB) {
            copy_str(s->inhib[s->ninhib], sizeof s->inhib[0], pos);
            s->inhib_ms[s->ninhib++] = (uint32_t)ms;
        }
    }
    return 0;
bad:
    nas_sl_state_init(s);
    return -1;
}

static int expired(uint32_t since, uint32_t now, uint32_t span) { return (int32_t)(now - since) >= (int32_t)span; }

size_t nas_sl_expire(nas_sl_state *s, uint32_t now_ms, uint32_t inhibit_ms)
{
    size_t i, k = 0, gone = 0;
    for (i = 0; i < s->ninhib; i++) {
        if (expired(s->inhib_ms[i], now_ms, inhibit_ms)) {
            gone++;
            continue;
        }
        if (k != i) {
            memcpy(s->inhib[k], s->inhib[i], sizeof s->inhib[0]);
            s->inhib_ms[k] = s->inhib_ms[i];
        }
        k++;
    }
    s->ninhib = k;
    return gone;
}

static void put_geo(buf *b, nas_point p)
{
    mp_array(b, 2);
    mp_f64(b, p.lat);
    mp_f64(b, p.lon);
}

void nas_put_sl_dto(buf *b, const nas_sl_airport *ap, const nas_sl_state *s, uint32_t now_ms, uint32_t inhibit_ms)
{
    size_t i, n = 0;
    int k;
    mp_array(b, 3);
    mp_array(b, ap ? (uint32_t)ap->nrwy : 0u);
    for (i = 0; ap != NULL && i < ap->nrwy; i++) {
        mp_array(b, 3);
        mp_str(b, ap->rwy[i].id);
        mp_array(b, 1); /* GeoRegion: its points */
        mp_array(b, 4);
        for (k = 0; k < 4; k++)
            put_geo(b, ap->rwy[i].c[k]);
        mp_bool(b, nas_sl_closed(s, ap->rwy[i].key));
    }
    mp_str(b, s->config);
    for (i = 0; i < s->ninhib; i++)
        n += !expired(s->inhib_ms[i], now_ms, inhibit_ms);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < s->ninhib; i++)
        if (!expired(s->inhib_ms[i], now_ms, inhibit_ms))
            mp_str(b, s->inhib[i]);
}

/* ---- alerts ------------------------------------------------------------------------------ */

enum {
    AU_WARNING = 0,
    AU_RUNWAY = 1,
    AU_ZERO = 2,
    AU_LEFT = 12,
    AU_RIGHT = 13,
    AU_CENTER = 14,
    AU_OCCUPIED = 16,
    AU_OPP_TAXI = 17,
    AU_OPP_DEP = 18,
    AU_OPP_LANDER = 19,
    AU_CLOSED = 20,
    AU_CONVERGING = 21,
    AU_TAXIWAY = 23,
    AU_ALPHA = 24
};

static const char *const AURAL[] = {
    "Warning",  "Runway",    "Zero",         "One",          "Two",         "Three",       "Four",
    "Five",     "Six",       "Seven",        "Eight",        "Nine",        "Left",        "Right",
    "Center",   "GoAround",  "Occupied",     "OppDirTaxi",   "OppDirDeparture", "OppDirLander", "Closed",
    "Converging", "TestMessage", "Taxiway",  "Alpha",        "Bravo",       "Charlie",     "Delta",
    "Echo",     "Foxtrot",   "Golf",         "Hotel",        "India",       "Juliet",      "Kilo",
    "Lima",     "Mike",      "November",     "Oscar",        "Papa",        "Quebec",      "Romeo",
    "Sierra",   "Tango",     "Uniform",      "Victor",       "Whiskey",     "Xray",        "Yankee",
    "Zulu"};
#define NAURAL (sizeof AURAL / sizeof AURAL[0])

static void aural(nas_sl_alert *a, int w)
{
    if (a->naural < NAS_SL_MAX_AURAL)
        a->aural[a->naural++] = (uint8_t)w;
}

void nas_sl_aural_words(nas_sl_alert *a, const char *id, int phonetic)
{
    for (; id && *id; id++) {
        char c = *id >= 'a' && *id <= 'z' ? (char)(*id - 32) : *id;
        if (c >= '0' && c <= '9')
            aural(a, AU_ZERO + (c - '0'));
        else if (!phonetic && c == 'L')
            aural(a, AU_LEFT);
        else if (!phonetic && c == 'R')
            aural(a, AU_RIGHT);
        else if (!phonetic && c == 'C')
            aural(a, AU_CENTER);
        else if (c >= 'A' && c <= 'Z')
            aural(a, AU_ALPHA + (c - 'A'));
    }
}

typedef struct {
    const nas_sl_airport *ap;
    const nas_sl_rules *rules;
    const nas_sl_state *st;
    uint32_t now_ms, inhibit_ms;
    const nas_sl_target *t;
    const nas_sl_class *cls;
    size_t n;
    nas_sl_alert *out;
    size_t cap, k;
    int limited;
} actx;

/* The runway end of target i (its phase's surface and end). */
static const char *end_of(const actx *x, size_t i)
{
    const nas_sl_class *c = &x->cls[i];
    if (c->rwy < 0 || c->end < 0)
        return "";
    return c->phase == NAS_SL_TWY_ARRIVAL ? x->ap->twy[c->rwy].id : x->ap->rwy[c->rwy].end[c->end];
}

/* Position runway tokens ("10R-28L" split on '-') that name end e, as
 * written (the client compares them as they are), and e itself. */
static void add_rwy_ids(const actx *x, nas_sl_alert *a, const char *e)
{
    size_t i, k;
    if (e == NULL || e[0] == '\0')
        return;
    for (k = 0; k < a->nrwys && strcmp(a->rwys[k], e) != 0; k++)
        ;
    if (k == a->nrwys && a->nrwys < NAS_SL_MAX_RWYIDS)
        copy_str(a->rwys[a->nrwys++], sizeof a->rwys[0], e);
    for (i = 0; x->rules != NULL && x->rules->a != NULL && i < x->rules->npos; i++) {
        const nas_sl_pos *p = &x->rules->pos[i];
        size_t j;
        for (j = 0; j < p->nrw; j++) {
            const char *s = x->rules->a->ids[p->rw0 + j], *q = s;
            while (1) {
                const char *dash = strchr(q, '-');
                size_t len = dash ? (size_t)(dash - q) : strlen(q);
                char tok[16], tr[16];
                if (len < sizeof tok) {
                    memcpy(tok, q, len);
                    tok[len] = '\0';
                    trim(tok, len, tr, sizeof tr);
                    if (strcmp(tr, e) == 0) {
                        for (k = 0; k < a->nrwys && strcmp(a->rwys[k], tok) != 0; k++)
                            ;
                        if (k == a->nrwys && a->nrwys < NAS_SL_MAX_RWYIDS)
                            copy_str(a->rwys[a->nrwys++], sizeof a->rwys[0], tok);
                    }
                }
                if (dash == NULL)
                    break;
                q = dash + 1;
            }
        }
    }
}

/* Are arrival alerts on runway end e inhibited (a position that has it)? */
static int arr_inhibited(const actx *x, const char *e)
{
    size_t i, j;
    if (x->rules == NULL || x->rules->a == NULL)
        return 0;
    for (i = 0; i < x->st->ninhib; i++) {
        const nas_sl_pos *p = NULL;
        size_t k;
        if (expired(x->st->inhib_ms[i], x->now_ms, x->inhibit_ms))
            continue;
        for (k = 0; k < x->rules->npos; k++)
            if (strcmp(x->rules->pos[k].id, x->st->inhib[i]) == 0)
                p = &x->rules->pos[k];
        for (j = 0; p != NULL && j < p->nrw; j++) {
            const char *q = x->rules->a->ids[p->rw0 + j];
            while (1) {
                const char *dash = strchr(q, '-');
                size_t len = dash ? (size_t)(dash - q) : strlen(q);
                char tr[16];
                trim(q, len < 15 ? len : 15, tr, sizeof tr);
                if (strcmp(tr, e) == 0)
                    return 1;
                if (dash == NULL)
                    break;
                q = dash + 1;
            }
        }
    }
    return 0;
}

static const char *const DESC[NAS_SLA_N] = {"LANDING CLOSED RWY",     "LANDING OCCUPIED RWY", "CONVERGING ARRIVALS",
                                            "ARRIVAL DEPARTURE CONV", "DEPARTURE CLOSED RWY", "DEPARTURE OCCUPIED RWY",
                                            "TAXI ONTO ACTIVE RWY",   "TAXIWAY ARRIVAL"};
static const char *const CODE[NAS_SLA_N] = {"AC", "AO", "CA", "AD", "DC", "DO", "TO", "TW"};

static void cat2(char *out, size_t cap, const char *a, const char *sep, const char *b)
{
    size_t n = 0;
    const char *parts[3];
    int k;
    parts[0] = a;
    parts[1] = b && b[0] ? sep : "";
    parts[2] = b ? b : "";
    for (k = 0; k < 3; k++)
        for (; *parts[k] && n + 1u < cap; parts[k]++)
            out[n++] = *parts[k];
    out[n] = '\0';
}

/* A new alert of type for target i (and j, or (size_t)-1): NULL when full
 * or already there. */
static nas_sl_alert *add(actx *x, int type, size_t i, size_t j)
{
    nas_sl_alert *a;
    char id[sizeof a->id], pair[64];
    size_t k;
    cat2(pair, sizeof pair, x->t[i].aid, "/", j != (size_t)-1 ? x->t[j].aid : NULL);
    cat2(id, sizeof id, CODE[type], "/", pair); /* keys allow no colon */
    for (k = 0; k < x->k; k++)
        if (strcmp(x->out[k].id, id) == 0)
            return NULL;
    if (x->k >= x->cap)
        return NULL;
    a = &x->out[x->k++];
    memset(a, 0, sizeof *a);
    a->type = type;
    copy_str(a->id, sizeof a->id, id);
    copy_str(a->aid[0], sizeof a->aid[0], x->t[i].aid);
    if (j != (size_t)-1)
        copy_str(a->aid[1], sizeof a->aid[1], x->t[j].aid);
    cat2(a->lines[1], sizeof a->lines[1], x->t[i].label, " ", j != (size_t)-1 ? x->t[j].label : NULL);
    copy_str(a->lines[2], sizeof a->lines[2], DESC[type]);
    aural(a, AU_WARNING);
    return a;
}

static void runway_line(nas_sl_alert *a, const char *e1, const char *e2)
{
    char t[NAS_SL_LINE_MAX + 1];
    cat2(t, sizeof t, "RWY", " ", e1);
    cat2(a->lines[0], sizeof a->lines[0], t, " ", e2 && strcmp(e1, e2) != 0 ? e2 : NULL);
}

static int pair_ok(const actx *x, size_t i, size_t j)
{
    return !(x->t[i].mil && x->t[j].mil) && !x->t[i].inhibited && !x->t[j].inhibited;
}

/* The aural word for what occupies the runway of i's course: a target
 * moving the other way names what it is doing. */
static int occupant_word(const actx *x, size_t i, size_t j)
{
    const nas_sl_class *ci = &x->cls[i], *cj = &x->cls[j];
    if (cj->rolling && cj->rwy == ci->rwy && cj->end >= 0 && cj->end != ci->end)
        return cj->phase == NAS_SL_DEPARTURE ? AU_OPP_DEP : AU_OPP_LANDER;
    if (cj->phase == NAS_SL_ARRIVAL && cj->rwy == ci->rwy && cj->end != ci->end)
        return AU_OPP_LANDER;
    if (!cj->rolling && x->t[j].gs_kt >= NAS_SL_TAXI_KT && ci->rwy >= 0 && ci->end >= 0 &&
        angle_diff(x->t[j].trk_deg, x->ap->rwy[ci->rwy].dir[1 - ci->end]) <= NAS_SL_ALIGN_DEG)
        return AU_OPP_TAXI;
    return AU_OCCUPIED;
}

/* Is the crossing of runways r1 and r2 still ahead of target i (on r1's
 * end e)? */
static int crossing_ahead(const actx *x, size_t i, int r1, int r2)
{
    const nas_sl_surface *s = &x->ap->rwy[r1];
    const nas_sl_class *c = &x->cls[i];
    nas_sl_xy at = x->ap->xpt[r1][r2];
    double along_x = dot(sub(at, s->thr[c->end]), s->ux[c->end], s->uy[c->end]);
    return c->along_m < along_x + x->ap->rwy[r2].width_m * 0.5;
}

static void taxi_onto(actx *x, size_t taxi, size_t other)
{
    nas_sl_alert *a;
    const char *e = end_of(x, other);
    if (!pair_ok(x, taxi, other) || (a = add(x, NAS_SLA_TAXI_ONTO, taxi, other)) == NULL)
        return;
    runway_line(a, e, NULL);
    add_rwy_ids(x, a, e);
    aural(a, AU_RUNWAY);
    nas_sl_aural_words(a, e, 0);
    aural(a, AU_OCCUPIED);
}

static void arrival_alerts(actx *x, size_t i)
{
    const nas_sl_class *ci = &x->cls[i];
    const char *e = end_of(x, i);
    int r = ci->rwy, inh;
    size_t j;
    nas_sl_alert *a;
    inh = arr_inhibited(x, e);
    if (!x->t[i].inhibited && !inh && nas_sl_closed(x->st, x->ap->rwy[r].key) &&
        (a = add(x, NAS_SLA_ARR_CLOSED, i, (size_t)-1)) != NULL) {
        runway_line(a, e, NULL);
        add_rwy_ids(x, a, e);
        aural(a, AU_RUNWAY);
        nas_sl_aural_words(a, e, 0);
        aural(a, AU_CLOSED);
    }
    if (x->limited || inh)
        return;
    for (j = 0; j < x->n; j++) {
        const nas_sl_class *cj = &x->cls[j];
        if (j == i || !pair_ok(x, i, j))
            continue;
        if (cj->on_rwy[r] && cj->phase != NAS_SL_ARRIVAL) {
            if (cj->phase == NAS_SL_DEPARTURE && cj->rwy == r && cj->end == ci->end &&
                x->t[j].gs_kt >= NAS_SL_ROTATE_KT)
                continue; /* about to be airborne ahead of it */
            if (cj->crossing) {
                taxi_onto(x, j, i);
                continue;
            }
            if ((a = add(x, NAS_SLA_ARR_OCCUPIED, i, j)) != NULL) {
                runway_line(a, e, NULL);
                add_rwy_ids(x, a, e);
                aural(a, AU_RUNWAY);
                nas_sl_aural_words(a, e, 0);
                aural(a, occupant_word(x, i, j));
            }
            continue;
        }
        if (cj->rwy < 0 || cj->rwy == r || !x->ap->cross[r][cj->rwy])
            continue;
        if (cj->phase == NAS_SL_ARRIVAL && j > i && cj->to_thr_s <= NAS_SL_ALERT_S) {
            const char *e2 = end_of(x, j);
            if (arr_inhibited(x, e2) || nas_sl_lahso(x->ap, x->rules, r, ci->end, cj->rwy, NULL) ||
                nas_sl_lahso(x->ap, x->rules, cj->rwy, cj->end, r, NULL) || !crossing_ahead(x, i, r, cj->rwy) ||
                !crossing_ahead(x, j, cj->rwy, r))
                continue;
            if ((a = add(x, NAS_SLA_CONV_ARR, i, j)) != NULL) {
                runway_line(a, e, e2);
                add_rwy_ids(x, a, e);
                add_rwy_ids(x, a, e2);
                aural(a, AU_RUNWAY);
                nas_sl_aural_words(a, e, 0);
                aural(a, AU_CONVERGING);
            }
        } else if (cj->phase == NAS_SL_DEPARTURE) {
            const char *e2 = end_of(x, j);
            if (nas_sl_lahso(x->ap, x->rules, r, ci->end, cj->rwy, NULL) || !crossing_ahead(x, i, r, cj->rwy) ||
                !crossing_ahead(x, j, cj->rwy, r))
                continue;
            if ((a = add(x, NAS_SLA_ARR_DEP, i, j)) != NULL) {
                runway_line(a, e, e2);
                add_rwy_ids(x, a, e);
                add_rwy_ids(x, a, e2);
                aural(a, AU_RUNWAY);
                nas_sl_aural_words(a, e, 0);
                aural(a, AU_CONVERGING);
            }
        }
    }
}

static void departure_alerts(actx *x, size_t i)
{
    const nas_sl_class *ci = &x->cls[i];
    const nas_sl_surface *s = &x->ap->rwy[ci->rwy];
    const char *e = end_of(x, i);
    nas_sl_xy pi = nas_sl_xy_of(x->ap, x->t[i].lat, x->t[i].lon);
    size_t j;
    nas_sl_alert *a;
    if (!x->t[i].inhibited && nas_sl_closed(x->st, s->key) && (a = add(x, NAS_SLA_DEP_CLOSED, i, (size_t)-1)) != NULL) {
        runway_line(a, e, NULL);
        add_rwy_ids(x, a, e);
        aural(a, AU_RUNWAY);
        nas_sl_aural_words(a, e, 0);
        aural(a, AU_CLOSED);
    }
    if (x->limited)
        return;
    for (j = 0; j < x->n; j++) {
        const nas_sl_class *cj = &x->cls[j];
        nas_sl_xy pj;
        if (j == i || !cj->on_rwy[ci->rwy] || !pair_ok(x, i, j))
            continue;
        pj = nas_sl_xy_of(x->ap, x->t[j].lat, x->t[j].lon);
        if (dot(sub(pj, pi), s->ux[ci->end], s->uy[ci->end]) <= 0.0)
            continue; /* behind it */
        if (cj->crossing) {
            taxi_onto(x, j, i);
            continue;
        }
        if ((a = add(x, NAS_SLA_DEP_OCCUPIED, i, j)) != NULL) {
            runway_line(a, e, NULL);
            add_rwy_ids(x, a, e);
            aural(a, AU_RUNWAY);
            nas_sl_aural_words(a, e, 0);
            aural(a, occupant_word(x, i, j));
        }
    }
}

size_t nas_sl_alerts(const nas_sl_airport *ap, const nas_sl_rules *rules, const nas_sl_state *st, uint32_t now_ms,
                     uint32_t inhibit_ms, const nas_sl_target *t, const nas_sl_class *cls, size_t n,
                     nas_sl_alert *out, size_t cap)
{
    actx x;
    size_t i;
    memset(&x, 0, sizeof x);
    x.ap = ap;
    x.rules = rules;
    x.st = st;
    x.now_ms = now_ms;
    x.inhibit_ms = inhibit_ms;
    x.t = t;
    x.cls = cls;
    x.n = n;
    x.out = out;
    x.cap = cap;
    x.limited = rules == NULL || rules->cfg == NULL;
    for (i = 0; i < n; i++) {
        const nas_sl_class *c = &cls[i];
        if (c->phase == NAS_SL_ARRIVAL && c->to_thr_s <= NAS_SL_ALERT_S)
            arrival_alerts(&x, i);
        else if (c->phase == NAS_SL_DEPARTURE)
            departure_alerts(&x, i);
        else if (c->phase == NAS_SL_TWY_ARRIVAL && c->to_thr_s <= NAS_SL_ALERT_S && !x.limited &&
                 !t[i].inhibited) {
            nas_sl_alert *a = add(&x, NAS_SLA_TWY_ARR, i, (size_t)-1);
            if (a != NULL) {
                cat2(a->lines[0], sizeof a->lines[0], "TWY", " ", ap->twy[c->rwy].id);
                aural(a, AU_TAXIWAY);
                nas_sl_aural_words(a, ap->twy[c->rwy].id, 1);
            }
        }
    }
    return x.k;
}

/* ---- hold bars ---------------------------------------------------------------------------- */

void nas_sl_in_use(const nas_sl_airport *ap, const nas_sl_class *cls, size_t n, uint8_t in_use[NAS_SL_MAX_RWY])
{
    size_t i;
    memset(in_use, 0, NAS_SL_MAX_RWY);
    for (i = 0; i < n; i++) {
        const nas_sl_class *c = &cls[i];
        if (c->rwy >= 0 && (size_t)c->rwy < ap->nrwy &&
            (c->phase == NAS_SL_ARRIVAL || c->phase == NAS_SL_DEPARTURE || c->rolling))
            in_use[c->rwy] = 1;
    }
}

int nas_sl_bar_active(const nas_sl_airport *ap, const nas_sl_rules *rules, const uint8_t in_use[NAS_SL_MAX_RWY],
                      size_t i)
{
    const nas_sl_bar *b = &ap->bar[i];
    int e;
    if (b->kind == NAS_HB_TAXIWAY_LAHSO || b->rwy < 0 || !in_use[b->rwy])
        return 0;
    if (b->kind != NAS_HB_RUNWAY || b->cross < 0 || !nas_sl_active(ap, rules, b->cross))
        return 1;
    /* the crossing runway is active too: no bar, unless it lands and holds short */
    for (e = 0; e < 2; e++)
        if (nas_sl_lahso(ap, rules, b->cross, e, b->rwy, NULL))
            return 1;
    return 0;
}

/* ---- records ----------------------------------------------------------------------------- */

#define REC_VERSION 1

void nas_put_sl_alert_rec(buf *b, const nas_sl_alert *a, uint32_t since_ms)
{
    size_t i;
    mp_array(b, 8);
    mp_int(b, REC_VERSION);
    mp_int(b, a->type);
    mp_array(b, NAS_SL_MAX_LINES);
    for (i = 0; i < NAS_SL_MAX_LINES; i++)
        mp_str(b, a->lines[i]);
    mp_array(b, a->aid[1][0] ? 2u : 1u);
    mp_str(b, a->aid[0]);
    if (a->aid[1][0])
        mp_str(b, a->aid[1]);
    mp_array(b, (uint32_t)a->nrwys);
    for (i = 0; i < a->nrwys; i++)
        mp_str(b, a->rwys[i]);
    mp_array(b, (uint32_t)a->naural);
    for (i = 0; i < a->naural; i++)
        mp_int(b, a->aural[i]);
    mp_uint(b, since_ms);
    mp_str(b, a->id);
}

int nas_read_sl_alert_rec(slice v, nas_sl_alert *a, uint32_t *since_ms)
{
    mp_reader r;
    uint32_t n, k, i;
    int64_t x;
    uint64_t u;
    memset(a, 0, sizeof *a);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 8 || mp_read_int(&r, 0, 255, &x) != 0 || x != REC_VERSION ||
        mp_read_int(&r, 0, 255, &x) != 0 || mp_read_array(&r, &k) != 0)
        return -1;
    a->type = (int)x;
    for (i = 0; i < k; i++) {
        char line[NAS_SL_LINE_MAX + 1];
        if (mp_read_cstr(&r, line, sizeof line) != 0)
            return -1;
        if (i < NAS_SL_MAX_LINES)
            copy_str(a->lines[i], sizeof a->lines[i], line);
    }
    if (mp_read_array(&r, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char aid[24];
        if (mp_read_cstr(&r, aid, sizeof aid) != 0)
            return -1;
        if (i < 2)
            copy_str(a->aid[i], sizeof a->aid[i], aid);
    }
    if (mp_read_array(&r, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char id[16];
        if (mp_read_cstr(&r, id, sizeof id) != 0)
            return -1;
        if (a->nrwys < NAS_SL_MAX_RWYIDS)
            copy_str(a->rwys[a->nrwys++], sizeof a->rwys[0], id);
    }
    if (mp_read_array(&r, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        if (mp_read_int(&r, 0, 255, &x) != 0)
            return -1;
        if (a->naural < NAS_SL_MAX_AURAL && (size_t)x < NAURAL)
            a->aural[a->naural++] = (uint8_t)x;
    }
    if (mp_read_u64(&r, &u) != 0 || u > 0xffffffffu || mp_read_cstr(&r, a->id, sizeof a->id) != 0)
        return -1;
    *since_ms = (uint32_t)u;
    return 0;
}

void nas_put_sl_alert_dto(buf *b, const nas_sl_alert *a, int play)
{
    size_t i;
    mp_array(b, 6);
    mp_str(b, a->id);
    mp_array(b, NAS_SL_MAX_LINES);
    for (i = 0; i < NAS_SL_MAX_LINES; i++)
        mp_str(b, a->lines[i]);
    mp_array(b, a->aid[1][0] ? 2u : 1u);
    mp_str(b, a->aid[0]);
    if (a->aid[1][0])
        mp_str(b, a->aid[1]);
    mp_array(b, (uint32_t)a->nrwys);
    for (i = 0; i < a->nrwys; i++)
        mp_str(b, a->rwys[i]);
    mp_array(b, (uint32_t)a->naural);
    for (i = 0; i < a->naural; i++)
        mp_str(b, a->aural[i] < NAURAL ? AURAL[a->aural[i]] : "Warning");
    mp_bool(b, play);
}

void nas_put_sl_holds_rec(buf *b, const nas_sl_airport *ap, const uint8_t *active)
{
    size_t i, n = 0;
    for (i = 0; i < ap->nbar; i++)
        n += active[i] != 0;
    mp_array(b, 2);
    mp_int(b, REC_VERSION);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < ap->nbar; i++)
        if (active[i])
            mp_str(b, ap->bar[i].id);
}

int nas_read_sl_holds_rec(slice v, const nas_sl_airport *ap, uint8_t *active)
{
    mp_reader r;
    uint32_t n, k, i;
    int64_t x;
    size_t j;
    if (ap->nbar)
        memset(active, 0, ap->nbar);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 2 || mp_read_int(&r, 0, 255, &x) != 0 || x != REC_VERSION ||
        mp_read_array(&r, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char id[NAS_SL_ID_MAX + 1];
        if (mp_read_cstr(&r, id, sizeof id) != 0)
            return -1;
        for (j = 0; j < ap->nbar; j++)
            if (strcmp(ap->bar[j].id, id) == 0)
                active[j] = 1;
    }
    return 0;
}

void nas_put_sl_bar_dto(buf *b, const nas_sl_bar *bar, int active)
{
    size_t i;
    mp_array(b, 3);
    mp_str(b, bar->id);
    mp_array(b, (uint32_t)bar->npts);
    for (i = 0; i < bar->npts; i++)
        put_geo(b, bar->pts[i]);
    mp_str(b, active ? "Active" : "Suppressed");
}

void nas_put_sl_coast(buf *b, const nas_sl_coast *c)
{
    mp_array(b, 21);
    mp_int(b, REC_VERSION);
    mp_bool(b, c->dropped);
    mp_str(b, c->coast_id);
    mp_uint(b, c->until_ms);
    mp_uint(b, c->target);
    mp_str(b, c->aircraft_id);
    mp_str(b, c->callsign);
    mp_str(b, c->cat);
    mp_str(b, c->type);
    mp_str(b, c->fix);
    mp_str(b, c->sp1);
    mp_str(b, c->sp2);
    mp_int(b, c->voice);
    mp_bool(b, c->has_beacon);
    mp_int(b, c->beacon);
    mp_bool(b, c->has_alt);
    mp_f64(b, c->alt_ft);
    mp_bool(b, c->has_fp);
    mp_f64(b, c->lat);
    mp_f64(b, c->lon);
    mp_f64(b, c->hdg);
}

int nas_read_sl_coast(slice v, nas_sl_coast *c)
{
    mp_reader r;
    uint32_t n, i;
    int64_t x, voice, beacon;
    uint64_t until, target;
    int dropped, hb, ha, hf;
    memset(c, 0, sizeof *c);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 21 || mp_read_int(&r, 0, 255, &x) != 0 || x != REC_VERSION ||
        mp_read_bool(&r, &dropped) != 0 || mp_read_cstr(&r, c->coast_id, sizeof c->coast_id) != 0 ||
        mp_read_u64(&r, &until) != 0 || until > 0xffffffffu || mp_read_u64(&r, &target) != 0 ||
        mp_read_cstr(&r, c->aircraft_id, sizeof c->aircraft_id) != 0 ||
        mp_read_cstr(&r, c->callsign, sizeof c->callsign) != 0 || mp_read_cstr(&r, c->cat, sizeof c->cat) != 0 ||
        mp_read_cstr(&r, c->type, sizeof c->type) != 0 || mp_read_cstr(&r, c->fix, sizeof c->fix) != 0 ||
        mp_read_cstr(&r, c->sp1, sizeof c->sp1) != 0 || mp_read_cstr(&r, c->sp2, sizeof c->sp2) != 0 ||
        mp_read_int(&r, 0, 16, &voice) != 0 || mp_read_bool(&r, &hb) != 0 ||
        mp_read_int(&r, -1, 7777, &beacon) != 0 || mp_read_bool(&r, &ha) != 0 || mp_read_f64(&r, &c->alt_ft) != 0 ||
        mp_read_bool(&r, &hf) != 0 || mp_read_f64(&r, &c->lat) != 0 || mp_read_f64(&r, &c->lon) != 0 ||
        mp_read_f64(&r, &c->hdg) != 0)
        return -1;
    for (i = 21; i < n; i++)
        if (mp_skip(&r) != 0)
            return -1;
    c->dropped = (uint8_t)(dropped != 0);
    c->until_ms = (uint32_t)until;
    c->target = target;
    c->voice = (int)voice;
    c->has_beacon = hb;
    c->beacon = (int)beacon;
    c->has_alt = ha;
    c->has_fp = hf;
    return 0;
}

void nas_sl_coast_id(int (*used)(void *ud, const char *id), void *ud, char out[4])
{
    int i;
    for (i = 1; i <= 999; i++) {
        out[0] = (char)('0' + i / 100);
        out[1] = (char)('0' + i / 10 % 10);
        out[2] = (char)('0' + i % 10);
        out[3] = '\0';
        if (!used(ud, out))
            return;
    }
    out[0] = '\0';
}

void nas_sl_suspend_id(int (*used)(void *ud, const char *id), void *ud, char out[4])
{
    char c;
    for (c = 'A'; c <= 'Z'; c++) {
        out[0] = c;
        out[1] = '\0';
        if (!used(ud, out))
            return;
    }
    out[0] = '\0';
}

size_t nas_sl_suspend_pass(nas_sl_susp *t, size_t n, uint32_t now_ms, uint32_t span_ms)
{
    size_t i, j, k = 0;
    for (i = 0; i < n; i++) {
        t[i].expired = (int32_t)(now_ms - t[i].since_ms) >= (int32_t)span_ms;
        t[i].changed = 0;
        k += t[i].expired;
    }
    for (i = 0; i < n; i++) {
        int dup = 0;
        if (t[i].expired)
            continue;
        for (j = 0; j < i && !dup; j++)
            dup = !t[j].expired && strcmp(t[j].letter, t[i].letter) == 0;
        if (dup) {
            char c;
            for (c = 'A'; c <= 'Z'; c++) {
                int taken = 0;
                for (j = 0; j < n && !taken; j++)
                    taken = j != i && !t[j].expired && t[j].letter[0] == c && t[j].letter[1] == '\0';
                if (!taken)
                    break;
            }
            t[i].letter[0] = c <= 'Z' ? c : '\0';
            t[i].letter[1] = '\0';
            t[i].changed = 1;
            k++;
        }
    }
    return k;
}
