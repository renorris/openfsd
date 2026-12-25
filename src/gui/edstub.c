/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Until src/sweatbox/way.c is there: the route planner's functions the airport
 * editor's model calls, just enough to link. Nothing is planned here. The
 * Makefile takes this file only while way.c is missing; this file and its
 * lines there go with the merge that brings it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/sim.h"

int sbx_route_plan(const sbx_apt *a, sbx_pt from, const char *path, sbx_route *out, char *err, size_t cap)
{
    (void)a, (void)from, (void)path;
    memset(out, 0, sizeof *out);
    snprintf(err, cap, "This build cannot plan taxi routes yet.");
    return -1;
}

void sbx_route_free(sbx_route *r)
{
    free(r->pt);
    memset(r, 0, sizeof *r);
}
