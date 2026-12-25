/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Until src/sweatbox/ can read airports: just enough for the sweatbox window to
 * be linked and tried. The Makefile takes this file only while
 * src/sweatbox/apt.c is not there; it goes with the first merge that has it. */
#include <string.h>

#include "sweatbox/apt.h"
#include "sweatbox/native.h"

void sbx_apt_free(sbx_apt *a) { memset(a, 0, sizeof *a); }

int sbx_apt_centre(const sbx_apt *a, sbx_pt *out)
{
    size_t i, k, n = 0;
    out->lat = out->lon = 0.0;
    for (i = 0; i < a->ns; i++)
        for (k = 0; k < a->s[i].npt; k++, n++) {
            out->lat += a->s[i].pt[k].lat;
            out->lon += a->s[i].pt[k].lon;
        }
    if (n == 0)
        return -1;
    out->lat /= (double)n;
    out->lon /= (double)n;
    return 0;
}

int sbx_airport_read(slice text, sbx_apt *a, sbx_issues *issues, sbx_format *fmt)
{
    (void)text, (void)issues, (void)fmt;
    memset(a, 0, sizeof *a);
    return -1;
}

sbx_format sbx_format_of(slice text)
{
    (void)text;
    return SBX_FMT_UNKNOWN;
}
