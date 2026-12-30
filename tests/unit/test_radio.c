/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Radio paths: the packed terrain grid (every malformed file, the golden one
 * of tools/terrain.py), the search of a profile against a walk over every
 * sample of it, the diffraction loss against a plain transcription of ITU-R
 * P.526, and the link budget around it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/atomic.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/fs.h"
#include "radio/internal.h"
#include "radio/path.h"
#include "radio/terrain.h"

#undef near /* windows.h has them, for thread.h */
#undef far

#define PI_D 3.14159265358979323846
#define AE RADIO_AE_M
#define F_VHF 127500000u
#define V_EQUATOR 0x40000000u

static unsigned long long g_rng = 0x9E3779B97F4A7C15ull;

static unsigned long long rnd64(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}

static double rnd(double lo, double hi) { return lo + (hi - lo) * (double)(rnd64() >> 11) / 9007199254740992.0; }

/* ---- a small packer ---------------------------------------------------------------- */

/* Sea everywhere but a rectangle of cells. */
typedef struct {
    unsigned bits;
    uint32_t row, col, rows, cols; /* of the rectangle */
    int32_t *h;
} land;

static int32_t land_at(const land *l, uint32_t row, uint32_t col)
{
    uint32_t r = row - l->row, c = (col - l->col) & ((1u << l->bits) - 1u);
    return row >= l->row && r < l->rows && c < l->cols ? l->h[r * l->cols + c] : 0;
}

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static void seal(uint8_t *f, size_t len) { sha256(f + TERRAIN_HDR, len - TERRAIN_HDR, f + 32); }

/* The 256 heights of a block. */
typedef void block_fn(const void *ctx, uint32_t brow, uint32_t bcol, int32_t v[256]);

static void land_block(const void *ctx, uint32_t brow, uint32_t bcol, int32_t v[256])
{
    uint32_t i;
    for (i = 0; i < 256; i++)
        v[i] = land_at(ctx, brow * 16u + i / 16u, bcol * 16u + i % 16u);
}

/* One block: its index entry, its cells at c and its node. Returns its width.
 * A step that gives every height exactly is taken if there is one, else
 * heights are rounded up. */
static uint32_t pack_block(const int32_t v[256], uint8_t *e, uint8_t *c, uint32_t units, uint8_t *node)
{
    int32_t lo = INT32_MAX, hi = 0, step, exact;
    uint32_t i, width, most = 0, sum = 0;
    for (i = 0; i < 256; i++) {
        lo = v[i] < lo ? v[i] : lo;
        hi = v[i] > hi ? v[i] : hi;
    }
    put16(e, (uint32_t)lo);
    put16(node, (uint32_t)lo);
    put16(node + 2, (uint32_t)lo);
    if (hi == lo)
        return 0;
    width = hi - lo <= 1 ? 1 : hi - lo <= 3 ? 2 : hi - lo <= 15 ? 4 : 8;
    step = width < 8 ? 1 : (hi - lo + 254) / 255;
    for (exact = step; exact < 256; exact++) {
        for (i = 0; i < 256 && (v[i] - lo) % exact == 0; i++)
            ;
        if (i == 256) {
            step = exact;
            break;
        }
    }
    for (i = 0; i < 256; i++) {
        uint32_t bit = i * width, q = (uint32_t)((v[i] - lo + step - 1) / step);
        c[bit / 8] = (uint8_t)(c[bit / 8] | q << (bit % 8));
        most = q > most ? q : most;
        sum += q;
    }
    e[2] = (uint8_t)step;
    e[3] = (uint8_t)width;
    put16(e + 4, units);
    put16(node, (uint32_t)lo + (uint32_t)step * most);
    put16(node + 2, (uint32_t)lo + ((uint32_t)step * sum + 255u) / 256u);
    return width;
}

/* The nodes above the blocks' in the tile p, and the tile's own at entry. */
static void pack_nodes(uint8_t *p, uint8_t *entry)
{
    uint32_t side, r, c, k;
    const uint8_t *from = p;
    uint8_t *to = p + 1024;
    for (side = 8; side > 0; side /= 2) {
        uint8_t *row = side > 1 ? to : entry;
        for (r = 0; r < side; r++)
            for (c = 0; c < side; c++) {
                uint32_t max = 0, sum = 3;
                for (k = 0; k < 4; k++) {
                    const uint8_t *n = from + 4 * ((2 * r + k / 2) * 2 * side + 2 * c + k % 2);
                    max = get16(n) > max ? get16(n) : max;
                    sum += get16(n + 2);
                }
                put16(row + 4 * (r * side + c), max);
                put16(row + 4 * (r * side + c) + 2, sum / 4);
            }
        from = to;
        to += 4 * side * side;
    }
}

/* all: also the tiles that are flat get their nodes and index. */
static uint8_t *pack_file(unsigned bits, block_fn *block, const void *ctx, int all, size_t *len)
{
    const size_t largest = TERRAIN_CELLS + 65536;
    uint32_t rows = 1u << (bits - 9u), cols = 1u << (bits - 8u), r, c, i;
    size_t n = TERRAIN_HDR + 16u * (size_t)rows * cols, cap = n + 2 * largest;
    uint8_t *f = calloc(cap, 1);
    for (r = 0; r < rows && f != NULL; r++)
        for (c = 0; c < cols; c++) {
            uint8_t *d, *p;
            uint32_t units = 0, base = 0;
            int flat = !all;
            if (n + largest > cap) {
                uint8_t *g = realloc(f, cap * 2);
                if (g == NULL) {
                    free(f);
                    return NULL;
                }
                f = g;
                memset(f + cap, 0, cap);
                cap *= 2;
            }
            d = f + TERRAIN_HDR + 16u * ((size_t)r * cols + c);
            p = f + n;
            for (i = 0; i < 256; i++) {
                int32_t v[256];
                block(ctx, r * 16u + i / 16u, c * 16u + i % 16u, v);
                units += pack_block(v, p + TERRAIN_INDEX + 8 * i, p + TERRAIN_CELLS + 32u * units, units, p + 4 * i);
                base = i == 0 ? get16(p) : base;
                flat = flat && units == 0 && get16(p + 4 * i) == base;
            }
            if (flat) {
                memset(p, 0, largest);
                put16(d + 8, base);
                put16(d + 10, base);
                put16(d + 12, base);
                continue;
            }
            pack_nodes(p, d + 10);
            put32(d, (uint32_t)(n / 32u));
            put32(d + 4, TERRAIN_CELLS / 32u + units);
            n += TERRAIN_CELLS + 32u * (size_t)units;
        }
    if (f == NULL)
        return NULL;
    memcpy(f, "OFSDTERR\2\0", 10);
    f[10] = (uint8_t)bits;
    f[11] = 4;
    f[12] = 8;
    put32(f + 16, (uint32_t)n);
    seal(f, n);
    *len = n;
    return f;
}

static uint8_t *pack(const land *l, size_t *len) { return pack_file(l->bits, land_block, l, 0, len); }

/* Mountains of up to `peak` metres with valleys of a few cells, from sines. */
static void mountains(land *l, double peak)
{
    uint32_t r, c;
    for (r = 0; r < l->rows; r++)
        for (c = 0; c < l->cols; c++) {
            double x = c, y = r, h;
            h = 0.5 + 0.25 * sin(x * 0.045 + 2.0 * sin(y * 0.021)) + 0.25 * sin(y * 0.052 + 1.5 * sin(x * 0.033));
            h *= 0.35 + 0.65 * fabs(sin(x * 0.61 + 1.7 * sin(y * 0.17)) * cos(y * 0.53 + sin(x * 0.29)));
            h = (h - 0.12) * peak;
            l->h[r * l->cols + c] = h > 0.0 ? (int32_t)h : 0;
        }
}

static terrain *open_land(const land *l, uint8_t **file, size_t *len)
{
    char err[96] = "";
    terrain *t;
    *file = pack(l, len);
    if (*file == NULL)
        return NULL;
    t = terrain_open(*file, *len, err, sizeof err);
    if (t == NULL)
        t_fail(__FILE__, __LINE__, "terrain_open: %s", err);
    return t;
}

/* ---- the file ------------------------------------------------------------------------- */

/* Opens a copy in a block of exactly its size, so that a sanitizer sees any
 * byte read past it. */
static int opens(const uint8_t *f, size_t len)
{
    char err[96] = "";
    uint8_t *copy = malloc(len > 0 ? len : 1);
    terrain *t;
    int ok;
    if (copy == NULL)
        return -1;
    memcpy(copy, f, len);
    t = terrain_open(copy, len, err, sizeof err);
    ok = t != NULL;
    T_ASSERT(ok == (err[0] == '\0'));
    terrain_close(t);
    free(copy);
    return ok;
}

static void test_format(void)
{
    static const uint8_t widths[] = {3, 5, 7, 9, 16, 32, 128, 255};
    static const uint16_t levels[] = {0, 4 * 255, 1024, 1024 + 4 * 63, 1280, 1280 + 4 * 15, 1344, 1344 + 4 * 3};
    int32_t h[32 * 32];
    land l = {10, 256, 1008, 32, 32, NULL}; /* across longitude 0 */
    uint8_t *f, *d, *p, *e, id[TERRAIN_HDR];
    char err[96] = "";
    size_t len = 0, n, i;
    uint32_t units;
    unsigned got = 0;
    terrain *t;

    T_CASE("terrain file");
    for (i = 0; i < 32 * 32; i++)
        h[i] = i / 32 < 16 ? (i % 32 < 16 ? (int32_t)(i % 2) : 100 + (int32_t)(i % 16)) : (int32_t)(i * 8);
    l.h = h;
    f = pack(&l, &len);
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    t = terrain_open(f, len, NULL, 0);
    T_ASSERT(t != NULL);
    if (t != NULL) {
        uint32_t r, c;
        T_EQ_INT(terrain_bits(t), 10);
        T_ASSERT(terrain_memory(t) < 1024);
        for (r = 0; r < 512; r++)
            for (c = 0; c < 1024; c++) {
                int32_t have = terrain_height(t, (r << 22) + (uint32_t)(rnd64() >> 42), (c << 22) + (uint32_t)(rnd64() >> 42));
                int32_t want = land_at(&l, r, c), over = have - want;
                if (over < 0 || over > (want >= 4096 ? 16 : 0))
                    got++;
            }
        T_EQ_INT(got, 0);
        T_EQ_INT(terrain_height(t, 0x80000000u, 0), 0);
        T_EQ_INT(terrain_height(t, 0xffffffffu, 0xffffffffu), 0);
        terrain_close(t);
    }
    terrain_close(NULL);

    T_CASE("terrain file cut short");
    got = 0;
    for (n = 0; n < len; n++)
        got += opens(f, n) != 0;
    T_EQ_INT(got, 0);
    T_EQ_INT(opens(f, len), 1);
    /* cut, but with a header that agrees, and then also with a directory that does */
    d = f + TERRAIN_HDR + 16 * 7; /* of the last tile, whose cells end the file */
    units = get32(d + 4);
    T_ASSERT(get32(d) + units == len / 32);
    for (n = 1; n <= (len - TERRAIN_HDR) / 32; n++) {
        uint8_t *g = malloc(len);
        if (g == NULL)
            break;
        memcpy(g, f, len);
        put32(g + 16, (uint32_t)(len - 32 * n));
        seal(g, len - 32 * n);
        got += opens(g, len - 32 * n) != 0;
        if (n < units && len - 32 * n >= TERRAIN_HDR + 16 * 8) {
            put32(g + TERRAIN_HDR + 16 * 7 + 4, units - (uint32_t)n);
            seal(g, len - 32 * n);
            got += opens(g, len - 32 * n) != 0;
        }
        free(g);
    }
    T_EQ_INT(got, 0);

    T_CASE("terrain file damaged");
    for (i = 0; i < len; i += i < 400 ? 1 : 97) {
        f[i] ^= 0x10;
        got += opens(f, len) != 0;
        f[i] ^= 0x10;
    }
    T_EQ_INT(got, 0);
    /* Changed in earnest: with a checksum that fits. */
#define REFUSED(at, size, change)       \
    do {                                \
        uint8_t keep_[8];               \
        memcpy(keep_, at, size);        \
        change;                         \
        seal(f, len);                   \
        T_EQ_INT(opens(f, len), 0);     \
        memcpy(at, keep_, size);        \
    } while (0)
    REFUSED(f + 8, 1, f[8] = 1); /* the version before */
    REFUSED(f + 10, 1, f[10] = 9);
    REFUSED(f + 10, 1, f[10] = 17);
    REFUSED(f + 10, 1, f[10] = 11); /* the directory would be longer */
    REFUSED(f + 11, 1, f[11] = 5);
    REFUSED(f + 12, 1, f[12] = 7);
    for (i = 13; i < 32; i++) {
        if (i >= 16 && i < 24)
            continue;
        REFUSED(f + i, 1, f[i] = 1);
    }
    p = f + 32u * (size_t)get32(d);
    REFUSED(d, 4, put32(d, 0));                  /* flat, but with a length */
    REFUSED(d, 4, put32(d, get32(d) - 1));       /* in the tile before */
    REFUSED(d, 4, put32(d, 0xffffffffu));
    REFUSED(d + 4, 4, put32(d + 4, units - 1));  /* something left behind it */
    REFUSED(d + 4, 4, put32(d + 4, units + 1));  /* past the end */
    REFUSED(d + 4, 4, put32(d + 4, 0xffffffffu)); /* overflows */
    REFUSED(d + 4, 4, put32(d + 4, 106));
    REFUSED(d + 8, 2, put16(d + 8, 1));          /* flat and not */
    REFUSED(d + 10, 2, put16(d + 10, get16(d + 10) + 1));
    REFUSED(d + 10, 2, put16(d + 10, 0x8000));
    REFUSED(d + 12, 2, put16(d + 12, get16(d + 12) - 1));
    REFUSED(d + 14, 2, d[15] = 1);
    e = f + TERRAIN_HDR; /* a tile of the sea */
    T_EQ_INT(get32(e), 0);
    REFUSED(e, 4, put32(e, 6));
    REFUSED(e + 4, 4, put32(e + 4, 107));
    REFUSED(e + 8, 2, put16(e + 8, 5));
    REFUSED(e + 8, 6, (put16(e + 8, 0xfffe), put16(e + 10, 0xfffe), put16(e + 12, 0xfffe)));
    REFUSED(e + 14, 2, e[14] = 1);
    for (i = 0; i < sizeof levels / sizeof levels[0]; i++) { /* the nodes are those of the cells */
        REFUSED(p + levels[i], 2, put16(p + levels[i], get16(p + levels[i]) + 1));
        REFUSED(p + levels[i] + 2, 2, put16(p + levels[i] + 2, get16(p + levels[i] + 2) + 1));
    }
    for (i = 1360; i < TERRAIN_INDEX; i++)
        REFUSED(p + i, 1, p[i] = 1);
    for (e = p + TERRAIN_INDEX; e[3] != 8; e += 8)
        ;
    for (i = 0; i < sizeof widths; i++)
        REFUSED(e, 8, e[3] = widths[i]);
    REFUSED(e, 8, e[2] = 0);                              /* no step */
    REFUSED(e, 8, e[1] = 0x80);                           /* below the sea */
    REFUSED(e, 8, put16(e, INT16_MAX));                   /* over INT16_MAX with its cells */
    REFUSED(e, 8, put16(e + 4, 0xffff));                  /* outside */
    REFUSED(e, 8, put16(e + 4, units - 107 - 7));         /* its last unit is outside */
    REFUSED(e, 8, e[3] = 0);                              /* flat, but with a step and an offset */
    REFUSED(e, 8, e[6] = 1);
    for (i = 0; p[TERRAIN_INDEX + 8 * i + 3] != 0; i++)
        ;
    REFUSED(p + TERRAIN_INDEX + 8 * i, 8, put16(p + TERRAIN_INDEX + 8 * i + 4, 1)); /* flat, with an offset */
    p += TERRAIN_CELLS + 32u * (size_t)get16(e + 4);
    REFUSED(p, 1, p[0] ^= 0x80); /* another cell, by 2 km: the block's mean is off */
#undef REFUSED
    seal(f, len);
    T_EQ_INT(opens(f, len), 1);

    /* Opened again: the header has to be the one of the check, the directory
     * is looked at, and nothing behind it. */
    T_CASE("terrain file opened again");
    T_EQ_INT(terrain_check(f, len, id, err, sizeof err), 0);
    T_EQ_INT(memcmp(id, f, sizeof id), 0);
    e = malloc(len);
    T_ASSERT(e != NULL);
    if (e != NULL) {
        memcpy(e, f, len);
        memset(e + TERRAIN_HDR + 16 * 8, 0xa5, len - TERRAIN_HDR - 16 * 8);
        t = terrain_reopen(e, len, id, err, sizeof err);
        T_ASSERT(t != NULL);
        terrain_close(t);
        T_EQ_INT(terrain_check(e, len, id, err, sizeof err), -1);
        T_ASSERT(err[0] != '\0');
        memcpy(id, f, sizeof id);
        T_ASSERT(terrain_reopen(e, len - 1, id, NULL, 0) == NULL);
        T_ASSERT(terrain_reopen(e, len - 32, id, NULL, 0) == NULL);
        T_ASSERT(terrain_reopen(NULL, 0, id, NULL, 0) == NULL);
        id[40] ^= 1;
        T_ASSERT(terrain_reopen(e, len, id, NULL, 0) == NULL);
        id[40] ^= 1;
        put32(e + TERRAIN_HDR + 16 * 7, 0x7fffffffu); /* cannot be, with this checksum, but is not followed */
        T_ASSERT(terrain_reopen(e, len, id, NULL, 0) == NULL);
        free(e);
    }

    /* blocks of a tile may share their cells */
    T_CASE("terrain blocks that share cells");
    for (i = 0; i < 32 * 32; i++)
        h[i] = (int32_t)(i % 16 * 9);
    free(f);
    f = pack(&l, &len);
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    d = f + TERRAIN_HDR + 16 * 4; /* east of longitude 0: two such blocks, one north of the other */
    p = f + 32u * (size_t)get32(d);
    T_ASSERT(p[TERRAIN_INDEX + 3] == 8 && p[TERRAIN_INDEX + 128 + 3] == 8);
    put16(p + TERRAIN_INDEX + 128 + 4, get16(p + TERRAIN_INDEX + 4));
    seal(f, len);
    T_EQ_INT(opens(f, len), 1);
    free(f);
}

/* Which tiles a place needs: every one of the nine that has bytes, no other,
 * and none twice. Tiles here and there, so that flat ones are between them. */
static void some_tiles(const void *ctx, uint32_t brow, uint32_t bcol, int32_t v[256])
{
    uint32_t tile = (brow >> 4) * 32u + (bcol >> 4), i;
    for (i = 0; i < 256; i++)
        v[i] = 0;
    if ((((const uint8_t *)ctx)[tile / 8] >> (tile % 8) & 1) != 0)
        v[(brow * 7 + bcol) % 256] = 1 + (int32_t)(tile % 3);
}

static void test_around(void)
{
    uint8_t set[64], *f, *want;
    size_t len = 0, i, n, k, j;
    unsigned round, bad = 0, most = 0;
    T_CASE("terrain around a place");
    for (round = 0; round < 4; round++) {
        terrain *t;
        for (i = 0; i < sizeof set; i++)
            set[i] = round == 0 ? 0 : round == 1 ? 0xff : (uint8_t)(rnd64() & (round == 2 ? 0xffu : 0x55u));
        f = pack_file(13, some_tiles, set, 0, &len);
        t = f != NULL ? terrain_open(f, len, NULL, 0) : NULL;
        want = malloc(len / 32 + 1);
        T_ASSERT(t != NULL && want != NULL);
        if (t == NULL || want == NULL) {
            terrain_close(t);
            free(want);
            free(f);
            return;
        }
        for (i = 0; i < 16 * 32; i++) {
            terrain_range r[TERRAIN_AROUND];
            uint32_t lat = (uint32_t)(i / 32) << 27 | (uint32_t)(rnd64() >> 37), lon = (uint32_t)(i % 32) << 27 | (uint32_t)(rnd64() >> 37);
            bad += terrain_tile(t, lat, lon) != i;
            memset(want, 0, len / 32 + 1);
            for (j = 0; j < 9; j++) {
                size_t row = i / 32 + j / 3, at;
                if (row < 1 || row > 16)
                    continue;
                at = TERRAIN_HDR + 16 * ((row - 1) * 32 + (i + 31 + j % 3) % 32);
                memset(want + get32(f + at), 1, get32(f + at + 4));
            }
            n = terrain_around(t, lat, lon, r);
            most = n > most ? (unsigned)n : most;
            for (k = 0; k < n && k < TERRAIN_AROUND; k++) {
                bad += r[k].len == 0 || r[k].off % 32 != 0 || r[k].len % 32 != 0 || r[k].off + r[k].len > len;
                for (j = r[k].off / 32; j < (r[k].off + r[k].len) / 32 && j < len / 32; j++)
                    want[j] ^= 1;
            }
            for (j = 0; j < len / 32; j++)
                bad += want[j] != 0;
            bad += round == 0 && n != 0;
        }
        T_EQ_INT(terrain_tile(t, 0x80000000u, 0), 15 * 32); /* the pole is in the last row */
        T_EQ_INT(terrain_tile(t, 0xffffffffu, 0xffffffffu), 16 * 32 - 1);
        T_ASSERT(terrain_memory(t) < 16384);
        terrain_close(t);
        free(want);
        free(f);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(most <= TERRAIN_AROUND && most > 3);
}

static void test_fixture(void)
{
    static const char path[] = "tests/fixtures/radio/terrain-10.bin";
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long len;
    char line[256], err[96] = "";
    terrain *t;
    unsigned looked = 0, wrong = 0;

    T_CASE("terrain fixture");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    rewind(f);
    data = malloc((size_t)len);
    T_ASSERT(data != NULL && fread(data, 1, (size_t)len, f) == (size_t)len);
    fclose(f);
    t = terrain_open(data, (size_t)len, err, sizeof err);
    T_EQ_STR(err, "");
    f = fopen("tests/fixtures/radio/terrain-10.tsv", "r");
    T_ASSERT(f != NULL);
    if (t != NULL && f != NULL)
        while (fgets(line, sizeof line, f) != NULL) {
            char *end;
            unsigned long lat = strtoul(line, &end, 10), lon;
            if (line[0] == '#' || end == line)
                continue;
            lon = strtoul(end, &end, 10);
            looked++;
            wrong += terrain_height(t, (uint32_t)lat, (uint32_t)lon) != (int32_t)strtol(end, NULL, 10);
        }
    T_ASSERT(looked > 500);
    T_EQ_INT(wrong, 0);
    if (f != NULL)
        fclose(f);
    terrain_close(t);
    free(data);
}

/* ---- P.526, as it is written ------------------------------------------------------------ */

static double ref_knife(double nu)
{
    return nu > -0.78 ? 6.9 + 20.0 * log10(sqrt((nu - 0.1) * (nu - 0.1) + 1.0) + nu - 0.1) : 0.0;
}

/* One point of a profile seen from both antennas, eq. 49, 51 and 53. */
typedef struct {
    double d, hts, hrs, ae, wave;
    double stim, srim, numax;
} ref_view;

static void ref_point(ref_view *v, double di, double hi)
{
    double up = hi + di * (v->d - di) / (2.0 * v->ae);
    v->stim = fmax(v->stim, (up - v->hts) / di);
    v->srim = fmax(v->srim, (up - v->hrs) / (v->d - di));
    v->numax = fmax(v->numax, (up - (v->hts * (v->d - di) + v->hrs * di) / v->d) *
                                  sqrt(2.0 * v->d / (v->wave * di * (v->d - di))));
}

static void ref_begin(ref_view *v, double d, double hts, double hrs, double ae, double wave)
{
    v->d = d;
    v->hts = hts;
    v->hrs = hrs;
    v->ae = ae;
    v->wave = wave;
    v->stim = v->srim = v->numax = -1e30;
}

/* The bare sea level, closely enough: all along, and where each antenna's
 * horizon is. */
static void ref_sea(ref_view *v)
{
    double lo = 1e-6 * v->d, hi = (1.0 - 1e-6) * v->d, ta = sqrt(2.0 * v->ae * v->hts), tb = v->d - sqrt(2.0 * v->ae * v->hrs);
    int i;
    for (i = 1; i < 400; i++)
        ref_point(v, v->d * i / 400.0, 0.0);
    for (i = 0; i < 100; i++) { /* the middle third of what is left holds the maximum of nu */
        double a = lo + (hi - lo) / 3.0, b = hi - (hi - lo) / 3.0;
        ref_view x = *v, y = *v;
        x.numax = y.numax = -1e30;
        ref_point(&x, a, 0.0);
        ref_point(&y, b, 0.0);
        if (x.numax > y.numax)
            hi = b;
        else
            lo = a;
    }
    ref_point(v, 0.5 * (lo + hi), 0.0);
    if (ta < v->d)
        ref_point(v, ta, 0.0);
    if (tb > 0.0)
        ref_point(v, tb, 0.0);
}

/* Eq. 50 to 57. */
static double ref_bullington(const ref_view *v)
{
    double str = (v->hrs - v->hts) / v->d, luc, db, nu;
    if (v->stim < str) {
        luc = ref_knife(v->numax);
    } else {
        db = (v->hrs - v->hts + v->srim * v->d) / (v->stim + v->srim);
        nu = (v->hts + v->stim * db - (v->hts * (v->d - db) + v->hrs * db) / v->d) *
             sqrt(2.0 * v->d / (v->wave * db * (v->d - db)));
        luc = ref_knife(nu);
    }
    return luc + (1.0 - exp(-luc / 6.0)) * (10.0 + 0.02 * v->d / 1000.0);
}

/* Section 3.1.1, in its practical units (with more digits). */
static double ref_beyond(double d, double h1, double h2, double ae, double mhz, double beta, double k)
{
    double a = ae / 1000.0, x, y[2], g[2], f;
    int i;
    x = 2.18838 * beta * pow(mhz, 1.0 / 3.0) * pow(a, -2.0 / 3.0) * d / 1000.0;
    y[0] = 9.57802e-3 * beta * pow(mhz, 2.0 / 3.0) * pow(a, -1.0 / 3.0) * h1;
    y[1] = 9.57802e-3 * beta * pow(mhz, 2.0 / 3.0) * pow(a, -1.0 / 3.0) * h2;
    for (i = 0; i < 2; i++) {
        double b = beta * y[i];
        g[i] = b > 2.0 ? 17.6 * sqrt(b - 1.1) - 5.0 * log10(b - 1.1) - 8.0 : 20.0 * log10(b + 0.1 * b * b * b);
        g[i] = fmax(g[i], 2.0 + 20.0 * log10(k));
    }
    f = x >= 1.6 ? 11.0 + 10.0 * log10(x) - 17.6 * x : -20.0 * log10(x) - 5.6488 * pow(x, 1.425);
    return -(f + g[0] + g[1]);
}

static void ref_ground(double ae, double mhz, double eps, double sigma, double *beta, double *k)
{
    double g = 17987.547 * sigma / mhz;
    *k = 0.36268 * pow(ae / 1000.0 * mhz, -1.0 / 3.0) * pow((eps - 1.0) * (eps - 1.0) + g * g, -0.25) *
         sqrt(eps * eps + g * g);
    *beta = (1.0 + 1.6 * pow(*k, 2.0) + 0.67 * pow(*k, 4.0)) / (1.0 + 4.5 * pow(*k, 2.0) + 1.53 * pow(*k, 4.0));
}

/* The same for a path with a share of sea: between the two surfaces. */
static double ref_mixed(double d, double h1, double h2, double ae, double mhz, double sea)
{
    double bl, kl, bs, ks;
    ref_ground(ae, mhz, 22.0, 0.003, &bl, &kl);
    ref_ground(ae, mhz, 80.0, 5.0, &bs, &ks);
    bl = 1.0; /* "over land above 20 MHz, over sea above 300 MHz" */
    bs = mhz >= 300.0 ? 1.0 : bs;
    return ref_beyond(d, h1, h2, ae, mhz, bl + sea * (bs - bl), pow(kl, 1.0 - sea) * pow(ks, sea));
}

/* Section 3.2. */
static double ref_sphere(double d, double h1, double h2, double ae, double mhz, double sea)
{
    double wave = 299.792458 / mhz, dlos = sqrt(2.0 * ae) * (sqrt(h1) + sqrt(h2));
    if (d < dlos) {
        double c = (fmax(h1, h2) - fmin(h1, h2)) / (h1 + h2), m = d * d / (4.0 * ae * (h1 + h2)), b, d1, d2, h, need, a;
        b = 2.0 * sqrt((m + 1.0) / (3.0 * m)) *
            cos(PI_D / 3.0 + acos(fmin(1.0, 3.0 * c / 2.0 * sqrt(3.0 * m / pow(m + 1.0, 3.0)))) / 3.0);
        d1 = d / 2.0 * (1.0 + b);
        d2 = d - d1;
        h = ((fmax(h1, h2) - d1 * d1 / (2.0 * ae)) * d2 + (fmin(h1, h2) - d2 * d2 / (2.0 * ae)) * d1) / d;
        need = 0.552 * sqrt(d1 * d2 * wave / d);
        if (h > need)
            return 0.0;
        a = ref_mixed(d, h1, h2, 0.5 * pow(d / (sqrt(h1) + sqrt(h2)), 2.0), mhz, sea);
        return a < 0.0 ? 0.0 : (1.0 - h / need) * a;
    }
    return fmax(0.0, ref_mixed(d, h1, h2, ae, mhz, sea));
}

/* The surface through the four cells' centres around a place, which is given
 * in cells from those of row 0 and column 0. Beyond a pole goes on as before it. */
static double surface(const terrain *t, double row, double col)
{
    double r = floor(row), c = floor(col), h[4];
    unsigned i;
    for (i = 0; i < 4; i++) {
        double at = r + (i >> 1);
        h[i] = terrain_cell(t, at < 0.0 ? 0 : at > t->rows - 1.0 ? t->rows - 1u : (uint32_t)at,
                            (uint32_t)(int64_t)(c + (i & 1)) & (t->cols - 1u));
    }
    row -= r;
    col -= c;
    return (h[0] * (1.0 - col) + h[1] * col) * (1.0 - row) + (h[2] * (1.0 - col) + h[3] * col) * row;
}

/* All points of a profile, one after the other: where the course crosses the
 * lines between the cells' centres, and where the ground begins and ceases to
 * count. */
#define POINTS 60000u

typedef struct {
    unsigned n;
    double d[POINTS], h[POINTS];
} profile;

static profile g_profile;

static double cubic(const double c[4], double k) { return c[0] + c[1] * k + c[2] * k * k + c[3] * k * k * k; }

static void ref_add(const terrain *t, const radio_piece *p, double k, double v, double d)
{
    double u = p->line0 + p->step * k - (double)t->cols;
    v -= (double)t->cols;
    if (g_profile.n < POINTS) {
        g_profile.d[g_profile.n] = d;
        g_profile.h[g_profile.n++] = p->rows ? surface(t, u, v) : surface(t, v, u);
    }
}

static void ref_profile(const terrain *t, radio_course *c)
{
    const radio_piece *p;
    double at = 0.0;
    g_profile.n = 0;
    while ((p = radio_course_piece(c, t, &at)) != NULL) {
        double k0 = p->lo;
        if (p->lo > p->hi)
            continue;
        if (p->cut_lo)
            ref_add(t, p, p->lo, cubic(p->v, p->lo), cubic(p->d, p->lo));
        while (k0 < p->hi) {
            double k1 = floor(k0) + 1.0 < p->hi ? floor(k0) + 1.0 : p->hi, v0 = cubic(p->v, k0), v1 = cubic(p->v, k1), i;
            for (i = floor(fmin(v0, v1)) + 1.0; i <= fmax(v0, v1); i += 1.0) {
                double part = (i - v0) / (v1 - v0);
                ref_add(t, p, k0 + part * (k1 - k0), i, cubic(p->d, k0) * (1.0 - part) + cubic(p->d, k1) * part);
            }
            if (k1 == floor(k1))
                ref_add(t, p, k1, v1, cubic(p->d, k1));
            k0 = k1;
        }
        if (p->lo == floor(p->lo))
            ref_add(t, p, p->lo, cubic(p->v, p->lo), cubic(p->d, p->lo));
        if (p->cut_hi)
            ref_add(t, p, p->hi, cubic(p->v, p->hi), cubic(p->d, p->hi));
    }
}

/* The ground the engine puts under an antenna: the lowest of nine cells around
 * each of the four points that are nearest, and evenly from one to the next. */
static double ref_floor(const terrain *t, const radio_pos *p)
{
    double row = (p->lat < 0x80000000u ? p->lat : 0x80000000u) / 4294967296.0 * t->cols - 0.5, col = p->lon / 4294967296.0 * t->cols - 0.5;
    double r = floor(row), c = floor(col), low[4] = {1e9, 1e9, 1e9, 1e9};
    int i, k;
    for (i = 0; i < 4; i++)
        for (k = 0; k < 9; k++)
            low[i] = fmin(low[i], surface(t, r + (i >> 1) + k / 3 - 1.0, c + (i & 1) + k % 3 - 1.0));
    row -= r;
    col -= c;
    return (low[0] * (1.0 - col) + low[1] * col) * (1.0 - row) + (low[2] * (1.0 - col) + low[3] * col) * row;
}

/* Diffraction loss over the terrain and over a smooth earth, every point
 * looked at. Returns the length. */
static double ref_loss(const terrain *t, const radio_pos *a, const radio_pos *b, double mhz, double *over_terrain,
                       double *over_smooth)
{
    double wave = 299.792458 / mhz, ga = a->alt_cm / 100.0, gb = b->alt_cm / 100.0, fa, fb, ha, hb, sa, sb, sea, lba;
    double top = 0.0, ta = 0.0, tb = 0.0, d, part;
    radio_knot ka, kb;
    radio_course c;
    ref_view v, w;
    unsigned i;
    ga = fmax(ga, 10.0);
    gb = fmax(gb, 10.0);
    fa = ref_floor(t, a);
    fb = ref_floor(t, b);
    ha = fmax(ga, fa + 10.0);
    hb = fmax(gb, fb + 10.0);
    if (ha > hb) /* the lower end first, like the engine */
        return ref_loss(t, b, a, mhz, over_terrain, over_smooth);
    radio_knot_at(&ka, a->lat, a->lon, terrain_bits(t));
    radio_knot_at(&kb, b->lat, b->lon, terrain_bits(t));
    radio_course_between(&c, &ka, &kb);
    d = c.length;
    ref_begin(&v, d, ha, hb, AE, wave);
    ref_sea(&v);
    ref_begin(&w, d, ha, hb, AE, wave);
    ref_sea(&w);
    ref_profile(t, &c);
    for (i = 0; i < g_profile.n; i++) {
        double di = g_profile.d[i], hi = g_profile.h[i], over = hi - (ha * (d - di) + hb * di) / d;
        if (hi <= 0.0)
            continue;
        ref_point(&v, di, hi);
        top = fmax(top, over); /* eq. 61 */
        ta = fmax(ta, over / di);
        tb = fmax(tb, over / (d - di));
    }
    /* all of it from three cells on */
    part = fmin(fmax(d / (2.0 * PI_D * RADIO_EARTH_M / t->cols) - 2.0, 0.0), 1.0);
    lba = ref_bullington(&v) * part;
    radio_profile_fit(t, &c, &sa, &sb, &sea);
    if (top > 0.0) {
        sa -= part * top * ta / (ta + tb);
        sb -= part * top * tb / (ta + tb);
    }
    sa = ha - fmin(sa, fa);
    sb = hb - fmin(sb, fb);
    ref_begin(&w, d, sa, sb, AE, wave);
    ref_sea(&w);
    *over_smooth = ref_sphere(d, ga, gb, AE, mhz, sea);
    *over_terrain = fmax(*over_smooth, lba + ref_sphere(d, sa, sb, AE, mhz, sea) - ref_bullington(&w));
    return d;
}

/* What ITU-R's own implementation has for the smooth profile of its validation
 * example Kippure to Dalton (P.1812, b2iseac): 95.3 MHz, horizontal (beta is
 * 1), 235.1 km, effective heights 734.45 and 154.81 m, an earth of 3 radii. */
static void test_reference(void)
{
    const double d = 235100.0, h1 = 734.4522796, h2 = 154.8142878, ae = 3.0 * 6371000.0;
    ref_view v;
    T_CASE("P.526 reference");
    ref_begin(&v, d, h1, h2, ae, 299.792458 / 95.3);
    ref_sea(&v);
    T_ASSERT(fabs(ref_bullington(&v) - 13.84863239) < 0.001);
    T_ASSERT(fabs(ref_sphere(d, h1, h2, ae, 95.3, 0.0) - 13.921474) < 0.001);
}

/* ---- the search ---------------------------------------------------------------------------- */

#define ALPS_BITS 14u
#define ALPS_SIDE 384u

static radio_pos pos(double lat_deg, double lon_deg, double alt_m, int ground)
{
    radio_pos p;
    p.lat = (uint32_t)((lat_deg + 90.0) * (4294967296.0 / 360.0));
    p.lon = (uint32_t)(int64_t)(lon_deg * (4294967296.0 / 360.0));
    p.alt_cm = (int32_t)(alt_m * 100.0);
    p.ground = (uint8_t)(ground != 0);
    return p;
}

/* A place `cells` or so from another. */
static radio_pos away(const radio_pos *p, double metres, double course, double alt_m, int ground)
{
    double up = metres / 111194.9, lat = p->lat / (4294967296.0 / 360.0) - 90.0, lon = p->lon / (4294967296.0 / 360.0);
    lat += up * cos(course);
    lat = lat > 89.9 ? 89.9 : lat < -89.9 ? -89.9 : lat;
    lon += up * sin(course) / cos(lat * PI_D / 180.0);
    return pos(lat, lon > 180.0 ? lon - 360.0 : lon, alt_m, ground);
}

/* Heights that aircraft and masts have, low ones as often as high ones. */
static double some_height(void) { return pow(10.0, rnd(0.5, 4.15)); }

/* The same as radio_profile_search and radio_profile_top, point by point. */
static void walk(const terrain *t, radio_course *c, radio_profile *o)
{
    unsigned i, pass;
    ref_profile(t, c);
    for (pass = 0; pass < 2; pass++) /* first whether anything reaches the line of sight, then the rest */
        for (i = 0; i < g_profile.n; i++) {
            double d = g_profile.d[i], h = g_profile.h[i], far = o->length - d, bare = h - o->ha - (o->hb - o->ha) * d / o->length;
            double e = bare + d * far * 0.5 / AE;
            if (h <= 0.0)
                continue;
            if (pass == 0) {
                if (e >= 0.0)
                    o->over = 1;
                else
                    o->q = fmin(o->q, e * e / (d * far));
            } else if (o->over) {
                o->sa = fmax(o->sa, e / d);
                o->sb = fmax(o->sb, e / far);
                o->top = fmax(o->top, bare);
                o->ta = fmax(o->ta, bare / d);
                o->tb = fmax(o->tb, bare / far);
            }
        }
}

static int near(double a, double b, double rel) { return fabs(a - b) <= rel * (fabs(a) + fabs(b)) + 1e-12; }

static void compare_search(const terrain *t, const radio_pos *a, const radio_pos *b, double q, unsigned *over, unsigned *bad)
{
    radio_knot ka, kb;
    radio_course c;
    radio_profile p = {0}, w;
    radio_knot_at(&ka, a->lat, a->lon, terrain_bits(t));
    radio_knot_at(&kb, b->lat, b->lon, terrain_bits(t));
    radio_course_between(&c, &ka, &kb);
    p.length = c.length;
    p.ha = a->alt_cm / 100.0;
    p.hb = b->alt_cm / 100.0;
    p.q = q;
    w = p;
    radio_profile_search(t, &c, &p);
    if (p.over)
        radio_profile_top(t, &c, &p);
    walk(t, &c, &w);
    *over += (unsigned)p.over;
    if (p.over != w.over)
        ++*bad;
    else if (!p.over && !near(p.q, w.q, 1e-9))
        ++*bad;
    else if (p.over && (!near(p.sa, w.sa, 1e-9) || !near(p.sb, w.sb, 1e-9) || fabs(p.top - w.top) > 1e-6 ||
                        fabs(p.ta - w.ta) > 1e-11 || fabs(p.tb - w.tb) > 1e-11))
        ++*bad;
}

static void test_search(const terrain *t)
{
    unsigned over = 0, bad = 0, i;
    T_CASE("profile search finds what a full walk finds");
    for (i = 0; i < 20000; i++) {
        radio_pos a = pos(rnd(41.0, 52.0), rnd(2.0, 14.0), some_height(), 0), b;
        double far = i % 8 == 0 ? rnd(4e5, 9e5) : pow(10.0, rnd(3.0, 5.6));
        b = away(&a, far, rnd(0.0, 2.0 * PI_D), some_height(), 0);
        compare_search(t, &a, &b, i % 2 == 0 ? 0.6 * 2.35 / (2.0 * far) : 1e-9, &over, &bad);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(over > 3000 && over < 17000);
}

/* A low antenna and an aircraft that just clears the hills: now it is the
 * closest approach that counts, wherever on the way it is. */
static void test_grazing(const terrain *hills)
{
    unsigned over = 0, bad = 0, i;
    T_CASE("profile search along low hills");
    for (i = 0; i < 100000; i++) {
        double low = pow(10.0, rnd(1.0, 2.6)), high = rnd(2000.0, 12000.0), far = sqrt(2.0 * AE) * (sqrt(low) + sqrt(high));
        radio_pos a = pos(rnd(41.0, 52.0), rnd(2.0, 14.0), 0.0, 0), b;
        far *= rnd(0.5, 1.0);
        b = away(&a, far, rnd(0.0, 2.0 * PI_D), high, 0);
        a.alt_cm = (int32_t)(100.0 * (low + terrain_height(hills, a.lat, a.lon)));
        compare_search(hills, &a, &b, 0.6 * 2.35 / (2.0 * far), &over, &bad);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(over > 2500 && over < 75000);
}

/* The lines are crossed where the great circle does: a cell's size is what
 * matters. */
static void test_course(const terrain *t)
{
    const double turn = 2.0 * PI_D / t->cols;
    double worst = 0.0, worst_len = 0.0, most_gap = 0.0;
    unsigned i, lost = 0;
    T_CASE("lines on the great circle");
    for (i = 0; i < 4000; i++) {
        radio_pos a = pos(rnd(-75.0, 75.0), rnd(-180.0, 180.0), 100.0, 0), b;
        radio_knot ka, kb;
        radio_course c;
        const radio_piece *p;
        double at = 0.0, gc, end = 0.0;
        if (i % 4 == 0)
            b = pos(rnd(-89.0, 89.0), rnd(-180.0, 180.0), 100.0, 0);
        else
            b = away(&a, pow(10.0, rnd(3.5, 6.1)), rnd(0.0, 2.0 * PI_D), 100.0, 0);
        radio_knot_at(&ka, a.lat, a.lon, terrain_bits(t));
        radio_knot_at(&kb, b.lat, b.lon, terrain_bits(t));
        radio_course_between(&c, &ka, &kb);
        gc = atan2(sqrt(pow(ka.y * kb.z - ka.z * kb.y, 2.0) + pow(ka.z * kb.x - ka.x * kb.z, 2.0) + pow(ka.x * kb.y - ka.y * kb.x, 2.0)),
                   ka.x * kb.x + ka.y * kb.y + ka.z * kb.z);
        worst_len = fmax(worst_len, fabs(gc - c.angle));
        while ((p = radio_course_piece(&c, t, &at)) != NULL) {
            int32_t k, n = p->last - p->first;
            double was = p->beg;
            if (fabs(p->from - end) > 1.0)
                lost++;
            end = p->from + p->len;
            if (p->beg > p->end)
                continue;
            if (fabs(cubic(p->d, p->beg) - p->from) > 0.01 || fabs(cubic(p->d, p->end) - end) > 0.01)
                lost++;
            for (k = p->first; k <= p->last; k += 1 + n / 7) {
                /* its place in the grid, against the distance from a */
                double u = (p->line0 + k * p->step - (double)t->cols + 0.5) * turn, v = (cubic(p->v, k) - t->cols + 0.5) * turn;
                double la = (p->rows ? u : v) - 0.5 * PI_D, lo = p->rows ? v : u, s = cubic(p->d, k) / RADIO_EARTH_M, x, y, z, off;
                x = (ka.x * sin(c.angle - s) + kb.x * sin(s)) / sin(c.angle);
                y = (ka.y * sin(c.angle - s) + kb.y * sin(s)) / sin(c.angle);
                z = (ka.z * sin(c.angle - s) + kb.z * sin(s)) / sin(c.angle);
                if (k == p->first && k - was > 1.0 && !p->cut_lo)
                    lost++;
                if (fabs(z) > 0.966) /* beyond 75 degrees lines are further apart */
                    continue;
                off = sqrt(pow(x - cos(la) * cos(lo), 2.0) + pow(y - cos(la) * sin(lo), 2.0) + pow(z - sin(la), 2.0));
                worst = fmax(worst, off * RADIO_EARTH_M);
                most_gap = fmax(most_gap, cubic(p->d, k + 1.0) - cubic(p->d, k));
            }
        }
        if (fabs(end - c.length) > 1.0 && c.sin_angle > 1e-6)
            lost++;
    }
    T_ASSERT(worst_len < 1e-9);
    T_ASSERT(worst < 180.0);
    T_ASSERT(most_gap < 1.5 * turn * RADIO_EARTH_M); /* metres from one line to the next: a diagonal at most */
    T_EQ_INT(lost, 0);
}

static void test_loss(const terrain *t)
{
    static const uint32_t freqs[] = {118000000u, F_VHF, 136975000u, 243000000u, 400000000u, 30000000u};
    unsigned i, bad = 0, dear = 0, swapped = 0, n = 0, lost = 0;
    double worst = 0.0;
    T_CASE("loss against P.526 over every point");
    for (i = 0; i < 6000; i++) {
        uint32_t f = freqs[i % 6];
        radio_pos a = pos(rnd(41.0, 52.0), rnd(2.0, 14.0), some_height(), i % 3 == 0), b;
        radio_link l, back;
        double terr, smooth, d, slant;
        b = away(&a, i % 8 == 0 ? rnd(3e5, 9e5) : pow(10.0, rnd(3.0, 5.6)), rnd(0.0, 2.0 * PI_D), some_height(), 0);
        radio_path(t, NULL, &a, &b, f, &l);
        radio_path(t, NULL, &b, &a, f, &back);
        if (l.loss_db != back.loss_db || l.terrain_db != back.terrain_db || l.dist_cm != back.dist_cm)
            swapped++;
        d = ref_loss(t, &a, &b, f / 1e6, &terr, &smooth);
        if (l.why == RADIO_FAR && back.why == RADIO_FAR && l.terrain_db == 0.0f && l.snr_db < 4.0f && back.snr_db < 4.0f) {
            lost++; /* the engine did not look; it would have made no difference */
            if (fmax(l.snr_db + l.loss_db, back.snr_db + back.loss_db) - smooth - 20.0 * log10(4.0 * PI_D * d * f / 299792458.0) > 4.05)
                bad++;
            continue;
        }
        slant = hypot(2.0 * sqrt((RADIO_EARTH_M + fmax(10.0, a.alt_cm / 100.0)) * (RADIO_EARTH_M + fmax(10.0, b.alt_cm / 100.0))) *
                      sin(d / 2.0 / RADIO_EARTH_M), fmax(10.0, a.alt_cm / 100.0) - fmax(10.0, b.alt_cm / 100.0));
        terr = terr - smooth;
        smooth += 20.0 * log10(4.0 * PI_D * slant * f / 299792458.0);
        worst = fmax(worst, fabs(l.terrain_db - terr));
        if (fabs(l.loss_db - smooth - terr) > 0.03 || fabs(l.terrain_db - terr) > 0.03)
            bad++;
        dear += terr > 10.0;
        n++;
    }
    T_ASSERT(worst < 0.01 && n > 4000);
    T_EQ_INT(bad, 0);
    T_EQ_INT(swapped, 0);
    T_ASSERT(dear > 500 && lost < 2500);
}

/* Nothing is heard beyond radio_reach_cm, over any ground; and the bound is
 * close where it is wanted, between aircraft far up. */
static void test_reach(const terrain *t)
{
    static const uint32_t freqs[] = {118000000u, F_VHF, 136975000u, 30000000u, 400000000u, 2000000000u};
    unsigned i, beyond = 0, heard = 0;
    double loosest = 0.0;
    radio_pos a, b;
    T_CASE("reach");
    for (i = 0; i < 40000; i++) {
        uint32_t f = freqs[i % 6], reach;
        radio_link l;
        double high = i % 50 == 0 ? 90000.0 : 14000.0;
        a = pos(rnd(41.0, 52.0), rnd(2.0, 14.0), pow(10.0, rnd(0.0, log10(high))), (int)(rnd64() & 1));
        b = a;
        b.alt_cm = (int32_t)(100.0 * pow(10.0, rnd(0.0, log10(high))));
        b.ground = (uint8_t)(rnd64() & 1);
        reach = radio_reach_cm(&a, b.alt_cm, b.ground, f);
        T_ASSERT(reach > 1000000u);
        b = away(&a, fmin(reach / 100.0, 2.0e6) * (i % 2 ? rnd(0.9, 1.3) : rnd(0.1, 1.3)), rnd(0.0, 2.0 * PI_D), b.alt_cm / 100.0, b.ground);
        radio_path(i % 4 == 0 ? NULL : t, NULL, &a, &b, f, &l);
        if (radio_quality(l.snr_db, 1) == RADIO_Q_NONE)
            continue;
        heard++;
        beyond += l.dist_cm > reach;
    }
    T_EQ_INT(beyond, 0);
    T_ASSERT(heard > 10000);
    /* The last place where one still hears the other, over sea and over land;
     * a station that was heard stays open down to RADIO_SNR_EDGE -
     * RADIO_SNR_HYST, and all of that is within reach. */
    for (i = 0; i < 1500; i++) {
        int cruise = i % 3 == 0;
        uint32_t f = cruise ? F_VHF : freqs[i % 6];
        double far = 0.0, step, bound;
        a = pos(0.0, -30.0, cruise ? rnd(8000.0, 13000.0) : some_height(), !cruise && i % 2);
        b = pos(0.0, 0.0, cruise ? rnd(8000.0, 13000.0) : some_height(), 0);
        bound = radio_reach_cm(&a, b.alt_cm, 0, f) / 100.0;
        for (step = 1.0e6; step > 10.0; step *= 0.5) {
            radio_link l, up;
            b.lat = a.lat + (uint32_t)((far + step) / 111194.9 * 11930464.7);
            b.lon = a.lon;
            radio_path(i % 4 ? t : NULL, NULL, &a, &b, f, &l);
            radio_path(i % 4 ? t : NULL, NULL, &b, &a, f, &up);
            if (radio_quality(l.snr_db, 1) != RADIO_Q_NONE)
                far += step;
            /* and the same with the other as the sender */
            if (radio_quality(up.snr_db, 1) != RADIO_Q_NONE)
                beyond += up.dist_cm > radio_reach_cm(&b, a.alt_cm, a.ground, f);
        }
        beyond += far > bound;
        if (cruise)
            loosest = fmax(loosest, bound / far);
    }
    T_EQ_INT(beyond, 0);
    T_ASSERT(loosest < 1.01);
}

/* The router looks for receivers by the reach of the highest there is, so it
 * never falls as either end climbs: not by a centimetre. */
static void test_reach_rises(void)
{
    static const uint32_t freqs[] = {30000000u, 118000000u, F_VHF, 136975000u, 243000000u, 400000000u, 3000000000u};
    unsigned i, k, fell = 0;
    T_CASE("reach rises with height");
    for (i = 0; i < 7u * 4u * 8u; i++) {
        uint32_t f = freqs[i % 7], last_a = 0, last_b = 0;
        radio_pos a = {0, 0, 0, 0}, b = {0, 0, 0, 0};
        int32_t fixed = (int32_t)(100.0 * some_height());
        double h;
        a.ground = (uint8_t)(i / 7 & 1);
        for (k = 0, h = -300.0; h < 9.0e6; k++, h += h < 5.0e5 ? 150.0 + rnd(0.0, 50.0) : 0.005 * h) {
            uint32_t r;
            a.alt_cm = (int32_t)h;
            b.alt_cm = fixed;
            r = radio_reach_cm(&a, fixed, (int)(i / 14 & 1), f);
            fell += r < last_a;
            last_a = r;
            r = radio_reach_cm(&b, a.alt_cm, (int)(i / 14 & 1), f);
            fell += r < last_b;
            last_b = r;
        }
        T_ASSERT(k > 3000);
    }
    for (i = 0; i < 300000; i++) {
        uint32_t f = freqs[i % 7];
        radio_pos a = {0, 0, 0, 0};
        int32_t h = (int32_t)(100.0 * some_height()), more = i % 3 ? (int32_t)(rnd64() % 100u) : (int32_t)(rnd64() % 100000u);
        uint32_t r;
        a.alt_cm = (int32_t)(100.0 * some_height());
        a.ground = (uint8_t)(rnd64() & 1);
        r = radio_reach_cm(&a, h, (int)(i & 1), f);
        fell += radio_reach_cm(&a, h + more, (int)(i & 1), f) < r;
        a.alt_cm += more;
        fell += radio_reach_cm(&a, h, (int)(i & 1), f) < r;
    }
    T_EQ_INT(fell, 0);
}

/* ---- whole paths ------------------------------------------------------------------------------ */

/* Sea with rectangles of one height on it, over the whole globe if need be. */
typedef struct {
    uint32_t row0, row1, col0, col1; /* ends included */
    int32_t h;
} box;

typedef struct {
    const box *b;
    unsigned n;
} boxes;

static void boxes_block(const void *ctx, uint32_t brow, uint32_t bcol, int32_t v[256])
{
    const boxes *x = ctx;
    uint32_t i, k;
    for (i = 0; i < 256; i++)
        v[i] = 0;
    for (k = 0; k < x->n; k++) {
        const box *b = &x->b[k];
        if (brow < b->row0 / 16u || brow > b->row1 / 16u || bcol < b->col0 / 16u || bcol > b->col1 / 16u)
            continue;
        for (i = 0; i < 256; i++) {
            uint32_t row = brow * 16u + i / 16u, col = bcol * 16u + i % 16u;
            if (row >= b->row0 && row <= b->row1 && col >= b->col0 && col <= b->col1)
                v[i] = b->h;
        }
    }
}

static terrain *open_boxes(unsigned bits, const box *b, unsigned n, uint8_t **file)
{
    char err[96] = "";
    size_t len = 0;
    terrain *t = NULL;
    boxes x;
    x.b = b;
    x.n = n;
    *file = pack_file(bits, boxes_block, &x, 0, &len);
    if (*file != NULL)
        t = terrain_open(*file, len, err, sizeof err);
    T_EQ_STR(err, "");
    return t;
}

/* One ridge half way between two aircraft at 1,000 m, 97.73 km apart, worked
 * out by hand. Wave 2.3513 m; the bulge of the earth there is
 * 48.9 km^2 / 2 ae = 140.5 m, so a ridge of 2,000 m stands 1,140.5 m over the
 * line. It falls to the sea within a cell on either side, so both aircraft
 * see its crest, 48.86 km away: nu = 1140.5 sqrt(2 * 97730 / 2.3513) / 48865
 * = 6.73, J = 29.4 dB, and eq. 57 adds (1 - e^-4.9) (10 + 0.02 * 97.7) = 11.9. */
static void test_ridge(void)
{
    /* 40 cells of 2.44 km along a meridian, the ridge on the cell in the middle */
    box ridge = {5020, 5020, 0, 0, 2000};
    uint8_t *file;
    terrain *t;
    radio_pos a, b;
    radio_link l, none;
    int32_t alt;
    float before = 1e9f;
    T_CASE("one ridge");
    ridge.col1 = (1u << ALPS_BITS) - 1u;
    t = open_boxes(ALPS_BITS, &ridge, 1, &file);
    T_ASSERT(t != NULL);
    if (t == NULL) {
        free(file);
        return;
    }
    a.lat = 5000u * 0x40000u + 0x20000u;
    a.lon = b.lon = 0x12345678u;
    a.alt_cm = b.alt_cm = 100000;
    a.ground = b.ground = 0;
    b.lat = a.lat + 40u * 0x40000u;
    radio_path(t, NULL, &a, &b, F_VHF, &l);
    radio_path(NULL, NULL, &a, &b, F_VHF, &none);
    T_ASSERT(fabs(l.dist_cm / 100.0 - 97729.0) < 100.0);
    T_ASSERT(fabs((double)l.terrain_db - 41.27) < 0.02);
    T_ASSERT(fabs((double)(l.loss_db - none.loss_db) - (double)l.terrain_db) < 0.001 && none.terrain_db == 0.0f);
    T_EQ_INT(l.why, RADIO_TERRAIN);
    T_EQ_INT(l.quality, RADIO_Q_NONE);
    T_EQ_INT(none.why, RADIO_HEARD);
    /* From higher up the ridge matters less and less, and then not at all. */
    for (alt = 100000; alt <= 1200000; alt += 5000) {
        a.alt_cm = b.alt_cm = alt;
        radio_path(t, NULL, &a, &b, F_VHF, &l);
        T_ASSERT(l.terrain_db <= before);
        before = l.terrain_db;
    }
    T_ASSERT(before == 0.0f);
    T_EQ_INT(l.why, RADIO_HEARD);
    /* An antenna whose cell is higher than itself stands on the lower ground
     * beside it; one far below all of that is lifted out of it. */
    a.lat = 5020u * 0x40000u + 0x20000u;
    b.lat = a.lat + 0x40000u * 10u;
    a.alt_cm = 5000;
    b.alt_cm = 300000;
    radio_path(t, NULL, &a, &b, F_VHF, &l);
    radio_path(NULL, NULL, &a, &b, F_VHF, &none);
    T_ASSERT(l.terrain_db == 0.0f && l.loss_db == none.loss_db);
    terrain_close(t);
    free(file);
}

/* The golden paths of tests/fixtures/radio/gen.py, which shares nothing with
 * the engine. */
static void test_golden(void)
{
    FILE *f = fopen("tests/fixtures/radio/path.tsv", "r");
    char line[1024], held[512] = "-";
    uint8_t *file = NULL;
    terrain *t = NULL;
    unsigned rows = 0, i;
    T_CASE("golden paths");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    while (fgets(line, sizeof line, f) != NULL) {
        char *v[26], *p = line;
        double tol;
        radio_pos e[2];
        radio_link l;
        for (i = 0; i < 26 && p != NULL; i++) {
            v[i] = p;
            p = strchr(p, '\t');
            if (p != NULL)
                *p++ = '\0';
        }
        if (line[0] == '#' || i < 26)
            continue;
        if (strcmp(held, v[11]) != 0) {
            box b[4];
            unsigned n = 0;
            terrain_close(t);
            free(file);
            t = NULL;
            file = NULL;
            snprintf(held, sizeof held, "%s", v[11]);
            for (p = v[11]; strcmp(held, "-") != 0 && *p != '\0' && n < 4; n++) {
                b[n].row0 = (uint32_t)strtoul(p, &p, 10);
                b[n].row1 = (uint32_t)strtoul(p + 1, &p, 10);
                b[n].col0 = (uint32_t)strtoul(p + 1, &p, 10);
                b[n].col1 = (uint32_t)strtoul(p + 1, &p, 10);
                b[n].h = (int32_t)strtol(p + 1, &p, 10);
                p += *p == ';';
                if (b[n].row1 >= 1u << (strtoul(v[10], NULL, 10) - 1u)) /* from pole to pole */
                    b[n].row1 = (1u << (strtoul(v[10], NULL, 10) - 1u)) - 1u;
            }
            if (n > 0)
                t = open_boxes((unsigned)strtoul(v[10], NULL, 10), b, n, &file);
            T_ASSERT((t != NULL) == (n > 0));
        }
        for (i = 0; i < 2; i++) {
            e[i].lat = (uint32_t)strtoul(v[1 + 4 * i], NULL, 10);
            e[i].lon = (uint32_t)strtoul(v[2 + 4 * i], NULL, 10);
            e[i].alt_cm = (int32_t)strtol(v[3 + 4 * i], NULL, 10);
            e[i].ground = v[4 + 4 * i][0] == 'g';
        }
        rows++;
        for (i = 0; i < 2; i++) {
            static const char *const whys[] = {"heard", "far", "terrain", "skip", "absorbed"};
            const char *why = v[22 + 3 * i];
            double want = strtod(v[17 + i], NULL);
            radio_path(t, NULL, &e[i], &e[1 - i], (uint32_t)strtoul(v[9], NULL, 10), &l);
            tol = strtod(v[12], NULL);
            if (fabs(l.dist_cm - tol) > 100.0 + 1e-6 * tol)
                t_fail(__FILE__, __LINE__, "%s: %.0f cm", v[0], (double)l.dist_cm);
            if (fabs((double)l.snr_db - want) > strtod(v[19], NULL) && (want > 0.0 || l.snr_db > 0.0f))
                t_fail(__FILE__, __LINE__, "%s: SNR %.2f, not %.2f", v[0], (double)l.snr_db, want);
            if (want > 0.0 && (fabs((double)l.loss_db - strtod(v[13], NULL)) > strtod(v[14], NULL) ||
                               fabs((double)l.terrain_db - strtod(v[15], NULL)) > strtod(v[16], NULL)))
                t_fail(__FILE__, __LINE__, "%s: loss %.2f, terrain %.2f", v[0], (double)l.loss_db, (double)l.terrain_db);
            if (l.quality < strtoul(v[20 + 3 * i], NULL, 10) || l.quality > strtoul(v[21 + 3 * i], NULL, 10))
                t_fail(__FILE__, __LINE__, "%s: quality %u", v[0], l.quality);
            if (strncmp(why, "any", 3) != 0 && strncmp(why, whys[l.why], strlen(whys[l.why])) != 0)
                t_fail(__FILE__, __LINE__, "%s: why %u, not %s", v[0], l.why, why);
        }
    }
    T_ASSERT(rows >= 40);
    fclose(f);
    terrain_close(t);
    free(file);
}

/* The horizon everyone knows, 1.23 (sqrt(h1) + sqrt(h2)) NM with heights in
 * feet: clean before it, gone soon after; and higher is never worse. */
static void test_horizon(void)
{
    static const double feet[] = {1500.0, 5000.0, 10000.0, 20000.0, 35000.0, 43000.0};
    unsigned i, k;
    T_CASE("smooth earth");
    for (i = 0; i < sizeof feet / sizeof feet[0]; i++) {
        double nm = 1.23 * (sqrt(50.0) + sqrt(feet[i]));
        radio_pos mast = pos(10.0, 20.0, 50.0 * 0.3048, 1), at;
        radio_link up, down;
        double h, last;
        at = away(&mast, 0.8 * nm * 1852.0, 0.0, feet[i] * 0.3048, 0);
        radio_path(NULL, NULL, &mast, &at, F_VHF, &up);
        radio_path(NULL, NULL, &at, &mast, F_VHF, &down);
        T_ASSERT(up.snr_db > 20.0f && down.snr_db > 15.0f && up.snr_db > down.snr_db);
        T_ASSERT(up.terrain_db == 0.0f && up.loss_db == down.loss_db);
        at = away(&mast, (nm + 40.0) * 1852.0, 0.0, feet[i] * 0.3048, 0);
        radio_path(NULL, NULL, &mast, &at, F_VHF, &up);
        T_EQ_INT(up.quality, RADIO_Q_NONE);
        T_EQ_INT(up.why, RADIO_FAR);
        /* what the earth takes away, without the spreading over a longer way */
        for (k = 0, last = 1e9, h = 10.0; k < 60; k++, h *= 1.15) {
            double d, slant, bent;
            at.alt_cm = (int32_t)(h * 100.0);
            radio_path(NULL, NULL, &mast, &at, F_VHF, &up);
            d = sin(up.dist_cm / 200.0 / RADIO_EARTH_M) * 2.0;
            slant = hypot(d * sqrt((RADIO_EARTH_M + 50.0 * 0.3048) * (RADIO_EARTH_M + h)), h - 50.0 * 0.3048);
            bent = (double)up.loss_db - 20.0 * log10(4.0 * PI_D * slant * F_VHF / 299792458.0);
            T_ASSERT(bent < last + 0.02 && bent > -0.01); /* P.526 itself has a step of 0.02 dB in the height gain */
            last = bent;
        }
        T_ASSERT(last < 0.01);
    }
}

static int same_link(const radio_link *a, const radio_link *b)
{
    return a->quality == b->quality && a->why == b->why && a->dist_cm == b->dist_cm && a->snr_db == b->snr_db &&
           a->loss_db == b->loss_db && a->terrain_db == b->terrain_db;
}

static void test_many(const terrain *t)
{
    static const uint32_t freqs[] = {F_VHF, 5649000u, 243000000u};
    radio_env env = {1767182400, 90.0f};
    radio_pos rx[40];
    radio_link out[41], one;
    unsigned i, k, bad = 0;
    T_CASE("many receivers");
    for (i = 0; i < 600; i++) {
        unsigned n = i % 41u;
        uint32_t f = freqs[i % 3];
        radio_pos tx = pos(rnd(42.0, 51.0), rnd(3.0, 13.0), some_height(), (int)(rnd64() & 1));
        memset(&out[n], 0x5a, sizeof out[n]);
        one = out[n];
        for (k = 0; k < n; k++)
            rx[k] = away(&tx, pow(10.0, rnd(2.0, 6.0)), rnd(0.0, 2.0 * PI_D), some_height(), (int)(rnd64() & 1));
        radio_path_many(i % 5 ? t : NULL, i % 2 ? &env : NULL, &tx, f, rx, n, out);
        bad += memcmp(&one, &out[n], sizeof one) != 0; /* nothing behind the last */
        for (k = 0; k < n; k++) {
            radio_path(i % 5 ? t : NULL, i % 2 ? &env : NULL, &tx, &rx[k], f, &one);
            bad += !same_link(&one, &out[k]);
        }
    }
    T_EQ_INT(bad, 0);
}

/* What a path gets without its terrain looked at, or with only some of it, is
 * what all of the calculation gives. That is had from a grid that knows
 * nothing of its maxima: every bound is INT16_MAX, so no path is over it and
 * no cell is left out. */
static void test_shortcuts(const terrain *t, const land *from)
{
    static const uint32_t freqs[] = {F_VHF, 118000000u, 243000000u, 30000000u};
    size_t len = 0, node, n;
    uint8_t *file = pack_file(from->bits, land_block, from, 1, &len);
    terrain *blind = file != NULL ? terrain_open(file, len, NULL, 0) : NULL;
    unsigned level, i, bad = 0, over_all = 0, open = 0, wrong = 0;
    T_CASE("shortcuts give what the full calculation gives");
    T_ASSERT(blind != NULL);
    if (blind == NULL) {
        free(file);
        return;
    }
    n = (size_t)(blind->cols >> 8) * (blind->rows >> 8);
    for (node = 0; node < n; node++) { /* no tile is flat in this file, so all heights stay */
        uint32_t j;
        for (j = 0; j < 340; j++)
            put16(file + 32u * (size_t)blind->tiles[node].off + 4 * j, INT16_MAX);
        blind->tiles[node].node.max = INT16_MAX;
    }
    blind->highest = INT16_MAX;
    for (level = TERRAIN_TILE_BITS + 1; level <= blind->top; level++) {
        n = (size_t)(blind->cols >> level) * (blind->rows >> level);
        for (node = 0; node < n; node++)
            blind->nodes[level][node].max = INT16_MAX;
    }
    for (i = 0; i < 40000; i++) {
        int cruise = i % 4 != 0, mast = i % 8 == 0;
        uint32_t f = freqs[i % 7 < 4 ? 0 : i % 4];
        radio_pos a = pos(rnd(40.0, 53.0), rnd(0.0, 16.0), cruise ? rnd(6000.0, 13000.0) : some_height(), mast), b;
        radio_batch x;
        radio_link l, full, back;
        radio_band band;
        b = away(&a, cruise ? 9.0e5 * sqrt(rnd(0.0, 1.0)) : pow(10.0, rnd(3.0, 5.7)), rnd(0.0, 2.0 * PI_D),
                 cruise ? rnd(6000.0, 13000.0) : some_height(), 0);
        if (mast)
            a.alt_cm = (int32_t)(100.0 * (terrain_height(t, a.lat, a.lon) + rnd(10.0, 100.0)));
        radio_path(t, NULL, &a, &b, f, &l);
        radio_path(blind, NULL, &a, &b, f, &full);
        bad += l.quality != full.quality || l.why != full.why || fabs((double)(l.loss_db - full.loss_db)) > 1e-4;
        radio_path(t, NULL, &b, &a, f, &back);
        bad += back.loss_db != l.loss_db;
        open += l.quality != RADIO_Q_NONE;
        /* And if it is over all ground, then it is: point by point. */
        memset(&x, 0, sizeof x);
        x.n = 1;
        x.lat1 = a.lat;
        x.lon1 = a.lon;
        x.alt1 = (float)fmax(10.0, a.alt_cm * 0.01);
        x.lat[0] = b.lat;
        x.lon[0] = b.lon;
        x.alt[0] = x.above[0] = (float)fmax(10.0, b.alt_cm * 0.01);
        radio_band_of(&band, f);
        radio_far_plain(&band, &x);
        {
            radio_ray y = {a.lat, a.lon, b.lat, b.lon, (double)x.length[0], (double)x.alt1, (double)x.alt[0], (double)x.clear[0], 0, 0};
            radio_knot ka, kb;
            radio_course c;
            unsigned k;
            if (!radio_over_all(t, &band.wave, &y))
                continue;
            over_all++;
            radio_knot_at(&ka, a.lat, a.lon, terrain_bits(t));
            radio_knot_at(&kb, b.lat, b.lon, terrain_bits(t));
            radio_course_between(&c, &ka, &kb);
            ref_profile(t, &c);
            for (k = 0; k < g_profile.n; k++) {
                double d = g_profile.d[k], far = c.length - d;
                double line = (y.h1 * far + y.h2 * d) / c.length - d * far * 0.5 / AE - 0.78 * sqrt(band.wave.length * d * far / (2.0 * c.length));
                wrong += line < g_profile.h[k];
            }
        }
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(wrong, 0);
    T_ASSERT(over_all > 5000 && over_all < 35000 && open > 5000);
    terrain_close(blind);
    free(file);
}

/* Eight at a time against the plain version. */
static void test_lanes(void)
{
    static const uint32_t freqs[] = {118000000u, F_VHF, 136975000u, 30000000u, 400000000u, 3000000000u};
    double free_db = 0.0, bare_db = 0.0, snr_db = 0.0, length = 0.0, clear = 0.0;
    unsigned i, k, bent = 0, lost = 0, differ = 0;
    T_CASE("vector against scalar");
    for (i = 0; i < 40000; i++) {
        radio_batch x, y;
        radio_band b;
        radio_pos tx = pos(rnd(-90.0, 90.0), rnd(-180.0, 180.0), pow(10.0, rnd(1.0, 4.6)), 0);
        radio_band_of(&b, freqs[i % 6]);
        memset(&x, 0, sizeof x);
        x.n = 1u + i % RADIO_LANES;
        x.lat1 = tx.lat;
        x.lon1 = tx.lon;
        x.alt1 = (float)(tx.alt_cm / 100.0);
        x.ground1 = (uint32_t)(rnd64() & 1);
        for (k = 0; k < RADIO_LANES; k++) {
            radio_pos p = away(&tx, i % 9 == 0 ? rnd(0.0, 2.0e7) : pow(10.0, rnd(1.0, 6.2)), rnd(0.0, 2.0 * PI_D), 0.0, 0);
            x.lat[k] = p.lat;
            x.lon[k] = p.lon;
            x.alt[k] = (float)pow(10.0, rnd(1.0, 4.6));
            x.above[k] = (float)(x.alt[k] * rnd(-0.1, 1.0));
            x.ground[k] = (uint32_t)(rnd64() & 1);
        }
        y = x;
        radio_far(&b, &x);
        radio_far_plain(&b, &y);
        for (k = 0; k < x.n; k++) {
            double shorter = fmin(fabs(y.bare_db[k]), 1e9);
            if (y.length[k] < 1.5e7f) /* towards the antipode a float has less to say */
                length = fmax(length, fabs((double)x.length[k] - (double)y.length[k]) / (1.0 + (double)y.length[k]));
            free_db = fmax(free_db, fabs((double)x.free_db[k] - (double)y.free_db[k]));
            snr_db = fmax(snr_db, fabs((double)x.snr_db[k] - (double)y.snr_db[k]));
            if (shorter < 200.0) {
                bare_db = fmax(bare_db, fabs((double)x.bare_db[k] - (double)y.bare_db[k]));
                clear = fmax(clear, fabs((double)x.clear[k] - (double)y.clear[k]));
            }
            bent += y.bare_db[k] > 1.0f && shorter < 200.0;
            lost += y.lost[k] != 0;
            differ += (x.lost[k] != 0) != (y.lost[k] != 0);
        }
    }
    T_ASSERT(length < 2e-6);
    T_ASSERT(free_db < 0.001 && snr_db < 0.001);
    T_ASSERT(bare_db < 0.01);
    T_ASSERT(bent > 10000 && lost > 10000 && differ < 20);
}

/* The signal changes steadily with the place: one end walks in steps, and
 * every step that changes it by more than 1 dB is halved until it is a metre
 * long. From 4 dB, where nothing is heard any more, to 60. */
static float heard_at(const terrain *t, const radio_pos *a, const radio_pos *from, double metres, double course, double climb, uint32_t f)
{
    radio_pos b = away(from, metres, course, from->alt_cm * 0.01 + climb * metres, from->ground);
    radio_link l;
    radio_path(t, NULL, a, &b, f, &l);
    return fminf(fmaxf(l.snr_db, 4.0f), 60.0f);
}

static void test_steady(const terrain *t)
{
    static const uint32_t freqs[] = {F_VHF, F_VHF, F_VHF, 30000000u, 300000000u};
    unsigned i, k, halved = 0, jumps = 0;
    double worst = 0.0;
    T_CASE("a metre changes little");
    for (i = 0; i < 8000; i++) {
        radio_pos a = pos(rnd(41.0, 48.0), rnd(2.0, 14.0), 0.0, i % 3 == 0), b;
        double far = i % 4 == 0 ? rnd(2.0, 6.0) * 1200.0 : pow(10.0, rnd(3.4, 5.7)), step = pow(10.0, rnd(1.7, 2.7));
        double course = rnd(0.0, 2.0 * PI_D), climb = i % 3 == 0 ? rnd(-1.0, 1.0) : 0.0;
        uint32_t f = freqs[i % 5];
        float was;
        a.alt_cm = (int32_t)(100.0 * (terrain_height(t, a.lat, a.lon) + pow(10.0, rnd(0.5, 4.1))));
        b = away(&a, far, rnd(0.0, 2.0 * PI_D), 0.0, i % 5 == 0);
        b.alt_cm = (int32_t)(100.0 * (terrain_height(t, b.lat, b.lon) + pow(10.0, rnd(0.5, 4.1))));
        was = heard_at(t, &a, &b, 0.0, course, climb, f);
        for (k = 1; k < 25; k++) {
            double x0 = (k - 1) * step, x1 = k * step;
            float now = heard_at(t, &a, &b, x1, course, climb, f), s0 = was, s1 = now;
            was = now;
            if (fabsf(s1 - s0) <= 1.0f)
                continue;
            halved++;
            while (x1 - x0 > 1.0) {
                double mid = 0.5 * (x0 + x1);
                float s = heard_at(t, &a, &b, mid, course, climb, f);
                if (fabsf(s - s0) > fabsf(s1 - s)) {
                    x1 = mid;
                    s1 = s;
                } else {
                    x0 = mid;
                    s0 = s;
                }
            }
            worst = fmax(worst, (double)fabsf(s1 - s0));
            jumps += fabsf(s1 - s0) > 3.0f;
        }
    }
    T_ASSERT(halved > 2000);
    T_EQ_INT(jumps, 0);
    T_ASSERT(worst < 3.0);
}

/* Whatever comes in, an answer of numbers comes out, and the same both ways. */
static void test_anything(const terrain *t)
{
    static const uint32_t odd[] = {0u, 1u, 0x3fffffffu, 0x40000000u, 0x7fffffffu, 0x80000000u, 0x80000001u, 0xc0000000u, 0xffffffffu};
    static const int32_t alts[] = {INT32_MIN, -50000, -1, 0, 1, 999, 1000, 30000, 1200000, 8300000, INT32_MAX};
    static const uint32_t freqs[] = {0u, 1u, 2850000u, 29999999u, 30000000u, F_VHF, 400000000u, 0xffffffffu};
    radio_env envs[3] = {{0, 0.0f}, {INT64_C(4102444800), 200.0f}, {-1, -5.0f}};
    unsigned i, bad = 0, uneven = 0;
    T_CASE("any position, height and frequency");
    for (i = 0; i < 60000; i++) {
        radio_pos p[2];
        radio_link l, back;
        uint32_t f = freqs[rnd64() % 8];
        const terrain *on = rnd64() % 3 ? t : NULL;
        const radio_env *env = rnd64() % 4 ? &envs[rnd64() % 3] : NULL;
        unsigned k;
        for (k = 0; k < 2; k++) {
            p[k].lat = rnd64() % 3 ? odd[rnd64() % 9] : (uint32_t)rnd64();
            p[k].lon = rnd64() % 3 ? odd[rnd64() % 9] : (uint32_t)rnd64();
            p[k].alt_cm = rnd64() % 3 ? alts[rnd64() % 11] : (int32_t)(rnd64() % 1300000);
            p[k].ground = (uint8_t)(rnd64() % 5 ? rnd64() & 1 : rnd64());
        }
        if (i % 7 == 0) { /* next to each other */
            p[1].lat = p[0].lat + (uint32_t)(rnd64() % 3);
            p[1].lon = p[0].lon;
        }
        radio_path(on, env, &p[0], &p[1], f, &l);
        radio_path(on, env, &p[1], &p[0], f, &back);
        uneven += l.loss_db != back.loss_db || l.terrain_db != back.terrain_db || l.dist_cm != back.dist_cm;
        bad += !(l.loss_db >= 0.0f && l.loss_db < 1e9f && l.terrain_db >= 0.0f && l.terrain_db < 1e6f && l.snr_db > -1e9f && l.snr_db < 400.0f);
        bad += l.why > RADIO_ABSORBED || (l.quality == RADIO_Q_NONE) != (l.why != RADIO_HEARD) || (l.quality > 0 && l.quality < RADIO_Q_EDGE);
        bad += l.dist_cm > 2001600000u;
        bad += radio_reach_cm(&p[0], p[1].alt_cm, p[1].ground, f) < (l.quality != RADIO_Q_NONE ? l.dist_cm : 0u);
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(uneven, 0);
}

/* Paths over ground that may be anything: how many gave no answer of numbers. */
static unsigned wild_paths(const terrain *t, unsigned n)
{
    unsigned i, bad = 0;
    for (i = 0; i < n; i++) {
        radio_pos a = pos(rnd(39.0, 53.0), rnd(0.0, 16.0), some_height(), i % 3 == 0), b;
        radio_link l;
        b = away(&a, pow(10.0, rnd(3.0, 5.9)), rnd(0.0, 2.0 * PI_D), some_height(), 0);
        radio_path(t, NULL, &a, &b, F_VHF, &l);
        bad += !(l.loss_db >= 0.0f && l.loss_db < 1e9f && l.terrain_db >= 0.0f && l.snr_db < 400.0f);
        bad += terrain_height(t, a.lat, a.lon) < 0;
    }
    return bad;
}

/* The bytes of an open file change: heights are wrong then, but nothing is
 * read outside of it (a sanitizer sees to that). */
static void test_spoiled(const land *l)
{
    size_t len = 0, i;
    uint8_t *f = pack(l, &len), *own = f != NULL ? malloc(len) : NULL;
    terrain *t = NULL;
    unsigned pass, bad = 0;
    T_CASE("the file changes while it is open");
    if (own != NULL) {
        memcpy(own, f, len); /* a block of exactly its size */
        t = terrain_open(own, len, NULL, 0);
    }
    T_ASSERT(t != NULL);
    for (pass = 0; t != NULL && pass < 12; pass++) {
        for (i = 0; i < len; i++)
            own[i] = pass == 0 ? 0 : pass == 1 ? 0xff : pass < 6 ? (uint8_t)(rnd64() >> 56) : rnd64() % 8 ? f[i] : (uint8_t)(rnd64() >> 56);
        bad += wild_paths(t, 4000);
    }
    T_EQ_INT(bad, 0);
    terrain_close(t);
    free(own);
    free(f);
}

/* The same junk from the start, in a file that is opened by its header alone, unread (terrain_reopen after a check long
 * ago): the directory too can be anything that it lets pass, so tiles say of themselves what is not so. */
static void test_unread(const land *l)
{
    size_t len = 0, i, tiles;
    uint8_t *f = pack(l, &len), *own = f != NULL ? malloc(len) : NULL;
    uint8_t id[TERRAIN_HDR];
    unsigned pass, bad = 0, opened = 0;
    T_CASE("the file is anything when it is opened again");
    T_ASSERT(own != NULL && terrain_check(f, len, id, NULL, 0) == 0);
    tiles = own != NULL ? (size_t)1 << (2u * f[10] - 17u) : 0;
    for (pass = 0; own != NULL && pass < 24; pass++) {
        terrain *t;
        memcpy(own, f, len);
        for (i = TERRAIN_HDR + 16u * tiles; i < len; i++)
            own[i] = pass % 4u == 0 ? 0 : pass % 4u == 1 ? 0xff : (uint8_t)(rnd64() >> 56);
        for (i = 0; i < tiles; i++) { /* heights: they may be from 0 to 32767. Only some of the passes have such */
            uint8_t *e = own + TERRAIN_HDR + 16u * i;
            uint32_t any = (uint32_t)(rnd64() >> 33);
            int flat = e[0] == 0 && e[1] == 0 && e[2] == 0 && e[3] == 0;
            if (pass < 4)
                continue;
            put16(e + 10, any & 0x7fffu);
            put16(e + 12, flat ? any & 0x7fffu : any >> 15 & 0x7fffu);
            if (flat)
                put16(e + 8, any & 0x7fffu);
        }
        t = terrain_reopen(own, len, id, NULL, 0);
        opened += t != NULL;
        if (t != NULL)
            bad += wild_paths(t, 3000);
        terrain_close(t);
        /* and any byte of the directory: refused, or no harm */
        for (i = 0; i < 64; i++) {
            size_t at = TERRAIN_HDR + rnd64() % (16u * tiles);
            uint8_t was = own[at];
            own[at] = (uint8_t)(rnd64() >> 56);
            t = terrain_reopen(own, len, id, NULL, 0);
            if (t != NULL)
                bad += wild_paths(t, 50);
            terrain_close(t);
            own[at] = was;
        }
    }
    T_EQ_INT(opened, 24);
    T_EQ_INT(bad, 0);
    free(own);
    free(f);
}

/* What a careless cp does, over and over: the file is empty, then half of it
 * is there, then all, then something else. */
typedef struct {
    const char *path;
    const uint8_t *f;
    size_t len;
    a32 stop, rounds;
} spoiler;

static void spoil(void *arg)
{
    spoiler *x = arg;
    while (a32_load(&x->stop) == 0) {
        static const char other[4096] = "something else";
        FILE *f = fopen(x->path, "wb"); /* Windows: not while it is mapped */
        if (f != NULL) {
            (void)fwrite(x->f, 1, x->len / 2, f);
            (void)fflush(f);
            (void)fwrite(x->f + x->len / 2, 1, x->len - x->len / 2, f);
            (void)fclose(f);
        }
        f = fopen(x->path, "r+b");
        if (f != NULL) {
            (void)fseek(f, (long)(a32_load(&x->rounds) * 40503u % (x->len - sizeof other)), SEEK_SET);
            (void)fwrite(other, 1, sizeof other, f);
            (void)fclose(f);
        }
        (void)a32_add(&x->rounds, 1);
    }
}

static int write_file(const char *path, const uint8_t *f, size_t len)
{
    FILE *out = fopen(path, "wb");
    int ok = out != NULL && fwrite(f, 1, len, out) == len;
    if (out != NULL)
        ok = fclose(out) == 0 && ok;
    return ok;
}

static void test_cut_short(const land *l)
{
    static const char path[] = "test_radio.terrain";
    size_t len = 0, n = 0;
    uint8_t *f = pack(l, &len);
    const void *map;
    terrain *t;
    spoiler x;
    thread_t by;
    unsigned i, bad = 0, broken = 0;
    T_CASE("the file is cut short and written to while it is mapped");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    memset(&x, 0, sizeof x);
    x.path = path;
    x.f = f;
    x.len = len;
    for (i = 0; i < 20; i++) {
        T_ASSERT(write_file(path, f, len));
        map = fs_map(path, &n);
        T_ASSERT(map != NULL && n == len);
        t = map != NULL ? terrain_open(map, n, NULL, 0) : NULL;
        T_ASSERT(t != NULL && !fs_map_broken(map));
        if (t != NULL) {
            uint32_t from;
            a32_store(&x.stop, 0);
            from = a32_load(&x.rounds);
            T_ASSERT(thread_start(&by, spoil, &x) == 0);
            do
                bad += wild_paths(t, 500);
            while (a32_load(&x.rounds) - from < 20);
            a32_store(&x.stop, 1);
            thread_join(by);
#ifndef _WIN32
            { /* and for good */
                FILE *cut = fopen(path, "wb");
                T_ASSERT(cut != NULL);
                if (cut != NULL)
                    fclose(cut);
            }
#endif
            bad += wild_paths(t, 2000);
            broken += fs_map_broken(map) != 0;
        }
        terrain_close(t);
        fs_unmap(map, n);
    }
    T_EQ_INT(bad, 0);
#ifdef __linux__ /* others may keep what they had */
    T_EQ_INT(broken, 20);
#else
    T_ASSERT(broken <= 20);
#endif
    free(f);
    (void)remove(path);
}

/* Shannon and an aircraft over the Atlantic, round the clock and the year: on
 * the right one of six frequencies they hear each other, on a wrong one not,
 * and the ground is heard better than the aircraft. */
static void test_ocean(const terrain *t)
{
    static const uint32_t freqs[] = {3476000u, 5649000u, 8879000u, 11336000u, 13291000u, 17946000u};
    radio_pos shannon = pos(52.7, -8.9, 30.0, 1);
    unsigned west, month, hour, i;
    T_CASE("HF over the ocean");
    for (west = 30; west <= 50; west += 20) {
        radio_pos far = pos(53.0, -(double)west, 10668.0, 0);
        unsigned works = 0, both = 0, worse = 0;
        for (month = 0; month < 12; month += 3)
            for (hour = 0; hour < 24; hour++) {
                radio_env env = {1768435200 + (int64_t)month * 2629746 + (int64_t)hour * 3600, 70.0f};
                unsigned good = 0;
                for (i = 0; i < 6; i++) {
                    radio_link down, up;
                    radio_path(t, &env, &shannon, &far, freqs[i], &down);
                    radio_path(t, &env, &far, &shannon, freqs[i], &up);
                    T_ASSERT(up.terrain_db == 0.0f && up.loss_db == down.loss_db);
                    good += up.quality != RADIO_Q_NONE && down.quality != RADIO_Q_NONE;
                    worse += up.snr_db < down.snr_db;
                }
                works += good > 0;
                both += good;
            }
        T_ASSERT(works >= (west == 30 ? 90u : 60u)); /* hours of 96 */
        T_ASSERT(both < 400);                         /* of 576 */
        T_EQ_INT(worse, 576);
    }
    T_ASSERT(radio_reach_cm(&shannon, 0, 0, freqs[0]) == UINT32_MAX);
}

static void test_quality(void)
{
    unsigned i, k;
    T_CASE("the quality byte");
    T_EQ_INT(radio_quality(5.99f, 0), RADIO_Q_NONE);
    T_EQ_INT(radio_quality(6.0f, 0), RADIO_Q_EDGE);
    T_EQ_INT(radio_quality(5.99f, 1), RADIO_Q_EDGE);
    T_EQ_INT(radio_quality(4.0f, 1), RADIO_Q_EDGE);
    T_EQ_INT(radio_quality(3.99f, 1), RADIO_Q_NONE);
    T_EQ_INT(radio_quality(40.0f, 0), RADIO_Q_CLEAN);
    T_EQ_INT(radio_quality(1e30f, 0), RADIO_Q_CLEAN);
    T_EQ_INT(radio_quality(-1e30f, 1), RADIO_Q_NONE);
    T_EQ_INT(radio_quality((float)strtod("nan", NULL), 1), RADIO_Q_NONE);
    T_EQ_INT(radio_quality(23.0f, 0), 141); /* half way */
    for (i = RADIO_Q_EDGE; i <= 255; i++)
        T_EQ_INT(radio_quality(radio_snr((uint8_t)i), 0), i);
    T_ASSERT(radio_snr(RADIO_Q_NONE) < 0.0f);
    /* Two equal legs are 3 dB worse than one; a bad one decides. */
    T_ASSERT(fabs((double)(radio_snr(radio_quality_relay(141, 141)) - radio_snr(141)) + 3.01) < 0.15);
    for (i = 0; i <= 255; i++)
        for (k = 0; k <= 255; k++) {
            uint8_t q = radio_quality_relay((uint8_t)i, (uint8_t)k);
            unsigned less = i < k ? i : k;
            T_ASSERT(q == radio_quality_relay((uint8_t)k, (uint8_t)i));
            T_ASSERT(less < RADIO_Q_EDGE ? q == RADIO_Q_NONE : q >= RADIO_Q_EDGE && q <= less);
        }
}

void suite_radio(void)
{
    land alps = {ALPS_BITS, 5900, 60, ALPS_SIDE, ALPS_SIDE + 256u, NULL};
    uint8_t *file = NULL;
    terrain *t = NULL;
    size_t len = 0;

    test_format();
    test_around();
    test_fixture();
    test_reference();
    test_quality();
    test_horizon();
    test_reach_rises();
    test_lanes();
    test_ridge();
    test_golden();
    alps.h = malloc((size_t)alps.rows * alps.cols * sizeof *alps.h);
    if (alps.h != NULL) {
        mountains(&alps, 4500.0);
        t = open_land(&alps, &file, &len);
    }
    T_ASSERT(t != NULL);
    if (t != NULL) {
        test_course(t);
        test_search(t);
        test_loss(t);
        test_reach(t);
        test_steady(t);
        test_shortcuts(t, &alps);
        test_many(t);
        test_anything(t);
        test_ocean(t);
        test_spoiled(&alps);
        test_unread(&alps);
        test_cut_short(&alps);
    }
    terrain_close(t);
    free(file);
    if (alps.h != NULL) {
        mountains(&alps, 250.0);
        t = open_land(&alps, &file, &len);
        T_ASSERT(t != NULL);
        if (t != NULL) {
            test_grazing(t);
            test_shortcuts(t, &alps);
        }
        terrain_close(t);
        free(file);
    }
    free(alps.h);
}
