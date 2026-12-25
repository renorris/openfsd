/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The geometry of the sweatbox's map (sbxcanvas.h), without anything that
 * draws: from the whole region around an airport down to a few feet.
 *
 * Places are put on a plane once, in feet east and north of a reference in
 * the airport (azimuthal equidistant: distances and directions from there are
 * exact, and within 200 nm of it anything else is off by less than one part in
 * a thousand). What the view does to the plane is then only a scale and a
 * shift, in double precision: no wobble when it is panned, whatever the zoom.
 *
 * Pure: tests/unit/test_gui_sbxview.c.
 */
#ifndef OPENFSD_GUI_SBXVIEW_H
#define OPENFSD_GUI_SBXVIEW_H

#include <stddef.h>
#include <stdint.h>

#include "sweatbox/apt.h"

#define SBV_FT_PER_NM 6076.11548556

/* ---- the plane ------------------------------------------------------------------------ */

typedef struct {
    double x, y; /* feet, east and north */
} sbv_xy;
typedef struct {
    double lat0, lon0; /* degrees */
    double sin0, cos0;
} sbv_plane;
void sbv_plane_at(sbv_plane *p, sbx_pt ref);
sbv_xy sbv_to(const sbv_plane *p, sbx_pt at);
sbx_pt sbv_from(const sbv_plane *p, sbv_xy at);
/* A true direction at a place as a direction on the plane (north is not
 * exactly up away from the reference), degrees clockwise from up. */
double sbv_heading(const sbv_plane *p, sbx_pt at, double true_deg);
double sbv_true(const sbv_plane *p, sbx_pt at, double plane_deg); /* and back */

/* ---- the view ------------------------------------------------------------------------- */

#define SBV_PPF_MIN 1.2e-4 /* units per foot: 500 nm in 365 units */
#define SBV_PPF_MAX 60.0   /* ten feet in 600 units */
#define SBV_FAR_FT (400.0 * SBV_FT_PER_NM) /* the middle stays within this of the reference */

typedef struct {
    double cx, cy;    /* the place in the middle, on the plane */
    double ppf;       /* logical units per foot */
    float x, y, w, h; /* where it is in the window */
} sbv_view;
void sbv_screen(const sbv_view *v, sbv_xy p, double *x, double *y);
sbv_xy sbv_world(const sbv_view *v, double x, double y);
/* What was under a point is then under that point + (dx, dy). */
void sbv_pan(sbv_view *v, double dx, double dy);
/* By factor (> 1: closer), what is under (ax, ay) stays there. */
void sbv_zoom(sbv_view *v, double factor, double ax, double ay);
/* All of a box, with `margin` units left free around it. */
void sbv_fit(sbv_view *v, sbv_xy lo, sbv_xy hi, double margin);

/* A length for the scale bar that is at most `most` units long: a round
 * number of feet, or of nautical miles from half of one on. *units its length
 * on the screen. */
typedef struct {
    double ft;
    int nm;        /* say it in nautical miles */
    double value;  /* in what it is said in */
    double units;
} sbv_bar;
sbv_bar sbv_scale_bar(double ppf, double most);

/* ---- lines and areas ------------------------------------------------------------------ */

typedef struct {
    double x0, y0, x1, y1;
} sbv_box;
/* The part of a line inside a box: 1 (the ends moved), 0 when none is. */
int sbv_clip(const sbv_box *b, sbv_xy *p, sbv_xy *q);
/* The part of a convex polygon inside it: its corners into out (room for n +
 * 4), how many. */
size_t sbv_clip_poly(const sbv_box *b, const sbv_xy *in, size_t n, sbv_xy *out);
#define SBV_CLIP_MAX 16u
/* The distance of p from the line a-b; *t where, 0 at a, 1 at b. */
double sbv_dist(sbv_xy p, sbv_xy a, sbv_xy b, double *t);
int sbv_inside(const sbv_xy *ring, size_t n, sbv_xy p);
typedef struct {
    float x, y, w, h;
} sbv_rect;
/* Does a band, `half` to each side of the line a-b, touch a rectangle? */
int sbv_band_meets(double ax, double ay, double bx, double by, double half, sbv_rect r);

/* An outline and its holes as triangles. pt are the points of all of them, one
 * after another; ring[i] is where ring i begins, ring[0] == 0 the outline, the
 * others holes. Appends three indices into pt a triangle to *tri (malloc'd,
 * grown; free it). 0, or -1 (no memory). Any input ends: where outlines cross
 * themselves the result is only approximately right. */
typedef struct {
    uint32_t *v;
    size_t n, cap;
} sbv_tris;
int sbv_triangulate(const sbv_xy *pt, size_t n, const size_t *ring, size_t nring, sbv_tris *out);

/* ---- placing labels ------------------------------------------------------------------- */

/* Labels that never cover each other and do not flicker: the most important
 * first, each in the first of its places that is free. One that showed in the
 * last frame keeps its place as long as that is free; one that did not needs
 * a little more room than it covers, so nothing blinks at the edge of fitting. */
#define SBV_PLACES 9
#define SBV_GRID 40
typedef struct {
    uint64_t key; /* the same thing from one frame to the next */
    int prio;     /* higher first */
    float w, h;
    int nplace;
    struct {
        float x, y; /* the top left corner */
    } place[SBV_PLACES];
    int group;    /* not 0: all labels of this group are shown, or none (they need the same prio) */
    int instead;  /* not 0: only shown when that group is not */
    int slot;     /* out: which one, or -1: no room */
} sbv_label;
typedef struct {
    struct sbv_seen {
        uint64_t key;
        int8_t slot;
    } *seen;      /* by key */
    size_t nseen, cap;
    uint32_t *order;
    size_t order_cap;
    /* what is taken, by the cells of a grid over the view */
    struct sbv_cell {
        sbv_rect r;
        int32_t next;
    } *cell;
    size_t ncell, cell_cap;
    int32_t head[SBV_GRID][SBV_GRID];
} sbv_placer;
void sbv_placer_init(sbv_placer *p);
void sbv_placer_free(sbv_placer *p);
/* view: labels stay whole inside it. keep: what they must not cover either. A
 * place that cannot be used now is one outside the view, so that the others keep their numbers. */
void sbv_place(sbv_placer *p, sbv_label *l, size_t n, sbv_rect view, const sbv_rect *keep, size_t nkeep);

#endif
