/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the codes of ARINC 424 mean, for whoever reads navigation data that is
 * written with them: X-Plane's files (navxp.c), whose procedures are ARINC's
 * fields with commas between them, and ARINC 424 itself (nav424.c). Everything
 * about a field that is the same in both is here and nowhere else.
 *
 * PURE: no I/O, clocks, threads or global state. What is read is untrusted: every
 * field has a fixed width or a limit, and what is not as it should be is counted
 * (sbx_nav_got) and left out. Never a guess in its place.
 *
 * navc_... is for src/sweatbox/nav*.c only.
 */
#ifndef OPENFSD_SWEATBOX_NAVCODE_H
#define OPENFSD_SWEATBOX_NAVCODE_H

#include "sweatbox/navdata.h"

/* ---- what a source had in it -------------------------------------------------- */

enum {                       /* why something was left out */
    SBX_NG_LINE = 0,         /* a line too long or too short, or without the fields it must have */
    SBX_NG_NAME,             /* a name with other characters than letters, digits and '-', or too long */
    SBX_NG_PLACE,            /* coordinates that are none */
    SBX_NG_NUMBER,           /* another number that is none: only the field was left out */
    SBX_NG_CODE,             /* a code that ARINC does not have, or that nothing here is done with */
    SBX_NG_LEG,              /* the whole route of a procedure, for a leg that cannot be read */
    SBX_NG_TWICE,            /* a route that was there already */
    SBX_NG_HELICOPTER,       /* a procedure for helicopters */
    SBX_NG_COUNT
};
typedef struct {
    size_t lines;            /* read, with those that say nothing */
    size_t points, airways /* pieces */, holds, squares /* of minimum altitudes */;
    size_t airports, runways, routes, legs;
    size_t spaces;           /* airspaces of the classes that a rule can be about */
    size_t left[SBX_NG_COUNT];
} sbx_nav_got;

/* ---- lines -------------------------------------------------------------------- */

#define NAVC_LINE 1100u      /* the longest that is read: a header can be 1024 */
typedef struct {
    char p[NAVC_LINE];       /* the beginning of a line whose end has not come */
    size_t n;
    int over;                /* it is too long: passed over up to its end */
} navc_lines;
/* Takes a piece of any size apart. fn gets every line without its end; one that
 * is too long as a slice with p NULL. fn returns 0 to go on, and what else it
 * returns navc_feed does, too. navc_last: the line at the end of the file. */
typedef int (*navc_line_fn)(void *ud, slice line);
int navc_feed(navc_lines *l, const char *p, size_t n, navc_line_fn fn, void *ud);
int navc_last(navc_lines *l, navc_line_fn fn, void *ud);

/* ---- fields ------------------------------------------------------------------- */

slice navc_trim(slice s);                /* without blanks at both ends */
/* 1 and *out, 0 for a blank field, -1 for one that is no such thing. */
int navc_number(slice s, double per, double *out);     /* "0088" per 10: 8.8. A sign may be in front */
int navc_altitude(slice s, int32_t *ft);               /* "05000", "FL250", "-0020"; "UNKNN" and the like are blank */
int navc_course(slice s, double *deg, int *is_true);   /* "0905" is 90.5, "090T" 90 true */
int navc_distance(slice s, double *v, int *minutes);   /* "0070" is 7.0 miles, "T010" 1.0 minutes */
int navc_rnp(slice s, double *nm);                     /* "302" is 30 times 10 to the -2: 0.30 */
int navc_variation(slice s, double *east);             /* "W0055" is -5.5, "T0000" 0 */
int navc_place(slice lat, slice lon, sbx_pt *out);     /* "N12304500", "W001023000": 12.5125, -1.0417 */
/* A name into a field of cap bytes: 1, 0 blank, -1 (what is in it, or its length). */
int navc_name(slice s, char *out, size_t cap);
/* For people: what is no printable ASCII becomes a blank, and what is too long is cut. */
void navc_text(slice s, char *out, size_t cap);
/* Whose data it is, when a line of a file's header names somebody who does not let it be passed on: "Jeppesen", as it is
 * written there, in capital letters or not. NULL: nobody. And what the builder is told then: "Jeppesen (ARINC 424)". */
const char *navc_provider(slice line);
void navc_source(const char *provider, const char *format, char out[48]);
/* "RW28L" and "28L" are "28L"; "RW28B" "28B". 1, or -1: no runway with a number. */
int navc_runway(slice s, char out[4]);
/* What it is called from the other end: "10R" for "28L". */
void navc_opposite(const char *rwy, char out[4]);

/* A section and subsection ("D ", "EA", "PC") with a name: what it refers to. 1,
 * 0 for none (a blank name), or -1. apt: the airport whose data it is in. */
int navc_ref(slice id, slice region, char sec, char sub, const char *apt, sbx_navb_ref *out);

/* ---- a leg of a procedure ------------------------------------------------------- */

/* Its fields as they are written, blanks included. ARINC's numbers for them are
 * in navcode.c. */
typedef struct {
    slice proc, trans;       /* "I28L  ", "RW28L" */
    char type, q1, q2;       /* route type and its qualifiers */
    slice seq;
    slice fix, fix_region;
    char fix_sec, fix_sub;
    slice desc;              /* the waypoint description code, four characters */
    char turn;
    slice rnp, path;
    slice rec, rec_region;
    char rec_sec, rec_sub;
    slice radius, theta, rho, course, dist;
    char alt_code;
    slice alt1, alt2, trans_alt;
    char spd_code;
    slice speed, vangle;
    slice center, center_region;
    char center_sec, center_sub;
} navc_fields;

/* ---- an airport: its procedures and runways -------------------------------------- */

typedef struct navc_apt navc_apt;
navc_apt *navc_apt_new(void);
void navc_apt_free(navc_apt *a);
/* The airport that what follows is of; what was there before is forgotten. */
void navc_apt_begin(navc_apt *a, const char *icao);
/* A line of a procedure, in the file's order. kind: SBX_NP_*. 0, or -1: no memory. */
int navc_apt_leg(navc_apt *a, int kind, const navc_fields *f, sbx_nav_got *got);

typedef struct {
    char id[4];
    sbx_pt at;               /* the landing threshold */
    double elev_ft, tch_ft, displaced_ft; /* 0: not known */
    double length_ft;        /* 0: worked out from the other end */
    double course;           /* magnetic, < 0: worked out */
} navc_rwy;
int navc_apt_runway(navc_apt *a, const navc_rwy *r);
size_t navc_apt_runways(const navc_apt *a, const navc_rwy **first);
size_t navc_apt_legs(const navc_apt *a);
/* The region that its own points have, "" none said so; the transition altitude of
 * its departures and the level of its arrivals, 0 not said. */
const char *navc_apt_region(const navc_apt *a);
int32_t navc_apt_trans(const navc_apt *a, int level);
/* All of it goes to the builder: runways, and routes put together, named and
 * sorted out. var: the variation there, east positive. 0 or -1. */
int navc_apt_give(navc_apt *a, sbx_navb *to, double var, sbx_nav_got *got);

/* ---- dates ----------------------------------------------------------------------- */

/* The first and the last day of a cycle, "2601": "2026-01-22", "2026-02-18". 0, or
 * -1 and both "": there is no such cycle. */
int navc_cycle(const char *cycle, char from[12], char to[12]);
/* As the magnetic model takes it: 2026.98. Not known: the year the model begins. */
double navc_year(const char *cycle);
/* The variation at a place then, east positive. */
double navc_var(sbx_pt at, double year);

#endif
