/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flights of the sweatbox's real simulation, step by step, for the tests of how
 * they are shown (test_sbx_motion.c): turns, holds, arcs,
 * patterns, takeoffs and landings, taxiing with sharp corners, push back, and
 * what is done to the session's time. */
#ifndef OPENFSD_TEST_SBX_FLIGHTS_H
#define OPENFSD_TEST_SBX_FLIGHTS_H

#include <stdint.h>

#include "sweatbox/sim.h"

typedef struct {
    uint32_t at;             /* ms on the wall since the beginning: this step ends then */
    uint32_t ms;             /* the session's time */
    uint8_t paused;          /* no step was done */
    uint8_t jump;            /* it was put here: not moved */
    sbx_ac a;
} flight_step;

typedef struct {
    const char *name;
    flight_step *v;          /* one every SBX_STEP_MS */
    size_t n;
} flight;

/* Where it is, for a drawing: feet east and north of where the flight began, true degrees. */
typedef struct {
    double x, y, alt, hdg, bank, pitch;
} flight_pose;

/* The exact flight at a moment, between two steps too. 0: nothing is known of that moment (it jumps there, or it has no steps). */
int flight_at(const flight *f, double ms, flight_pose *o);
void flight_place(const flight *f, sbx_pt at, double *x, double *y);

/* What was shown, compared with the flight frame by frame. */
enum { FL_HDG, FL_BANK, FL_PITCH, FL_ALT, FL_POS, FL_AXES };
#define FL_BACK 12u
typedef struct {
    const flight *f;
    double late_ms;          /* so long after a pause, a jump or the beginning nobody can know of it: not counted */
    double err[FL_AXES];     /* the most it was off: degrees, feet */
    double err_at[FL_AXES];  /* and when, s */
    double jump[FL_AXES];    /* the most a rate changed from one tenth of a second to the next: degrees/s, ft/s (FL_POS: the speed) */
    double jump_at[FL_AXES];
    double own[FL_AXES];     /* the same of the flight itself */
    double off2[FL_AXES];    /* sum of err squared, over n frames */
    unsigned long n, stood;  /* frames; those in which it stood still in heading though the flight turns */
    double stood_at;
    /* the last frames */
    flight_pose had[FL_BACK + 1u], was[FL_BACK + 1u];
    double t[FL_BACK + 1u];
    unsigned nhad;
} flight_score;

void score_begin(flight_score *s, const flight *f, double late_ms);
/* Shown at ms on the wall, in place of the flight at truth_ms. Call it every frame; `placed`: it was put there on purpose. */
void score_frame(flight_score *s, double ms, double truth_ms, const flight_pose *shown, int placed);
const char *score_axis(int axis);
void score_print(const flight_score *s, const char *what);

/* ---- the two ways it is shown, 60 times a second ---- */

/* Each frame, for a drawing of the curves; exact is NULL where the flight jumps. */
typedef void (*flight_look)(void *ud, double ms, const flight_pose *shown, const flight_pose *exact);
typedef struct {
    unsigned long told;      /* records or STATEs */
    unsigned long bytes;     /* of these records, or of STATE bodies with one of them (none as a delta) */
} flight_cost;

/* On the sweatbox window's map: an AIRCRAFT record each second (and at once when something other than its motion changed), over
 * the wire and up to late_ms on the way, drawn by sbxpose.c. older: as from a server that does not send the motion. */
void flight_on_map(const flight *f, int older, unsigned late_ms, flight_score *s, flight_cost *c, flight_look look, void *ud);
/* In a pilot's simulator that has these demands (v2_demand_default(tier, dist_cm)): STATEs from the filter, drawn as the
 * adapters do. */
void flight_on_network(const flight *f, int tier, uint32_t dist_cm, unsigned late_ms, flight_score *s, flight_cost *c,
                       flight_look look, void *ud);

size_t flights_count(void);
const char *flights_name(size_t i);
int flight_fly(size_t i, flight *f);     /* 0, or -1. The steps are the caller's: flight_free */
void flight_free(flight *f);

#endif
