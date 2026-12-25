/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Until src/sweatbox/ has them: the four functions the editors' models call
 * that are not written yet, just enough to link. Nothing is planned or named
 * here, and a scenario is read only from an .air. The Makefile takes this file
 * only while way.c or native.c is missing, and each half only while its own
 * is; this file and its lines there go with the merge that brings the last one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/native.h"
#include "sweatbox/sim.h"

#ifndef SBX_HAVE_WAY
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
#endif

#ifndef SBX_HAVE_NATIVE
int sbx_scenario_read(slice text, sbx_air *a, sbx_issues *issues, sbx_format *fmt)
{
    if (fmt != NULL)
        *fmt = SBX_FMT_AIR;
    return sbx_air_read(text, a, issues);
}

int sbx_scenario_name_places(sbx_air *a, const sbx_apt *apt)
{
    (void)a, (void)apt;
    return 0;
}
#endif

/* Something is in it, whatever is there. */
typedef int edstub_not_empty;
