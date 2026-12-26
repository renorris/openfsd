/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Global terrain heights for radio paths, read where it lies from a packed
 * grid in memory: a mapped file, of which only the parts are touched that
 * somebody flies over. Pure: no I/O, no clock, no globals. The caller maps the
 * file and keeps it mapped for as long as the terrain is open; lookups
 * allocate nothing and may run on any number of threads at once. Should the
 * bytes change meanwhile, for the file was written to, heights are wrong, but
 * nothing is read outside of it.
 *
 * The grid divides the circle into 2^bits columns and the half circle from
 * the south pole into 2^(bits-1) rows, the binary angles of v2/motion.h, so a
 * position's cell is a shift: row = lat >> (32 - bits), col = lon >> (32 - bits).
 * A cell is 360 / 2^bits degrees: 1.2 km at the equator for bits = 15, 2.4 km
 * for 14. Its height stands for the ground in it as radio waves meet it,
 * metres above mean sea level: the mean plus one standard deviation, at most
 * the highest point (which alone would block far too much); water is 0,
 * ground below the sea is 0 too.
 *
 * File format, version 2 (tools/terrain.py writes it), little-endian. A block
 * is 16 x 16 cells, a tile 16 x 16 blocks; everything a path needs of a tile
 * lies together. Rows go from the south, columns from the west, everywhere,
 * those of the whole grid from longitude 0 eastwards. A unit is 32 bytes.
 *   0   8   "OFSDTERR"
 *   8   2   version, 2
 *   10  1   bits, 10..16
 *   11  1   block bits, 4
 *   12  1   tile bits, 8
 *   13  3   zero
 *   16  8   length of the whole file
 *   24  8   zero
 *   32  32  SHA-256 of everything after byte 64
 *   64      tile directory, row by row; 16 bytes per tile:
 *             u32 off    where the tile begins, in units from the start of the
 *                        file; 0: it is flat, every cell has the height base
 *             u32 len    its length in units; 0 when off is 0
 *             i16 base   metres; 0 when off is not 0
 *             i16 max    its highest cell
 *             i16 mean   the mean of its cells
 *             u16 zero
 *   then    the tiles that are not flat, in the same order, without gaps:
 *     0       nodes: i16 max and i16 mean of each block, row by row (256),
 *             then of each 2 x 2 blocks (64), 4 x 4 (16) and 8 x 8 (4), then
 *             zeros
 *     1376    block index, row by row; 8 bytes per block:
 *               i16 base   metres
 *               u8  step   metres per unit of value; 0 when width is 0
 *               u8  width  bits per cell: 0 (all cells = base), 1, 2, 4 or 8
 *               u16 off    first unit of the block's cells, counted from the
 *                          end of this index; 0 when width is 0
 *               u16 zero
 *     3424    cells: a block's 256 values of width bits, row by row, the first
 *             cell in the low bits of each byte
 * height = base + value * step, the source's height rounded to a step.
 * Blocks of one tile may share cells, tiles share nothing. The mean of a block
 * is base + step * sum / 256, that of a larger node the mean of its four, both
 * rounded up: 0 is all sea. The north pole (lat = 2^31) would be one row past
 * the end: it belongs to the last row. */
#ifndef OPENFSD_RADIO_TERRAIN_H
#define OPENFSD_RADIO_TERRAIN_H

#include <stddef.h>
#include <stdint.h>

#define TERRAIN_HDR 64u
#define TERRAIN_BLOCK_BITS 4u
#define TERRAIN_TILE_BITS 8u
#define TERRAIN_TILES_MAX 32768u /* of a grid of 16 bits */

typedef struct terrain terrain;

/* Checks all of the file: lengths, the hash, that every tile, block and cell
 * is inside it, and that maxima and means are those of the cells. So it reads
 * every page: map the file for this, and again for terrain_reopen, and what it
 * touched is not kept in memory. 0 and the header in id, which tells this file
 * from any other; or -1 with a reason in err. */
int terrain_check(const uint8_t *data, size_t len, uint8_t id[TERRAIN_HDR], char *err, size_t errcap);
/* Opens a file that terrain_check found good, wherever it is mapped now: reads
 * the header, which has to be id, and the directory. NULL with a reason in err. */
terrain *terrain_reopen(const uint8_t *data, size_t len, const uint8_t id[TERRAIN_HDR], char *err, size_t errcap);
/* Both at once. */
terrain *terrain_open(const uint8_t *data, size_t len, char *err, size_t errcap);
void terrain_close(terrain *t);

/* The tile a position is in, below TERRAIN_TILES_MAX. */
uint32_t terrain_tile(const terrain *t, uint32_t lat, uint32_t lon);
/* Where in the file that tile and the eight around it are, for an owner that
 * has them read from disk before a path needs them: returns how many ranges,
 * none over a flat sea. */
#define TERRAIN_AROUND 6u
typedef struct {
    size_t off, len;
} terrain_range;
size_t terrain_around(const terrain *t, uint32_t lat, uint32_t lon, terrain_range out[TERRAIN_AROUND]);

unsigned terrain_bits(const terrain *t);
size_t terrain_memory(const terrain *t); /* bytes of our own, beside the file */

/* Height of the cell that holds the position, metres. */
int32_t terrain_height(const terrain *t, uint32_t lat, uint32_t lon);

#endif
