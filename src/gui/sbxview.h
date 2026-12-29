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
 * a little more room than it covers, so nothing blinks at the edge of fitting.
 * A label can say how it is with less in it (less): that comes when there is no
 * room for all of it, and all of it again only when there is room to spare. */
#define SBV_PLACES 9
#define SBV_GRID 40
#define SBV_LESS 2
#define SBV_CELL 3.0f /* units: how exactly lines are known (sbv_lines_add) */
typedef struct {
    uint64_t key; /* the same thing from one frame to the next */
    int prio;     /* higher first */
    float w, h;
    int nplace;
    struct {
        float x, y; /* the top left corner */
    } place[SBV_PLACES];
    int fixed;    /* not 0: at its first place whatever is there; the others go around it (give it the highest prio) */
    int ordered;  /* the places are tried in this order, not as they are numbered: another order does not move a label that shows */
    uint8_t order[SBV_PLACES];
    int stays;    /* the mouse is on it: it does not go from there, but has less in it if there is no room for more */
    int nless;    /* how many smaller ones there are, in the same places */
    struct {
        float w, h;
        struct {
            float x, y;
        } place[SBV_PLACES];
    } less[SBV_LESS];
    int lines;    /* SBV_LINES_*: what it does about lines */
    int slot;     /* out: which one, or -1: no room */
    int size;     /* out: 0 all of it, 1.. less[size - 1] */
} sbv_label;
enum {
    SBV_LINES_NEVER = 0, /* never on a line of a flight; other lines do not matter */
    SBV_LINES_AVOID,     /* that, and beside other lines if there is such a place */
    SBV_LINES_RATHER,    /* beside the line of a flight, but on it rather than nowhere */
    SBV_LINES_ANY        /* it does not mind */
};
typedef struct {
    struct sbv_seen {
        uint64_t key;
        int8_t slot, size;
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
    /* where lines are: a cell of SBV_CELL units each */
    uint8_t *line;
    size_t line_cap;
    int line_w, line_h; /* 0: none were given */
    float line_x, line_y;
} sbv_placer;
void sbv_placer_init(sbv_placer *p);
void sbv_placer_free(sbv_placer *p);
/* view: labels stay whole inside it. keep: what they must not cover either. A
 * place that cannot be used now is one outside the view, so that the others keep their numbers. */
void sbv_place(sbv_placer *p, sbv_label *l, size_t n, sbv_rect view, const sbv_rect *keep, size_t nkeep);

/* Lines that labels go beside, for the next sbv_place: first begin (they are all forgotten), then each piece, in the
 * window. at_x, at_y: where some place of the map is in the window, always the same one; so labels stay while the map
 * is moved. flight: of what an aircraft flies, no label is on it; else SBV_LINES_AVOID. */
int sbv_lines_begin(sbv_placer *p, sbv_rect view, double at_x, double at_y); /* 0, or -1: no memory, then there are none */
void sbv_lines_add(sbv_placer *p, double x0, double y0, double x1, double y1, double half, int flight);
/* Is there one in this rectangle? any: also of the others. */
int sbv_lines_in(const sbv_placer *p, sbv_rect r, int any);
/* Is this free after sbv_place: of labels, what they keep off, and lines of flights? */
int sbv_is_free(const sbv_placer *p, sbv_rect view, sbv_rect r);

#endif
