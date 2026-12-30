/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Scenarios of the sweatbox (docs/sweatbox-files.md): one document in memory
 * for both file formats. openfsd's own (NAME.scenario.json, native.h) is what
 * the editors write and the server keeps; TWRTrainer's aircraft file (.air,
 * here) is read wherever a scenario is read, and written on request: sixteen
 * fields a line.
 *
 * PURE module, a document like sbx_apt (apt.h): comments stay where they are, as
 * headings between the aircraft, so that a file someone keeps by hand survives
 * the editor. Blank lines are not kept: writing puts one before each heading.
 *
 *   0 callsign  1 type        2 engine PTJH   3 plan VIDS    4 departure  5 destination
 *   6 cruise ft 7 route       8 remarks       9 squawk      10 mode NS
 *  11 latitude 12 longitude  13 altitude ft  14 speed kt    15 heading, MAGNETIC
 *
 * What TWRTrainer reads, this reads: also text after the heading ("360 ; gate
 * B1", kept as the aircraft's note).
 *
 * openfsd's own additions are comments to TWRTrainer, so a file with them
 * still loads there. A line that begins with ";@" is about the next aircraft:
 *   ;@ delay=120           joins the running scenario after that many seconds
 *   ;@ do=taxi a b 27      a command it gets once it is there; may repeat, in order
 */
#ifndef OPENFSD_SWEATBOX_AIR_H
#define OPENFSD_SWEATBOX_AIR_H

#include "sweatbox/apt.h"

#define SBX_AIR_MAX_ENTRIES 4000u
#define SBX_AIR_MAX_DO 16u
#define SBX_TOPS_MAX 64u     /* top altitudes of departures */
#define SBX_TOP_MIN 100      /* feet */
#define SBX_TOP_MAX 60000
#define SBX_SID_STEM 7       /* letters in the name of a departure, without its number */
#define SBX_CALLSIGN_MAX 10u
#define SBX_TYPE_MAX 15u      /* "H/B763/L" */
#define SBX_ROUTE_MAX 511u
#define SBX_REMARKS_MAX 255u
#define SBX_LINE_MAX 511u     /* a command line */
#define SBX_NOTE_MAX 511u     /* the note of an aircraft */
#define SBX_TITLE_MAX 255u
#define SBX_SIM_FIELDS 16     /* airports that a session, and so a scenario, has at the same time */

/* How the place of an aircraft is given. An .air has coordinates only.
 * openfsd's format can name the place, so a scenario still fits after the
 * airport was corrected: sbx_air_resolve works out pos, altitude, heading and
 * speed from it and the airport. A scenario can span several airports: then an
 * aircraft also says which one its place is at. */
enum { SBX_AT_POSITION = 0, SBX_AT_PARKING = 1, SBX_AT_FINAL = 2, SBX_AT_RADIAL = 3,
       SBX_AT_FIX = 4 /* of the navigation data; only a session that has some knows where: until then pos is the airport's */,
       SBX_AT_ROUTE = 5 /* at a share of the way that the route in its plan leads: the same goes for that */ };

/* What a file did not say, so that writing it does not say it either: there is
 * a value (what its absence means), but nobody gave it. sbx_acdef_unsaid. */
enum {
    SBX_AC_UNSAID_ALT = 1,           /* of a position: it is on the ground */
    SBX_AC_UNSAID_SPEED = 2,         /* of a position: 0, or a usual one in the air */
    SBX_AC_UNSAID_TYPE = 4,
    SBX_AC_UNSAID_ENGINE = 8,        /* of a type that is not known */
    SBX_AC_UNSAID_RULES = 16,        /* of a plan with other things in it */
    SBX_AC_UNSAID = 31,
    SBX_AC_WORKED_OUT = 32           /* ALT and SPEED are those at an airport (sbx_air_resolve) */
};

typedef struct {
    char at_airport[8];              /* the airport that its place is at, in capitals; "": the scenario's own */
    char callsign[SBX_CALLSIGN_MAX + 1];
    char type[SBX_TYPE_MAX + 1];     /* as in the file, with prefix and equipment suffix */
    char engine;                     /* 'P' 'T' 'J' 'H' */
    char rules;                      /* 'V' 'I' 'D' (DVFR) 'S' (SVFR) */
    char dep[8], arr[8];
    int cruise_ft;
    char route[SBX_ROUTE_MAX + 1];
    char remarks[SBX_REMARKS_MAX + 1];
    int squawk;                      /* the four digits as a decimal number: 1200 */
    char mode;                       /* 'N' normal, 'S' standby */
    sbx_pt pos;
    double alt_ft, speed_kt;
    double heading;                  /* magnetic, 0 < x <= 360 */
    /* openfsd's additions */
    int delay_s;
    char *cmd[SBX_AIR_MAX_DO];
    size_t ncmd;
    char note[SBX_NOTE_MAX + 1];     /* text after the heading, without the ';' */
    int at;                          /* SBX_AT_* */
    char at_name[SBX_NAME_MAX + 1];  /* the parking space, the runway of the final, the fix */
    double at_nm, at_bearing;        /* final, radial: distance; fix: miles before it, < 0: after it; route: percent;
                                      * radial: magnetic bearing from the field */
    int have_alt, have_speed;        /* final, radial, fix: alt_ft, speed_kt are given, not worked out.
                                      * Position: only looked at while it is not resolved */
    int have_heading;                /* parking: heading is given, not as the space says */
    int resolved;                    /* pos, alt_ft, speed_kt, heading are valid */
    int unsaid;                      /* SBX_AC_UNSAID_*. It counts only as long as the value is still the one */
    double unsaid_alt_ft, unsaid_speed_kt; /* that stands in for it, and these are those of a position: whoever */
                                     /* sets another one need not know of this, who sets the same one takes the bit off */
    char *extra;                     /* members this version does not know, as JSON text, kept */
} sbx_acdef;

typedef struct {
    int is_ac;                       /* 1: ac. 0: text: a heading, that is comments without the ';', lines separated by LF */
    int line;                        /* in the file read, 0: new */
    sbx_acdef ac;
    char *text;
    char *extra;                     /* text: members this version does not know, as in sbx_acdef */
} sbx_air_entry;

typedef struct {
    char sid[SBX_SID_STEM + 1];      /* "LUMI": of LUMI1A, LUMI2B... */
    int ft;
} sbx_air_top;

typedef struct {                     /* another airport of a scenario, that the scenario says something about */
    char icao[8];                    /* in capitals */
    uint8_t alone;                   /* 1: nobody works there, it runs by itself */
    sbx_apt *layout;                 /* the airport travels in the same file, or NULL */
    sbx_air_top *top;                /* top altitudes of its departures, or NULL (sbx_air_more_top) */
    size_t ntop;
    char *extra;                     /* as in sbx_acdef */
} sbx_air_airport;

typedef struct {
    sbx_air_entry *e;
    size_t n, cap;
    /* only in openfsd's format */
    char title[SBX_TITLE_MAX + 1];
    char airport[SBX_NAME_MAX + 1];  /* "EIDW", "" */
    char *briefing;                  /* for the instructor, UTF-8, or NULL */
    sbx_air_top top[SBX_TOPS_MAX];   /* top altitudes of the airport's departures (`topalt`) */
    size_t ntop;
    sbx_apt *own_airport;            /* the airport travels in the same file, or NULL */
    sbx_air_airport more[SBX_SIM_FIELDS - 1]; /* "airports": need not have all that aircraft are at (sbx_air_airports) */
    size_t nmore;
    char *extra;
} sbx_air;

void sbx_air_init(sbx_air *a);
void sbx_air_free(sbx_air *a);
int sbx_air_copy(sbx_air *dst, const sbx_air *src);
int sbx_air_equal(const sbx_air *a, const sbx_air *b);
/* The name of a departure without its number, in capitals: "LUMI1A": "LUMI". "": that is no name of one. */
void sbx_sid_stem(const char *id, char out[SBX_SID_STEM + 1]);
int sbx_air_set_top(sbx_air *a, const char *sid, int ft); /* -1: no name of a departure, or there are too many */
/* The entry of `more` for that airport: a new one, worked and without a layout, when there was none. NULL: it is the scenario's own, that is
 * no code of an airport (sbx_icao_ok), or there are too many. */
sbx_air_airport *sbx_air_more(sbx_air *a, const char *icao);
void sbx_air_more_remove(sbx_air *a, size_t i);
int sbx_air_more_top(sbx_air_airport *m, const char *sid, int ft); /* as sbx_air_set_top; -1 also: no memory */
int sbx_icao_ok(const char *icao);   /* 1 to 7 letters and digits: a further airport of a session or scenario needs a code like that */
/* Every airport that a scenario needs, each of them once: its own first when it names one, then those of `more`, then those that only
 * aircraft name. Its own is as the file has it, the others are codes. More than there is room for are not in it. How many. */
size_t sbx_air_airports(const sbx_air *a, char out[SBX_SIM_FIELDS][SBX_NAME_MAX + 1]);
void sbx_acdef_init(sbx_acdef *d);   /* a parked C172 with nothing filed */
void sbx_acdef_free(sbx_acdef *d);   /* its commands */
int sbx_acdef_copy(sbx_acdef *dst, const sbx_acdef *src);
/* Which of `what` (SBX_AC_UNSAID_*) the file left open, and nobody has set since. */
int sbx_acdef_unsaid(const sbx_acdef *d, int what);
/* Leave the altitude, the speed of a position open: alt_ft, speed_kt stand in. */
void sbx_acdef_leave_open(sbx_acdef *d, int what);

/* 0, perhaps with issues (lines with an error are left out, as TWRTrainer
 * does; issue.surface is the entry's index), or -1 as sbx_apt_read. */
int sbx_air_read(slice text, sbx_air *a, sbx_issues *issues);
/* Work out the places given by name, and the altitude and speed of a position that
 * nobody gave (again, if the airport is another one). Entries that do not fit the
 * airport stay unresolved, with an issue. Returns how many those are. */
int sbx_air_resolve(sbx_air *a, const sbx_apt *apt, sbx_issues *issues);
/* The same for a scenario that spans airports: `apt` is asked for the airport of each aircraft, for its own with what sbx_air.airport says ("":
 * it names none). NULL: that one is not there. What is at such a one stays unresolved, with an issue, unless its position is given in full.
 * sbx_air_resolve is this with one airport, taken for the scenario's own. */
typedef const sbx_apt *(*sbx_air_apt_fn)(void *ctx, const char *icao);
int sbx_air_resolve_all(sbx_air *a, sbx_air_apt_fn apt, void *ctx, sbx_issues *issues);
/* CRLF. Everything must be resolved (-1). What the format has no field for goes
 * into comments or is left out, and `lost` (may be NULL) says so. A scenario
 * that was read from an .air loses nothing. */
int sbx_air_write(const sbx_air *a, buf *out, sbx_issues *lost);
/* One aircraft's line, without the line end and additions. */
int sbx_acdef_write(const sbx_acdef *d, buf *out);
/* Against each other and an airport (may be NULL): callsigns twice, two on
 * one spot, below the field, on the ground but nowhere near a surface,
 * impossible speeds, wrong airport, unknown commands. Of aircraft at another
 * airport of the scenario only what needs no airport is looked at. */
void sbx_air_check(const sbx_air *a, const sbx_apt *apt, sbx_issues *issues);

/* Editing. Entries move as they are; insert copies the definition. */
int sbx_air_insert(sbx_air *a, size_t at, const sbx_acdef *d);
int sbx_air_insert_text(sbx_air *a, size_t at, const char *text);
void sbx_air_remove(sbx_air *a, size_t i);
int sbx_air_move(sbx_air *a, size_t from, size_t to);
size_t sbx_air_count(const sbx_air *a);              /* aircraft only */
int sbx_acdef_add_cmd(sbx_acdef *d, const char *line);
void sbx_acdef_remove_cmd(sbx_acdef *d, size_t i);

/* Put a definition on a parking space, on final, or on a radial (magnetic
 * bearing from the field): the place by name (at...) and position, altitude,
 * heading, speed. What `add`
 * does and what the editor's "place" does. at_airport is "" afterwards unless it
 * is this airport. 0, or -1 with a reason in err. */
int sbx_place_parking(sbx_acdef *d, const sbx_apt *a, const char *space, text_lang lang, char *err, size_t cap);
int sbx_place_final(sbx_acdef *d, const sbx_apt *a, const char *runway, double nm, text_lang lang, char *err, size_t cap);
int sbx_place_radial(sbx_acdef *d, const sbx_apt *a, double bearing, double nm, double alt_ft, text_lang lang, char *err,
                     size_t cap);
/* At a fix of the navigation data, or nm miles before it on the way along its route, < 0: after it. With a route, also at one of its
 * airports, and "": where one is wanted most of the time (fms_spot_at). alt_ft < 0: as it would have there. */
int sbx_place_fix(sbx_acdef *d, const sbx_apt *a, const char *fix, double nm, double alt_ft, text_lang lang, char *err, size_t cap);
int sbx_place_route(sbx_acdef *d, const sbx_apt *a, double percent, double alt_ft, text_lang lang, char *err, size_t cap); /* of its way */

#endif
