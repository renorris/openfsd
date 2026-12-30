/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* For the tests of sweatbox/fms.h: an aircraft in the invented world of
 * nav_world.h, plans made by hand, and what is measured while one is flown. The
 * checks of sbx_check.h hold after every step. */
#ifndef OPENFSD_TEST_FMS_FLY_H
#define OPENFSD_TEST_FMS_FLY_H

#include "sbx_play.h"
#include "sweatbox/fms.h"

typedef struct {
    double nm, alt, kt;      /* how near it came to the fix of the leg, on it or on the next one, and how it was there */
    double wind;             /* what it felt there, knots */
    double line;             /* the most miles beside its line, once it was on it */
    double arc;              /* and from the circle of an arc */
    double turn;             /* degrees between its heading at the end and the next leg */
    gpose from, to;          /* where it began and ended the leg */
    double from_alt, to_alt;
    double from_s, to_s;
    int flown;
} flown_leg;

typedef struct {
    sbx_sim *s;
    uint32_t id;
    fplan *p;                /* the plan it had when this began to look: a reference */
    int leg, settled;
    double t;
    flown_leg at[FMS_LEGS_MAX + 1];
} flown;

/* XXDB with its navigation data, from a file, so that a saved session has the same airport. */
sbx_sim *fly_world(void);
extern void (*fly_weather)(sbx_sim *s); /* gives every new world its wind; NULL: calm */
/* A fix or navaid of that world. It has to be there. */
sbx_nav_pt fly_pt(const sbx_sim *s, const char *id);
/* An aircraft in the air, on a heading (true), at a place. */
ac *fly_ac(sbx_sim *s, const char *type, sbx_pt at, double alt, double hdg, double kt);

/* A leg for a plan made by hand. Courses are true (the plan's variation is 0): SBX_NL_TRUE. */
fleg *fly_leg(fdraft *d, int term, const char *name, sbx_pt at);
fleg *fly_course(fdraft *d, int term, const char *name, sbx_pt at, double crs); /* one with a course; name NULL: no fix */
void fly_alt(fleg *l, int kind, int ft);
void fly_rec(fleg *l, const char *name, int kind, sbx_pt at);
/* From its beginning on, with what the draft has. */
void fly_plan(sbx_sim *s, ac *c, fdraft *d);

void flown_begin(flown *f, sbx_sim *s, uint32_t id);
void flown_step(flown *f);
void flown_end(flown *f);    /* drops the plan */
enum { FLY_TIME = 0, FLY_LANDED, FLY_LEFT /* it is on a heading */, FLY_HOLDS /* the second time round */, FLY_WAITS /* for vectors */, FLY_GONE };
int flown_until(flown *f, double secs, int hold_ends); /* what ended it: FLY_*. hold_ends: FLY_HOLDS counts */
int flown_leg_over(flown *f, int leg, double secs);    /* until it has flown that leg: 1, or 0 */
/* Every departure, arrival and approach of that world, to the touchdown, in that weather (test_sbx_fmsfly.c). */
void fly_published(void);
/* Checks every leg that was flown against what is published for it. */
void flown_judge(const flown *f, const char *what);

#endif
