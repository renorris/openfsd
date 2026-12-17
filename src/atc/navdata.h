/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data (NavData.dat): airports with their FAA and ICAO ids,
 * ARTCC, elevation and runways; fixes; airways; SIDs and STARs. The file
 * is a protocol buffer; this reads it into arrays the engine looks things
 * up in (by id, nearest to a point).
 *
 * No I/O, no globals; the arrays belong to the nas_navdata and are freed
 * with it. A string longer than its field makes the file invalid (an id
 * cut short would name something else).
 */
#ifndef OPENFSD_ATC_NAVDATA_H
#define OPENFSD_ATC_NAVDATA_H

#include <stddef.h>
#include <stdint.h>

#include "atc/facility.h"

#define NAS_NAV_ID_MAX 15
#define NAS_NAV_NAME_MAX 95

typedef struct {
    char id[NAS_NAV_ID_MAX + 1];  /* "10R" */
    double true_heading;          /* degrees */
    int32_t lda_ft, width_ft;     /* landing distance available, width */
    int has_start, has_end;
    nas_geo start, end;           /* threshold and far end */
} nas_runway;

typedef struct {
    char faa[NAS_NAV_ID_MAX + 1], icao[NAS_NAV_ID_MAX + 1], artcc[NAS_NAV_ID_MAX + 1];
    char name[NAS_NAV_NAME_MAX + 1];
    double elevation_ft;
    int has_loc;
    nas_geo loc;
    size_t rw0, nrw;              /* its runways: nas_navdata.rw[rw0 .. rw0 + nrw) */
} nas_airport;

typedef struct {
    char id[NAS_NAV_ID_MAX + 1];
    nas_geo loc;
} nas_fix;

/* A named list of fix ids: an airway, or a procedure's body or transition
 * (the ids are nas_navdata.names[f0 .. f0 + nf)). */
typedef struct {
    char id[NAS_NAV_ID_MAX + 1];
    size_t f0, nf;
} nas_fixlist;

/* A SID or STAR: its common route and its transitions. */
typedef struct {
    char id[NAS_NAV_ID_MAX + 1];
    size_t b0, nb;                /* body: names[b0 .. b0 + nb) */
    size_t t0, nt;                /* transitions: trans[t0 .. t0 + nt) */
} nas_proc;

typedef struct {
    nas_airport *apt;
    size_t napt;
    nas_runway *rw;
    size_t nrw;
    nas_fix *fix;                 /* sorted by id (file order among equal ids) */
    size_t nfix;
    nas_fixlist *awy;
    size_t nawy;
    nas_proc *sid, *star;
    size_t nsid, nstar;
    nas_fixlist *trans;           /* procedure transitions (no id) */
    size_t ntrans;
    char (*names)[NAS_NAV_ID_MAX + 1];
    size_t nnames;
    size_t *by_faa, *by_icao;     /* airport indexes sorted by FAA / ICAO id */
} nas_navdata;

/* Read a file. 0, or -1 with a reason in err (nav is then empty). */
int nas_navdata_parse(nas_navdata *nav, const uint8_t *p, size_t n, char *err, size_t cap);
void nas_navdata_free(nas_navdata *nav);

/* An airport by FAA or ICAO id (FAA first): NULL if none. */
const nas_airport *nas_navdata_airport(const nas_navdata *nav, const char *id);
/* A runway of an airport by id ("10R"): NULL if none. */
const nas_runway *nas_navdata_runway(const nas_navdata *nav, const nas_airport *a, const char *id);
/* A fix by id; of several with that id, the one nearest near (NULL: the
 * first in the file). NULL if none. */
const nas_fix *nas_navdata_fix(const nas_navdata *nav, const char *id, const nas_geo *near);
/* An airway, SID or STAR by id: NULL if none. */
const nas_fixlist *nas_navdata_airway(const nas_navdata *nav, const char *id);
const nas_proc *nas_navdata_sid(const nas_navdata *nav, const char *id);
const nas_proc *nas_navdata_star(const nas_navdata *nav, const char *id);
/* The navaid nearest p within max_nm: a fix whose id has two or three
 * letters (VOR, VORTAC, NDB idents), as FRDs use them. NULL if none. */
const nas_fix *nas_navdata_navaid_near(const nas_navdata *nav, nas_geo p, double max_nm);
/* A fix-radial-distance for p from the nearest navaid within max_nm
 * ("DUB090012": ident, bearing from it in whole degrees 001-360, distance
 * in whole nm 000-999). The bearing is true: the data has no magnetic
 * variation. 0, or -1 when no navaid is near (out is then ""). */
int nas_navdata_frd(const nas_navdata *nav, nas_geo p, double max_nm, double year, char *out, size_t cap);

/* Distance in nm on a flat earth around the midpoint (good to a few
 * hundred nm). */
double nas_dist_nm(double lat1, double lon1, double lat2, double lon2);
/* Fix-radial-distance: fix, the bearing from it (three digits: magnetic,
 * var the variation there in degrees east; 0 true) and the distance in
 * whole nm (three digits): "EIDW270012". */
void nas_frd_text(char *out, size_t cap, const char *fix, double flat, double flon, double lat, double lon, double var);

/* Are x and y the same airport (its ICAO or FAA id; a US airport's K form
 * of its FAA id when the data does not know it)? */
int nas_navdata_same_airport(const nas_navdata *nav, const char *x, const char *y);

#endif
