/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: an airport on a flat plane in feet, and where its
 * runways and taxiways meet. PURE. */
#ifndef OPENFSD_SWEATBOX_GEOM_H
#define OPENFSD_SWEATBOX_GEOM_H

#include "sweatbox/apt.h"

typedef struct {
    double x, y;             /* feet east and north of the origin */
} sbx_xy;

typedef struct {
    sbx_pt o;
    double kx, ky;           /* feet per degree */
} sbx_plane;

void sbx_plane_init(sbx_plane *pl, sbx_pt origin);
sbx_xy sbx_to_xy(const sbx_plane *pl, sbx_pt p);
sbx_pt sbx_from_xy(const sbx_plane *pl, sbx_xy q);
double sbx_xy_dist(sbx_xy a, sbx_xy b);
/* The point q of a-b nearest to p, at a + t (b - a); returns the distance. */
double sbx_seg_near(sbx_xy a, sbx_xy b, sbx_xy p, double *t, sbx_xy *q);
/* The nearest approach of a-b and c-d: at t on the one, u on the other. */
double sbx_seg_seg(sbx_xy a, sbx_xy b, sbx_xy c, sbx_xy d, double *t, double *u);

/* ---- pairs of segments that are near each other ---------------------------- */

typedef struct {
    sbx_xy a, b;
    double y0, y1, x0, x1;   /* its box */
    int s, i;                /* the caller's: surface, and index of a's point in it */
    int group;               /* 0 or 1 */
} sbx_seg;
void sbx_seg_box(sbx_seg *s);

/* Call fn for every pair whose boxes come within reach of each other: segments
 * of different surfaces (within: also of one group), a of the lower s. Sorts v.
 * The work is bounded: -1 when there was too much of it (or no memory), and then
 * not every pair was seen. fn returns 0 to go on. */
typedef int (*sbx_pair_fn)(void *ctx, const sbx_seg *a, const sbx_seg *b);
int sbx_seg_pairs(sbx_seg *v, size_t n, double reach, int within, sbx_pair_fn fn, void *ctx);

/* ---- where runways and taxiways meet --------------------------------------- */

#define SBX_SAME_FT 3.0      /* points this close are the same place */

/* One place where two surfaces cross or touch, or, where they do neither, the
 * nearest approach of a stretch within reach of each other. */
typedef struct {
    int sa, sb;              /* surfaces, sa < sb */
    int ia, ib;              /* the segments: from point ia, ib */
    double ta, tb;           /* where on them */
    double ft;               /* apart there */
    double la, lb;           /* feet along the surface from its first point */
    double a0, a1, b0, b1;   /* the stretch along each that is within reach */
    int ends;                /* 1: at an end of sa, 2: at an end of sb */
    int joined;              /* both have a point there, within SBX_JOIN_FT of each other */
    int pa, pb;              /* those points, or -1 */
} sbx_meet;

typedef struct {
    sbx_meet *v;
    size_t n, cap;
    sbx_plane pl;
    sbx_xy **xy;             /* of each surface: its points; NULL for the others */
    double **along;          /* and the way to each, feet */
    size_t ns;
    int partial;             /* there was too much to look at: some may be missing */
    size_t pairs;            /* of segments that were near each other: what it took */
} sbx_meets;
/* All of them, or only those of surface i (>= 0). 0, or -1 (no memory). */
int sbx_meets_find(const sbx_apt *a, int i, double reach, sbx_meets *out);
void sbx_meets_free(sbx_meets *m);
size_t sbx_way_points(const sbx_apt *a);  /* of all runways and taxiways */
/* sbx_apt_join; the pairs of all its sweeps are added to *pairs. */
int sbx_join_pairs(sbx_apt *a, int i, size_t *pairs);
/* Why an airport is not taken: SBX_APT_MAX_WAY_POINTS, or (points 0) what
 * sbx_apt_join says. refuse: by a reader, which has nothing else to say then. */
void sbx_say_too_much(sbx_issues *is, int line, int points);
void sbx_refuse_too_much(sbx_issues *is, int line, int points);

/* Middle of all points in a robust way (the median): one wrong point does not
 * move it. ways != 0: only of runways and taxiways. */
int sbx_apt_median(const sbx_apt *a, int ways, sbx_pt *out);

/* Leave out points that move the line by less than ft; those with keep[i] (may
 * be NULL) and the ends stay. drop[i] is set for the ones to leave out. 0 or -1. */
int sbx_simplify(const sbx_xy *p, size_t n, const unsigned char *keep, double ft, unsigned char *drop);

#endif
