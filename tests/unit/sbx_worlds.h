/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sweatboxes with several airports, for tests: XXDB of nav_world.h, its twin XXDC 60 miles to the south-east, others like them farther
 * away, and what aircraft do there and are told. */
#ifndef OPENFSD_TEST_SBX_WORLDS_H
#define OPENFSD_TEST_SBX_WORLDS_H

#include "sbx_play.h"
#include "sweatbox/fms.h"

sbx_field *worlds_field(sbx_apt *a);                /* takes it over */
int worlds_add(sbx_sim *s, sbx_apt *a);             /* the same, and into the simulation: 0 or -1 */
void worlds_add_twin(sbx_sim *s);
int worlds_add_far(sbx_sim *s, const char *icao, double nm); /* XXDB by that name, so far to the south */
sbx_sim *worlds_one(uint64_t seed, int twin);       /* at XXDB; with its twin or without */
sbx_sim *worlds_three(uint64_t seed);               /* the first airport is another one, 700 miles away */
void worlds_to_the_south(sbx_apt *a, double nm);
const sbx_sim_place *worlds_place(const sbx_sim *s, const char *icao); /* until the next call; NULL: it is not loaded */
void worlds_fill(sbx_sim *s, uint32_t seed);        /* ten aircraft and more at the airport where the operator works */

void worlds_smooth_step(sbx_sim *s, uint32_t id);    /* and that one does not jump */
uint32_t worlds_leaves(sbx_sim *s);                 /* from stand S1 of XXDB with a flight plan to XXDC, until it is in the air */

/* Numbers that a test can count on, and that have nothing to do with those of the simulation. */
uint32_t worlds_dice(uint32_t *v, uint32_t n);      /* 0 .. n - 1 */
const char *worlds_fleet(uint32_t *v);              /* one of the commands of worlds_fill */
const char *worlds_told(uint32_t *v);               /* any command to an aircraft */
const char *worlds_about(uint32_t *v, const char *callsign); /* one that names another aircraft */

#endif
