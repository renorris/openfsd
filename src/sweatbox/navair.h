/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airspaces in the OpenAir format, as X-Plane has them (airspaces/airspace.txt): classes A to D and control zones, for
 * the speed limits that depend on them. Everything else in the file is passed over.
 *
 * PURE, like navxp.c, which feeds it line by line. What is read is untrusted: whatever is wrong with an airspace, that one
 * is left out and counted. */
#ifndef OPENFSD_SWEATBOX_NAVAIR_H
#define OPENFSD_SWEATBOX_NAVAIR_H

#include "sweatbox/navcode.h"

typedef struct navair navair;
navair *navair_new(sbx_navb *to);    /* NULL: no memory */
void navair_free(navair *a);
/* A line without its end, p NULL: it was too long. And the end of the file. 0, or -1: no memory. */
int navair_line(navair *a, slice line, sbx_nav_got *got);
int navair_end(navair *a, sbx_nav_got *got);

#endif
