/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data as ARINC 424 text, records of 132 columns, into a builder
 * (navdata.h): what the FAA publishes for the United States every four weeks,
 * free of charge, as CIFP (the file FAACIFP18), and what providers of navigation
 * data exchange. Read are waypoints, VOR, DME and NDB, airways, holds, airports,
 * runways, localizers, departures, arrivals and approaches, and the minimum
 * altitudes by square degree, as of supplement 18 and with the FAA's use of 19;
 * everything else (airspaces, communications, heliports) is passed over.
 *
 * PURE: the caller reads the file and gives it here in pieces of any size, once
 * from its beginning to its end.
 */
#ifndef OPENFSD_SWEATBOX_NAV424_H
#define OPENFSD_SWEATBOX_NAV424_H

#include "sweatbox/navcode.h"

/* Does a file that begins like this hold such records? */
int sbx_nav424_is(slice begin);

typedef struct sbx_nav424 sbx_nav424;
sbx_nav424 *sbx_nav424_new(sbx_navb *to);   /* NULL: no memory. `to` stays the caller's, and has to outlive it */
void sbx_nav424_free(sbx_nav424 *x);

int sbx_nav424_feed(sbx_nav424 *x, const char *p, size_t n);  /* 0, or -1: no memory */
/* The file has ended: the builder has everything, and the cycle. 0, -1 (no
 * memory), or 1: there was no such record in it. */
int sbx_nav424_end(sbx_nav424 *x);

const char *sbx_nav424_cycle(const sbx_nav424 *x);  /* "2601", or "" */
/* What the builder is told: SBX_NAV_ARINC, or "Jeppesen (ARINC 424)" when the header names a provider. */
void sbx_nav424_source(const sbx_nav424 *x, char out[48]);
const sbx_nav_got *sbx_nav424_got(const sbx_nav424 *x);

#endif
