/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's navigation data, versions 11 and 12, into a builder (navdata.h):
 * the files earth_*.dat with the world's points, airways, holds and minimum
 * altitudes, and CIFP/ICAO.dat with the runways and procedures of an airport.
 * Laminar Research publishes the formats (developer.x-plane.com: XPFIX1101 and
 * 1200, XPNAV1150 and 1200, XPAWY1101, XPHOLD1140, XPMORA1150, XPCIFP1250).
 *
 * PURE: the caller reads the files (gui/navimport.c) and gives them here:
 *
 *   x = sbx_navxp_new(builder);
 *   for each file, SBX_NAVXP_FIX first:
 *       sbx_navxp_feed(x, file, piece, n) ...; sbx_navxp_end(x, file);
 *   sbx_navxp_airport(x, "XXDB", CIFP/XXDB.dat);
 *   n = sbx_navxp_near(x, "XXDB", 100, names, max);
 *   for each of names:
 *       if (!sbx_navxp_has(x, name)) sbx_navxp_airport(x, name, CIFP/name.dat);
 *   sbx_navxp_done(x);
 *   sbx_navb_make(builder, ...);
 *
 * and for the next airport the same from sbx_navxp_airport on. All but earth_fix.dat
 * and earth_nav.dat may be missing.
 */
#ifndef OPENFSD_SWEATBOX_NAVXP_H
#define OPENFSD_SWEATBOX_NAVXP_H

#include "sweatbox/navcode.h"

enum {
    SBX_NAVXP_FIX = 0, SBX_NAVXP_NAV, SBX_NAVXP_AWY, SBX_NAVXP_HOLD, SBX_NAVXP_MORA,
    SBX_NAVXP_APTMETA,       /* only X-Plane 12 has it */
    SBX_NAVXP_AIRSPACE,      /* in the OpenAir format (navair.h). One that is something else has no airspaces, and that is all */
    SBX_NAVXP_FILES
};
extern const char *const sbx_navxp_name[SBX_NAVXP_FILES]; /* "earth_fix.dat" */

typedef struct sbx_navxp sbx_navxp;
sbx_navxp *sbx_navxp_new(sbx_navb *to);     /* NULL: no memory. `to` stays the caller's, and has to outlive it */
void sbx_navxp_free(sbx_navxp *x);

enum { SBX_NAVXP_MEMORY = -1, SBX_NAVXP_OTHER = -2 /* it is no such file */, SBX_NAVXP_OLD = -3 /* X-Plane 10 or older */ };
/* The next piece of a file, of any size; the pieces of one file come one after
 * the other. 0 or SBX_NAVXP_*. */
int sbx_navxp_feed(sbx_navxp *x, int file, const char *p, size_t n);
int sbx_navxp_end(sbx_navxp *x, int file);

/* cycle_info.txt or cycle.json: which cycle it is, if the files did not say. */
void sbx_navxp_info(sbx_navxp *x, slice text);
typedef struct {
    char cycle[8];           /* "2601", "" not known */
    char from[12], to[12];   /* its first and last day, or "" */
    int version;             /* 11 or 12: X-Plane's */
    char source[48];         /* "Navigraph (X-Plane 12)": what the builder is told, a name in every language */
} sbx_navxp_about;
void sbx_navxp_get_about(const sbx_navxp *x, sbx_navxp_about *out);

/* The airports with procedures, as far as the files know, within nm of one: up
 * to max names, the nearest first, itself not among them. Without
 * SBX_NAVXP_APTMETA an airport is only known to be near its fixes, and some that
 * are farther are there, too. 0 also when the airport itself is not known. */
size_t sbx_navxp_near(const sbx_navxp *x, const char *icao, double nm, char (*names)[5], size_t max);
/* What the caller knows of a runway itself (its own airport file): where one lands,
 * how far that is from the end, feet, and how high. Used when the data names the runway and does not
 * say where it is. Before sbx_navxp_airport. 0, or SBX_NAVXP_MEMORY. */
int sbx_navxp_runway(sbx_navxp *x, const char *icao, const char *rwy, sbx_pt at, double displaced_ft, double elev_ft);
int sbx_navxp_has(const sbx_navxp *x, const char *icao);  /* it was fed */
/* An airport with its CIFP/ICAO.dat (text.n 0: there is none). 1: it is in the
 * data, 0: nothing is known of it, or SBX_NAVXP_MEMORY. */
int sbx_navxp_airport(sbx_navxp *x, const char *icao, slice text);
/* Tells the builder the cycle. 0, or SBX_NAVXP_MEMORY. */
int sbx_navxp_done(sbx_navxp *x);

const sbx_nav_got *sbx_navxp_got(const sbx_navxp *x);

#endif
