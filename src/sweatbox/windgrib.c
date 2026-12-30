/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Winds out of GRIB edition 2: see windgrib.h. */
#include "sweatbox/windgrib.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- bytes and bits ------------------------------------------------------------------ */

static uint32_t be(const unsigned char *p, unsigned n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | *p++;
    return v;
}

/* The first bit is the sign, the others are the number. */
static int64_t with_sign(uint32_t v, unsigned bits)
{
    uint32_t top = (uint32_t)1 << (bits - 1u);
    return (v & top) ? -(int64_t)(v & (top - 1u)) : (int64_t)v;
}

static double ieee32(const unsigned char *p)
{
    uint32_t v = be(p, 4);
    float f;
    memcpy(&f, &v, sizeof f);
    return (double)f;
}

typedef struct {
    const unsigned char *p;
    size_t n;                /* bytes */
    uint64_t at;             /* bits */
    int bad;                 /* there were not so many */
} bits;

static uint32_t take(bits *b, unsigned n)
{
    uint64_t v = 0;
    size_t i = (size_t)(b->at / 8u);
    unsigned skip = (unsigned)(b->at % 8u), k, bytes = (skip + n + 7u) / 8u;
    if (n == 0)
        return 0;
    if (b->bad || i + bytes > b->n) {
        b->bad = 1;
        return 0;
    }
    for (k = 0; k < bytes; k++)
        v = v << 8 | b->p[i + k];
    b->at += n;
    return (uint32_t)(v >> (bytes * 8u - skip - n) & (((uint64_t)1 << n) - 1u));
}

static void to_byte(bits *b) { b->at = (b->at + 7u) / 8u * 8u; }

/* ---- a field ------------------------------------------------------------------------------ */

typedef struct {
    uint32_t ni, nj;         /* along a parallel; parallels */
    double lat0, dlat, lon0, dlon;
} world;

typedef struct {             /* section 5 */
    const unsigned char *p;
    size_t n;
    uint32_t count;
    unsigned kind;           /* its template: 0, 2, 3 */
    double ref, scale;
    unsigned width;
} packing;

/* Section 3: a grid around the whole world. */
static int read_world(const unsigned char *p, size_t n, world *g)
{
    double lat1, lon1;
    unsigned mode;
    if (n < 72u)
        return SBX_GRIB_DAMAGED;
    if (p[5] != 0 || p[10] != 0 || be(p + 12, 2) != 0) /* another kind of grid, or one with rows of its own */
        return SBX_GRIB_REGION;
    g->ni = be(p + 30, 4);
    g->nj = be(p + 34, 4);
    if (be(p + 38, 4) != 0) /* angles in other parts of a degree than millionths */
        return SBX_GRIB_REGION;
    g->lat0 = (double)with_sign(be(p + 46, 4), 32) * 1e-6;
    g->lon0 = (double)with_sign(be(p + 50, 4), 32) * 1e-6;
    lat1 = (double)with_sign(be(p + 55, 4), 32) * 1e-6;
    lon1 = (double)with_sign(be(p + 59, 4), 32) * 1e-6;
    mode = p[71];
    if (g->ni < 4u || g->nj < 3u || g->ni > SBX_GRIB_POINTS_MAX || g->nj > SBX_GRIB_POINTS_MAX || (uint64_t)g->ni * g->nj > SBX_GRIB_POINTS_MAX)
        return SBX_GRIB_REGION;
    if ((mode & 0xbfu) != 0) /* row by row, all eastwards */
        return SBX_GRIB_REGION;
    if (lon1 <= g->lon0)
        lon1 += 360.0;
    g->dlat = (lat1 - g->lat0) / (double)(g->nj - 1u);
    g->dlon = (lon1 - g->lon0) / (double)(g->ni - 1u);
    if (!(fabs(g->lat0) > 89.99 && fabs(g->lat0) < 90.01) || !(fabs(lat1 + g->lat0) < 0.01) || !(fabs(g->dlon * (double)g->ni - 360.0) < 0.01))
        return SBX_GRIB_REGION;
    return SBX_GRIB_OK;
}

static int read_packing(const unsigned char *p, size_t n, packing *k)
{
    int64_t e, d;
    if (n < 21u)
        return SBX_GRIB_DAMAGED;
    k->p = p;
    k->n = n;
    k->count = be(p + 5, 4);
    k->kind = (unsigned)be(p + 9, 2);
    if (k->kind != 0 && k->kind != 2u && k->kind != 3u)
        return SBX_GRIB_PACKING;
    k->ref = ieee32(p + 11);
    e = with_sign(be(p + 15, 2), 16);
    d = with_sign(be(p + 17, 2), 16);
    k->width = p[19];
    if (!(k->ref > -1e12 && k->ref < 1e12) || e < -100 || e > 100 || d < -30 || d > 30 || k->width > 32u)
        return SBX_GRIB_DAMAGED;
    k->ref *= pow(10.0, (double)-d);
    k->scale = pow(2.0, (double)e) * pow(10.0, (double)-d);
    if (k->kind != 0 && n < (k->kind == 3u ? 49u : 47u))
        return SBX_GRIB_DAMAGED;
    if (k->kind != 0 && p[22] != 0) /* some values are missing: a wind never is */
        return SBX_GRIB_PACKING;
    return SBX_GRIB_OK;
}

/* Section 7 with groups: the numbers of a group have as many bits as they need, and are above the group's lowest. Then, with
 * template 5.3, they are differences from the one before, or of such differences. */
static int in_groups(const packing *k, const unsigned char *p, size_t n, uint32_t *v)
{
    const unsigned char *q = k->p;
    uint32_t groups = be(q + 31, 4), width_ref = q[35], length_ref = be(q + 37, 4), last = be(q + 42, 4), i, at = 0;
    unsigned width_bits = q[36], step = q[41], length_bits = q[46], order = k->kind == 3u ? q[47] : 0, octets = k->kind == 3u ? q[48] : 0;
    uint32_t first[2] = {0, 0}, least = 0;
    bits ref, wid, len, val;
    uint64_t skip;
    if (groups == 0 || groups > k->count || width_bits > 32u || length_bits > 32u || order > 2u || octets > 4u || (order > 0 && octets == 0))
        return SBX_GRIB_DAMAGED;
    if (k->count < order)
        return SBX_GRIB_DAMAGED;
    memset(&ref, 0, sizeof ref);
    ref.p = p;
    ref.n = n;
    for (i = 0; i < order; i++)
        first[i] = take(&ref, octets * 8u);
    if (order > 0)
        least = (uint32_t)with_sign(take(&ref, octets * 8u), octets * 8u);
    /* three lists, one after the other, each from a whole byte on, and then the values: all read side by side */
    wid = ref;
    wid.at += (uint64_t)groups * k->width;
    to_byte(&wid);
    len = wid;
    len.at += (uint64_t)groups * width_bits;
    to_byte(&len);
    val = len;
    val.at += (uint64_t)groups * length_bits;
    to_byte(&val);
    for (i = 0; i < groups; i++) {
        uint32_t base = take(&ref, k->width), w = width_ref + take(&wid, width_bits), l;
        skip = length_ref + (uint64_t)take(&len, length_bits) * step;
        l = i + 1u == groups ? last : skip > k->count ? k->count + 1u : (uint32_t)skip;
        if (ref.bad || wid.bad || len.bad || w > 32u || l > k->count - at)
            return SBX_GRIB_DAMAGED;
        while (l-- > 0)
            v[at++] = base + take(&val, w); /* modulo 2^32: so are the differences */
        if (val.bad)
            return SBX_GRIB_DAMAGED;
    }
    if (at != k->count)
        return SBX_GRIB_DAMAGED;
    if (order == 1u) {
        v[0] = first[0];
        for (i = 1; i < at; i++)
            v[i] += least + v[i - 1u];
    } else if (order == 2u) {
        v[0] = first[0];
        v[1] = first[1];
        for (i = 2; i < at; i++)
            v[i] += least + 2u * v[i - 1u] - v[i - 2u];
    }
    return SBX_GRIB_OK;
}

static int unpack(const packing *k, const unsigned char *p, size_t n, uint32_t *v)
{
    bits b;
    uint32_t i;
    if (k->kind != 0)
        return in_groups(k, p, n, v);
    memset(&b, 0, sizeof b);
    b.p = p;
    b.n = n;
    for (i = 0; i < k->count; i++)
        v[i] = take(&b, k->width);
    return b.bad ? SBX_GRIB_DAMAGED : SBX_GRIB_OK;
}

/* The field at the points of our grid. less: what is taken off (temperatures are in kelvin). */
static void resample(const world *g, const packing *k, const uint32_t *v, double less, unsigned level, int what, sbx_windgrid *out)
{
    unsigned i, j;
    for (i = 0; i < SBX_WG_LATS; i++) {
        double y = ((double)i * SBX_WG_DEG - 90.0 - g->lat0) / g->dlat, fy;
        uint32_t r;
        y = y > 0.0 ? y : 0.0;
        r = (uint32_t)(y + 1e-6);
        if (r > g->nj - 2u)
            r = g->nj - 2u;
        fy = y - (double)r;
        for (j = 0; j < SBX_WG_LONS; j++) {
            double x = fmod((double)j * SBX_WG_DEG - g->lon0 + 720.0, 360.0) / g->dlon, fx, a, b;
            uint32_t c = (uint32_t)(x + 1e-6), d;
            fx = x - (double)c;
            c %= g->ni;
            d = (c + 1u) % g->ni;
#define AT(row, col) (k->ref + (double)v[(size_t)(row) * g->ni + (col)] * k->scale)
            a = AT(r, c) + (AT(r, d) - AT(r, c)) * fx;
            b = AT(r + 1u, c) + (AT(r + 1u, d) - AT(r + 1u, c)) * fx;
#undef AT
            sbx_windgrid_set(out, level, what, i, j, a + (b - a) * fy - less);
        }
    }
}

/* ---- the file ------------------------------------------------------------------------------------ */

/* Days since 1970 of a date of the calendar that is used everywhere now. */
static int64_t days(int64_t y, unsigned m, unsigned d)
{
    int64_t era, yoe, doy;
    y -= m <= 2u;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (int64_t)((153u * (m + (m > 2u ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u);
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

/* Section 1: when the forecast was made. */
static int read_time(const unsigned char *p, size_t n, int64_t *t)
{
    if (n < 21u || p[14] < 1u || p[14] > 12u || p[15] < 1u || p[15] > 31u || p[16] > 23u || p[17] > 59u || p[18] > 60u)
        return SBX_GRIB_DAMAGED;
    *t = days((int64_t)be(p + 12, 2), p[14], p[15]) * 86400 + p[16] * 3600 + p[17] * 60 + p[18];
    return SBX_GRIB_OK;
}

typedef struct {
    int level, what;         /* -1: it is not one of ours */
    int64_t ahead;           /* seconds after the forecast was made */
} product;

/* Section 4. */
static int read_product(const unsigned char *p, size_t n, unsigned discipline, product *x)
{
    static const struct {
        unsigned char code;
        int32_t s;
    } units[] = {{0, 60}, {1, 3600}, {2, 86400}, {10, 10800}, {11, 21600}, {12, 43200}, {13, 1}};
    unsigned i, scale;
    uint32_t ahead;
    double pa;
    x->level = x->what = -1;
    x->ahead = 0;
    if (n < 9u)
        return SBX_GRIB_DAMAGED;
    if (be(p + 7, 2) > 1u) /* 4.0 and 4.1: at a point in time */
        return SBX_GRIB_OK;
    if (n < 34u)
        return SBX_GRIB_DAMAGED;
    if (discipline != 0 || p[22] != 100u)
        return SBX_GRIB_OK;
    if (p[9] == 2u && (p[10] == 2u || p[10] == 3u))
        x->what = p[10] == 2u ? SBX_WG_U : SBX_WG_V;
    else if (p[9] == 0 && p[10] == 0)
        x->what = SBX_WG_T;
    scale = p[23];
    pa = scale <= 9u ? (double)be(p + 24, 4) / pow(10.0, (double)scale) : (scale & 0x80u) && scale <= 0x84u ? (double)be(p + 24, 4) * pow(10.0, (double)(scale & 0x7fu)) : 0.0;
    for (i = 0; i < SBX_WG_LEVELS; i++)
        if (fabs(pa - sbx_wg_hpa[i] * 100.0) < 0.5)
            x->level = (int)i;
    ahead = be(p + 18, 4);
    for (i = 0; i < sizeof units / sizeof units[0]; i++)
        if (units[i].code == p[17] && ahead <= 100000000u)
            x->ahead = (int64_t)ahead * units[i].s;
    return SBX_GRIB_OK;
}

typedef struct {
    sbx_windgrid *out;
    unsigned have[SBX_WG_WHAT];
    unsigned fields;
    int64_t valid;
    uint32_t *v;             /* room to unpack in */
    size_t room;
} reading;

static int read_field(reading *r, const world *g, const product *x, const packing *k, int64_t valid, const unsigned char *p, size_t n)
{
    int rc;
    if (r->fields++ >= SBX_GRIB_FIELDS_MAX || k->count != g->ni * g->nj)
        return SBX_GRIB_DAMAGED;
    if (r->out == NULL) {
        r->out = sbx_windgrid_new(valid);
        r->valid = valid;
        if (r->out == NULL)
            return SBX_GRIB_MEMORY;
        sbx_windgrid_set_made(r->out, valid - x->ahead);
    } else if (r->valid != valid)
        return SBX_GRIB_TIMES;
    if (r->room < k->count) {
        free(r->v);
        r->room = 0;
        r->v = malloc((size_t)k->count * sizeof *r->v);
        if (r->v == NULL)
            return SBX_GRIB_MEMORY;
        r->room = k->count;
    }
    rc = unpack(k, p, n, r->v);
    if (rc != SBX_GRIB_OK)
        return rc;
    resample(g, k, r->v, x->what == SBX_WG_T ? 273.15 : 0.0, (unsigned)x->level, x->what, r->out);
    r->have[x->what] |= 1u << x->level;
    return SBX_GRIB_OK;
}

/* One message: sections until "7777"; those from 2 on can come again, for another field. */
static int read_message(reading *r, const unsigned char *p, size_t n)
{
    unsigned discipline = p[6], seen = 0;
    size_t at = 16;
    int64_t made = 0;
    int grid = SBX_GRIB_DAMAGED, pack = SBX_GRIB_DAMAGED, rc;
    world g;
    packing k;
    product x;
    memset(&g, 0, sizeof g);
    memset(&k, 0, sizeof k);
    x.level = x.what = -1;
    x.ahead = 0;
    for (;;) {
        const unsigned char *s = p + at;
        size_t len;
        if (n - at < 4u)
            return SBX_GRIB_DAMAGED;
        if (memcmp(s, "7777", 4) == 0)
            return SBX_GRIB_OK;
        len = n - at < 5u ? 0 : be(s, 4);
        if (len < 5u || len > n - at)
            return SBX_GRIB_DAMAGED;
        rc = SBX_GRIB_OK;
        switch (s[4]) {
        case 1: rc = read_time(s, len, &made); break;
        case 3: grid = read_world(s, len, &g); break;    /* told only when a field of ours has it */
        case 4: rc = read_product(s, len, discipline, &x); break;
        case 5: pack = read_packing(s, len, &k); break;
        case 6:
            if (len < 6u)
                return SBX_GRIB_DAMAGED;
            if (s[5] != 255u && pack == SBX_GRIB_OK)     /* a map of which points are there: all have to be */
                pack = SBX_GRIB_PACKING;
            break;
        case 7:
            if (x.level < 0 || x.what < 0)
                break;
            if ((seen & 1u << 1) == 0)
                return SBX_GRIB_DAMAGED;
            rc = grid != SBX_GRIB_OK ? grid : pack != SBX_GRIB_OK ? pack : read_field(r, &g, &x, &k, made + x.ahead, s + 5, len - 5u);
            break;
        default: break;
        }
        if (rc != SBX_GRIB_OK)
            return rc;
        seen |= s[4] < 8u ? 1u << s[4] : 0;
        at += len;
    }
}

int sbx_grib_winds(slice file, sbx_windgrid **out)
{
    const unsigned char *p = (const unsigned char *)file.p;
    size_t at = 0;
    int rc = SBX_GRIB_OK;
    reading r;
    memset(&r, 0, sizeof r);
    *out = NULL;
    while (rc == SBX_GRIB_OK && at < file.n) {
        const unsigned char *m = p + at;
        uint64_t len;
        if (file.n - at < 20u || memcmp(m, "GRIB", 4) != 0 || m[7] != 2u) {
            rc = SBX_GRIB_NOT;
            break;
        }
        len = (uint64_t)be(m + 8, 4) << 32 | be(m + 12, 4);
        if (len < 20u || len > file.n - at) {
            rc = SBX_GRIB_NOT;
            break;
        }
        rc = read_message(&r, m, (size_t)len);
        at += (size_t)len;
    }
    free(r.v);
    if (rc == SBX_GRIB_OK && file.n == 0)
        rc = SBX_GRIB_NOT;
    if (rc == SBX_GRIB_OK && (r.out == NULL || sbx_windgrid_finish(r.out, r.have) != 0))
        rc = SBX_GRIB_NO_WIND;
    if (rc != SBX_GRIB_OK) {
        sbx_windgrid_drop(r.out);
        return rc;
    }
    *out = r.out;
    return SBX_GRIB_OK;
}

/* ---- the index ---------------------------------------------------------------------------------------- */

/* The next field of a line that has ':' between them. */
static slice part(slice *line)
{
    const char *c = line->n > 0 ? memchr(line->p, ':', line->n) : NULL;
    size_t n = c != NULL ? (size_t)(c - line->p) : line->n;
    slice s = slice_make(line->p, n);
    *line = slice_drop(*line, c != NULL ? n + 1u : n);
    return s;
}

static int wanted(slice what, slice level)
{
    int hpa;
    unsigned i;
    if (!slice_eq_cstr(what, "UGRD") && !slice_eq_cstr(what, "VGRD") && !slice_eq_cstr(what, "TMP"))
        return 0;
    if (level.n < 4u || memcmp(level.p + level.n - 3u, " mb", 3) != 0 || slice_to_int(slice_make(level.p, level.n - 3u), 1, 2000, &hpa) != 0)
        return 0;
    for (i = 0; i < SBX_WG_LEVELS; i++)
        if (sbx_wg_hpa[i] == hpa)
            return 1;
    return 0;
}

size_t sbx_grib_pieces(slice index, sbx_grib_piece out[SBX_GRIB_PIECES_MAX])
{
    size_t n = 0;
    uint64_t from, was = 0;
    int open = 0; /* the last piece goes on until the next line says where that begins */
    while (index.n > 0) {
        const char *nl = memchr(index.p, '\n', index.n);
        size_t len = nl != NULL ? (size_t)(nl - index.p) : index.n;
        slice line = slice_make(index.p, len), at, what, level;
        index = slice_drop(index, nl != NULL ? len + 1u : len);
        (void)part(&line);
        at = part(&line);
        (void)part(&line);
        what = part(&line);
        level = part(&line);
        if (slice_to_u64(at, 10, &from) != 0 || from < was)
            return 0;
        if (from == was && n > 0 && open)
            continue; /* the second field of one message */
        was = from;
        if (wanted(what, level)) {
            if (open)
                continue;
            if (n == SBX_GRIB_PIECES_MAX)
                return 0;
            out[n].from = from;
            out[n++].to = UINT64_MAX;
            open = 1;
        } else if (open) {
            out[n - 1u].to = from - 1u;
            open = 0;
        }
    }
    return n;
}
