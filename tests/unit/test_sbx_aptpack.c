/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A pack of airports (src/sweatbox/aptpack.c): the one that tools/airports.py makes from this folder's made-up.apt.dat,
 * and packs with every length wrong but the checksums right. tests/bench/aptpack-check.c does this with the world's. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apt_pack.h"
#include "harness.h"
#include "suites.h"

#include "sweatbox/aptpack.h"

#define DAT "tests/fixtures/sweatbox/made-up.apt.dat"
#define PACK "tests/fixtures/sweatbox/made-up.airports.bin"

static char *slurp(const char *path, size_t *n)
{
    char *b = malloc(100000);
    FILE *f = fopen(path, "rb");
    *n = f != NULL && b != NULL ? fread(b, 1, 100000, f) : 0;
    if (f == NULL)
        t_fail(__FILE__, __LINE__, "cannot open %s", path);
    else
        fclose(f);
    return b;
}

/* All that a caller does with a pack in memory. How far it got: 0 not a pack, 1 texts, 2 list, 3 and every airport.
 * dat: what has to come out of it, or n 0. */
static int read_all(const char *p, size_t n, slice dat)
{
    aptpack a;
    aptpack_about about;
    aptdat_index *x;
    size_t i, sum;
    int damaged = 0, bad = 0;
    char *licence;
    slice list;
    if (aptpack_open(slice_make(p, n), n, &a) != 0)
        return 0;
    T_ASSERT(a.index.off + a.index.packed <= n && a.first < n);
    if (aptpack_texts(&a, slice_make(p + APTPACK_HEAD, aptpack_texts_len(&a)), &about) != 0)
        return 0;
    licence = aptpack_unpack(&a.licence, slice_make(p + a.licence.off, a.licence.packed), slice_make("", 0), &sum, &damaged);
    T_ASSERT((licence == NULL) == (damaged != 0));
    if (licence == NULL)
        return 0;
    if (dat.n > 0)
        T_EQ_MEM(licence, sum, APT_PACK_LICENCE);
    free(licence);
    sum = about.head.n;
    list = slice_make(p + a.index.off, a.index.packed);
    x = aptpack_index(&a, list, &damaged);
    if (x == NULL) {
        T_ASSERT(damaged);
        return 1;
    }
    T_EQ_INT(aptdat_index_count(x), a.airports);
    for (i = 0; i < aptdat_index_count(x); i++) {
        const aptdat_entry *e = aptdat_index_at(x, i);
        aptpack_piece w;
        size_t len = 0;
        char *t;
        T_EQ_INT(aptpack_find(&a, list, e->id, &w, &damaged), 1);
        T_ASSERT(w.off >= a.first && w.off + w.packed <= n);
        t = aptpack_unpack(&w, slice_make(p + w.off, w.packed), about.head, &len, &damaged);
        if (t == NULL) {
            T_ASSERT(damaged);
            bad = 1;
            continue;
        }
        T_ASSERT(len == about.head.n + e->len && t[len] == '\0');
        sum += (size_t)e->len;
        if (dat.n > 0)
            T_ASSERT(e->off + e->len <= dat.n && memcmp(t, dat.p, about.head.n) == 0 &&
                     memcmp(t + about.head.n, dat.p + e->off, (size_t)e->len) == 0);
        free(t);
    }
    if (dat.n > 0 && !bad)
        T_ASSERT(sum + a.tail == dat.n);
    aptdat_index_free(x);
    return bad ? 2 : 3;
}

static void same_as_the_file(const char *p, size_t n, slice dat, const char *title)
{
    aptdat_index *x = aptdat_index_new(), *y;
    aptpack a;
    aptpack_about about;
    int damaged = 0;
    size_t i;
    T_ASSERT(x != NULL && aptdat_index_feed(x, dat.p, dat.n) == 0 && aptdat_index_done(x) == 0);
    T_EQ_INT(aptpack_open(slice_make(p, n), n, &a), 0);
    T_EQ_INT(a.source_size, dat.n);
    T_EQ_INT(aptpack_texts(&a, slice_make(p + APTPACK_HEAD, aptpack_texts_len(&a)), &about), 0);
    T_EQ_STR(about.title, title);
    T_EQ_STR(about.date, "2026-12-29");
    y = aptpack_index(&a, slice_make(p + a.index.off, a.index.packed), &damaged);
    T_ASSERT(y != NULL && aptdat_index_count(x) == aptdat_index_count(y));
    for (i = 0; y != NULL && i < aptdat_index_count(x); i++) {
        const aptdat_entry *e = aptdat_index_at(x, i), *f = aptdat_index_at(y, i);
        T_EQ_STR(f->id, e->id);
        T_EQ_STR(f->icao, e->icao);
        T_EQ_STR(f->faa, e->faa);
        T_EQ_STR(f->name, e->name);
        T_ASSERT(f->off == e->off && f->len == e->len && f->lat == e->lat && f->lon == e->lon && f->elev_ft == e->elev_ft &&
                 f->kind == e->kind && f->towered == e->towered && f->runways == e->runways &&
                 f->taxi_edges == e->taxi_edges && f->ramps == e->ramps);
        T_ASSERT(aptdat_index_find(y, e->id) != NULL);
    }
    T_EQ_INT(read_all(p, n, dat), 3);
    aptdat_index_free(x);
    aptdat_index_free(y);
}

static void test_find(void)
{
    static const char dat[] =
        "I\n1200 Made up\n\n"
        "1 10 0 0 ZZAA Its code is another's name\n1302 icao_code ZZBB\n1302 faa_code Q1\n"
        "1 20 0 0 ZZBB The one with that name\n1302 icao_code ZZCC\n1302 faa_code Q2\n"
        "1 30 0 0 X123 Q2 is its code\n1302 icao_code Q2\n"
        "99\n";
    static const struct { const char *ask; int want; } t[] = {
        {"ZZAA", 10}, {"ZZBB", 20}, {"zzbb", 20}, {"ZZCC", 20}, {"Q1", 10}, {"Q2", 30}, {"X123", 30}};
    size_t i;
    aptpack a;
    aptpack_piece w;
    int damaged = 0;
    buf b;
    slice list;
    T_CASE("an airport by its identifier, then by its ICAO code, then by its FAA code");
    buf_init(&b, 1u << 20);
    T_EQ_INT(apt_pack_make(slice_cstr(dat), "", &b), 0);
    T_EQ_INT(aptpack_open(buf_slice(&b), b.len, &a), 0);
    list = slice_make(b.p + a.index.off, a.index.packed);
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        size_t len = 0;
        char *s, want[16];
        T_EQ_INT(aptpack_find(&a, list, t[i].ask, &w, &damaged), 1);
        s = aptpack_unpack(&w, slice_make(b.p + w.off, w.packed), slice_make("", 0), &len, &damaged);
        snprintf(want, sizeof want, "1 %d ", t[i].want);
        T_ASSERT(s != NULL && strncmp(s, want, strlen(want)) == 0);
        free(s);
    }
    T_EQ_INT(aptpack_find(&a, list, "NONE", &w, &damaged), 0);
    T_EQ_INT(aptpack_find(&a, list, "", &w, &damaged), 0);
    T_EQ_INT(damaged, 0);
    buf_free(&b);
}

static void test_damaged(const char *p, size_t n, slice dat, int stored)
{
    static const uint32_t some[] = {0, 1, 2, 5, 127, 128, 0x7FFF, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0x7FC00000u};
    size_t i, k, at;
    int got[4] = {0, 0, 0, 0};
    char *q = malloc(n + 8u);
    T_ASSERT(q != NULL);

    T_CASE("a pack that is cut off or too long is none; with another byte it gives nothing, or what was in it");
    for (i = 0; i < n; i++) {
        /* copies of just that size: the sanitizers see a byte beyond */
        char *c = malloc(i ? i : 1u);
        memcpy(c, p, i);
        T_EQ_INT(read_all(c, i, slice_make("", 0)), 0);
        free(c);
    }
    memcpy(q, p, n);
    q[n] = 0;
    T_EQ_INT(read_all(q, n + 1u, slice_make("", 0)), 0);
    for (i = 0; i < n; i++) {
        memcpy(q, p, n);
        q[i] = (char)(q[i] ^ (1 << (i & 7)));
        got[read_all(q, n, dat)]++;
    }

    T_ASSERT(got[0] > 128 && got[2] > 0 && got[3] < 8); /* 3: bits that deflate does not look at */

    if (!stored) {
        free(q);
        return;
    }
    T_CASE("lengths and numbers that are not true, with checksums that are right");
    memset(got, 0, sizeof got);
    for (i = 8; i < 124; i += 4)
        for (k = 0; k < sizeof some / sizeof some[0]; k++) {
            memcpy(q, p, n);
            apt_pack_u32(q + i, some[k]);
            apt_pack_seal(q, n);
            got[read_all(q, n, slice_make("", 0))]++;
        }
    at = apt_pack_list(p, n);
    for (i = at; i < at + 80u; i++)
        for (k = 0; k < sizeof some / sizeof some[0]; k++) {
            memcpy(q, p, n);
            apt_pack_u32(q + i, some[k]);
            apt_pack_seal(q, n);
            got[read_all(q, n, slice_make("", 0))]++;
        }
    T_ASSERT(got[0] > 0 && got[1] > 0 && got[2] > 0); /* what is no more than another number is read as it is */
    free(q);
}

static void test_numbers(const char *p, size_t n)
{
    static const struct { size_t off; uint32_t v; } bad[] = {
        {12, 0x7FC00000u}, {16, 0x7F800000u}, {20, 0xFF800000u}, {12, 0x42B60000u} /* 91 */, {16, 0xC3350000u} /* -181 */};
    size_t i;
    char *q = malloc(n);
    T_CASE("a place that is not on earth");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memcpy(q, p, n);
        apt_pack_u32(q + apt_pack_list(p, n) + bad[i].off, bad[i].v);
        apt_pack_seal(q, n);
        T_EQ_INT(read_all(q, n, slice_make("", 0)), 1);
    }
    free(q);
}

static void test_add(void)
{
    aptdat_index *x = aptdat_index_new();
    aptdat_entry e;
    T_CASE("an index from entries that are there already");
    memset(&e, 0, sizeof e);
    snprintf(e.id, sizeof e.id, "ZZZB");
    T_EQ_INT(aptdat_index_add(x, &e), 0);
    snprintf(e.id, sizeof e.id, "ZZZA");
    T_EQ_INT(aptdat_index_add(x, &e), 0);
    T_EQ_INT(aptdat_index_done(x), 0);
    T_EQ_STR(aptdat_index_at(x, 0)->id, "ZZZA");
    T_ASSERT(aptdat_index_find(x, "zzzb") == aptdat_index_at(x, 1));
    T_EQ_INT(aptdat_index_add(x, &e), -1); /* it is finished */
    aptdat_index_free(x);
    x = aptdat_index_new();
    T_EQ_INT(aptdat_index_done(x), -1);
    aptdat_index_free(x);
}

void suite_sbx_aptpack(void)
{
    size_t n, npack;
    char *dat = slurp(DAT, &n), *pack = slurp(PACK, &npack);
    buf b;
    buf_init(&b, 1u << 20);
    T_CASE("the pack of tools/airports.py has what the apt.dat has");
    same_as_the_file(pack, npack, slice_make(dat, n), "Airports that do not exist");
    T_CASE("and so has the pack of this test");
    T_EQ_INT(apt_pack_make(slice_make(dat, n), "Made for a test", &b), 0);
    same_as_the_file(b.p, b.len, slice_make(dat, n), "Made for a test");
    T_EQ_INT(aptpack_crc(0, "123456789", 9), 0xCBF43926u);
    T_EQ_INT(aptpack_crc(aptpack_crc(0, "1234", 4), "56789", 5), 0xCBF43926u);
    test_find();
    test_damaged(b.p, b.len, slice_make(dat, n), 1);
    test_damaged(pack, npack, slice_make(dat, n), 0);
    test_numbers(b.p, b.len);
    test_add();
    buf_free(&b);
    free(dat);
    free(pack);
}
