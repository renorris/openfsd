/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reading a pack of airports: see aptpack.h. */
#include "sweatbox/aptpack.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/inflate.h"
#include "sweatbox/aptrow.h"
#include "sweatbox/text.h"

#define MAGIC "OFSDAPTS"
#define VERSION 1u
#define MAX_AIRPORTS 200000u             /* there are 39,000 in the world's file */
#define MAX_TEXTS (64u * 1024u)          /* of each of the three */
#define MAX_LICENCE (256u * 1024u)
#define MAX_INDEX (64u * 1024u * 1024u)  /* 3 MB in the world's file */
#define MAX_AIRPORT (16u * 1024u * 1024u) /* 1.3 MB is the largest */
#define ENTRY_MIN 36u                    /* bytes of an airport in the list: its numbers, and four lengths */

uint32_t aptpack_crc(uint32_t crc, const void *p, size_t n)
{
    /* four bits at a time: 16 numbers instead of a table that has to be made */
    static const uint32_t t[16] = {0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu, 0x76dc4190u, 0x6b6b51f4u,
                                   0x4db26158u, 0x5005713cu, 0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
                                   0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu};
    const uint8_t *b = p;
    crc = ~crc;
    while (n-- > 0) {
        crc ^= *b++;
        crc = (crc >> 4) ^ t[crc & 15u];
        crc = (crc >> 4) ^ t[crc & 15u];
    }
    return ~crc;
}

static uint64_t get(const char *p, unsigned bytes)
{
    uint64_t v = 0;
    while (bytes-- > 0)
        v = v << 8 | (unsigned char)p[bytes];
    return v;
}
static uint32_t get32(const char *p) { return (uint32_t)get(p, 4); }

/* Can so much come out of so many bytes? */
static int fits(uint32_t packed, uint32_t len, uint32_t most)
{
    return packed > 0 && len > 0 && len <= most && packed <= most && len / INF_MOST <= packed;
}

int aptpack_open(slice first, uint64_t file_size, aptpack *p)
{
    const char *b = first.p;
    uint64_t at;
    memset(p, 0, sizeof *p);
    if (first.n < APTPACK_HEAD || memcmp(b, MAGIC, 8) != 0 || get32(b + 8) != VERSION ||
        get32(b + 124) != aptpack_crc(0, b, 124))
        return -1;
    p->airports = get32(b + 12);
    p->size = get(b + 16, 8);
    p->source_size = get(b + 24, 8);
    memcpy(p->source_sha256, b + 32, 32);
    p->info = get32(b + 64);
    p->head = get32(b + 68);
    p->tail = get32(b + 72);
    p->text_crc = get32(b + 76);
    p->licence.packed = get32(b + 80);
    p->licence.len = get32(b + 84);
    p->licence.crc = get32(b + 88);
    p->index.packed = get32(b + 92);
    p->index.len = get32(b + 96);
    p->index.crc = get32(b + 100);
    if (p->size != file_size || p->size > APTPACK_MAX || p->airports == 0 || p->airports > MAX_AIRPORTS ||
        p->info > MAX_TEXTS || p->head > MAX_TEXTS || p->tail > MAX_TEXTS ||
        !fits(p->licence.packed, p->licence.len, MAX_LICENCE) || !fits(p->index.packed, p->index.len, MAX_INDEX) ||
        p->index.len / ENTRY_MIN < p->airports)
        return -1;
    at = APTPACK_HEAD + aptpack_texts_len(p);
    p->licence.off = at;
    p->index.off = at + p->licence.packed;
    p->first = p->index.off + p->index.packed;
    return p->first < p->size ? 0 : -1;
}

size_t aptpack_texts_len(const aptpack *p) { return (size_t)p->info + p->head + p->tail; }

/* The value of "name=value" in the lines of the info, "" if it is not there. */
static void info_line(slice info, const char *name, char *out, size_t cap)
{
    slice line;
    size_t n = strlen(name);
    out[0] = '\0';
    while (slice_next_line(&info, &line))
        if (slice_has_prefix(line, name) && line.n > n && line.p[n] == '=') {
            aptrow_text(out, cap, slice_drop(line, n + 1u));
            return;
        }
}

int aptpack_texts(const aptpack *p, slice texts, aptpack_about *out)
{
    slice info;
    memset(out, 0, sizeof *out);
    if (texts.n != aptpack_texts_len(p) || aptpack_crc(0, texts.p, texts.n) != p->text_crc)
        return -1;
    info = slice_make(texts.p, p->info);
    info_line(info, "title", out->title, sizeof out->title);
    info_line(info, "date", out->date, sizeof out->date);
    out->head = slice_make(texts.p + p->info, p->head);
    return 0;
}

char *aptpack_unpack(const aptpack_piece *w, slice packed, slice before, size_t *len, int *damaged)
{
    char *out;
    size_t n = 0;
    *damaged = packed.n != w->packed || w->len / INF_MOST > w->packed;
    if (*damaged || (out = malloc(before.n + w->len + 1u)) == NULL)
        return NULL;
    if (before.n > 0)
        memcpy(out, before.p, before.n);
    if (inf_raw((const uint8_t *)packed.p, packed.n, (uint8_t *)out + before.n, w->len, &n) != 0 || n != w->len ||
        aptpack_crc(0, out + before.n, n) != w->crc) {
        *damaged = 1;
        free(out);
        return NULL;
    }
    *len = before.n + n;
    out[*len] = '\0';
    return out;
}

/* ---- the list ------------------------------------------------------------------ */

typedef struct {
    slice rest;
    uint64_t at, end;        /* in the pack: of the next airport, and of the file */
    uint64_t source;         /* where the next airport is in the apt.dat */
    uint32_t left;           /* airports */
} walk;

typedef struct {
    aptpack_piece w;
    uint64_t source;
    float lat, lon, elev_ft;
    uint16_t runways, taxi_edges, ramps;
    uint8_t kind, towered;
    slice text[4];           /* id, ICAO, FAA, name: as in the apt.dat */
} item;

static float get_float(const char *p)
{
    uint32_t v = get32(p);
    float f;
    memcpy(&f, &v, sizeof f);
    return f;
}

/* 1: the next one; 0: that was all, and it fits exactly; -1: damaged. */
static int next(walk *k, item *i)
{
    const char *b = k->rest.p;
    int t;
    if (k->left == 0)
        return k->rest.n == 0 && k->at == k->end ? 0 : -1;
    if (k->rest.n < ENTRY_MIN)
        return -1;
    i->w.off = k->at;
    i->w.packed = get32(b);
    i->w.len = get32(b + 4);
    i->w.crc = get32(b + 8);
    i->source = k->source;
    i->lat = get_float(b + 12);
    i->lon = get_float(b + 16);
    i->elev_ft = get_float(b + 20);
    i->runways = (uint16_t)get(b + 24, 2);
    i->taxi_edges = (uint16_t)get(b + 26, 2);
    i->ramps = (uint16_t)get(b + 28, 2);
    i->kind = (uint8_t)b[30];
    i->towered = (uint8_t)b[31];
    if (!fits(i->w.packed, i->w.len, MAX_AIRPORT) || i->w.packed > k->end - k->at || !(fabs(i->lat) <= 90) ||
        !(fabs(i->lon) <= 180) || !(fabs(i->elev_ft) <= 30000)) /* and what is not a number */
        return -1;
    k->rest = slice_drop(k->rest, 32);
    for (t = 0; t < 4; t++) {
        size_t n = k->rest.n > 0 ? (unsigned char)k->rest.p[0] : 0;
        if (k->rest.n < 1u + n)
            return -1;
        i->text[t] = slice_make(k->rest.p + 1, n);
        k->rest = slice_drop(k->rest, 1u + n);
    }
    k->at += i->w.packed;
    k->source += i->w.len;
    k->left--;
    return 1;
}

static char *open_list(const aptpack *p, slice packed, walk *k, int *damaged)
{
    size_t n;
    char *raw = aptpack_unpack(&p->index, packed, slice_make("", 0), &n, damaged);
    if (raw == NULL)
        return NULL;
    k->rest = slice_make(raw, n);
    k->at = p->first;
    k->end = p->size;
    k->source = p->head;
    k->left = p->airports;
    return raw;
}

static void entry_of(const item *i, aptdat_entry *e)
{
    memset(e, 0, sizeof *e);
    aptrow_text(e->id, sizeof e->id, i->text[0]);
    aptrow_text(e->icao, sizeof e->icao, i->text[1]);
    aptrow_text(e->faa, sizeof e->faa, i->text[2]);
    aptrow_text(e->name, sizeof e->name, i->text[3]);
    e->off = i->source;
    e->len = i->w.len;
    e->lat = i->lat;
    e->lon = i->lon;
    e->elev_ft = i->elev_ft;
    e->kind = i->kind;
    e->towered = i->towered;
    e->runways = i->runways;
    e->taxi_edges = i->taxi_edges;
    e->ramps = i->ramps;
}

aptdat_index *aptpack_index(const aptpack *p, slice packed, int *damaged)
{
    walk k;
    item i;
    aptdat_entry e;
    char *raw = open_list(p, packed, &k, damaged);
    aptdat_index *x = raw != NULL ? aptdat_index_new() : NULL;
    int rc = -1;
    while (x != NULL && (rc = next(&k, &i)) > 0) {
        entry_of(&i, &e);
        if (e.id[0] == '\0') {
            rc = -1;
            break;
        }
        if (aptdat_index_add(x, &e) != 0)
            break;
    }
    if (rc == -1 && x != NULL)
        *damaged = 1;
    if (x != NULL && (rc != 0 || aptdat_index_done(x) != 0)) {
        aptdat_index_free(x);
        x = NULL;
    }
    free(raw);
    return x;
}

int aptpack_find(const aptpack *p, slice packed, const char *id, aptpack_piece *out, int *damaged)
{
    walk k;
    item i;
    aptdat_entry e;
    char *raw = open_list(p, packed, &k, damaged);
    int rc, best = 3;
    if (raw == NULL)
        return -1;
    while ((rc = next(&k, &i)) > 0) {
        const char *const code[3] = {e.id, e.icao, e.faa};
        int t;
        entry_of(&i, &e);
        for (t = 0; t < best; t++)
            if (code[t][0] != '\0' && sbxt_icmp(code[t], id) == 0) {
                best = t;
                *out = i.w;
            }
    }
    free(raw);
    if (rc < 0) {
        *damaged = 1;
        return -1;
    }
    return best < 3;
}
