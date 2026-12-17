/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EXIF corners of tower cab images, HTTP and ISO 8601 times, and ARTCC
 * document dates (files.h). No I/O. */
#include "nas/files.h"

#include <stdlib.h>
#include <string.h>

#include "core/json.h"

/* ---- EXIF ------------------------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p; /* the TIFF header */
    size_t n;
    int be;
} tiff;

static unsigned u16(const tiff *t, size_t at)
{
    return t->be ? (unsigned)t->p[at] << 8 | t->p[at + 1] : (unsigned)t->p[at + 1] << 8 | t->p[at];
}

static uint32_t u32(const tiff *t, size_t at)
{
    if (t->be)
        return (uint32_t)t->p[at] << 24 | (uint32_t)t->p[at + 1] << 16 | (uint32_t)t->p[at + 2] << 8 | t->p[at + 3];
    return (uint32_t)t->p[at + 3] << 24 | (uint32_t)t->p[at + 2] << 16 | (uint32_t)t->p[at + 1] << 8 | t->p[at];
}

/* The 12-byte entry of tag in the IFD at off: its offset, or 0. */
static size_t ifd_entry(const tiff *t, size_t off, unsigned tag)
{
    unsigned n, i;
    if (off + 2u > t->n)
        return 0;
    n = u16(t, off);
    for (i = 0; i < n; i++) {
        size_t e = off + 2u + 12u * i;
        if (e + 12u > t->n)
            return 0;
        if (u16(t, e) == tag)
            return e;
    }
    return 0;
}

/* An ASCII ref ("N", "S", "E", "W"): its first character, or 0. */
static char ref_of(const tiff *t, size_t ifd, unsigned tag)
{
    size_t e = ifd_entry(t, ifd, tag);
    if (e == 0 || u16(t, e + 2) != 2 || u32(t, e + 4) < 1u)
        return 0;
    return (char)t->p[e + 8]; /* four bytes or fewer: in the entry */
}

/* Three RATIONALs (degrees, minutes, seconds) as degrees: 0, or -1. */
static int dms_of(const tiff *t, size_t ifd, unsigned tag, double *out)
{
    size_t e = ifd_entry(t, ifd, tag), at;
    double v = 0.0, scale = 1.0;
    int i;
    if (e == 0 || u16(t, e + 2) != 5 || u32(t, e + 4) != 3u)
        return -1;
    at = u32(t, e + 8);
    if (at + 24u > t->n || at + 24u < at)
        return -1;
    for (i = 0; i < 3; i++, scale *= 60.0) {
        uint32_t num = u32(t, at + 8u * (size_t)i), den = u32(t, at + 8u * (size_t)i + 4u);
        if (den != 0)
            v += (double)num / (double)den / scale;
    }
    *out = v;
    return 0;
}

static int corner(const tiff *t, size_t gps, unsigned lat_tag, unsigned lon_tag, nas_geo *out)
{
    char lr = ref_of(t, gps, lat_tag - 1u), or_ = ref_of(t, gps, lon_tag - 1u);
    double lat, lon;
    if (lr == 0 || or_ == 0 || dms_of(t, gps, lat_tag, &lat) != 0 || dms_of(t, gps, lon_tag, &lon) != 0)
        return -1;
    out->lat = lr == 'S' ? -lat : lat;
    out->lon = or_ == 'W' ? -lon : lon;
    return 0;
}

int nas_cab_corners(const uint8_t *p, size_t n, nas_geo *bottom_left, nas_geo *top_right)
{
    size_t at = 2;
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8)
        return -1;
    while (at + 4u <= n && p[at] == 0xFF) {
        unsigned marker = p[at + 1];
        size_t len = (size_t)p[at + 2] << 8 | p[at + 3];
        if (marker == 0xD9 || marker == 0xDA || len < 2 || at + 2u + len > n)
            return -1; /* the image data: no EXIF before it */
        if (marker == 0xE1 && len >= 16 && memcmp(p + at + 4, "Exif\0\0", 6) == 0) {
            tiff t;
            size_t e;
            uint32_t ifd0, gps;
            t.p = p + at + 10;
            t.n = len - 8u;
            if (memcmp(t.p, "II*\0", 4) == 0)
                t.be = 0;
            else if (memcmp(t.p, "MM\0*", 4) == 0)
                t.be = 1;
            else
                return -1;
            ifd0 = u32(&t, 4);
            if ((e = ifd_entry(&t, ifd0, 0x8825)) == 0)
                return -1;
            gps = u32(&t, e + 8);
            if (corner(&t, gps, 2, 4, bottom_left) != 0 || corner(&t, gps, 0x14, 0x16, top_right) != 0)
                return -1;
            return 0;
        }
        at += 2u + len;
    }
    return -1;
}

/* ---- times ----------------------------------------------------------------------------------- */

/* Days since 1970-01-01 of a civil date (proleptic Gregorian). */
static long long days_of(long long y, unsigned m, unsigned d)
{
    long long era;
    unsigned yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153u * (m > 2 ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (long long)doe - 719468;
}

static void civil_of(long long z, long long *y, unsigned *m, unsigned *d)
{
    long long era;
    unsigned doe, yoe, doy, mp;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    mp = (5u * doy + 2u) / 153u;
    *d = doy - (153u * mp + 2u) / 5u + 1u;
    *m = mp < 10 ? mp + 3u : mp - 9u;
    *y = (long long)yoe + era * 400 + (*m <= 2);
}

static int digits(const char *s, size_t n, size_t at, size_t k, unsigned *out)
{
    unsigned v = 0;
    size_t i;
    if (at + k > n)
        return -1;
    for (i = 0; i < k; i++) {
        if (s[at + i] < '0' || s[at + i] > '9')
            return -1;
        v = v * 10u + (unsigned)(s[at + i] - '0');
    }
    *out = v;
    return 0;
}

static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
static const char DAYS[] = "ThuFriSatSunMonTueWed"; /* 1970-01-01 was a Thursday */

static int month_of(const char *s, size_t n, size_t at, unsigned *m)
{
    unsigned i;
    if (at + 3u > n)
        return -1;
    for (i = 0; i < 12; i++)
        if (memcmp(s + at, MONTHS + 3u * i, 3) == 0) {
            *m = i + 1u;
            return 0;
        }
    return -1;
}

static int valid(unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned se)
{
    return mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h <= 23 && mi <= 59 && se <= 60;
}

int nas_http_date_parse(const char *s, size_t n, long long *out)
{
    unsigned d, mo, y, h, mi, se;
    size_t at;
    const char *comma = memchr(s, ',', n);
    if (comma == NULL) { /* asctime: "Sun Nov  6 08:49:37 1994" */
        if (n < 24 || month_of(s, n, 4, &mo) != 0 || digits(s, n, 8 + (s[8] == ' '), s[8] == ' ' ? 1 : 2, &d) != 0 ||
            digits(s, n, 11, 2, &h) != 0 || digits(s, n, 14, 2, &mi) != 0 || digits(s, n, 17, 2, &se) != 0 ||
            digits(s, n, 20, 4, &y) != 0)
            return -1;
    } else {
        at = (size_t)(comma - s) + 2u;
        if (digits(s, n, at, 2, &d) != 0)
            return -1;
        if (at + 2u < n && s[at + 2] == '-') { /* RFC 850: "Sunday, 06-Nov-94 08:49:37 GMT" */
            unsigned yy;
            if (month_of(s, n, at + 3u, &mo) != 0 || digits(s, n, at + 7u, 2, &yy) != 0)
                return -1;
            y = yy < 70 ? 2000u + yy : 1900u + yy;
            at += 10;
        } else { /* IMF: "Sun, 06 Nov 1994 08:49:37 GMT" */
            if (month_of(s, n, at + 3u, &mo) != 0 || digits(s, n, at + 7u, 4, &y) != 0)
                return -1;
            at += 12;
        }
        if (digits(s, n, at, 2, &h) != 0 || digits(s, n, at + 3u, 2, &mi) != 0 || digits(s, n, at + 6u, 2, &se) != 0)
            return -1;
    }
    if (!valid(mo, d, h, mi, se))
        return -1;
    *out = days_of((long long)y, mo, d) * 86400 + (long long)h * 3600 + (long long)mi * 60 + (long long)se;
    return 0;
}

static void put2(char *p, unsigned v)
{
    p[0] = (char)('0' + v / 10u % 10u);
    p[1] = (char)('0' + v % 10u);
}

void nas_http_date_put(long long t, char out[30])
{
    long long days = (t >= 0 ? t : t - 86399) / 86400, y;
    unsigned sod = (unsigned)(t - days * 86400), m, d, wd = (unsigned)(((days % 7) + 7) % 7);
    civil_of(days, &y, &m, &d);
    memcpy(out, DAYS + 3u * wd, 3);
    out[3] = ',';
    out[4] = ' ';
    put2(out + 5, d);
    out[7] = ' ';
    memcpy(out + 8, MONTHS + 3u * (m - 1u), 3);
    out[11] = ' ';
    put2(out + 12, (unsigned)(y / 100));
    put2(out + 14, (unsigned)(y % 100));
    out[16] = ' ';
    put2(out + 17, sod / 3600u);
    out[19] = ':';
    put2(out + 20, sod / 60u % 60u);
    out[22] = ':';
    put2(out + 23, sod % 60u);
    memcpy(out + 25, " GMT", 5);
}

int nas_iso_parse(const char *s, size_t n, long long *out)
{
    unsigned y, mo, d, h, mi, se;
    size_t at = 19;
    long long v;
    if (digits(s, n, 0, 4, &y) != 0 || n < 19 || s[4] != '-' || digits(s, n, 5, 2, &mo) != 0 || s[7] != '-' ||
        digits(s, n, 8, 2, &d) != 0 || (s[10] != 'T' && s[10] != 't' && s[10] != ' ') ||
        digits(s, n, 11, 2, &h) != 0 || s[13] != ':' || digits(s, n, 14, 2, &mi) != 0 || s[16] != ':' ||
        digits(s, n, 17, 2, &se) != 0 || !valid(mo, d, h, mi, se))
        return -1;
    v = days_of((long long)y, mo, d) * 86400 + (long long)h * 3600 + (long long)mi * 60 + (long long)se;
    if (at < n && s[at] == '.') /* fractions: whole seconds are enough */
        for (at++; at < n && s[at] >= '0' && s[at] <= '9'; at++)
            ;
    if (at < n && (s[at] == '+' || s[at] == '-')) {
        unsigned oh, om;
        size_t k = at + 3u;
        if (digits(s, n, at + 1u, 2, &oh) != 0)
            return -1;
        if (k < n && s[k] == ':')
            k++;
        if (digits(s, n, k, 2, &om) != 0)
            return -1;
        v -= (s[at] == '+' ? 1 : -1) * ((long long)oh * 3600 + (long long)om * 60);
        at = k + 2u;
    } else if (at < n && (s[at] == 'Z' || s[at] == 'z')) {
        at++;
    }
    if (at != n)
        return -1;
    *out = v;
    return 0;
}

void nas_iso_put(long long t, char out[21])
{
    long long days = (t >= 0 ? t : t - 86399) / 86400, y;
    unsigned sod = (unsigned)(t - days * 86400), m, d;
    civil_of(days, &y, &m, &d);
    put2(out, (unsigned)(y / 100));
    put2(out + 2, (unsigned)(y % 100));
    out[4] = '-';
    put2(out + 5, m);
    out[7] = '-';
    put2(out + 8, d);
    out[10] = 'T';
    put2(out + 11, sod / 3600u);
    out[13] = ':';
    put2(out + 14, sod / 60u % 60u);
    out[16] = ':';
    put2(out + 17, sod % 60u);
    out[19] = 'Z';
    out[20] = '\0';
}

/* ---- ARTCC document dates ------------------------------------------------------------------- */

typedef struct {
    size_t at, end; /* bytes of the document replaced (end == at: inserted) */
    char text[64];
} edit;

static int by_at(const void *x, const void *y)
{
    const edit *a = x, *b = y;
    return a->at < b->at ? -1 : a->at > b->at;
}

/* A string value's time: 1 parsed, 0 not a time (or not a string). */
static int time_of(const json_tok *t, long long *v)
{
    return t->kind == JSON_STRING && nas_iso_parse(t->raw.p, t->raw.n, v) == 0;
}

/* Replace the value token v (with its quotes when a string) by t's date. */
static void replace(edit *e, const char *doc, const json_tok *v, long long t)
{
    size_t q = v->kind == JSON_STRING ? 1u : 0u;
    e->at = (size_t)(v->raw.p - doc) - q;
    e->end = (size_t)(v->raw.p - doc) + v->raw.n + q;
    e->text[0] = '"';
    nas_iso_put(t, e->text + 1);
    e->text[21] = '"';
    e->text[22] = '\0';
}

int nas_doc_stamp(const char *doc, size_t n, const nas_doc_times *tm, buf *out, long long *updated)
{
    size_t ntok = n / 2u + 64u, ne = 0, i, at = 0;
    json_tok *t = malloc(ntok * sizeof *t);
    edit *ed = NULL;
    long long top = 0, latest;
    int k, ui, ai, vi, have_top;
    if (updated != NULL)
        *updated = 0;
    if (t == NULL || (k = json_parse(slice_make(doc, n), t, (int)ntok)) <= 0 || t[0].kind != JSON_OBJECT ||
        (ui = json_get(t, 0, "lastUpdatedAt")) < 0) {
        free(t);
        buf_put(out, doc, n);
        return -1;
    }
    vi = json_get(t, 0, "videoMaps");
    ai = json_get(t, 0, "aliasesLastUpdatedAt");
    ed = calloc((vi >= 0 && t[vi].kind == JSON_ARRAY ? (size_t)t[vi].size : 0u) + 3u, sizeof *ed);
    if (ed == NULL) {
        free(t);
        buf_put(out, doc, n);
        return -1;
    }
    have_top = time_of(&t[ui], &top);
    latest = have_top ? top : 0;
    if (tm->doc_s > latest)
        latest = tm->doc_s;
    /* the aliases file */
    if (tm->aliases_s > 0) {
        long long a = 0;
        if (tm->aliases_s > latest)
            latest = tm->aliases_s;
        if (ai >= 0 && t[ai].kind == JSON_STRING) {
            if (!time_of(&t[ai], &a) || tm->aliases_s > a)
                replace(&ed[ne++], doc, &t[ai], tm->aliases_s);
        } else if (ai >= 0) { /* null */
            replace(&ed[ne++], doc, &t[ai], tm->aliases_s);
        } else { /* absent: first in the object */
            edit *e = &ed[ne++];
            e->at = e->end = (size_t)(t[0].raw.p - doc) + 1u;
            memcpy(e->text, "\"aliasesLastUpdatedAt\":\"", 24);
            nas_iso_put(tm->aliases_s, e->text + 24);
            memcpy(e->text + 44, "\",", 3);
        }
    }
    /* video maps */
    if (vi >= 0 && t[vi].kind == JSON_ARRAY) {
        int el;
        for (el = vi + 1; el < t[vi].end; el = t[el].end) {
            int id = t[el].kind == JSON_OBJECT ? json_get(t, el, "id") : -1;
            int lu = t[el].kind == JSON_OBJECT ? json_get(t, el, "lastUpdatedAt") : -1;
            long long v = 0;
            size_t m;
            if (id < 0 || lu < 0 || t[id].kind != JSON_STRING)
                continue;
            for (m = 0; m < tm->nmaps; m++)
                if (strlen(tm->maps[m]) == t[id].raw.n && memcmp(tm->maps[m], t[id].raw.p, t[id].raw.n) == 0)
                    break;
            if (m == tm->nmaps)
                continue;
            if (tm->maps_s[m] > latest)
                latest = tm->maps_s[m];
            if (!time_of(&t[lu], &v) || tm->maps_s[m] > v)
                replace(&ed[ne++], doc, &t[lu], tm->maps_s[m]);
        }
    }
    if ((!have_top && latest > 0) || (have_top && latest > top))
        replace(&ed[ne++], doc, &t[ui], latest);
    else
        latest = top;
    qsort(ed, ne, sizeof *ed, by_at);
    for (i = 0; i < ne; i++) {
        buf_put(out, doc + at, ed[i].at - at);
        buf_puts(out, ed[i].text);
        at = ed[i].end;
    }
    buf_put(out, doc + at, n - at);
    if (updated != NULL)
        *updated = latest;
    free(ed);
    free(t);
    return 0;
}
