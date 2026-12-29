/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data of the sweatbox: fixes, navaids, airways, and the departure,
 * arrival and approach procedures of airports, as ARINC 424 describes them.
 *
 * PURE: no I/O, clocks, threads or global state. A set is built once
 * (sbx_navb_*), from whatever the operator has (navxp.c, nav424.c),
 * cut to the area around an airport, and never changes
 * afterwards. Everybody who uses it counts a reference. As a file it is
 * openfsd's own binary format (navfile.c): what is read is untrusted, and
 * every index and length in it is checked before it is used.
 *
 * openfsd ships none of this data and gets none from anywhere: it is the
 * operator's own, and its licence is between them and whoever they have it from.
 *
 * Units: feet, nautical miles, knots, degrees. Courses are magnetic as they are
 * published unless a flag says otherwise; variation is EAST positive here, as
 * in ARINC 424 (sbx_apt.magvar is west positive).
 */
#ifndef OPENFSD_SWEATBOX_NAVDATA_H
#define OPENFSD_SWEATBOX_NAVDATA_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "sweatbox/apt.h"

#define SBX_NAV_FILE_MAX (4u * 1024u * 1024u) /* bytes of a set as a file */
#define SBX_NAV_EXT ".navdata"                /* of its name on a disk */
#define SBX_NAV_NONE UINT32_MAX               /* no such point */
#define SBX_NAV_PLACE "+"                     /* the id of a place that is no point of the data (sbx_nav_place): show its name */

typedef struct sbx_nav sbx_nav;

/* ---- points ----------------------------------------------------------------- */

typedef enum {
    SBX_NV_FIX = 1,          /* waypoint, intersection */
    SBX_NV_VOR,              /* also VOR/DME and VORTAC */
    SBX_NV_DME,              /* DME or TACAN alone */
    SBX_NV_NDB,
    SBX_NV_LOC,              /* localizer, LDA, SDF, with or without a glide slope; the point is the antenna */
    SBX_NV_GLS,
    SBX_NV_AIRPORT,          /* the reference point */
    SBX_NV_RUNWAY,           /* a landing threshold: id "28L" */
    SBX_NV_KINDS
} sbx_nav_kind;

typedef struct {
    char id[6];              /* "NEVRI", "DUB", "28L", "EIDW" */
    char region[3];          /* ICAO region, "EI", or "" */
    char apt[5];             /* terminal points, localizers and runways: whose. "" en route */
    char name[26];           /* "DUBLIN", or "" */
    unsigned char kind;      /* sbx_nav_kind */
    unsigned char has_dme, has_gs;
    sbx_pt pos;
    uint32_t khz;            /* 114900, NDB 339; 0: none */
    float var;               /* station declination or local variation, east positive. Of a LOC, GLS or RUNWAY: what makes
                              * course + var its exact true course */
    float course;            /* LOC, RUNWAY: magnetic */
    float gs;                /* LOC: glide slope angle; RUNWAY: 0 */
    float elev_ft;           /* AIRPORT, RUNWAY (threshold), navaids where it is known */
    float length_ft;         /* RUNWAY */
    float tch_ft;            /* RUNWAY: threshold crossing height, 0: not known */
    int32_t trans_alt, trans_level; /* AIRPORT: feet, 0: not known */
} sbx_nav_pt;

/* ---- airways ------------------------------------------------------------------ */

typedef struct {
    uint32_t pt;
    int32_t min_ft, max_ft;  /* of the piece to the next point; 0: not known */
    unsigned char dir;       /* of that piece: 0 both, 1 only onwards, 2 only backwards */
    unsigned char end;       /* the airway has a gap here, or ends */
} sbx_nav_awpt;

typedef struct {
    char id[8];              /* "UL975" */
    const sbx_nav_awpt *p;
    size_t n;
} sbx_nav_airway;

/* ---- procedures ---------------------------------------------------------------- */

/* Path terminators, all of ARINC 424's. */
typedef enum {
    SBX_PT_IF = 1, SBX_PT_TF, SBX_PT_CF, SBX_PT_DF, SBX_PT_FA, SBX_PT_FC, SBX_PT_FD, SBX_PT_FM,
    SBX_PT_CA, SBX_PT_CD, SBX_PT_CI, SBX_PT_CR, SBX_PT_RF, SBX_PT_AF, SBX_PT_VA, SBX_PT_VD,
    SBX_PT_VI, SBX_PT_VM, SBX_PT_VR, SBX_PT_PI, SBX_PT_HA, SBX_PT_HF, SBX_PT_HM, SBX_PT_COUNT
} sbx_nav_term;

enum { /* sbx_nav_leg.flags */
    SBX_NL_OVERFLY = 1,      /* fly over the fix, do not cut the corner */
    SBX_NL_IAF = 2, SBX_NL_IF = 4, SBX_NL_FAF = 8, SBX_NL_MAP = 16,
    SBX_NL_MISSED = 32,      /* the first leg of the missed approach */
    SBX_NL_TRUE = 64,        /* course is true, not magnetic */
    SBX_NL_MINUTES = 128,    /* dist is minutes, not miles */
    SBX_NL_STEP = 256        /* a step-down fix of the final */
};
enum { SBX_ALT_NONE = 0, SBX_ALT_AT, SBX_ALT_ABOVE, SBX_ALT_BELOW, SBX_ALT_BETWEEN /* alt1 the upper, alt2 the lower */,
       SBX_ALT_GLIDE /* alt1 at the fix; alt2 where it meets the glide slope */ };
enum { SBX_SPD_NONE = 0, SBX_SPD_AT, SBX_SPD_MOST, SBX_SPD_LEAST };

typedef struct {
    unsigned char term;      /* sbx_nav_term */
    unsigned char turn;      /* 0 either, 'L', 'R' */
    unsigned char alt, spd;  /* SBX_ALT_*, SBX_SPD_* */
    uint16_t flags;          /* SBX_NL_* */
    uint32_t fix;            /* point, or SBX_NAV_NONE */
    uint32_t rec;            /* recommended navaid, or SBX_NAV_NONE */
    uint32_t center;         /* RF: the centre of the arc, or SBX_NAV_NONE */
    float theta, rho;        /* from rec: magnetic bearing and miles, < 0: not given */
    float course;            /* outbound course or heading of the leg, < 0: not given */
    float dist;              /* miles (or minutes) of the leg, a hold's leg, a DME distance; < 0: not given */
    float radius;            /* RF: miles, 0 not given */
    float vangle;            /* vertical path angle, -3.00; 0: none */
    float rnp;               /* 0: not given */
    int32_t alt1, alt2;      /* feet */
    int32_t kt;
} sbx_nav_leg;

enum { SBX_NP_SID = 1, SBX_NP_STAR, SBX_NP_APPROACH };
/* In the order flown: a SID is RUNWAY, COMMON, ENROUTE; a STAR ENROUTE, COMMON,
 * RUNWAY; an approach TRANSITION, FINAL (with the missed approach behind it). */
enum { SBX_NR_RUNWAY = 1, SBX_NR_COMMON, SBX_NR_ENROUTE, SBX_NR_TRANSITION, SBX_NR_FINAL };

typedef struct {             /* one route of a procedure */
    char id[8];              /* "NUGRA1A", "I28L", "R10RZ" */
    char trans[6];           /* RUNWAY: "28L", "28B" (all parallel ones), "ALL". ENROUTE, TRANSITION: "NUGRA". COMMON: "", or a
                              * runway as in RUNWAY: a procedure that is all in one part, and for that runway only
                              * (sbx_nav_serves). FINAL: "" */
    char rwy[4];             /* APPROACH: "28L", "" for circling only */
    char type;               /* APPROACH: ARINC's route type, 'I' ILS, 'L' LOC, 'R' RNAV, 'H' RNP AR, 'D' VOR/DME,
                              * 'V' VOR, 'N' NDB, 'Q' NDB/DME, 'B' back course, 'X' LDA, 'U' SDF, 'J' GLS, 'P' GPS... */
    unsigned char kind;      /* SBX_NP_* */
    unsigned char part;      /* SBX_NR_* */
    uint32_t apt;            /* the airport's point */
    const sbx_nav_leg *leg;
    size_t nleg;
} sbx_nav_route;

/* A published hold (en route or of an airport). */
typedef struct {
    uint32_t fix;
    char turn;               /* 'L' or 'R' */
    float inbound;           /* magnetic */
    float minutes, miles;    /* one of them; 0 the other */
    int32_t min_ft, max_ft, kt; /* 0: not given */
} sbx_nav_hold;

/* ---- airspaces ------------------------------------------------------------------- */

/* Only those that a speed limit needs where they are (speedlaw.h), and their outlines simplified. */
enum { SBX_NA_A = 1, SBX_NA_B, SBX_NA_C, SBX_NA_D, SBX_NA_ZONE /* a control zone: its class is not said */, SBX_NA_KINDS };

typedef struct {
    unsigned char kind;      /* SBX_NA_* */
    unsigned char ground;    /* it begins at the ground; low_ft is 0 then */
    int32_t low_ft, high_ft; /* above the sea. What a source gives above the ground: above that of the nearest airport */
    uint32_t apt;            /* one from the ground up: the airport that it is for, or SBX_NAV_NONE */
    const sbx_pt *p;         /* its corners; the last one is joined to the first */
    size_t n;                /* 3 or more */
    double south, north;     /* the box around them */
    double west, wide;       /* its western side, and so many degrees to its eastern one: it can be on both sides of 180 degrees */
} sbx_nav_space;

/* ---- reading a set ------------------------------------------------------------- */

const sbx_nav *sbx_nav_keep(const sbx_nav *n);  /* one more reference (not atomic: one thread at a time) */
void sbx_nav_drop(const sbx_nav *n);            /* NULL is fine */

typedef struct {
    char icao[5];            /* the airport it was cut around */
    char cycle[8];           /* "2601", "" not known */
    char from[12], to[12];   /* "2026-12-24", or "" */
    char source[48];         /* "X-Plane 12", "Navigraph (X-Plane 12)", "ARINC 424", "Jeppesen (ARINC 424)" */
    unsigned radius_nm;      /* fixes and airways within this */
    unsigned apt_nm;         /* procedures of airports within this */
    size_t points, airways, routes, legs, holds, airports; /* airports: those with procedures */
    int have_spaces;         /* the source had airspaces. 0: also when it is data that an older openfsd made */
    size_t spaces;           /* so many are in it: those that a speed limit needs */
} sbx_nav_about;
void sbx_nav_get_about(const sbx_nav *n, sbx_nav_about *out);

const sbx_nav_pt *sbx_nav_point(const sbx_nav *n, uint32_t i);   /* NULL: there is none */
size_t sbx_nav_points(const sbx_nav *n);
/* The point of that name nearest to `near`, in any case of letters. kinds: bits
 * 1u << SBX_NV_*, 0: fixes, VOR, DME, NDB. apt: its own terminal points are taken
 * first, NULL: none are. SBX_NAV_NONE: there is none. */
uint32_t sbx_nav_find(const sbx_nav *n, const char *name, sbx_pt near, const char *apt, unsigned kinds);
size_t sbx_nav_named(const sbx_nav *n, const char *name); /* how many points have that name: what is looked at to find one */
uint32_t sbx_nav_first(const sbx_nav *n, const char *name); /* the first of them, the others follow it; SBX_NAV_NONE */
uint32_t sbx_nav_airport(const sbx_nav *n, const char *icao); /* SBX_NAV_NONE */
/* A name as an operator types it, which can also be a runway "28L" (of apt), "DUB090020" (fix, magnetic bearing, miles),
 * "5325N00616W" or "53.4/-6.2": 0 with *out filled (its index in *i, SBX_NAV_NONE for a place that is
 * not in the data), or -1. */
int sbx_nav_place(const sbx_nav *n, const char *name, sbx_pt near, const char *apt, sbx_nav_pt *out, uint32_t *i);
/* All points whose box is within nm of a place, nearest not first: for the map. fn returns 0 to go on. */
void sbx_nav_around(const sbx_nav *n, sbx_pt at, double nm, unsigned kinds, int (*fn)(void *ud, uint32_t i), void *ud);
/* Names that begin with `begin`, for completion: up to max, the nearest first. */
size_t sbx_nav_complete(const sbx_nav *n, const char *begin, sbx_pt near, unsigned kinds, uint32_t *out, size_t max);

size_t sbx_nav_airways(const sbx_nav *n);
const sbx_nav_airway *sbx_nav_airway_at(const sbx_nav *n, size_t i);
const sbx_nav_airway *sbx_nav_airway_find(const sbx_nav *n, const char *id); /* two airways of one name are one, with a gap */

/* Routes of an airport, sorted by kind, id, part, transition. */
size_t sbx_nav_routes(const sbx_nav *n, const char *apt, const sbx_nav_route **first);
/* Of these the ones of a kind, from the first one on whose id is not before `begin` (in capitals; "": all of them). */
size_t sbx_nav_routes_from(const sbx_nav *n, const char *apt, int kind, const char *begin, const sbx_nav_route **first);
/* And the ones of one procedure. */
size_t sbx_nav_procedure(const sbx_nav *n, const char *apt, int kind, const char *id, const sbx_nav_route **first);
/* The one: trans NULL any, part 0 any. A runway as trans finds the part that serves it: "28L" itself, else "28B" or "ALL",
 * else a COMMON part for every runway. NULL: there is none. */
const sbx_nav_route *sbx_nav_route_find(const sbx_nav *n, const char *apt, int kind, const char *id, int part, const char *trans);
/* Does the trans of a RUNWAY or COMMON part, "28B", "ALL" or "", serve runway "28L"? */
int sbx_nav_serves(const char *trans, const char *runway);

size_t sbx_nav_holds(const sbx_nav *n, const sbx_nav_hold **first);
const sbx_nav_hold *sbx_nav_hold_at(const sbx_nav *n, uint32_t fix);  /* the one published there, or NULL */
/* Minimum altitudes, hundreds of feet as published; 0: not known. */
int sbx_nav_mora_ft(const sbx_nav *n, sbx_pt at);

size_t sbx_nav_spaces(const sbx_nav *n, const sbx_nav_space **first);
int sbx_nav_space_near(const sbx_nav_space *a, sbx_pt at, double nm); /* does its box come so near? */
int sbx_nav_space_has(const sbx_nav_space *a, sbx_pt at);  /* is that place above or below it, or in it? */
/* The region of the airport nearest to a place, "K2", "EI", no farther than so many miles; "": there is none. */
void sbx_nav_region(const sbx_nav *n, sbx_pt at, double nm, char out[3]);

/* ---- making one ----------------------------------------------------------------- */

/* An importer puts everything of its source in (the world, if it likes), in any
 * order, by names; sbx_navb_make keeps what is around an airport and resolves the
 * names. What does not resolve is left out and told as an issue, never a crash:
 * sources have mistakes in them. */
typedef struct sbx_navb sbx_navb;
sbx_navb *sbx_navb_new(void);
void sbx_navb_free(sbx_navb *b);
void sbx_navb_cycle(sbx_navb *b, const char *cycle, const char *from, const char *to, const char *source);
/* Every call: 0, or -1 (no memory, or more than any source has). What cannot be is left out: names that are not capital
 * letters and digits, places that are none. Numbers that cannot be become "not known".
 *
 * var of a point: NAN where the source does not say (0 is the same for a FIX, NDB or AIRPORT): the magnetic model's. */
int sbx_navb_point(sbx_navb *b, const sbx_nav_pt *p);

typedef struct {             /* a point by name, as the sources refer to it */
    char id[6], region[3], apt[5];
    unsigned char kind;      /* 0: not said. VOR: a VHF navaid, which can be a DME alone */
} sbx_navb_ref;              /* apt "": en route. Else that airport's own point, or, when it has none of that name, the one
                              * en route or of the nearest airport that has */
/* One piece of an airway, from a to z. Pieces come in any order and are joined; a piece that comes twice (for the lower and
 * the upper airspace, say) is one with the limits of both. dir as in sbx_nav_awpt: 0 both ways, 1 only a to z, 2 only z to a. */
int sbx_navb_airway(sbx_navb *b, const char *id, const sbx_navb_ref *a, const sbx_navb_ref *z, int32_t min_ft, int32_t max_ft,
                    int dir);
typedef struct {
    sbx_nav_leg leg;         /* its points are not read */
    sbx_navb_ref fix, rec, center; /* id "": none */
} sbx_navb_leg;
int sbx_navb_route(sbx_navb *b, const char *apt, int kind, const char *id, int part, const char *trans, const char *rwy, char type,
                   const sbx_navb_leg *leg, size_t nleg);
int sbx_navb_hold(sbx_navb *b, const sbx_navb_ref *fix, const sbx_nav_hold *h);
int sbx_navb_mora(sbx_navb *b, int lat, int lon, int ft);  /* the square degree with that south-west corner */
typedef struct {
    int32_t ft;
    int ground;              /* above the ground: 0 is the ground itself. Else above the sea */
} sbx_navb_level;
int sbx_navb_space(sbx_navb *b, int kind, sbx_navb_level low, sbx_navb_level high, const sbx_pt *p, size_t n);
void sbx_navb_have_spaces(sbx_navb *b); /* the source has airspaces, if perhaps none that count */

typedef struct {
    const char *icao;        /* the airport it is for; it must be in the source */
    unsigned radius_nm;      /* points and airways; 0: 600, and less when the file would be too large */
    unsigned apt_nm;         /* procedures of airports this near; 0: 600, and less when it would be too large */
} sbx_navb_cut;
/* 0 and *out (one reference), or -1 with a reason in err. The builder can be used again. */
int sbx_navb_make(sbx_navb *b, const sbx_navb_cut *cut, const sbx_nav **out, sbx_issues *issues, text_lang lang, char *err, size_t cap);

/* ---- as a file -------------------------------------------------------------------- */

int sbx_nav_is_file(slice file);                     /* by its first bytes */
int sbx_nav_write(const sbx_nav *n, buf *out);       /* 0, SBX_TOO_LARGE or -1 */
int sbx_nav_read(slice file, const sbx_nav **out, text_lang lang, char *err, size_t cap);
/* Only what sbx_nav_about says, without reading the rest: 0 or -1. */
int sbx_nav_peek(slice file, sbx_nav_about *out);

/* May data from this source (sbx_nav_about) be passed on to other people? 1 only for what an importer calls plain ARINC 424:
 * records whose header names no provider, such as the FAA's. Not for X-Plane's files, whatever they say, nor for a source that
 * is not known here. Whoever makes a file by hand can write what they like in it: the licence is their responsibility. */
#define SBX_NAV_ARINC "ARINC 424"
int sbx_nav_may_share(const char *source);

#endif
