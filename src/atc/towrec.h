/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Surface tracks (ASDE-X and SAID) as the NAS displays and the server's
 * facility automation share them: the annotations controllers make to a
 * track (a facility record), and the values a data block derives from the
 * flight (category, paired fix).
 *
 * Pure: no I/O, no globals.
 */
#ifndef OPENFSD_ATC_TOWREC_H
#define OPENFSD_ATC_TOWREC_H

#include <stdint.h>

#include "atc/acdata.h"
#include "atc/facility.h"
#include "core/buf.h"
#include "core/slice.h"

/* ---- shared state ------------------------------------------------------------------ */

/* What the controllers of a facility did to one surface track: kept in a
 * facility record, so every surface display of the facility shows it. */
typedef struct {
    uint8_t tagged, terminated, suspended, blanked, inhibited;
    char coast_id[4];              /* suspended: its coast list id */
    uint8_t ov_beacon, ov_cat, ov_type, ov_fix; /* data block fields set by hand */
    int beacon;                    /* decimal form, -1 none */
    char cat[2], type[5], fix[4];
    uint32_t suspended_ms;         /* suspended: since (network ms) */
} nas_tower_annot;

void nas_tower_annot_init(nas_tower_annot *a);
void nas_put_tower_annot(buf *b, const nas_tower_annot *a);
/* 0, or -1 (then a is the initial state). */
int nas_read_tower_annot(slice v, nas_tower_annot *a);
/* Nothing set: the record can go. */
int nas_tower_annot_empty(const nas_tower_annot *a);

/* ---- derived values ----------------------------------------------------------------- */

/* The one-letter aircraft category of a surface data block. A facility
 * with CWT: the type's CWT category (A super .. I lower small; by wake
 * class when the type is unknown). Without: J super, B heavy, L B757, T
 * any other aircraft with TCAS (every non-piston one), V VFR, W heavy and
 * VFR; "" a piston aircraft flying IFR. t: the type's data (NULL unknown);
 * wake: the wake class filed ("" none). */
void nas_asdex_category(int cwt, const nas_actype *t, const char *wake, const char *type, int vfr, char out[2]);
/* Heavy or super. */
int nas_wake_heavy(const char *wake);
/* A data block's fix: the first fix rule of facility fac (of its SAID
 * adaptation, else ASDE-X) whose pattern the route contains ('#' any
 * digit, whole route elements), else (dest_fix) the destination's FAA id
 * (dest_faa, "" none); "" none. */
void nas_asdex_fix(const nas_artcc *a, int fac, int said, const char *route, const char *dest_faa, int dest_fix,
                   char out[4]);

#endif
