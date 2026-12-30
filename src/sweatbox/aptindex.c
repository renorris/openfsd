/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The index of an apt.dat (aptdat.h): which airports are in it, and where. */
#include "sweatbox/aptdat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptname.h"
#include "sweatbox/aptrow.h"
#include "sweatbox/text.h"

#define MAX_ENTRIES 200000u  /* there are 39,000 in the world's file */
#define LINE_KEEP 512u       /* of a row; none of those looked at here is longer */

typedef struct {
    const char *code;
    uint32_t i;
    uint8_t rank;            /* 0 ICAO, 1 id, 2 FAA */
} ident;

struct aptdat_index {
    aptdat_entry *e;
    size_t n, cap;
    ident *by;               /* all identifiers, sorted */
    size_t nby;
    /* while it is read */
    uint64_t fed;
    uint64_t line_at;        /* where the row began */
    char line[LINE_KEEP];
    size_t len;
    int open;                /* the last entry is not at its end yet */
    int have_place;          /* 1 a runway's, 2 the datum */
    char lat_text[24];       /* the datum's latitude, and its length */
    size_t lat;
    int full, done;
};

aptdat_index *aptdat_index_new(void) { return calloc(1, sizeof(aptdat_index)); }

void aptdat_index_free(aptdat_index *x)
{
    if (x == NULL)
        return;
    free(x->e);
    free(x->by);
    free(x);
}

uint64_t aptdat_index_fed(const aptdat_index *x) { return x->fed; }

static void close_entry(aptdat_index *x, uint64_t at)
{
    if (x->open)
        x->e[x->n - 1u].len = at - x->e[x->n - 1u].off;
    x->open = 0;
}

static void place(aptdat_index *x, slice lat, slice lon, int rank)
{
    aptdat_entry *e = &x->e[x->n - 1u];
    sbx_pt p;
    if (x->have_place >= rank || aptrow_point(lat, lon, &p) != 0)
        return;
    e->lat = (float)p.lat;
    e->lon = (float)p.lon;
    x->have_place = rank;
}

static void more(uint16_t *v)
{
    if (*v < 65535u)
        (*v)++;
}

static int put_entry(aptdat_index *x, const aptdat_entry *a)
{
    if (x->n == x->cap) {
        size_t c = x->cap ? 2u * x->cap : 1024u;
        aptdat_entry *e = realloc(x->e, c * sizeof *e);
        if (e == NULL)
            return -1;
        x->e = e;
        x->cap = c;
    }
    x->e[x->n++] = *a;
    return 0;
}

int aptdat_index_add(aptdat_index *x, const aptdat_entry *e)
{
    if (x->n >= MAX_ENTRIES || x->done)
        return -1;
    return put_entry(x, e);
}

/* One row, without its end. 0 or -1 (no memory). */
static int row(aptdat_index *x, slice s)
{
    slice w[12];
    aptdat_entry *e;
    int code = aptrow_code(&s);
    size_t n;
    switch (code) {
    case 1: case 16: case 17: {
        aptdat_entry a;
        if (aptrow_header(code, s, &a) != 0)
            return 0;
        close_entry(x, x->line_at);
        if (x->n >= MAX_ENTRIES) {
            x->full = 1;
            return 0;
        }
        a.off = x->line_at;
        if (put_entry(x, &a) != 0)
            return -1;
        x->open = 1;
        x->have_place = 0;
        x->lat = 0;
        return 0;
    }
    case 99:
        close_entry(x, x->line_at);
        return 0;
    default:
        break;
    }
    if (!x->open)
        return 0;
    e = &x->e[x->n - 1u];
    switch (code) {
    case 14: /* not a tower: a place to look from */
        break;
    case 54: case 1054:
        e->towered = 1;
        break;
    case 100:
        more(&e->runways);
        n = aptrow_words(s, w, 11);
        if (n >= 10)
            place(x, w[8], w[9], 1);
        break;
    case 101:
        more(&e->runways);
        n = aptrow_words(s, w, 6);
        if (n >= 5)
            place(x, w[3], w[4], 1);
        break;
    case 102:
        n = aptrow_words(s, w, 4);
        if (n >= 3)
            place(x, w[1], w[2], 1);
        break;
    case 15: case 1300:
        more(&e->ramps);
        break;
    case 1202:
        more(&e->taxi_edges);
        break;
    case 1302:
        aptrow_meta(s, e);
        if (aptrow_words(s, w, 2) < 2)
            break;
        /* the datum is two rows, the latitude first */
        if (slice_eq_cstr(w[0], "datum_lat")) {
            x->lat = w[1].n < sizeof x->lat_text ? w[1].n : 0;
            memcpy(x->lat_text, w[1].p, x->lat);
        } else if (slice_eq_cstr(w[0], "datum_lon")) {
            place(x, slice_make(x->lat_text, x->lat), w[1], 2);
        }
        break;
    default:
        break;
    }
    return 0;
}

int aptdat_index_feed(aptdat_index *x, const char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t from = i;
        while (i < n && p[i] != '\n' && p[i] != '\r')
            i++;
        if (i == n || x->len > 0) { /* a row in more than one piece */
            size_t k = i - from, room = LINE_KEEP - x->len;
            if (k > room)
                k = room;
            memcpy(x->line + x->len, p + from, k);
            x->len += k;
        }
        if (i < n) {
            /* the same of a row, whether it comes in one piece or in several */
            size_t k = i - from < LINE_KEEP ? i - from : LINE_KEEP;
            slice s = x->len > 0 ? slice_make(x->line, x->len) : slice_make(p + from, k);
            if (s.n > 0 && row(x, s) != 0)
                return -1;
            x->len = 0;
            i++;
            x->line_at = x->fed + i;
        }
    }
    x->fed += n;
    return 0;
}

/* ---- finding ------------------------------------------------------------------ */

static int by_code(const void *a, const void *b)
{
    const ident *x = a, *y = b;
    int c = sbxt_icmp(x->code, y->code);
    if (c != 0)
        return c;
    if (x->rank != y->rank)
        return x->rank < y->rank ? -1 : 1;
    return (x->i > y->i) - (x->i < y->i);
}

static const char *code_of(const aptdat_entry *e) { return e->icao[0] != '\0' ? e->icao : e->id; }

static int by_name(const void *a, const void *b)
{
    const aptdat_entry *x = a, *y = b;
    int c = sbxt_icmp(code_of(x), code_of(y));
    return c != 0 ? c : (x->off > y->off) - (x->off < y->off);
}

static int make_idents(aptdat_index *x)
{
    size_t i, k;
    x->by = malloc((3u * x->n + 1u) * sizeof *x->by);
    if (x->by == NULL)
        return -1;
    x->nby = 0;
    for (i = 0; i < x->n; i++) {
        const char *const code[3] = {x->e[i].icao, x->e[i].id, x->e[i].faa};
        for (k = 0; k < 3; k++) {
            if (code[k][0] == '\0' || (k > 0 && strcmp(code[k], code[k - 1u]) == 0))
                continue;
            x->by[x->nby].code = code[k];
            x->by[x->nby].i = (uint32_t)i;
            x->by[x->nby++].rank = (uint8_t)k;
        }
    }
    if (x->nby > 0)
        qsort(x->by, x->nby, sizeof *x->by, by_code);
    return 0;
}

int aptdat_index_done(aptdat_index *x)
{
    if (x->done)
        return x->n > 0 ? 0 : -1;
    if (x->len > 0 && row(x, slice_make(x->line, x->len)) != 0)
        return -1;
    close_entry(x, x->fed);
    x->len = 0;
    x->done = 1;
    if (x->full || x->n == 0)
        return -1;
    qsort(x->e, x->n, sizeof *x->e, by_name);
    return make_idents(x);
}

size_t aptdat_index_count(const aptdat_index *x) { return x->n; }
const aptdat_entry *aptdat_index_at(const aptdat_index *x, size_t i) { return i < x->n ? &x->e[i] : NULL; }

/* The first identifier that is not before the code. */
static size_t lower(const aptdat_index *x, const char *code)
{
    size_t lo = 0, hi = x->nby;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (sbxt_icmp(x->by[mid].code, code) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

const aptdat_entry *aptdat_index_find(const aptdat_index *x, const char *id)
{
    size_t i, best;
    if (x->by == NULL)
        return NULL;
    best = x->nby;
    for (i = lower(x, id); i < x->nby && sbxt_icmp(x->by[i].code, id) == 0; i++)
        if (best == x->nby || x->by[i].rank < x->by[best].rank)
            best = i;
    return best < x->nby ? &x->e[x->by[best].i] : NULL;
}

/* A name as it is searched: lower case, without accents, one blank between
 * words. Returns its length. */
static size_t fold(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    int blank = 1;
    while (*s != '\0' && o + 1u < cap) {
        char l = aptname_letter(&s);
        if (l >= 'A' && l <= 'Z')
            l = (char)(l + 32);
        else if (!((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || (l & 0x80)))
            l = ' ';
        if (l == ' ' && blank)
            continue;
        blank = l == ' ';
        out[o++] = l;
    }
    while (o > 0 && out[o - 1u] == ' ')
        o--;
    out[o] = '\0';
    return o;
}

typedef struct {
    const aptdat_entry *e;
    unsigned score;          /* lower is better */
} hit;

static int by_score(const void *a, const void *b)
{
    const hit *x = a, *y = b;
    if (x->score != y->score)
        return x->score < y->score ? -1 : 1;
    return by_name(x->e, y->e);
}

static int begins(const char *code, const char *text, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (code[i] == '\0' || sbxt_up(code[i]) != sbxt_up(text[i]))
            return 0;
    return code[n] == '\0' ? 2 : 1;
}

size_t aptdat_index_search(const aptdat_index *x, const char *text, const aptdat_entry **out, size_t cap)
{
    char want[64], name[80];
    slice t = sbxt_trim(slice_cstr(text));
    size_t i, k, n = 0, len = fold(text, want, sizeof want);
    hit *v;
    if (t.n == 0 || cap == 0 || x->n == 0)
        return 0;
    v = malloc(x->n * sizeof *v);
    if (v == NULL)
        return 0;
    for (i = 0; i < x->n; i++) {
        const aptdat_entry *e = &x->e[i];
        const char *const code[3] = {e->icao, e->id, e->faa}, *at;
        unsigned class = 9;
        for (k = 0; k < 3 && t.n < sizeof e->id; k++) {
            int b = begins(code[k], t.p, t.n);
            unsigned c = b == 2 ? (unsigned)k / 2u : b == 1 ? 2u + (unsigned)k / 2u : 9u;
            if (c < class)
                class = c;
        }
        if (class == 9 && len > 0) {
            fold(e->name, name, sizeof name);
            at = strstr(name, want);
            for (; at != NULL && class != 4; at = strstr(at + 1, want)) /* where a word begins, or inside of one */
                class = at == name || at[-1] == ' ' ? 4 : 5;
        }
        if (class == 9)
            continue;
        /* the larger airport first: a tower, then taxiways, then runways */
        k = 2000u * (e->towered != 0) + (e->taxi_edges < 1000u ? e->taxi_edges : 1000u) + 10u * (e->runways < 50u ? e->runways : 50u);
        v[n].e = e;
        v[n++].score = class * 10000u + (9999u - (unsigned)k);
    }
    qsort(v, n, sizeof *v, by_score);
    if (n > cap)
        n = cap;
    for (i = 0; i < n; i++)
        out[i] = v[i].e;
    free(v);
    return n;
}

#define NO_TOWER_NM 3.0      /* so much farther away an airport without a tower seems, */
#define STRIP_NM 6.0         /* and one without taxiways */

size_t aptdat_index_around(const aptdat_index *x, sbx_pt mid, double nm, const aptdat_entry **out, size_t cap)
{
    const double wide = nm / 60.0, across = cos(mid.lat * (3.14159265358979 / 180.0));
    size_t i, k, n = 0;
    double *far_off = cap > 0 && x != NULL ? malloc(cap * sizeof *far_off) : NULL;
    if (far_off == NULL)
        return 0;
    for (i = 0; i < x->n; i++) {
        const aptdat_entry *e = &x->e[i];
        double d, east;
        if (fabs((double)e->lat - mid.lat) > wide || e->kind != 1 || e->runways == 0 || strlen(e->icao[0] != '\0' ? e->icao : e->id) != 4)
            continue;
        east = (double)e->lon - mid.lon;
        east -= 360.0 * floor((east + 180.0) / 360.0);
        d = 60.0 * hypot(east * across, (double)e->lat - mid.lat);
        if (d > nm)
            continue;
        d += e->towered ? 0.0 : e->taxi_edges > 0 ? NO_TOWER_NM : STRIP_NM;
        if (n == cap && far_off[n - 1u] <= d)
            continue;
        for (k = n < cap ? n++ : cap - 1u; k > 0 && far_off[k - 1u] > d; k--) {
            far_off[k] = far_off[k - 1u];
            out[k] = out[k - 1u];
        }
        far_off[k] = d;
        out[k] = e;
    }
    free(far_off);
    return n;
}

/* ---- on disk ------------------------------------------------------------------ */

/* Little endian. "OFAPTIX" and the version, the apt.dat's size and time, how
 * many entries, the entries, and a checksum of all of it (FNV-1a). An entry:
 * four texts with their length before them, offset, length, latitude and
 * longitude in 1e-5 degrees, elevation in 0.1 ft, kind, towered, three counts. */
#define MAGIC "OFAPTIX\2"
#define ENTRY_MIN 43u
#define HEAD 28u

static void put_int(buf *b, uint64_t v, int bytes)
{
    while (bytes-- > 0) {
        buf_putc(b, (char)(unsigned char)(v & 0xFF));
        v >>= 8;
    }
}

static void put_signed(buf *b, double v)
{
    double r = floor(v + 0.5);
    put_int(b, (uint32_t)(int32_t)(r > 2e9 ? 2e9 : r < -2e9 ? -2e9 : r), 4);
}

static void put_text(buf *b, const char *s)
{
    size_t n = strlen(s);
    put_int(b, n, 1);
    buf_put(b, s, n);
}

static uint64_t checksum(const char *p, size_t n)
{
    uint64_t h = 14695981039346656037u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ (unsigned char)p[i]) * 1099511628211u;
    return h;
}

int aptdat_index_save(const aptdat_index *x, uint64_t file_size, int64_t file_time, buf *out)
{
    size_t i, start = out->len;
    if (!x->done || x->by == NULL)
        return -1;
    buf_put(out, MAGIC, 8);
    put_int(out, file_size, 8);
    put_int(out, (uint64_t)file_time, 8);
    put_int(out, x->n, 4);
    for (i = 0; i < x->n; i++) {
        const aptdat_entry *e = &x->e[i];
        put_text(out, e->id);
        put_text(out, e->icao);
        put_text(out, e->faa);
        put_text(out, e->name);
        put_int(out, e->off, 8);
        put_int(out, e->len, 8);
        put_signed(out, (double)e->lat * 1e7);
        put_signed(out, (double)e->lon * 1e7);
        put_signed(out, (double)e->elev_ft * 1000);
        put_int(out, e->kind, 1);
        put_int(out, e->towered, 1);
        put_int(out, e->runways, 2);
        put_int(out, e->taxi_edges, 2);
        put_int(out, e->ramps, 2);
    }
    if (!out->err)
        put_int(out, checksum(out->p + start, out->len - start), 8);
    if (!out->err)
        return 0;
    out->len = start;
    return -1;
}

typedef struct {
    slice s;
    int bad;
} reader;

static uint64_t get_int(reader *r, unsigned bytes)
{
    uint64_t v = 0;
    unsigned i;
    if (r->bad || r->s.n < bytes) {
        r->bad = 1;
        return 0;
    }
    for (i = 0; i < bytes; i++)
        v |= (uint64_t)(unsigned char)r->s.p[i] << (8u * i);
    r->s = slice_drop(r->s, bytes);
    return v;
}

static double get_signed(reader *r)
{
    uint32_t v = (uint32_t)get_int(r, 4);
    return v < 0x80000000u ? (double)v : -(double)(0xFFFFFFFFu - v) - 1.0;
}

static void get_text(reader *r, char *out, size_t cap)
{
    size_t n = (size_t)get_int(r, 1);
    if (r->bad || n >= cap || n > r->s.n || memchr(r->s.p, '\0', n) != NULL) {
        r->bad = 1;
        return;
    }
    memcpy(out, r->s.p, n);
    out[n] = '\0';
    r->s = slice_drop(r->s, n);
}

aptdat_index *aptdat_index_load(slice in, uint64_t file_size, int64_t file_time)
{
    aptdat_index *x;
    reader r;
    size_t i, k, n;
    if (in.n < HEAD + 8u || memcmp(in.p, MAGIC, 8) != 0)
        return NULL;
    r.bad = 0;
    r.s = slice_make(in.p + in.n - 8u, 8);
    if (get_int(&r, 8) != checksum(in.p, in.n - 8u))
        return NULL;
    r.s = slice_make(in.p + 8, in.n - 16u);
    if (get_int(&r, 8) != file_size || get_int(&r, 8) != (uint64_t)file_time)
        return NULL;
    n = (size_t)get_int(&r, 4);
    if (n == 0 || n > MAX_ENTRIES || n > r.s.n / ENTRY_MIN)
        return NULL;
    x = aptdat_index_new();
    if (x == NULL || (x->e = calloc(n, sizeof *x->e)) == NULL) {
        aptdat_index_free(x);
        return NULL;
    }
    x->n = x->cap = n;
    x->done = 1;
    x->fed = file_size;
    for (i = 0; i < n && !r.bad; i++) {
        aptdat_entry *e = &x->e[i];
        get_text(&r, e->id, sizeof e->id);
        get_text(&r, e->icao, sizeof e->icao);
        get_text(&r, e->faa, sizeof e->faa);
        get_text(&r, e->name, sizeof e->name);
        e->off = get_int(&r, 8);
        e->len = get_int(&r, 8);
        e->lat = (float)(get_signed(&r) / 1e7);
        e->lon = (float)(get_signed(&r) / 1e7);
        e->elev_ft = (float)(get_signed(&r) / 1000);
        e->kind = (uint8_t)get_int(&r, 1);
        e->towered = (uint8_t)get_int(&r, 1);
        e->runways = (uint16_t)get_int(&r, 2);
        e->taxi_edges = (uint16_t)get_int(&r, 2);
        e->ramps = (uint16_t)get_int(&r, 2);
        for (k = 0; e->id[k] != '\0'; k++)
            r.bad |= (unsigned char)e->id[k] <= ' '; /* no word of a row */
        if (k == 0 || e->off > file_size || e->len > file_size - e->off || !(fabs((double)e->lat) <= 90) ||
            !(fabs((double)e->lon) <= 180))
            r.bad = 1;
    }
    if (r.bad || r.s.n != 0 || make_idents(x) != 0) {
        aptdat_index_free(x);
        return NULL;
    }
    return x;
}
