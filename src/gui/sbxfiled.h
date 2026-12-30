/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The flight plan of an aircraft as a text that can be changed, as controllers write one: "EIDW NEVRI UL975 LIFFF EGLL", with its
 * cruising level and type beside it. And the command that files what somebody has made of it. PURE: no window, no I/O. */
#ifndef OPENFSD_GUI_SBXFILED_H
#define OPENFSD_GUI_SBXFILED_H

#include <stddef.h>

#include "sweatbox/air.h"
#include "sweatbox/navdata.h"
#include "v2/sweatbox.h"

#define SBF_ROUTE (SBX_ROUTE_MAX + 25u) /* with an airport at both ends */

typedef struct {
    char route[SBF_ROUTE];
    char level[12];          /* "FL340", "8500", "" not known */
    char type[SBX_TYPE_MAX + 1];
    int vfr;
} sbf_plan;

/* The route that it has filed, all of it. */
void sbf_route(const v2_sbx_aircraft *a, char *out, size_t cap);

/* What its speed is told in and a scenario has: its indicated airspeed. An older server says only how fast it is over the ground. */
uint32_t sbf_airspeed(const v2_sbx_aircraft *a);
/* Its plan as text: what is filed, or, when an operator has given it another route since, that one from where it is now on. f: the
 * plan that it flies by, NULL none. No route and no airports: route is "". */
void sbf_of(const v2_sbx_aircraft *a, const v2_sbx_fms *f, sbf_plan *out);
/* Do both say the same? Blanks and small letters do not count. */
int sbf_same(const sbf_plan *a, const sbf_plan *b);

long sbf_feet(const char *z); /* "FL340", "340", "34000", "F340", "A045": feet; -1: none that an aircraft flies at */
enum { SBF_OK = 0, SBF_EMPTY /* no route */, SBF_LEVEL /* no level, or none that there is */, SBF_TYPE, SBF_LONG };
/* The command for it, "fp a320 340 eidw nevri ul975 lifff egll". An airport that is not in the text is the one that the aircraft has
 * (a), or else `here`. n: which names are airports, NULL: each of four letters. SBF_*: what is wrong with it, and out is "". */
int sbf_line(const sbf_plan *p, const v2_sbx_aircraft *a, const sbx_nav *n, const char *here, char *out, size_t cap);
/* The airports in the text, or those that count when there are none. */
void sbf_ends(const sbf_plan *p, const v2_sbx_aircraft *a, const sbx_nav *n, const char *here, char dep[8], char arr[8]);

#endif
