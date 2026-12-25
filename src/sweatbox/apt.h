/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airport files of the sweatbox (.apt, docs/sweatbox-files.md): the format of
 * TWRTrainer, read, checked, edited and written.
 *
 * PURE module: no I/O, no globals. An airport is a document that can be edited:
 * everything in it is allocated, sbx_apt_free frees it, sbx_apt_copy copies
 * it whole (an editor's undo step). The server flies on one, the client draws
 * and edits one, so what the editor shows is what the aircraft follow.
 *
 * Coordinates are degrees (WGS84), altitudes feet above mean sea level,
 * displaced thresholds feet. Magnetic variation is positive to the WEST, as
 * TWRTrainer has it: magnetic = true + variation, true = magnetic - variation.
 *
 * Reading is lenient, writing strict. What TWRTrainer reads, this reads; on
 * top of that keys and section names in any case, leading zeros of runways,
 * coordinates without a decimal point, tabs and trailing blanks, comments
 * (lines that begin with ';') and byte order marks. What it had to put right
 * is an issue with severity SBX_WARN. What is written, TWRTrainer reads.
 */
#ifndef OPENFSD_SWEATBOX_APT_H
#define OPENFSD_SWEATBOX_APT_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

#define SBX_FILE_MAX (512u * 1024u)  /* bytes of an .apt or .air file */
#define SBX_NAME_MAX 15u             /* a parking space, taxiway or hold point */
#define SBX_APT_MAX_SURFACES 2000u
#define SBX_APT_MAX_POINTS 2000u     /* of one surface */
#define SBX_AIRLINES_MAX 511u        /* a list of airlines, as written */
#define SBX_JOIN_FT 100.0            /* points of two surfaces this close are one intersection */

typedef struct {
    double lat, lon;
} sbx_pt;

/* ---- issues --------------------------------------------------------------- */

enum { SBX_INFO = 0, SBX_WARN = 1, SBX_ERROR = 2 };

typedef struct {
    int severity;           /* SBX_ERROR: that line or section was left out, or TWRTrainer would refuse it */
    int line;               /* 1.. in the file read; 0: none (a check of the whole) */
    int surface;            /* index into sbx_apt.s it is about, or -1; for .air the entry */
    int point;              /* index of the point it is about, or -1 */
    char text[200];         /* one sentence for the user, UTF-8 */
} sbx_issue;

typedef struct {
    sbx_issue *v;
    size_t n, cap;
    int errors, warnings;   /* counted, also past the limit of what is kept (500) */
} sbx_issues;

void sbx_issues_init(sbx_issues *l);
void sbx_issues_free(sbx_issues *l);
/* Add one (printf-like text; cut to fit). l may be NULL. */
#if defined(__GNUC__)
__attribute__((format(printf, 6, 7)))
#endif
void sbx_issue_add(sbx_issues *l, int severity, int line, int surface, int point, const char *fmt, ...);

/* ---- the document --------------------------------------------------------- */

typedef enum { SBX_PARKING = 1, SBX_RUNWAY = 2, SBX_TAXIWAY = 3, SBX_HOLD = 4 } sbx_kind;
enum { SBX_TURNOFF_NONE = 0, SBX_TURNOFF_LEFT = 1, SBX_TURNOFF_RIGHT = 2 };

typedef struct {
    sbx_kind kind;
    char name[SBX_NAME_MAX + 1];   /* "GA1", "F"; a runway's first end: "33" (points run from it) */
    char name2[SBX_NAME_MAX + 1];  /* a runway's other end: "15"; else "" */
    int have_displaced;
    int displaced_ft[2];           /* of the first end and the other */
    int turnoff;                   /* SBX_TURNOFF_*, of the first end: the other's is opposite */
    sbx_pt *pt;                    /* parking, hold: one. Runway, taxiway: two or more, in order */
    size_t npt, cappt;
    char *lead;                    /* comment lines right before the section (LF, no final one), or NULL */
} sbx_surface;

typedef struct {
    char icao[SBX_NAME_MAX + 1];   /* four characters in a file TWRTrainer reads */
    double magvar;                 /* west positive */
    double field_ft, pattern_ft;
    double pattern_nm;
    double climb_props_ft, climb_jets_ft;
    char jets[SBX_AIRLINES_MAX + 1];        /* "AAL,ACA" */
    char turboprops[SBX_AIRLINES_MAX + 1];
    char registration;             /* 'N' */
    char *lead;                    /* comments at the top, or NULL */
    sbx_surface *s;                /* in file order */
    size_t ns, caps;
} sbx_apt;

/* A new airport: TWRTrainer's defaults and nothing on the ground. */
void sbx_apt_init(sbx_apt *a);
void sbx_apt_free(sbx_apt *a);                 /* and init */
int sbx_apt_copy(sbx_apt *dst, const sbx_apt *src); /* dst uninitialised. 0 or -1 (no memory) */
int sbx_apt_equal(const sbx_apt *a, const sbx_apt *b);

/* Read a file into *a (uninitialised). 0: an airport, perhaps with issues.
 * -1: none at all (not text, too large, no memory), a is empty. issues may be
 * NULL. sbx_apt_check is not part of it. */
int sbx_apt_read(slice text, sbx_apt *a, sbx_issues *issues);
/* Write the file: CRLF, sections in document order. 0, or -1 (no memory, or
 * the document has an error that TWRTrainer would refuse: see check). */
int sbx_apt_write(const sbx_apt *a, buf *out);

/* What is wrong or doubtful in the airport as a whole: header values, names
 * and duplicates, surfaces with too few points, taxiways that meet nothing,
 * points that miss an intersection by little (within three times
 * SBX_JOIN_FT), crossings without a point, runways off by more than 12
 * degrees from their number (and whether the other sign of the variation
 * would fit), points far from the field. Each names its surface and point, so
 * that an editor can show it. */
void sbx_apt_check(const sbx_apt *a, sbx_issues *issues);

/* ---- editing (the caller keeps the undo copies) --------------------------- */

sbx_surface *sbx_apt_add(sbx_apt *a, sbx_kind kind, const char *name, const char *name2); /* at the end; NULL */
void sbx_apt_remove(sbx_apt *a, size_t i);
int sbx_apt_move(sbx_apt *a, size_t from, size_t to);
int sbx_surface_insert(sbx_surface *s, size_t at, sbx_pt p); /* before point `at`. 0 or -1 */
void sbx_surface_remove(sbx_surface *s, size_t at);
void sbx_surface_reverse(sbx_surface *s);                    /* a runway: its ends, displacements and turnoff too */
/* Insert the points missing where surface i crosses, ends on, or passes within
 * SBX_JOIN_FT of another runway or taxiway, on both of them (i < 0: all of
 * them), so that aircraft can turn there. Returns how many were added, -1. */
int sbx_apt_join(sbx_apt *a, int i);

/* Is it a valid name for the kind? Taxiways and holds: letters, then digits.
 * Parking: letters, digits, '_'. A runway end: 1..36 and L, R or C. */
int sbx_name_ok(sbx_kind kind, const char *name);

/* ---- finding -------------------------------------------------------------- */

/* A surface by kind and name in any case, a runway by either end (*end: 0 the
 * first, 1 the other; may be NULL). kind 0: any. -1 if there is none. */
int sbx_apt_find(const sbx_apt *a, int kind, const char *name, int *end);

typedef struct {
    int surface, end;
    sbx_pt start, stop;     /* the pavement's ends in the landing direction */
    sbx_pt threshold;       /* start moved on by the displacement */
    double course;          /* true, degrees, from start to stop */
    double length_ft;       /* start to stop */
} sbx_runway;
/* A runway by the end's name: 0, or -1. */
int sbx_apt_runway(const sbx_apt *a, const char *end, sbx_runway *out);

/* Every point two surfaces have in common (within SBX_JOIN_FT). Up to cap
 * pairs of indices, nearest first; returns how many there are. */
typedef struct {
    size_t ia, ib;
    double ft;
} sbx_join_at;
size_t sbx_surface_joins(const sbx_surface *a, const sbx_surface *b, sbx_join_at *out, size_t cap);

/* Middle of the runways (or of everything): 0, or -1 without any point. */
int sbx_apt_centre(const sbx_apt *a, sbx_pt *out);

/* ---- a little geography --------------------------------------------------- */

double sbx_dist_ft(sbx_pt a, sbx_pt b);
double sbx_dist_nm(sbx_pt a, sbx_pt b);
double sbx_bearing(sbx_pt a, sbx_pt b);           /* true, 0 <= x < 360 */
sbx_pt sbx_offset(sbx_pt from, double true_deg, double nm);
double sbx_norm360(double deg);
double sbx_angle(double from, double to);         /* the shorter way: -180 < x <= 180, right positive */

#endif
