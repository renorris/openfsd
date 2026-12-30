/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An invented piece of the world with navigation data, for the tests of
 * everything that works with it (sweatbox/navdata.h). Nothing in it exists: not
 * the airport XXDB, its fixes, frequencies or procedures. The geometry is as it
 * would be: finals of 3 degrees, turns that can be flown, holds with room.
 *
 * XXDB has the parallel runways 10L/28R and 10R/28L and, across the southern
 * one, 16/34. The variation is 3 degrees west everywhere: magnetic 278 is true
 * 275. Every one of the 23 path terminators is in a procedure:
 *
 *   SID   LUMI1A  RNAV, "28B" + common + LUMIX, TEVKA       CA DF IF TF
 *         BANO1B  "10L", "10R" + common                     VA CA VI CF IF TF
 *         ROSD2C  all in one part, for runway 16 only       FA CD VI CF
 *         KUGA1D  the same, for runway 34                   CA CI CF TF
 *         OSTI1G  "10R" only                                CA CR VR DF
 *         VELB1V  ends with vectors, + ROSDI                VA VD VM IF TF
 *         NIDE1F  "28B"                                     CF FC CF FD CF
 *   STAR  LUMI2R  LUMIX, TEVKA + common + "28B", "10B"      IF TF
 *         BANO2K  ends with vectors                         IF TF FM
 *         ROSD1N  all in one part, for runway 28L only      IF TF
 *   APPR  I28L    transitions GERPA NOLDA XDB               IF TF HF CF, CA DF HM
 *         I28R I10L I10R I16: two transitions each
 *         R28LZ   RNAV with a glide path                    IF TF, DF HM
 *         H16     RNP AR: a quarter circle to the final     IF TF RF, DF HM
 *         L34     localizer only, with a step-down fix
 *         D34     VOR/DME, arcs from DB701 (right) and DB702 (left): AF, CA DF HA TF
 *         N28L    NDB, procedure turn from XB               IF PI CF, CA DF HM
 */
#ifndef OPENFSD_TEST_NAV_WORLD_H
#define OPENFSD_TEST_NAV_WORLD_H

#include "sweatbox/navdata.h"

#define NAV_WORLD_LAT 53.42      /* XXDB's reference point */
#define NAV_WORLD_LON (-6.27)
#define NAV_WORLD_ELEV 240
#define NAV_WORLD_VAR (-3.0)     /* east positive: true = magnetic + this */

/* Around XXDB, as the operator's client makes it. The caller has the one reference. NULL: something is wrong with it. */
const sbx_nav *nav_world(void);
/* Everything an importer would find, for a builder: also what is far away, and names that mean several things. */
int nav_world_fill(sbx_navb *b);
/* The same in another country: with that region code in place of XX. */
int nav_world_fill_in(sbx_navb *b, const char *region);
/* And with a second one: XXDC, 60 miles to the south-east, has all that XXDB has, by the same names in the region XY, and another variation. */
#define NAV_TWIN "XXDC"
#define NAV_TWIN_BRG 120.0       /* true */
#define NAV_TWIN_NM 60.0
#define NAV_TWIN_VAR 5.0
const sbx_nav *nav_world_twin(void);
/* XXDB on the ground, with the same thresholds: three runways, a taxiway beside each, stands. 0 or -1. */
int nav_world_apt(sbx_apt *a);
int nav_world_twin_apt(sbx_apt *a); /* the same for XXDC */

#endif
