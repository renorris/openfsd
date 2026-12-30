/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airports of the sweatbox (docs/sweatbox-files.md): one document in memory for
 * both file formats. openfsd's own (NAME.airport.json, native.h) is what the
 * editors write and the server keeps; TWRTrainer's (.apt, here) is read
 * wherever an airport is read, and written on request.
 *
 * PURE module: no I/O, no globals. An airport is a document that can be edited:
 * everything in it is allocated, sbx_apt_free frees it, sbx_apt_copy copies
 * it whole (an editor's undo step). The server flies on one, the client draws
 * and edits one, so what the editor shows is what the aircraft follow.
 *
 * Coordinates are degrees (WGS84), altitudes feet above mean sea level,
 * displaced thresholds feet. Magnetic variation is positive to the WEST, as
 * TWRTrainer has it: magnetic = true + variation, true = magnetic - variation.
 * Many .apt files in use have the sign the wrong way round. They are taken as
 * they are, and sbx_apt_check says so (it knows the real variation).
 *
 * Reading .apt is lenient, writing strict. What TWRTrainer reads, this reads; on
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
#include "core/text.h"

#define SBX_FILE_MAX (1024u * 1024u) /* bytes of an airport or scenario file, any format */
#define SBX_NAME_MAX 15u             /* a parking space, taxiway or hold point */
#define SBX_APT_MAX_SURFACES 2000u
#define SBX_APT_MAX_POINTS 2000u     /* of one surface */
/* Of all runways and taxiways together, with those where they meet. A file with
 * more is not taken. The largest one that X-Plane knows, CYYC, has 1360. */
#define SBX_APT_MAX_WAY_POINTS 10000u
#define SBX_AIRLINES_MAX 511u        /* a list of airlines, as written */
#define SBX_APT_MAX_RINGS 4000u      /* pavement */
#define SBX_APT_MAX_RING_POINTS 60000u /* of all rings together */
#define SBX_TOO_LARGE (-2)           /* returned: more than one of these limits */
#define SBX_JOIN_FT 100.0            /* points of two surfaces this close are one intersection */

typedef struct {
    double lat, lon;
} sbx_pt;

/* ---- issues --------------------------------------------------------------- */

enum { SBX_INFO = 0, SBX_WARN = 1, SBX_ERROR = 2 };

/* What an issue is about, for programs: an editor offers a fix by it. The text
 * is for people and may change. Set by the checks and by sbx_air_resolve;
 * 0 for everything else, such as a line that cannot be read. */
enum {
    SBX_I_NONE = 0,
    /* airport */
    SBX_I_ICAO,             /* not four letters or digits */
    SBX_I_VARIATION,        /* far from the magnetic model's value */
    SBX_I_VARIATION_SIGN,   /* the same, and it would fit with the other sign */
    SBX_I_NAME_BAD,
    SBX_I_NAME_TWICE,       /* other: the surface that has it already */
    SBX_I_FEW_POINTS,
    SBX_I_ALONE,            /* a taxiway or runway that meets nothing */
    SBX_I_NEAR_MISS,        /* point: ends just short of `other` */
    SBX_I_CROSSING,         /* crosses `other` without a point */
    SBX_I_RUNWAY_NUMBER,    /* does not fit the course */
    SBX_I_FAR_AWAY,         /* point: far from the field */
    SBX_I_HOLD_RUNWAY,      /* a hold line for a runway that is not there */
    SBX_I_VALUE,            /* an altitude or size of the airport that can hardly be right */
    SBX_I_NO_RUNWAY,
    SBX_I_RUNWAY_ENDS,      /* its two names are not opposite */
    SBX_I_DISPLACED,        /* thresholds displaced by more than the runway has */
    SBX_I_ORDER,            /* point: the line doubles back there, or leaves the runway */
    SBX_I_HOLD_ALONE,       /* a hold point that is on no taxiway */
    SBX_I_TOO_MUCH,         /* more points or crossings than a file may have */
    /* scenario: surface and other are entries */
    SBX_I_CALLSIGN_BAD = 100,
    SBX_I_CALLSIGN_TWICE,   /* other: the first with it */
    SBX_I_SAME_SPOT,        /* other: who stands there already */
    SBX_I_BELOW_FIELD,
    SBX_I_NO_SURFACE,       /* on the ground, and nowhere near a surface */
    SBX_I_SPEED,
    SBX_I_AIRPORT,          /* made for another airport */
    SBX_I_COMMAND,          /* a first command that does not exist */
    SBX_I_PLACE             /* a stand or runway by name that is not there */
};

typedef struct {
    int severity;           /* SBX_ERROR: that line or section was left out, or TWRTrainer would refuse it */
    int line;               /* 1.. in the file read; 0: none (a check of the whole) */
    int surface;            /* index into sbx_apt.s it is about, or -1; for .air the entry */
    int point;              /* index of the point it is about, or -1 */
    int code;               /* SBX_I_* */
    int other;              /* index of the second surface or entry it is about, or -1 */
    char text[400];         /* one sentence for the user, UTF-8 */
} sbx_issue;

typedef struct {
    sbx_issue *v;
    size_t n, cap;
    int errors, warnings;   /* counted, also past the limit of what is kept (500) */
    text_lang lang;         /* of the texts; sbx_issues_init: this program's */
} sbx_issues;

void sbx_issues_init(sbx_issues *l);
void sbx_issues_free(sbx_issues *l);
/* The language of what goes into it. l may be NULL. */
static inline text_lang sbx_issues_lang(const sbx_issues *l) { return l != NULL ? l->lang : TEXT_ENGLISH; }
/* Add one (a text with its arguments; cut to fit). l may be NULL. */
#if defined(__GNUC__)
__attribute__((format(printf, 6, 7)))
#endif
void sbx_issue_add(sbx_issues *l, int severity, int line, int surface, int point, const char *fmt, ...);
/* The same with a code and a second index (sbx_issue_add: SBX_I_NONE and -1). */
#if defined(__GNUC__)
__attribute__((format(printf, 8, 9)))
#endif
void sbx_issue_add_code(sbx_issues *l, int code, int severity, int line, int surface, int point, int other,
                        const char *fmt, ...);

/* ---- the document --------------------------------------------------------- */

typedef enum { SBX_PARKING = 1, SBX_RUNWAY = 2, SBX_TAXIWAY = 3, SBX_HOLD = 4 } sbx_kind;
enum { SBX_TURNOFF_NONE = 0, SBX_TURNOFF_LEFT = 1, SBX_TURNOFF_RIGHT = 2 };

/* What a parking space is for, and what a hold point is. 0: not said. */
enum { SBX_USE_AIRLINE = 1, SBX_USE_CARGO = 2, SBX_USE_GA = 3, SBX_USE_MILITARY = 4, SBX_USE_HELICOPTER = 5 };
enum { SBX_HOLD_RUNWAY = 1, SBX_HOLD_ILS = 2, SBX_HOLD_INTERMEDIATE = 3 };

/* A taxiway that forks or has gaps is several surfaces of the same kind and
 * name, its parts: "A" means all of them (sbx_apt_find, sbx_apt_next_part).
 * An .apt cannot say that, so there the parts become A, A1, A2... */
typedef struct {
    sbx_kind kind;
    char name[SBX_NAME_MAX + 1];   /* "GA1", "F"; a runway's first end: "33" (points run from it) */
    char name2[SBX_NAME_MAX + 1];  /* a runway's other end: "15"; else "" */
    int have_displaced;
    int displaced_ft[2];           /* of the first end and the other */
    int turnoff;                   /* SBX_TURNOFF_*, of the first end: the other's is opposite */
    sbx_pt *pt;                    /* parking, hold: one. Runway, taxiway: two or more, in order */
    size_t npt, cappt;
    char *lead;                    /* notes: comment lines right before the section (LF, no final one), or NULL */
    /* only in openfsd's format; 0 or "" when not known */
    int have_heading;
    double heading;                /* parking: which way the nose points, TRUE */
    char size;                     /* parking: largest aircraft, ICAO code letter 'A'..'F' */
    int use;                       /* parking: SBX_USE_* */
    char airlines[64];             /* parking: "RYR,EIN" */
    int hold;                      /* hold: SBX_HOLD_*. Aircraft told to hold short of hold_runway on the */
    char hold_runway[SBX_NAME_MAX + 1]; /* taxiway it lies on stop here: "10L", either end */
    double width_ft;               /* runway, taxiway */
    char *extra;                   /* members this version does not know, as JSON text, kept */
} sbx_surface;

typedef struct {                   /* pavement, for drawing only */
    sbx_pt *pt;
    size_t npt;
    int hole;                      /* a hole in the outline before it */
    char *extra;                   /* of an outline, with its holes: as in sbx_surface */
} sbx_ring;

typedef struct {
    char name[32];                 /* "Tower" */
    unsigned khz;
    char *extra;                   /* as in sbx_surface */
} sbx_freq;

/* What a file did not say about an airport: the value here is what its absence
 * means, and is not written for as long as it is that (sbx_apt_unsaid). */
enum {
    SBX_APT_UNSAID_ICAO = 1,
    SBX_APT_UNSAID_ELEVATION = 2,
    SBX_APT_UNSAID_VARIATION = 4,  /* what the magnetic model says */
    SBX_APT_UNSAID_PATTERN_FT = 8, /* 1000 ft above the field */
    SBX_APT_UNSAID_PATTERN_NM = 16,
    SBX_APT_UNSAID_CLIMB_PROPS = 32,
    SBX_APT_UNSAID_CLIMB_JETS = 64,
    SBX_APT_UNSAID_JETS = 128,
    SBX_APT_UNSAID_TURBOPROPS = 256,
    SBX_APT_UNSAID_REGISTRATION = 512,
    SBX_APT_UNSAID = 1023
};

/* Who made the airport's data, and under which licence it may be passed on: "" not known. It stays with the airport whatever is
 * done to it. */
typedef struct {
    char source[48];               /* "X-Plane Scenery Gateway" */
    char license[24];              /* "GPL 2.0" */
    char authors[128];             /* names, as the source has them */
} sbx_credits;
/* "Airport data: X-Plane Scenery Gateway, GPL 2.0. Authors: …", "" when nothing is known. */
void sbx_credits_text(const sbx_credits *c, text_lang lang, char *out, size_t cap);

typedef struct {
    char icao[SBX_NAME_MAX + 1];   /* four characters in a file TWRTrainer reads */
    double magvar;                 /* west positive */
    double field_ft, pattern_ft;
    double pattern_nm;
    double climb_props_ft, climb_jets_ft;
    char jets[SBX_AIRLINES_MAX + 1];        /* "AAL,ACA" */
    char turboprops[SBX_AIRLINES_MAX + 1];
    char registration[4];          /* "N", "EI"; an .apt has one letter */
    char *lead;                    /* notes: comments at the top, or NULL */
    /* only in openfsd's format */
    char name[64];                 /* "Dublin" */
    sbx_credits credits;           /* in an .apt it is a comment */
    sbx_ring *ring;
    size_t nring;
    sbx_freq freq[24];
    size_t nfreq;
    char *extra;                   /* as in sbx_surface */
    sbx_surface *s;                /* in file order */
    size_t ns, caps;
    int unsaid;                    /* SBX_APT_UNSAID_*: whoever sets such a value takes its bit off */
} sbx_apt;

/* A new airport: TWRTrainer's defaults and nothing on the ground. */
void sbx_apt_init(sbx_apt *a);
void sbx_apt_free(sbx_apt *a);                 /* and init */
int sbx_apt_copy(sbx_apt *dst, const sbx_apt *src); /* dst uninitialised. 0 or -1 (no memory) */
int sbx_apt_equal(const sbx_apt *a, const sbx_apt *b);
/* Which of `what` (SBX_APT_UNSAID_*) the file left open, and nobody has set since. */
int sbx_apt_unsaid(const sbx_apt *a, int what);

/* Read an .apt into *a (uninitialised). 0: an airport, perhaps with issues.
 * -1: none at all (not text, no memory, or more than the limits above allow for
 * the whole), a is empty, and the last SBX_ERROR says why. issues may be
 * NULL. sbx_apt_check is not part of it. */
int sbx_apt_read(slice text, sbx_apt *a, sbx_issues *issues);
/* Write an .apt: CRLF, sections in document order. What the format cannot hold
 * is put into its terms (parts of a taxiway get names of their own, names
 * become valid ones, missing intersection points are inserted) or left out,
 * and `lost` (may be NULL) says so. Aircraft taxi the same way on the result.
 * An airport that was read from an .apt loses nothing. 0, or -1 (no memory, or
 * the document has an error that TWRTrainer would refuse: see check). */
int sbx_apt_write(const sbx_apt *a, buf *out, sbx_issues *lost);

/* What is wrong or doubtful in the airport as a whole: header values, names
 * and duplicates, surfaces with too few points, taxiways that meet nothing,
 * points that miss an intersection by little (within three times
 * SBX_JOIN_FT), crossings without a point, runways off by more than 12
 * degrees from their number (and whether the other sign of the variation
 * would fit), points far from the field. Each names its surface and point, so
 * that an editor can show it. SBX_ERROR is what aircraft cannot use; the rest is
 * SBX_WARN. */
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
 * them), so that aircraft can turn there. Returns how many were added, -1 (no
 * memory), or SBX_TOO_LARGE for all of them: they would have more points than
 * SBX_APT_MAX_WAY_POINTS, or meet in more places than can be looked at. */
int sbx_apt_join(sbx_apt *a, int i);

/* Is it a valid name for the kind? In an .apt (apt != 0), taxiways and holds:
 * letters, then digits; parking: letters, digits, '_'. In openfsd's format
 * they are one word of letters, digits, '-' and '_' that a command can name.
 * A runway end, in both: 1..36 and L, R or C. */
int sbx_name_ok(sbx_kind kind, const char *name, int apt);
/* What a text calls a surface: "A", "10L/28R". Returns out. */
#define SBX_FULL_NAME_MAX (2u * SBX_NAME_MAX + 2u)
const char *sbx_full_name(const sbx_surface *s, char *out, size_t cap);
/* One of four, by what a surface is: texts are whole sentences for each kind. */
#define SBX_BY_KIND(kind, parking, runway, taxiway, hold) \
    ((kind) == SBX_PARKING ? (parking) : (kind) == SBX_RUNWAY ? (runway) : (kind) == SBX_TAXIWAY ? (taxiway) : (hold))

/* ---- finding -------------------------------------------------------------- */

/* A surface by kind and name in any case, a runway by either end (*end: 0 the
 * first, 1 the other; may be NULL). kind 0: any. -1 if there is none. */
int sbx_apt_find(const sbx_apt *a, int kind, const char *name, int *end);
/* The next part of the same taxiway after surface i, or -1. */
int sbx_apt_next_part(const sbx_apt *a, int i);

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
