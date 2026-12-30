/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An IFR clearance as one thing: how far, by which departure and route, how high, which squawk code, which frequency. It is
 * written as the words of the command `clr`, which are what an aircraft keeps (sbx_ac.clr), what a session is saved with and
 * what the window gets and sends:
 *
 *   [to LUMIX] [efc 1432] [rwy 28R] [sid LUMI1A.LUMIX | vectors | rh | hdg 270 [left|right] | direct LUMIX | own]
 *   [cvia [10000] | cm 5000 | unr 8000] [xalt [LUMIX ...]] [xspd [LUMIX ...]] [expect FL350 [10]] [sq 4321] [freq 124.3]
 *   [rte UX14 BANOR filed]
 *
 * A part that is not there was not said: it stays as it is filed or published, or as it was cleared before. What each means
 * for the aircraft is in simclear.c and, for people, in docs/sweatbox.md.
 *
 * Here is only how it is read, written, put together and said. PURE: no I/O, clocks, globals or allocation, and nothing of a
 * simulation, so that the window can use it as well. */
#ifndef OPENFSD_SWEATBOX_CLEARANCE_H
#define OPENFSD_SWEATBOX_CLEARANCE_H

#include <stddef.h>

#include "core/text.h"

#define SBX_CLR_MAX 319u     /* bytes of the words of a clearance */
#define SBX_CLR_ROUTE_MAX 199u
#define SBX_CLR_FIXES 4u     /* so many can be named behind xalt and xspd */
#define SBX_CLR_NAME 12u     /* room for a fix */

/* What was said: bits of sbx_clearance.has. */
enum { SBX_CLR_LIMIT = 1, SBX_CLR_RUNWAY = 2, SBX_CLR_DEPARTURE = 4, SBX_CLR_ROUTE = 8, SBX_CLR_ALTITUDE = 16, SBX_CLR_EXPECT = 32,
       SBX_CLR_SQUAWK = 64, SBX_CLR_FREQUENCY = 128,
       SBX_CLR_NO_ALTS = 256,   /* altitude restrictions are cancelled: all, or those at fixes */
       SBX_CLR_NO_SPEEDS = 512,
       SBX_CLR_FURTHER = 1024 }; /* expect further clearance: efc */

enum { SBX_CLR_BY_SID = 1,      /* sid */
       SBX_CLR_BY_VECTORS, SBX_CLR_BY_RUNWAY_HEADING, SBX_CLR_BY_HEADING, /* heading, turn */
       SBX_CLR_BY_DIRECT,       /* direct */
       SBX_CLR_BY_ITSELF };     /* own navigation */

enum { SBX_CLR_VIA = 1,         /* along the SID with its restrictions, up to alt, or (ft 0) to its top altitude */
       SBX_CLR_MAINTAIN,        /* to alt; the altitude restrictions are cancelled with that, its speeds stay */
       SBX_CLR_UNRESTRICTED,    /* to alt, without the altitudes and speeds of the SID */
       SBX_CLR_CLIMB };         /* "climb to": the one or the other of the first two, see sbx_clr_climb_cancels. Only as it is said */

enum { SBX_CLR_FEET = 0, SBX_CLR_LEVEL, SBX_CLR_METRES }; /* how an altitude was said */

typedef struct {
    int ft;                  /* 0: none */
    int as;                  /* SBX_CLR_FEET.. */
    int metres;              /* of SBX_CLR_METRES */
} sbx_clr_alt;

typedef struct {
    unsigned has;            /* SBX_CLR_*. A part that is there and empty takes away what was said before: "freq off" */
    char limit[SBX_CLR_NAME]; /* a fix or an airport; "": its destination */
    int efc;                 /* expect further clearance at: 1432 for 14:32 UTC; -1 */
    char runway[4];          /* "28R", "" */
    int by;                  /* SBX_CLR_BY_*, 0 */
    char sid[16];            /* "LUMI1A", "LUMI1A.LUMIX" */
    int heading, turn;       /* magnetic, 1..360; -1 left, 1 right, 0 the shorter way */
    char direct[SBX_CLR_NAME];
    int up;                  /* SBX_CLR_VIA.., 0 */
    sbx_clr_alt alt;
    char no_alt[SBX_CLR_FIXES][SBX_CLR_NAME], no_speed[SBX_CLR_FIXES][SBX_CLR_NAME]; /* "": all */
    sbx_clr_alt expect;
    int expect_min;          /* minutes after departure; 0: not said */
    int squawk;              /* 4321, its digits read as a number */
    int khz;                 /* 124300, 0 */
    int filed;               /* the route ends "as filed": all of it, or from the last fix of `route` on */
    char route[SBX_CLR_ROUTE_MAX + 1];
} sbx_clearance;

/* Why words are no clearance. */
enum { SBX_CLR_OK = 0, SBX_CLR_WORD, SBX_CLR_TWICE, SBX_CLR_LIMIT_WHAT, SBX_CLR_TIME, SBX_CLR_RUNWAY_WHAT, SBX_CLR_SID_WHAT, SBX_CLR_HEADING_WHAT,
       SBX_CLR_DIRECT_WHAT, SBX_CLR_ALTITUDE_WHAT, SBX_CLR_ALTITUDE_ODD, SBX_CLR_ALTITUDE_MISSING, SBX_CLR_FIX_WHAT, SBX_CLR_FIXES_MANY,
       SBX_CLR_EXPECT_WHAT, SBX_CLR_MINUTES, SBX_CLR_SQUAWK_WHAT, SBX_CLR_SQUAWK_EMERGENCY, SBX_CLR_FREQUENCY_WHAT, SBX_CLR_ROUTE_WHAT, SBX_CLR_LONG,
       SBX_CLR_SID_RUNWAY,      /* the SID, word, is not for the runway in use, runway: only with navigation data, sbx_clr_read never says it */
       SBX_CLR_WHYS };
typedef struct {
    int why;                 /* SBX_CLR_OK.. */
    unsigned part;           /* the bit of the part it is about, 0: none */
    char word[24];           /* the word */
    char runway[4];          /* of SBX_CLR_SID_RUNWAY */
} sbx_clr_bad;

int sbx_clr_read(const char *words, sbx_clearance *out, sbx_clr_bad *bad);       /* 0, or -1. "" is one without parts */
void sbx_clr_why(text_lang lang, const sbx_clr_bad *bad, char *out, size_t cap); /* that for people */
/* The words again, parts that take something away included. 0, or -1: they have no room, and out is "". */
int sbx_clr_write(const sbx_clearance *c, char *out, size_t cap);
/* What was cleared now goes over what was cleared before. Nothing that takes away is left: this is what an aircraft keeps. */
void sbx_clr_merge(sbx_clearance *before, const sbx_clearance *now);
/* The parts of `now` that say something else than `before`: what a correction has to say. */
void sbx_clr_changes(const sbx_clearance *before, sbx_clearance *now);

/* An altitude as people write it: "5000", "5,000ft", "050" (hundreds of feet), "FL80", "A050", "900m", "S0900" and "M0840" (tens
 * of metres, as in a flight plan). hundreds: figures up to 999 are those. SBX_CLR_OK, _ALTITUDE_WHAT, _ALTITUDE_ODD. */
int sbx_clr_altitude(const char *word, int hundreds, sbx_clr_alt *out);
void sbx_clr_alt_word(const sbx_clr_alt *a, char out[12]);                       /* as a word that is read again: "FL80" */
/* For people: "5000 ft", "FL80", "900 m". trans_ft: feet above that altitude are a flight level; 0: as it was said */
void sbx_clr_alt_text(text_lang lang, const sbx_clr_alt *a, int trans_ft, char *out, size_t cap);

/* Whose words an airport's controllers use: from the beginning of its ICAO code. */
enum { SBX_CLR_ICAO = 0, SBX_CLR_US };
int sbx_clr_words(const char *icao);
int sbx_clr_trans_ft(const char *icao);        /* the transition altitude where all of a country has one, else 0 */
/* "Climb to 5000" in a clearance along a SID: 1 when its altitudes are cancelled with that. So it is in the US and Canada and in the United
 * Kingdom; elsewhere they stay (ICAO Doc 4444). */
int sbx_clr_climb_cancels(const char *icao);

/* As the pilot reads it back, on one line. words SBX_CLR_US or _ICAO; dest: its destination, for a limit that is not there ("":
 * not said); whole: the route as filed is said too when nobody said another; sid: it flies a SID. Then "maintain" is said in ICAO's words
 * with "level restrictions cancelled", as "climb to" alone would leave them in force in most countries. */
void sbx_clr_say(text_lang lang, const sbx_clearance *c, int words, int trans_ft, const char *dest, int whole, int sid, char *out, size_t cap);
/* In a few words: "LUMI1A, via SID to 10000 ft, 4321". */
void sbx_clr_short(text_lang lang, const sbx_clearance *c, int trans_ft, char *out, size_t cap);

/* ---- squawk codes: 4321 for the digits 4, 3, 2, 1 ---- */

enum { SBX_CODE_FREE = 0,    /* one that a controller gives to one aircraft */
       SBX_CODE_EMERGENCY,   /* 7500, 7600, 7700: only a pilot sets those */
       SBX_CODE_VFR,         /* 1200, 7000 */
       SBX_CODE_SHARED };    /* 1000: known by Mode S; 2000: no code was given */
int sbx_code_kind(int code);
/* One that nobody in used[n] has, another one for each seed. */
int sbx_code_free(const int *used, size_t n, unsigned seed);

#endif
