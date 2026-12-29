/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How fast an aircraft may legally fly at a place: a table of rules for each country (speedlaw.c), and what follows from
 * them. The place is the aircraft's own: which country it is over, which airspaces it is in or below, and which airport it
 * is near. There is nothing here about the airport of a session.
 *
 * PURE: no I/O, clocks, threads or global state, and nothing that is read from outside.
 *
 * The simulation has no wind and no difference between the speeds of a pilot's instrument and through the air: its knots
 * are held against the numbers of the law, which are indicated airspeed. */
#ifndef OPENFSD_SWEATBOX_SPEEDLAW_H
#define OPENFSD_SWEATBOX_SPEEDLAW_H

enum { SPEEDLAW_NONE = 0,
       SPEEDLAW_BELOW,       /* below an altitude: 250 kt below 10,000 ft */
       SPEEDLAW_UNDER,       /* in the airspace beneath a class B one */
       SPEEDLAW_IN,          /* in that airspace */
    SPEEDLAW_NEAR,        /* low and near a controlled airport: one that an airspace from the ground up is for */
       SPEEDLAW_KINDS };

/* Sets of airspaces are bits, 1 << SBX_NA_* (navdata.h), and this one for any that begins at the ground. */
#define SPEEDLAW_GROUND 0x80u

typedef struct {
    double alt_ft;           /* above the sea */
    unsigned in;             /* the airspaces that it is in */
    unsigned under;          /* those that begin above it, at that place */
    double near_nm;          /* to the nearest airport that a rule can be about (speedlaw_zones); < 0: none is near */
    double near_ft;          /* how high it is above that one */
    int vfr, piston;
    int lifted;              /* a controller has lifted what they may, or told it to fly a speed, which does the same */
} speedlaw_here;

typedef struct {
    int kt;                  /* 0: there is no limit */
    int why;                 /* SPEEDLAW_* */
    int ft;                  /* of SPEEDLAW_BELOW and SPEEDLAW_NEAR: the altitude, or the height above the airport */
    int level;               /* it is written as a flight level there: FL100 */
    int nm;                  /* of SPEEDLAW_NEAR */
    int may_lift;            /* a controller may lift it */
} speedlaw_limit;

/* The country of a region or an airport as ICAO writes them ("K2", "EI", "KJFK"): a number for the functions below. One
 * that has no rules of its own here, or "", has ICAO's. */
int speedlaw_country(const char *code);

/* The lowest limit that holds there. */
speedlaw_limit speedlaw_at(int country, const speedlaw_here *h);
/* The same for an aircraft that cannot safely fly that slowly. */
double speedlaw_kt(speedlaw_limit l, double least_kt);

/* What a country's rules have to know about airspaces: those with an outline, and those from the ground up whose airport
 * counts. No rule asks about anything above speedlaw_top, or is about an airport farther away than SPEEDLAW_NEAR_NM. */
#define SPEEDLAW_NEAR_NM 10
unsigned speedlaw_spaces(int country);
unsigned speedlaw_zones(int country);
double speedlaw_top(int country);
int speedlaw_least(int piston); /* no limit anywhere is lower */

#endif
