/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/radio/: the open terrain, and how a path is laid over its grid.
 * For terrain.c, path.c and their test, which walks the same samples one by
 * one to check the search. */
#ifndef OPENFSD_RADIO_INTERNAL_H
#define OPENFSD_RADIO_INTERNAL_H

#include <stdint.h>

#include "core/cpu.h"
#include "radio/path.h"
#include "radio/terrain.h"

#if defined(CPU_X86) || defined(CPU_NEON) /* a hint, where the compiler is known to have it */
#define RADIO_PREFETCH(p) __builtin_prefetch(p)
#else
#define RADIO_PREFETCH(p) ((void)(p))
#endif

/* ---- terrain -------------------------------------------------------------- */

#define TERRAIN_LEVELS 17u  /* indexed by the bits of a node's side in cells */
#define TERRAIN_INDEX 1376u /* in a tile: its block index */
#define TERRAIN_CELLS 3424u /* and its cells */
#define TERRAIN_UNIT 32u

typedef struct {
    int16_t max;  /* the highest cell */
    int16_t mean; /* of the cells, rounded up: 0 is all sea */
} terrain_node;

/* The directory, as far as paths need it. */
typedef struct {
    uint32_t off; /* units from the start of the file, 0: flat, and node has its height */
    terrain_node node;
} terrain_tile_entry;

struct terrain {
    const uint8_t *data;
    uint32_t units; /* of the file */
    unsigned bits;
    uint32_t cols, rows; /* cells */
    unsigned top;        /* the coarsest level: 4 columns */
    int32_t highest;
    terrain_tile_entry *tiles;           /* row by row */
    terrain_node *nodes[TERRAIN_LEVELS]; /* of the levels above a tile's, row by row */
    size_t memory;
};

/* The tile with a node of 2^level cells a side, level <= TERRAIN_TILE_BITS. */
static inline const terrain_tile_entry *terrain_tile_at(const terrain *t, unsigned level, uint32_t row, uint32_t col)
{
    unsigned up = TERRAIN_TILE_BITS - level;
    return &t->tiles[(size_t)(row >> up) << (t->bits - TERRAIN_TILE_BITS) | col >> up];
}

/* Where in a tile the nodes of a level begin: finer ones come first. */
static const uint16_t terrain_level_at[TERRAIN_TILE_BITS] = {0, 0, 0, 0, 0, 1024, 1280, 1344};

/* A node finer than the whole tile, in a tile that is not flat. */
static inline const uint8_t *terrain_node_in(const terrain *t, const terrain_tile_entry *e, unsigned level, uint32_t row,
                                             uint32_t col)
{
    unsigned up = TERRAIN_TILE_BITS - level;
    uint32_t in = (1u << up) - 1u;
    return t->data + TERRAIN_UNIT * (size_t)e->off + terrain_level_at[level] + 4u * ((row & in) << up | (col & in));
}

/* The node of a level from TERRAIN_BLOCK_BITS to top. */
static inline terrain_node terrain_node_at(const terrain *t, unsigned level, uint32_t row, uint32_t col)
{
    const terrain_tile_entry *e;
    if (level > TERRAIN_TILE_BITS)
        return t->nodes[level][(size_t)row << (t->bits - level) | col];
    e = terrain_tile_at(t, level, row, col);
    if (level < TERRAIN_TILE_BITS && e->off != 0) {
        const uint8_t *p = terrain_node_in(t, e, level, row, col);
        terrain_node n;
        n.max = (int16_t)(p[0] | (uint32_t)p[1] << 8); /* never negative, like everything here: terrain_check */
        n.mean = (int16_t)(p[2] | (uint32_t)p[3] << 8);
        return n;
    }
    return e->node;
}

static inline int32_t terrain_high(const uint8_t *node) { return (int32_t)(node[0] | (uint32_t)node[1] << 8); }

/* The highest of up to four nodes next to each other: rows r0 and r1, columns
 * c0 and c1, in either order and also the same. Most often one tile has them. */
static inline int32_t terrain_highest_of(const terrain *t, unsigned level, uint32_t r0, uint32_t r1, uint32_t c0, uint32_t c1)
{
    unsigned up = TERRAIN_TILE_BITS - level; /* of no use in the levels above */
    int32_t a, b, c, d;
    if (level < TERRAIN_TILE_BITS && ((r0 ^ r1) | (c0 ^ c1)) >> up == 0) {
        const terrain_tile_entry *e = terrain_tile_at(t, level, r0, c0);
        const uint8_t *p;
        uint32_t in = (1u << up) - 1u;
        if (e->off == 0)
            return e->node.max;
        p = t->data + TERRAIN_UNIT * (size_t)e->off + terrain_level_at[level];
        r0 = (r0 & in) << up;
        r1 = (r1 & in) << up;
        c0 &= in;
        c1 &= in;
        a = terrain_high(p + 4u * (r0 | c0));
        b = terrain_high(p + 4u * (r0 | c1));
        c = terrain_high(p + 4u * (r1 | c0));
        d = terrain_high(p + 4u * (r1 | c1));
    } else {
        a = terrain_node_at(t, level, r0, c0).max;
        b = terrain_node_at(t, level, r0, c1).max;
        c = terrain_node_at(t, level, r1, c0).max;
        d = terrain_node_at(t, level, r1, c1).max;
    }
    a = a > b ? a : b;
    c = c > d ? c : d;
    return a > c ? a : c;
}

/* A block's index entry. */
typedef struct {
    int32_t base, step;
    unsigned width;
    const uint8_t *cells;
} terrain_block;

static inline const uint8_t *terrain_index_at(const terrain *t, const terrain_tile_entry *e, uint32_t row, uint32_t col)
{
    return t->data + TERRAIN_UNIT * (size_t)e->off + TERRAIN_INDEX + 8u * ((row & 15u) << 4 | (col & 15u));
}

/* The file was good when it was opened, but whoever writes to it, or cuts it
 * short, changes what is mapped: then heights are wrong until its owner finds
 * out, and nothing worse. So what leads from one place in it to another is
 * read once and looked at before it is followed: here, and nowhere else. The
 * directory is a copy of our own. */
static inline void terrain_block_at(const terrain *t, uint32_t row, uint32_t col, terrain_block *b)
{
    const terrain_tile_entry *e = terrain_tile_at(t, TERRAIN_BLOCK_BITS, row, col);
    const volatile uint8_t *i;
    uint32_t width, at;
    if (e->off == 0) {
        b->base = e->node.max;
        b->step = 0;
        b->width = 0;
        b->cells = NULL;
        return;
    }
    i = terrain_index_at(t, e, row, col);
    width = i[3];
    at = i[4];
    at |= (uint32_t)i[5] << 8;
    at += e->off + TERRAIN_CELLS / TERRAIN_UNIT;
    if (((width & (width - 1u)) != 0) | (width > 8u) | (at + width > t->units))
        width = 0;
    b->base = i[0];
    b->base |= (int32_t)i[1] << 8;
    b->step = i[2];
    b->width = width;
    b->cells = t->data + TERRAIN_UNIT * (size_t)(width != 0 ? at : 0);
}

/* row and col of the cell in the block, 0..15. */
static inline int32_t terrain_block_cell(const terrain_block *b, uint32_t row, uint32_t col)
{
    uint32_t bit;
    if (b->width == 0)
        return b->base;
    bit = (row << TERRAIN_BLOCK_BITS | col) * b->width;
    return b->base + b->step * (int32_t)((uint32_t)(b->cells[bit >> 3] >> (bit & 7u)) & ((1u << b->width) - 1u));
}

/* row < rows, col < cols. */
static inline int32_t terrain_cell(const terrain *t, uint32_t row, uint32_t col)
{
    terrain_block b;
    terrain_block_at(t, row >> TERRAIN_BLOCK_BITS, col >> TERRAIN_BLOCK_BITS, &b);
    return terrain_block_cell(&b, row & 15u, col & 15u);
}

/* ---- diffraction ------------------------------------------------------------- */

#define RADIO_EARTH_M 6371000.0
#define RADIO_AE_M (RADIO_EARTH_M * 4.0 / 3.0)
#define RADIO_NU_CLEAR 0.7806 /* a knife edge this far below the line costs nothing */

/* P.526 eq. 12: the square of the surface admittance K, for an earth of
 * RADIO_AE_M, and the least height gain, 2 + 20 log K. */
typedef struct {
    double k2, floor;
    int one; /* beta is 1 */
} radio_surface;

typedef struct {
    double length;             /* m */
    double spread_db;          /* free-space loss at 1 m */
    double x1, y1;             /* P.526 eq. 14 and 15 with beta = 1, earth radius RADIO_AE_M */
    radio_surface land, sea;
} radio_wave;

/* How a smooth earth lies under the line between two antennas. Clear of it: q
 * is the least clearance^2 / (d1 d2). Else the slopes to the two horizons,
 * over that of the line. */
typedef struct {
    int over;
    double q, sa, sb;
} radio_smooth;

void radio_wave_of(radio_wave *w, uint32_t freq_hz, double log_mhz);
/* Section 4.5.1: the loss of a knife edge at nu on a path of length m. */
double radio_bullington(double nu, double length);
double radio_least_height(const radio_wave *w, double length, double low, double high);
int radio_smooth_clear(const radio_wave *w, double length, double low, double high);
void radio_smooth_of(radio_smooth *s, double length, double ha, double hb);
double radio_smooth_bullington(const radio_wave *w, const radio_smooth *s, double length);
/* Section 3.2; sea: the share of the path over it. */
double radio_spherical(const radio_wave *w, double sea, double length, double h1, double h2);

/* A length, m, beyond which a smooth earth or free space lose more than most
 * dB, spreading included. Close to it where that is beyond the horizon. */
double radio_horizon(const radio_wave *w, int sea, double h1, double h2, double most);

/* ---- the link budget, in batches ----------------------------------------------- */

#define RADIO_LANES 8u

/* What depends on the frequency alone. Index 1 is a ground station, 0 an aircraft. */
typedef struct {
    radio_wave wave;
    double noise_man, noise_galaxy; /* as factors over kT0 */
    double base_db[2];              /* transmitter: SNR at no loss and a noise factor of 1 */
    double noise_own[2];            /* receiver: its noise factor less 1 */
    double most_db[3];              /* by the number of ground stations: no path that loses more is heard either way */
} radio_band;

/* One end against RADIO_LANES others, over a smooth earth. */
typedef struct {
    unsigned n;                 /* of the lanes that are filled; the rest is whatever */
    uint32_t lat1, lon1;
    float alt1;
    uint32_t ground1;
    uint32_t lat[RADIO_LANES], lon[RADIO_LANES];
    float alt[RADIO_LANES];     /* antenna over the sea, m, RADIO_MAST_M at least */
    float above[RADIO_LANES];   /* and over the ground around it */
    uint32_t ground[RADIO_LANES];
    /* out */
    float length[RADIO_LANES];  /* along the ground, m */
    float free_db[RADIO_LANES]; /* free-space loss */
    float bare_db[RADIO_LANES]; /* diffraction over smooth land */
    float snr_db[RADIO_LANES];  /* at no loss at all */
    float clear[RADIO_LANES];   /* ground lower than this anywhere is out of the signal's way, m */
    uint32_t lost[RADIO_LANES]; /* not 0: beyond hearing even over a smooth sea, whichever way */
} radio_batch;

#define RADIO_MAST_M 10.0 /* an antenna is never lower than this over the ground, or the sea */

void radio_band_of(radio_band *b, uint32_t freq_hz);
/* The outside noise of P.372 at a height above the ground, as a factor over kT0. */
double radio_noise(const radio_band *b, int ground, double above);
/* The first is the reference and the fallback; the second is what the
 * processor does best. They agree to 0.01 dB, and to 1e-6 of the length
 * short of the antipode, where a float has less to say. */
void radio_far_plain(const radio_band *b, radio_batch *x);
void radio_far(const radio_band *b, radio_batch *x);

/* ---- a path over the grid -------------------------------------------------- */

/* A point on the sphere: unit vector (z to the north pole, x to longitude 0),
 * the directions north and east there, and its place in the grid in cells. */
typedef struct {
    double x, y, z;
    double nx, ny, nz, ex, ey; /* east has no z */
    double cos_lat;
    double row, col;
} radio_knot;

/* A piece of a course, laid over the lines that join the centres of the grid's
 * cells. It crosses more of one kind of them, rows or columns: its lines, k,
 * and between them k is a part of the way. The coordinate along the lines and
 * the metres from a are cubics in k. Coordinates are those of the cells'
 * centres, plus the grid's columns, so none is negative. */
typedef struct {
    double v[4], d[4];
    double bend_v, bend_d; /* they leave a chord over k lines by at most bend * k * k */
    double from, len;      /* metres */
    double beg, end;       /* k, of the piece */
    double lo, hi;         /* and of where the ground counts, not near either end */
    int cut_lo, cut_hi;    /* lo, hi are where that begins or ends */
    int32_t first, last;   /* the lines between */
    int32_t line0, step;   /* line k is the row or column line0 + k * step */
    int32_t stride;        /* step, without its sign */
    int rows;              /* the lines are rows */
    double row[4], col[4]; /* the place in cells, as cubics in the part of the piece, 0 .. 1 */
} radio_piece;

/* The great circle between two knots. */
typedef struct {
    radio_knot a, b;
    double angle, sin_angle, cos_angle;
    double length; /* metres along the ground */
    int whole;     /* piece is all of it, and stays */
    radio_piece piece;
} radio_course;

/* What the terrain does to the line between two antennas. Heights are over a
 * plane that the earth bulges out of (radius RADIO_AE_M), as in ITU-R P.526. */
typedef struct {
    double length, ha, hb;   /* metres; the antennas at the course's a and b */
    int over;                /* something reaches the line of sight */
    /* !over: the least (clearance^2 / (d1 * d2)) of any point, no more than it was set to */
    double q;
    /* over: the steepest slopes to any point from a and from b, above the
     * slope to the other antenna */
    double sa, sb;
    /* the same without the bulge, eq. 61, and the highest any point stands
     * over the line of sight: so far as radio_profile_search came upon them,
     * and in full after radio_profile_top. 0 if there are none */
    double ta, tb, top;
} radio_profile;

/* Ground nearer than this to an antenna does not count, in cells (north to
 * south): an airfield in a valley shares its cell with the hill beside it. */
#define RADIO_END_CELLS 1.0

/* The ground is that of the grid's points, the centres of the cells, joined
 * by straight lines, and a path has it where it crosses those: in between, too,
 * it is taken to be straight. So a path that moves a little finds ground that
 * is a little different, wherever it runs, and not another cell's. Next to an
 * end, where the ground begins to count, it is that of the surface through the
 * four points around. The profile is all of these points: radio_profile_search
 * finds what a walk over every one of them would. */

/* bits 0: no grid, row and col are not set. */
void radio_knot_at(radio_knot *k, uint32_t lat, uint32_t lon, unsigned bits);
void radio_course_between(radio_course *c, const radio_knot *a, const radio_knot *b);
/* The piece from angle *at on; moves *at to its end. NULL when there is none left. */
const radio_piece *radio_course_piece(radio_course *c, const terrain *t, double *at);
/* Takes every point of the profile into p; what p holds already is kept where
 * it is higher, so a caller begins with a smooth earth. */
void radio_profile_search(const terrain *t, radio_course *c, radio_profile *p);
/* The rest of ta, tb and top. */
void radio_profile_top(const terrain *t, radio_course *c, radio_profile *p);
/* The straight line that fits the ground best (P.526 eq. 58 to 60): its
 * heights at both ends, and the share of the path over the sea. */
void radio_profile_fit(const terrain *t, radio_course *c, double *at_a, double *at_b, double *sea);
/* That share alone, for paths of any length. */
double radio_sea_share(const terrain *t, radio_course *c);
/* The lowest of the nine cells around a cell, going over evenly from those of
 * one to those of the next. */
double radio_lowest_near(const terrain *t, const radio_knot *k);
/* The mean height of the ground for some 10 km around. */
double radio_mean_near(const terrain *t, uint32_t lat, uint32_t lon);
/* Whether no ground comes near the line between two antennas anywhere, so that
 * the search and the smooth surface would find nothing: from a few nodes,
 * and no when in doubt. ground1, ground2: no lower than what is around either
 * end; clear: radio_least_height over the sea. */
typedef struct {
    uint32_t lat1, lon1, lat2, lon2;
    double length, h1, h2, clear;
    int32_t ground1, ground2;
} radio_ray;
int radio_over_all(const terrain *t, const radio_wave *w, const radio_ray *y);

#endif
