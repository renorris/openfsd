/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "radio/terrain.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto/crypto.h"
#include "radio/internal.h"
#include "text/server.h"

#define UNIT TERRAIN_UNIT
#define ENTRY 16u /* bytes of a tile in the directory */
#define BEFORE (TERRAIN_CELLS / UNIT) /* units of a tile before its cells */
#define NODES 340u /* maxima and means in a tile */

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

/* Somebody may write to a mapped file while it is checked. What is looked at
 * and then relied on, lengths and offsets, is read once, into a copy. */
static void copy_once(uint8_t *to, const uint8_t *from, size_t n)
{
    const volatile uint8_t *p = from;
    while (n-- > 0)
        *to++ = *p++;
}

static size_t tiles_of(unsigned bits) { return (size_t)1 << (2u * bits - 1u - 2u * TERRAIN_TILE_BITS); }

/* ---- the check ------------------------------------------------------------------- */

/* All of these: NULL when all is well, else what is wrong. The header goes
 * to h. */
static const char *check_header(uint8_t h[TERRAIN_HDR], const uint8_t *data, size_t len)
{
    if (data == NULL || len < TERRAIN_HDR)
        return TE(server_v2_terrain_log_no_header);
    copy_once(h, data, TERRAIN_HDR);
    if (memcmp(h, "OFSDTERR", 8) != 0)
        return TE(server_v2_terrain_log_no_terrain);
    if (le16(h + 8) != 2)
        return TE(server_v2_terrain_log_version);
    if (h[10] < 10 || h[10] > 16)
        return TE(server_v2_terrain_log_bits);
    if (h[11] != TERRAIN_BLOCK_BITS || h[12] != TERRAIN_TILE_BITS)
        return TE(server_v2_terrain_log_sizes);
    if (le16(h + 13) != 0 || h[15] != 0 || le64(h + 24) != 0)
        return TE(server_v2_terrain_log_reserved);
    if (le64(h + 16) != (uint64_t)len)
        return TE(server_v2_terrain_log_length);
    if (len < TERRAIN_HDR + ENTRY * tiles_of(h[10]) || len % UNIT != 0 || len / UNIT > UINT32_MAX)
        return TE(server_v2_terrain_log_bad_length);
    return NULL;
}

/* A tile's entry in the directory. *at: where the next tile that is not flat
 * begins, in units. */
static const char *check_entry(const uint8_t *e, size_t units, size_t *at)
{
    uint32_t off = le32(e), n = le32(e + 4), base = le16(e + 8), max = le16(e + 10), mean = le16(e + 12);
    if (le16(e + 14) != 0)
        return TE(server_v2_terrain_log_reserved);
    if ((base | max | mean) > INT16_MAX)
        return TE(server_v2_terrain_log_tile_below_sea);
    if (off == 0)
        return n == 0 && max == base && mean == base ? NULL : TE(server_v2_terrain_log_tile_not_flat);
    if (base != 0)
        return TE(server_v2_terrain_log_tile_height);
    if (off != *at || n < BEFORE || n > BEFORE + 256u * 8u || n > units - off)
        return TE(server_v2_terrain_log_tile_place);
    *at += n;
    return NULL;
}

/* Highest value and sum of a block's 256. */
static void block_values(const uint8_t *cells, unsigned width, uint32_t *high, uint32_t *sum)
{
    uint32_t hi = 0, s = 0, mask = (1u << width) - 1u, i, k;
    if (width == 8) {
        for (i = 0; i < 256u; i++) {
            hi = cells[i] > hi ? cells[i] : hi;
            s += cells[i];
        }
    } else {
        for (i = 0; i < UNIT * width; i++)
            for (k = 0; k < 8u; k += width) {
                uint32_t v = ((uint32_t)cells[i] >> k) & mask;
                hi = v > hi ? v : hi;
                s += v;
            }
    }
    *high = hi;
    *sum = s;
}

/* The block with an entry in its tile's index, and node n; units of cells in
 * the tile. */
static const char *check_block(const uint8_t *entry, const uint8_t *n, const uint8_t *cells, uint32_t units)
{
    uint8_t e[8];
    uint32_t base, step, width, off, high = 0, sum = 0;
    copy_once(e, entry, sizeof e);
    base = le16(e);
    step = e[2];
    width = e[3];
    off = le16(e + 4);
    if (le16(e + 6) != 0)
        return TE(server_v2_terrain_log_reserved);
    if (base > INT16_MAX)
        return TE(server_v2_terrain_log_block_below_sea);
    if (width == 0) {
        if (step != 0 || off != 0)
            return TE(server_v2_terrain_log_block_flat_cells);
    } else {
        if (width != 1 && width != 2 && width != 4 && width != 8)
            return TE(server_v2_terrain_log_cell_width);
        if (step == 0)
            return TE(server_v2_terrain_log_block_no_step);
        if (off > units || width > units - off) /* 256 cells of width bits are width units */
            return TE(server_v2_terrain_log_block_outside);
        block_values(cells + UNIT * (size_t)off, width, &high, &sum);
    }
    if (base + step * high > INT16_MAX)
        return TE(server_v2_terrain_log_height);
    if (le16(n) != base + step * high || le16(n + 2) != base + (step * sum + 255u) / 256u)
        return TE(server_v2_terrain_log_summary);
    return NULL;
}

/* The tile p, n units long, with its entry in the directory. */
static const char *check_tile(const uint8_t *p, uint32_t n, const uint8_t *entry)
{
    const uint8_t *fine = p, *node = p + 4u * 256u;
    uint32_t side, r, c, i;
    const char *bad = NULL;
    for (i = 0; i < 256u && bad == NULL; i++)
        bad = check_block(p + TERRAIN_INDEX + 8u * i, p + 4u * i, p + TERRAIN_CELLS, n - BEFORE);
    if (bad != NULL)
        return bad;
    /* Each level against the finer one before it, and the directory's last. */
    for (side = 8u; side > 0; side >>= 1) {
        const uint8_t *next = side > 1u ? node + 4u * side * side : NULL;
        node = side > 1u ? node : entry + 10;
        for (r = 0; r < side; r++)
            for (c = 0; c < side; c++) {
                const uint8_t *a = fine + 4u * (2u * r * 2u * side + 2u * c), *b = a + 4u * 2u * side, *m = node + 4u * (r * side + c);
                uint32_t max = le16(a), mean = (le16(a + 2) + le16(a + 6) + le16(b + 2) + le16(b + 6) + 3u) / 4u;
                max = le16(a + 4) > max ? le16(a + 4) : max;
                max = le16(b) > max ? le16(b) : max;
                max = le16(b + 4) > max ? le16(b + 4) : max;
                if (le16(m) != max || le16(m + 2) != mean)
                    return TE(server_v2_terrain_log_summary);
            }
        fine = node;
        node = next;
    }
    for (i = 4u * NODES; i < TERRAIN_INDEX; i++)
        if (p[i] != 0)
            return TE(server_v2_terrain_log_reserved);
    return NULL;
}

/* The header goes to id. */
static const char *check_all(uint8_t id[TERRAIN_HDR], const uint8_t *data, size_t len)
{
    unsigned char sum[32];
    const char *bad = check_header(id, data, len);
    size_t i, n, at;
    if (bad != NULL)
        return bad;
    sha256(data + TERRAIN_HDR, len - TERRAIN_HDR, sum);
    if (memcmp(sum, id + 32, sizeof sum) != 0)
        return TE(server_v2_terrain_log_checksum);
    n = tiles_of(id[10]);
    at = (TERRAIN_HDR + ENTRY * n) / UNIT;
    for (i = 0; i < n && bad == NULL; i++) {
        uint8_t e[ENTRY];
        copy_once(e, data + TERRAIN_HDR + ENTRY * i, sizeof e);
        bad = check_entry(e, len / UNIT, &at);
        if (bad == NULL && le32(e) != 0)
            bad = check_tile(data + UNIT * (size_t)le32(e), le32(e + 4), e);
    }
    return bad != NULL ? bad : at * UNIT != len ? TE(server_v2_terrain_log_behind) : NULL;
}

static void say(char *err, size_t errcap, const char *what)
{
    if (err != NULL && errcap > 0)
        snprintf(err, errcap, "%s", what);
}

int terrain_check(const uint8_t *data, size_t len, uint8_t id[TERRAIN_HDR], char *err, size_t errcap)
{
    const char *bad = check_all(id, data, len);
    if (bad == NULL)
        return 0;
    say(err, errcap, bad);
    return -1;
}

/* ---- opening it ------------------------------------------------------------------- */

/* The levels above a tile's, each from the finer one. */
static const char *build(terrain *t)
{
    unsigned level;
    for (level = TERRAIN_TILE_BITS + 1u; level <= t->top; level++) {
        uint32_t rows = t->rows >> level, cols = t->cols >> level, r, c, k;
        terrain_node *to = calloc((size_t)rows * cols, sizeof *to);
        if (to == NULL)
            return TE(server_v2_terrain_log_no_memory);
        t->nodes[level] = to;
        t->memory += (size_t)rows * cols * sizeof *to;
        for (r = 0; r < rows; r++)
            for (c = 0; c < cols; c++, to++) {
                int32_t sum = 0;
                for (k = 0; k < 4u; k++) {
                    terrain_node from = terrain_node_at(t, level - 1u, 2u * r + (k >> 1), 2u * c + (k & 1u));
                    to->max = from.max > to->max ? from.max : to->max;
                    sum += from.mean;
                }
                to->mean = (int16_t)((sum + 3) / 4);
            }
    }
    return NULL;
}

static const char *fill(terrain *t, unsigned bits, const uint8_t *data, size_t len)
{
    size_t n = tiles_of(bits), at = (TERRAIN_HDR + ENTRY * n) / UNIT, i;
    t->data = data;
    t->units = (uint32_t)(len / UNIT);
    t->bits = bits;
    t->cols = 1u << t->bits;
    t->rows = t->cols >> 1;
    t->top = t->bits - 2u;
    t->tiles = malloc((n + 1u) * sizeof *t->tiles);
    if (t->tiles == NULL)
        return TE(server_v2_terrain_log_no_memory);
    t->memory = sizeof *t + (n + 1u) * sizeof *t->tiles;
    for (i = 0; i < n; i++) {
        uint8_t e[ENTRY];
        const char *bad;
        copy_once(e, data + TERRAIN_HDR + ENTRY * i, sizeof e);
        bad = check_entry(e, len / UNIT, &at);
        if (bad != NULL)
            return bad;
        t->tiles[i].off = le32(e);
        t->tiles[i].node.max = (int16_t)le16(e + 10);
        t->tiles[i].node.mean = (int16_t)le16(e + 12);
        if (t->tiles[i].node.max > t->highest)
            t->highest = t->tiles[i].node.max;
    }
    t->tiles[n].off = (uint32_t)at; /* where the last one ends */
    return at * UNIT != len ? TE(server_v2_terrain_log_behind) : build(t);
}

terrain *terrain_reopen(const uint8_t *data, size_t len, const uint8_t id[TERRAIN_HDR], char *err, size_t errcap)
{
    uint8_t h[TERRAIN_HDR];
    const char *bad = check_header(h, data, len);
    terrain *t = NULL;
    if (bad == NULL && memcmp(h, id, TERRAIN_HDR) != 0)
        bad = TE(server_v2_terrain_log_other_file);
    if (bad == NULL) {
        t = calloc(1, sizeof *t);
        bad = t == NULL ? TE(server_v2_terrain_log_no_memory) : fill(t, h[10], data, len);
    }
    if (bad == NULL)
        return t;
    terrain_close(t);
    say(err, errcap, bad);
    return NULL;
}

terrain *terrain_open(const uint8_t *data, size_t len, char *err, size_t errcap)
{
    uint8_t id[TERRAIN_HDR];
    return terrain_check(data, len, id, err, errcap) == 0 ? terrain_reopen(data, len, id, err, errcap) : NULL;
}

void terrain_close(terrain *t)
{
    unsigned level;
    if (t == NULL)
        return;
    for (level = 0; level < TERRAIN_LEVELS; level++)
        free(t->nodes[level]);
    free(t->tiles);
    free(t);
}

/* ---- questions ----------------------------------------------------------------------- */

unsigned terrain_bits(const terrain *t) { return t->bits; }

size_t terrain_memory(const terrain *t) { return t->memory; }

/* The pole itself, and nonsense beyond it, are in the last row. */
static uint32_t row_of(const terrain *t, uint32_t lat)
{
    uint32_t row = lat >> (32u - t->bits);
    return row < t->rows ? row : t->rows - 1u;
}

int32_t terrain_height(const terrain *t, uint32_t lat, uint32_t lon)
{
    return terrain_cell(t, row_of(t, lat), lon >> (32u - t->bits));
}

uint32_t terrain_tile(const terrain *t, uint32_t lat, uint32_t lon)
{
    return (uint32_t)(terrain_tile_at(t, 0, row_of(t, lat), lon >> (32u - t->bits)) - t->tiles);
}

size_t terrain_around(const terrain *t, uint32_t lat, uint32_t lon, terrain_range out[TERRAIN_AROUND])
{
    uint32_t cols = t->cols >> TERRAIN_TILE_BITS, rows = t->rows >> TERRAIN_TILE_BITS, tile = terrain_tile(t, lat, lon);
    uint32_t row = tile / cols, col = tile % cols, r = row > 0 ? row - 1u : 0, i;
    size_t n = 0;
    for (; r <= row + 1u && r < rows; r++)
        for (i = 0; i < 3u; i++) {
            /* from west to east as the file has them, also over longitude 0 */
            uint32_t c = col == 0 ? (i == 2u ? cols - 1u : i) : col == cols - 1u ? (i == 0 ? 0 : col - 2u + i) : col - 1u + i;
            size_t at = (size_t)r * cols + c, next = at + 1u, off;
            if (t->tiles[at].off == 0)
                continue;
            while (t->tiles[next].off == 0) /* the entry behind the last never is */
                next++;
            off = UNIT * (size_t)t->tiles[at].off;
            if (n == 0 || out[n - 1u].off + out[n - 1u].len != off) {
                out[n].off = off;
                out[n++].len = 0;
            }
            out[n - 1u].len += UNIT * (size_t)t->tiles[next].off - off;
        }
    return n;
}
