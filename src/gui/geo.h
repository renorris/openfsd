/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's base map: coastlines and land borders from Natural Earth
 * (third_party/naturalearth), at three levels of detail, drawn on the view's
 * globe (gm_view, model.h). No I/O, clock or threads: the caller hands in the
 * packed data (gg_embedded) and a function that strokes lines.
 *
 * Lines are cut into chunks of at most GG_CHUNK points; each chunk has a
 * cap (centre and angular radius) on the unit sphere, so a frame visits only
 * the chunks that can reach the view. Drawing projects a chunk's points,
 * cuts its lines at the horizon and at the viewport's edges, and drops
 * points closer than a pixel to the last one kept.
 */
#ifndef OPENFSD_GUI_GEO_H
#define OPENFSD_GUI_GEO_H

#include <stddef.h>
#include <stdint.h>

#include "gui/model.h"

#define GG_LEVELS 3  /* 0: 1:110m, 1: 1:50m, 2: 1:10m */
#define GG_CHUNK 64u /* points per chunk at most */

enum { GG_COAST = 0, GG_BORDER = 1 };

typedef struct {
    float cx, cy, cz;   /* cap centre, a unit vector */
    float cos_r, sin_r; /* the cap's angular radius */
    uint32_t first;     /* first point (gg_map.xyz[3 * first]) */
    uint16_t n;         /* points, 2..GG_CHUNK; a line's chunks share their end points */
    uint8_t kind;       /* GG_COAST, GG_BORDER */
} gg_chunk;

typedef struct {
    float *xyz; /* points as unit vectors: x toward 0N 0E, y toward 0N 90E, z north */
    size_t npts;
    gg_chunk *ch;
    size_t nch;
    size_t lv[GG_LEVELS + 1]; /* level l's chunks: ch[lv[l]] .. ch[lv[l + 1] - 1] */
    size_t lv_pts[GG_LEVELS]; /* points per level (with the points chunks share) */
} gg_map;

/* The packed data compiled into the client (geo_data.c). */
const unsigned char *gg_embedded(size_t *len);

/* Read packed data (tools/naturalearth.py has the format). 0, or -1 with g
 * empty (bad data, or out of memory). gg_free is safe either way. */
int gg_load(gg_map *g, const unsigned char *data, size_t len);
void gg_free(gg_map *g);

/* The level of detail for a scale in pixels per nm. */
int gg_level(double ppnm);

/* Stroke the lines of a level that are in view. fn gets screen polylines
 * of 2..GG_CHUNK + 1 points, x and y interleaved, inside the viewport (a
 * pixel or two over its edges). Returns the points passed to fn. */
typedef void (*gg_line_fn)(void *ctx, int kind, const float *xy, int n);
size_t gg_draw(const gg_map *g, const gm_view *v, int level, gg_line_fn fn, void *ctx);

#endif
