/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What an aircraft would do after a command, before it is given: the map draws
 * the line that comes of it. It is not worked out a second way. A simulation of
 * the window's own (sweatbox/sim.h), which no server knows of, has the session's
 * airport and the user's navigation data. A copy of the aircraft is put into it,
 * gets the flight plan that the real one has, is given the command, and says
 * what it will fly, or why it cannot. That takes a fraction of a millisecond.
 *
 * PURE: no I/O, no clock. Tests: tests/unit/test_gui_sbxnav.c.
 */
#ifndef OPENFSD_GUI_SBXTRY_H
#define OPENFSD_GUI_SBXTRY_H

#include "client/sweatbox.h"
#include "sweatbox/apt.h"
#include "sweatbox/navdata.h"
#include "sweatbox/sim.h"

typedef struct sbt sbt;
sbt *sbt_new(void);            /* NULL: no memory */
void sbt_free(sbt *t);
/* The airport (copied; NULL: none) and the data (a reference more; NULL: none, then nothing can be tried). */
void sbt_world(sbt *t, const sbx_apt *a, const sbx_nav *n);

/* What aircraft a, whose flight plan is f (NULL: none), would fly after this command. 1 and *out; 0: it would not do it, and
 * why; -1: that cannot be tried here (no data, on the ground and not at a stand, no memory). */
int sbt_try(sbt *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *line, sbx_fms *out, char *why, size_t cap);
int sbt_missed(const sbt *t);  /* after a 1: would it fly the missed approach then? */
/* What a command that adds aircraft on a route would add: `add ... rte`, `arrivals ... rte`. ac: those that are there already, whose
 * callsigns are taken, and who keep their room. */
#define SBT_NEW 50
typedef struct {
    char callsign[SBX_CALLSIGN_MAX + 1], type[SBX_TYPE_MAX + 1], engine;
    sbx_pt pos;
    double alt_ft, hdg, vs_fpm; /* hdg: true */
    double length_ft;
} sbt_one;
typedef struct {
    sbt_one ac[SBT_NEW];
    size_t n;
    sbx_fms fms;             /* the plan of the first one, and the line it will fly */
    sbx_along way;           /* and all of its way */
    char note[600];          /* a refusal, or what it says beside that it is done: lines */
} sbt_adds;
int sbt_add(sbt *t, const v2_sbx_aircraft *ac, size_t n, const char *line, sbt_adds *out); /* as sbt_try: 1, 0, -1 */
/* The legs of such a plan as the server tells them of its own, to be drawn and read in the same way. */
void sbt_plan(const sbx_fms *in, v2_sbx_fms *out);

#endif
