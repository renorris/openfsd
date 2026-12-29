/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Every procedure of the session's airport by every name under which it is shown: as `procs` lists it ("R28LZ", with the
 * transition LUMIX) and as answers and the window say it ("RNAV Z 28L"), typed back into the commands that take it. For
 * any navigation data. */
#ifndef OPENFSD_TESTS_SBX_NAMES_H
#define OPENFSD_TESTS_SBX_NAMES_H

#include <stdint.h>

#include "sweatbox/sim.h"

typedef struct {
    unsigned approaches, transitions, routes; /* what there was */
    unsigned commands, wrong;                 /* typed; refused, or it took another one */
    unsigned alike;                           /* approaches that are shown under the name of another one, which nobody can tell apart */
    char first[200];                          /* the first that was wrong */
} sbx_names;

/* id: an aircraft in the air near the airport. Every command goes to it. */
void sbx_names_try(sbx_sim *s, uint32_t id, sbx_names *n);

#endif
