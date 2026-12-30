/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Zips that the user has (gui/unzip.h, by the list at the end) and what is
 * compressed in them (core/inflate.h): also when they are cut off, lie about
 * their sizes, or are made to grow without end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/inflate.h"
#include "gui/unzip.h"
#include "harness.h"
#include "suites.h"

/* 40 lines of the text of plain(), and "abcabc...", compressed by zlib: with codes of its own, and with the fixed ones. */
static const uint8_t dynamic[] = {
    0x9d, 0xd5, 0x4d, 0x6e, 0x42, 0x31, 0x0c, 0x04, 0xe0, 0x7d, 0x4f, 0x91, 0x03, 0x54, 0xa3, 0xd8, 0xce, 0xef, 0x71, 0x40,
    0x84, 0xc2, 0x86, 0x4a, 0x80, 0xaa, 0xf6, 0xf6, 0x7d, 0xaa, 0xde, 0xb0, 0xef, 0xec, 0xb2, 0xc9, 0x28, 0x76, 0x3e, 0x27,
    0xe7, 0xeb, 0x77, 0xca, 0x39, 0xa7, 0xeb, 0x23, 0x1d, 0x9e, 0x29, 0x23, 0xa7, 0xd3, 0xfa, 0xb8, 0xaf, 0xf5, 0x48, 0xb7,
    0xcf, 0xfb, 0xf3, 0xf2, 0x9e, 0x0e, 0xb7, 0xd3, 0xb6, 0x3c, 0x7e, 0x9e, 0x7e, 0xd2, 0xe5, 0xf0, 0x48, 0xeb, 0x6b, 0xdd,
    0xd3, 0x71, 0xad, 0x5b, 0x7a, 0x5e, 0xd6, 0x7d, 0xbd, 0x9d, 0xff, 0xf6, 0xdb, 0xbe, 0xbf, 0xc3, 0xa4, 0xfd, 0xbe, 0xef,
    0xb7, 0x82, 0x22, 0x05, 0xc4, 0x1e, 0xe0, 0x86, 0x29, 0x05, 0x14, 0x06, 0x0c, 0x58, 0x93, 0x12, 0xea, 0x9e, 0x10, 0x15,
    0x5e, 0xa5, 0x84, 0xb6, 0x27, 0x14, 0x47, 0x68, 0x67, 0xe8, 0x4c, 0x98, 0x28, 0x5a, 0x1f, 0xc6, 0x9e, 0x50, 0x1b, 0x9a,
    0x76, 0x15, 0x93, 0x7d, 0xc0, 0x90, 0x30, 0x18, 0x31, 0x5a, 0x46, 0x48, 0x01, 0xd4, 0x68, 0x1d, 0x2e, 0xd5, 0x60, 0xf4,
    0xe8, 0x9b, 0xc7, 0x2e, 0x25, 0x10, 0x64, 0x18, 0xba, 0x4b, 0x09, 0x14, 0x19, 0x03, 0x5a, 0x00, 0x41, 0x96, 0x8a, 0xd0,
    0x6e, 0x82, 0x20, 0xab, 0xa3, 0x69, 0x67, 0x20, 0xc8, 0x3a, 0x31, 0xa5, 0xa1, 0x30, 0x82, 0x6c, 0x08, 0x4d, 0x03, 0x3d,
    0x5a, 0xa0, 0x4b, 0xaf, 0x9b, 0x13, 0xa4, 0x67, 0x98, 0xd4, 0x06, 0xa7, 0x48, 0xef, 0xa8, 0x52, 0x15, 0x4e, 0x91, 0x51,
    0x30, 0xa5, 0xb7, 0xc1, 0x29, 0xb2, 0x18, 0x8a, 0x34, 0x15, 0x4e, 0x91, 0x65, 0x60, 0x4a, 0xa0, 0x9c, 0x24, 0x6b, 0x45,
    0xd1, 0xfa, 0x40, 0x92, 0x8e, 0xa9, 0x15, 0x41, 0x91, 0x13, 0x55, 0xd3, 0x40, 0x90, 0xd6, 0x30, 0xa4, 0x00, 0x82, 0xf4,
    0x40, 0x93, 0x66, 0x22, 0x08, 0x32, 0x32, 0x5c, 0x7a, 0x9e, 0x82, 0x20, 0xa3, 0x63, 0x48, 0x55, 0x04, 0x41, 0x96, 0x82,
    0x2a, 0xdd, 0x44, 0x10, 0x64, 0x35, 0xb8, 0x34, 0x56, 0x41, 0x90, 0x75, 0x60, 0x48, 0xdf, 0x5d, 0xbc, 0x40, 0xa2, 0x49,
    0xa2, 0x83, 0x1e, 0x6d, 0xfb, 0xb3, 0xb5, 0xcb, 0x24, 0x48, 0x9b, 0x30, 0xed, 0x0c, 0x14, 0xe9, 0x9b, 0x48, 0xe9, 0x6d,
    0x88, 0xd7, 0x9f, 0xbd, 0x91, 0xfc, 0x6f, 0xc2, 0x2f
};
static const uint8_t fixed[] = {
    0x4b, 0x4c, 0x4a, 0x4e, 0x44, 0x45, 0x0a, 0x89, 0x79, 0x29, 0x0a, 0x89, 0xe9, 0x89, 0x99, 0x79, 0x56, 0x0a, 0x70, 0x41, 0x00
};

static const char again[] = "abcabcabcabcabcabc and again: abcabcabc";

static size_t plain(char *out, size_t cap)
{
    size_t n = 0;
    int i;
    for (i = 0; i < 40; i++)
        n += (size_t)snprintf(out + n, cap - n, "fix %03d is at %d.%d degrees north, and nobody has ever been there\n", i, i * 7 % 60, i * i % 97);
    return n;
}

static void test_inflate(void)
{
    static const uint8_t stored[] = {0x00, 0x03, 0x00, 0xfc, 0xff, 'a', 'b', 'c', 0x01, 0x02, 0x00, 0xfd, 0xff, 'd', 'e'};
    static const uint8_t empty[] = {0x03, 0x00};
    char want[4096];
    uint8_t out[4096];
    size_t n = plain(want, sizeof want), len, i, cut;
    T_CASE("inflate: the three kinds of blocks");
    T_EQ_INT(inf_raw(dynamic, sizeof dynamic, out, sizeof out, &len), 0);
    T_ASSERT(len == n && memcmp(out, want, n) == 0);
    T_EQ_INT(inf_raw(dynamic, sizeof dynamic, out, n, &len), 0); /* just enough room */
    T_EQ_INT(len, n);
    T_EQ_INT(inf_raw(fixed, sizeof fixed, out, sizeof out, &len), 0);
    T_EQ_MEM(out, len, again);
    T_EQ_INT(inf_raw(stored, sizeof stored, out, sizeof out, &len), 0);
    T_EQ_MEM(out, len, "abcde");
    T_EQ_INT(inf_raw(empty, sizeof empty, out, 0, &len), 0);
    T_EQ_INT(len, 0);

    T_CASE("inflate: too little room gives the beginning");
    for (cut = 0; cut < n; cut += 97) {
        memset(out, 0xEE, sizeof out);
        T_EQ_INT(inf_raw(dynamic, sizeof dynamic, out, cut, &len), INF_MORE);
        T_ASSERT(len == cut && memcmp(out, want, cut) == 0 && out[cut] == 0xEE);
    }
    T_EQ_INT(inf_raw(stored, sizeof stored, out, 4, &len), INF_MORE);
    T_EQ_MEM(out, len, "abcd");

    T_CASE("inflate: cut off");
    for (i = 0; i < sizeof dynamic; i++) {
        T_EQ_INT(inf_raw(dynamic, i, out, sizeof out, &len), INF_DAMAGED);
        T_ASSERT(len <= n && memcmp(out, want, len) == 0); /* never a byte that is not in it */
    }
    for (i = 0; i < sizeof fixed; i++)
        T_EQ_INT(inf_raw(fixed, i, out, sizeof out, &len), INF_DAMAGED);
    for (i = 0; i < sizeof stored; i++)
        T_EQ_INT(inf_raw(stored, i, out, sizeof out, &len), INF_DAMAGED);
}

/* Bits, the first one the lowest of a byte. */
typedef struct {
    uint8_t p[256];
    size_t n;
} bits;
static void put(bits *b, unsigned v, unsigned count)
{
    unsigned i;
    for (i = 0; i < count; i++, b->n++)
        b->p[b->n / 8u] = (uint8_t)(b->p[b->n / 8u] | (v >> i & 1u) << (b->n % 8u));
}

/* A block with its own codes: the lengths of the first codes, in their odd order. */
static void own_codes(bits *b, unsigned nlit, unsigned ndist, const uint8_t *order, unsigned n)
{
    unsigned i;
    memset(b, 0, sizeof *b);
    put(b, 1, 1);
    put(b, 2, 2);
    put(b, nlit - 257u, 5);
    put(b, ndist - 1u, 5);
    put(b, n - 4u, 4);
    for (i = 0; i < n; i++)
        put(b, order[i], 3);
}

static void test_wrong_streams(void)
{
    static const uint8_t reserved[] = {0x07, 0x00}, wrong_len[] = {0x01, 0x03, 0x00, 0xfd, 0xff, 'a', 'b', 'c'};
    static const uint8_t too_many[19] = {1, 1, 1, 1}, too_few[19] = {2, 2, 2}, none[19] = {0}, repeat[19] = {1, 0, 0, 1}, zeros[19] = {0, 0, 1, 1};
    uint8_t out[600];
    size_t len, i, k;
    bits b;
    T_CASE("inflate: what is no such stream");
    T_EQ_INT(inf_raw(reserved, sizeof reserved, out, sizeof out, &len), INF_DAMAGED);
    T_EQ_INT(inf_raw(wrong_len, sizeof wrong_len, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 257, 1, too_many, 4);
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 257, 1, too_few, 4);
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 257, 1, none, 4);
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 257, 1, repeat, 4); /* 16 first of all: there is nothing to repeat */
    put(&b, 1, 1);
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 257, 1, zeros, 4); /* only zeros: 138, and 138 again: more than there are */
    put(&b, 1, 1);
    put(&b, 127, 7);
    put(&b, 1, 1);
    put(&b, 127, 7);
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    own_codes(&b, 288, 32, zeros, 4); /* more symbols than there are */
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    memset(&b, 0, sizeof b); /* fixed codes, and a copy of what is before the beginning */
    put(&b, 1, 1);
    put(&b, 1, 2);
    put(&b, 0x40, 7); /* length 3 (257: 0000001, its first bit first) */
    put(&b, 0, 5);    /* distance 1 */
    T_EQ_INT(inf_raw(b.p, sizeof b.p, out, sizeof out, &len), INF_DAMAGED);
    T_EQ_INT(len, 0);
    /* any byte of a good stream changed: an answer, and nothing beyond the room */
    for (i = 0; i < sizeof dynamic; i++) {
        for (k = 1; k < 256; k += 50) {
            uint8_t z[sizeof dynamic];
            memcpy(z, dynamic, sizeof z);
            z[i] = (uint8_t)(z[i] ^ k);
            memset(out, 0xEE, sizeof out);
            (void)inf_raw(z, sizeof z, out, 500, &len);
            T_ASSERT(len <= 500 && out[500] == 0xEE && out[599] == 0xEE);
        }
    }
}

/* ---- zips ------------------------------------------------------------------------------- */

typedef struct {
    uint8_t z[8192];
    size_t n;
    struct {
        const char *name;
        size_t at, csize, usize;
        uint32_t crc;
        unsigned method;
    } f[8];
    size_t nf, list, end;
} zip;

static void le(zip *z, uint32_t v, unsigned count)
{
    for (; count > 0; count--, v >>= 8)
        z->z[z->n++] = (uint8_t)v;
}

static void add(zip *z, const char *name, unsigned method, const void *data, size_t n, size_t usize, uint32_t crc)
{
    z->f[z->nf].name = name;
    z->f[z->nf].at = z->n;
    z->f[z->nf].csize = n;
    z->f[z->nf].usize = usize;
    z->f[z->nf].crc = crc;
    z->f[z->nf++].method = method;
    le(z, 0x04034b50u, 4);
    le(z, 20, 2);
    le(z, 8, 2); /* the sizes are only in the list and behind the data: many programs write them so */
    le(z, method, 2);
    le(z, 0, 4);
    le(z, 0, 4);
    le(z, 0, 4);
    le(z, 0, 4);
    le(z, (uint32_t)strlen(name), 2);
    le(z, 5, 2);
    memcpy(z->z + z->n, name, strlen(name));
    z->n += strlen(name);
    le(z, 0, 4);
    le(z, 0, 1);
    memcpy(z->z + z->n, data, n);
    z->n += n;
}

static void finish(zip *z, const char *comment)
{
    size_t i;
    z->list = z->n;
    for (i = 0; i < z->nf; i++) {
        le(z, 0x02014b50u, 4);
        le(z, 20, 2);
        le(z, 20, 2);
        le(z, 8, 2);
        le(z, z->f[i].method, 2);
        le(z, 0, 4);
        le(z, z->f[i].crc, 4);
        le(z, (uint32_t)z->f[i].csize, 4);
        le(z, (uint32_t)z->f[i].usize, 4);
        le(z, (uint32_t)strlen(z->f[i].name), 2);
        le(z, 3, 2);
        le(z, 2, 2);
        le(z, 0, 4);
        le(z, 0, 4);
        le(z, (uint32_t)z->f[i].at, 4);
        memcpy(z->z + z->n, z->f[i].name, strlen(z->f[i].name));
        z->n += strlen(z->f[i].name);
        le(z, 0, 4);
        le(z, 0, 1);
    }
    z->end = z->n;
    le(z, 0x06054b50u, 4);
    le(z, 0, 4);
    le(z, (uint32_t)z->nf, 2);
    le(z, (uint32_t)z->nf, 2);
    le(z, (uint32_t)(z->end - z->list), 4);
    le(z, (uint32_t)z->list, 4);
    le(z, (uint32_t)strlen(comment), 2);
    memcpy(z->z + z->n, comment, strlen(comment));
    z->n += strlen(comment);
}

/* Reads all that is in it: how many files, or -1 for a list that is damaged; *bad: those that cannot be read. */
static int walk(const uint8_t *z, size_t n, int *bad, char *last, size_t cap)
{
    uint32_t off, len, at;
    size_t i = 0;
    guz_file f;
    int k = 0, r;
    *bad = 0;
    if (guz_end(z, n, n, &off, &len) != 0)
        return -1;
    while ((r = guz_list(z + off, len, &i, &f)) == 1) {
        uint8_t *out;
        k++;
        if (!guz_possible(&f) || f.usize > 100000u || (size_t)f.off + GUZ_HEAD > n || guz_data(z + f.off, &f, n, &at) != 0) {
            (*bad)++;
            continue;
        }
        out = malloc((size_t)f.usize + 1u);
        if (guz_take(&f, z + at, out) != 0)
            (*bad)++;
        else
            snprintf(last, cap, "%.*s=%.*s", (int)f.nname, f.name, (int)(f.usize < 60u ? f.usize : 60u), (const char *)out);
        free(out);
    }
    return r == 0 ? k : -1;
}

static void three(zip *z, const char *comment)
{
    char text[4096];
    size_t n = plain(text, sizeof text);
    memset(z, 0, sizeof *z);
    add(z, "a/long.txt", 8, dynamic, sizeof dynamic, n, guz_crc32((const uint8_t *)text, n));
    add(z, "a/", 0, "", 0, 0, 0);
    add(z, "a/short.txt", 8, fixed, sizeof fixed, sizeof again - 1u, guz_crc32((const uint8_t *)again, sizeof again - 1u));
    finish(z, comment);
}

static void test_zip(void)
{
    zip *z = malloc(sizeof *z), *y = malloc(sizeof *y);
    guz_file f;
    char last[200], text[4096];
    uint8_t some[100];
    uint32_t off, len, at;
    size_t i, n = plain(text, sizeof text);
    int bad;
    T_CASE("zip: by the list at its end");
    three(z, "");
    T_EQ_INT(walk(z->z, z->n, &bad, last, sizeof last), 3);
    T_EQ_INT(bad, 0);
    T_EQ_STR(last, "a/short.txt=abcabcabcabcabcabc and again: abcabcabc");
    three(z, "a comment behind it: PK\5\6 and more"); /* with what looks like the end in it */
    T_EQ_INT(walk(z->z, z->n, &bad, last, sizeof last), 3);
    T_EQ_INT(bad, 0);

    T_CASE("zip: the beginning of a file");
    T_EQ_INT(guz_end(z->z, z->n, z->n, &off, &len), 0);
    i = 0;
    T_EQ_INT(guz_list(z->z + off, len, &i, &f), 1);
    T_EQ_INT(guz_data(z->z + f.off, &f, z->n, &at), 0);
    T_EQ_INT(guz_peek(&f, z->z + at, f.csize, some, sizeof some), sizeof some);
    T_ASSERT(memcmp(some, text, sizeof some) == 0);
    i = guz_peek(&f, z->z + at, 150, some, sizeof some); /* from the beginning of its data only */
    T_ASSERT(i > 0 && i <= sizeof some && memcmp(some, text, i) == 0);

    T_CASE("zip: what it says is not so");
    f.usize = (uint32_t)n - 1u; /* larger than it says */
    T_EQ_INT(guz_take(&f, z->z + at, (uint8_t *)text), -1);
    f.usize = (uint32_t)n + 1u; /* smaller */
    T_EQ_INT(guz_take(&f, z->z + at, (uint8_t *)text), -1);
    f.usize = (uint32_t)n;
    f.crc ^= 1u;
    T_EQ_INT(guz_take(&f, z->z + at, (uint8_t *)text), -1);
    f.crc ^= 1u;
    T_EQ_INT(guz_take(&f, z->z + at, (uint8_t *)text), 0);
    T_ASSERT(guz_possible(&f));
    f.usize = 0xffffffffu; /* more than such data can become: nobody makes room for it */
    T_ASSERT(!guz_possible(&f) && guz_take(&f, z->z + at, NULL) == -1);
    f.usize = (uint32_t)n;
    f.method = 12;
    T_ASSERT(!guz_possible(&f) && guz_peek(&f, z->z + at, f.csize, some, sizeof some) == 0);
    f.method = 0; /* stored, and then as large as it is */
    T_ASSERT(!guz_possible(&f));
    f.method = 8;
    f.encrypted = 1;
    T_ASSERT(!guz_possible(&f) && guz_peek(&f, z->z + at, f.csize, some, sizeof some) == 0);
    f.encrypted = 0;
    f.csize = (uint32_t)z->n; /* goes past the end */
    T_EQ_INT(guz_data(z->z + f.off, &f, z->n, &at), -1);
    T_EQ_INT(guz_data(z->z + f.off + 1, &f, z->n, &at), -1);

    T_CASE("zip: cut off, and with bytes changed");
    for (i = 0; i < z->n; i++)
        T_EQ_INT(walk(z->z, i, &bad, last, sizeof last), -1);
    for (i = 0; i < z->n; i++) {
        size_t k;
        for (k = 1; k < 256; k += 84) {
            uint8_t *q = malloc(z->n); /* no larger: the sanitizers look on */
            memcpy(q, z->z, z->n);
            q[i] = (uint8_t)(q[i] ^ k);
            T_ASSERT(walk(q, z->n, &bad, last, sizeof last) <= 3);
            free(q);
        }
    }
    memset(y, 0, sizeof *y);
    finish(y, "");
    T_EQ_INT(walk(y->z, y->n, &bad, last, sizeof last), 0); /* an empty one */
    T_EQ_INT(guz_end(y->z, y->n, (uint64_t)5 << 32, &off, &len), -1);
    y->z[y->end + 4] = 1; /* the second of several */
    T_EQ_INT(walk(y->z, y->n, &bad, last, sizeof last), -1);
    free(z);
    free(y);
}

void suite_gui_zip(void)
{
    test_inflate();
    test_wrong_streams();
    test_zip();
}
