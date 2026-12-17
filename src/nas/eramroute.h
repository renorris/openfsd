/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ERAM routes (eramroute.c): a flight plan's route as elements, expanded
 * against NavData into points (airways between their entry and exit fixes,
 * departure procedures with the transition to the next fix, arrivals from
 * the transition at the previous fix), the route display line for so many
 * minutes ahead of an aircraft, the direct-to amendment (an FRD for the
 * present position, then the fixes given, then the route from the last of
 * them), the dot-notation route amendment, and the locations a message may
 * type (fixes, FRDs, latitude/longitude).
 *
 * Pure: no I/O, no globals. Radials are magnetic (magvar.h) for the year
 * given; geometry is on a sphere of 3440.065 nm.
 */
#ifndef OPENFSD_NAS_ERAMROUTE_H
#define OPENFSD_NAS_ERAMROUTE_H

#include <stddef.h>

#include "atc/facility.h"
#include "atc/navdata.h"

#define NAS_RT_MAX 96          /* route elements kept */
#define NAS_RT_ELEM 16         /* element text, with its terminator */
#define NAS_RT_PTS 256         /* expanded points kept */

/* A route as elements: the departure airport first and the destination
 * last when the plan has them. */
typedef struct {
    char el[NAS_RT_MAX][NAS_RT_ELEM];
    size_t n;
    int has_dep, has_dest;
    int truncated;             /* more elements than kept */
} nas_rt_text;

typedef struct {
    char id[NAS_RT_ELEM];
    double lat, lon;
    size_t elem;               /* the element it came from */
} nas_rt_point;

typedef struct {
    nas_rt_point p[NAS_RT_PTS];
    size_t n;
} nas_rt_exp;

/* Great circle: distance (nm), initial true bearing (degrees), and the
 * point at a distance along a bearing. */
double nas_rt_dist(double lat1, double lon1, double lat2, double lon2);
double nas_rt_bearing(double lat1, double lon1, double lat2, double lon2);
nas_geo nas_rt_dest(double lat, double lon, double brg_deg, double nm);

/* The route field of a plan (DCT, speed and level groups and "/" suffixes
 * dropped, "PROC.TRANS" split) between the departure and destination. */
void nas_rt_split(const char *dep, const char *route, const char *dest, nas_rt_text *out);
/* The route field again (the elements between departure and destination),
 * and the departure and destination ("" none). */
void nas_rt_join(const nas_rt_text *t, char *route, size_t cap, char *dep, size_t dcap, char *dest, size_t scap);

/* A location as a message types it, with or without a leading "//": a fix
 * or navaid (the one nearest near, if given), an airport, a fix-radial-
 * distance ("DUB090012": magnetic radial, nm), or latitude/longitude
 * ("5325N/00616W", "5325N00616W", "4220N/7110W"). 0, or -1. */
int nas_rt_location(const nas_navdata *nav, const char *tok, const nas_geo *near, double year, nas_geo *out);
/* Latitude/longitude as a route element: "5325N/00616W". */
void nas_rt_latlon_text(double lat, double lon, char *out, size_t cap);
/* The fix-radial-distance of a point from the nearest of the reference
 * fixes (ids, as NavData names them), else the nearest navaid; else the
 * latitude/longitude. */
void nas_rt_frd(const nas_navdata *nav, const char *const *refs, size_t nrefs, nas_geo p, double year, char *out,
                size_t cap);

/* The route's points, in order. Elements NavData does not know add none. */
void nas_rt_expand(const nas_navdata *nav, const nas_rt_text *t, double year, nas_rt_exp *out);

/* The point the aircraft at pos is flying to next (x->n: none left). */
size_t nas_rt_next(const nas_rt_exp *x, nas_geo pos);

/* The route display line from pos: pos, then the route's points from the
 * next one, for minutes at gs_kt (minutes <= 0: the whole route). Returns
 * the number of points; *to_term 1 when the line reaches the destination. */
size_t nas_rt_line(const nas_rt_text *t, const nas_rt_exp *x, nas_geo pos, double gs_kt, double minutes,
                   nas_geo *out, size_t cap, int *to_term);

/* Direct to: the fixes given (the last one must be on the route ahead of
 * the aircraft) after frd (the present position), then the route from the
 * last of them. 0, or -1 (the last fix is not on the route ahead). */
int nas_rt_direct(const nas_rt_text *t, const nas_rt_exp *x, nas_geo pos, const char *const *fixes, size_t nfix,
                  const char *frd, nas_rt_text *out);

/* A dot-notation amendment ("LOGAN4.SSOXS", "SEY.ROBER2", "KBED[" new
 * departure, "SEY.VALRE.HAARP3.KLGA]" new destination; the arrows may be
 * '[' ']', U+0080 U+0081 or U+2191 U+2193). 0, or -1 (format). */
int nas_rt_splice(const nas_rt_text *t, const char *amend, nas_rt_text *out);

#endif
