/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* All airports of the world as circles on the sweatbox's map: the server's list
 * of where they are (V2_SBX_F_PLACES), which of them have room at a scale, and
 * which one somebody looks at. PURE.
 */
#ifndef OPENFSD_GUI_SBXDOTS_H
#define OPENFSD_GUI_SBXDOTS_H

#include "core/slice.h"
#include "sweatbox/apt.h"
#include "v2/sweatbox.h"

typedef struct sdt sdt;

typedef struct {
    const char *code;        /* what `center` takes */
    int size;                /* V2_SBX_PLACE_* */
    sbx_pt at;
} sdt_dot;

/* It takes the place of the one before in well under a tenth of a second, for all airports of the world. NULL: it is no such list, or there
 * is no memory. */
sdt *sdt_new(slice file);
void sdt_free(sdt *d); /* NULL is fine */
size_t sdt_count(const sdt *d);

/* Those within `within` nautical miles of a place, the ones that matter most last, so that they lie over the others. No two of them
 * are nearer to each other than `apart` (up to 16 miles; below a quarter of a mile all are there): of such the one that matters more
 * stays. The nearer the map, the more there are: one that is there stays when `apart` gets less. */
void sdt_each(const sdt *d, sbx_pt mid, double within, double apart, void (*fn)(void *ud, const sdt_dot *x), void *ud);

/* The one that somebody means who looks at this place on a map `across` nautical miles wide: the nearest, and one with a tower before one
 * without that is not much nearer. None is farther away than `most`. *score: how good that is, less is better, to compare it with
 * sdt_score of others. 1, or 0: there is none. */
int sdt_looks_at(const sdt *d, sbx_pt eye, double across, double most, sdt_dot *out, double *score);
double sdt_score(double nm, int size, double across);

#endif
