/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ERAM geometry (eramgeo.c): conflict alert prediction, reduced
 * separation airspace, target symbols, and the range, bearing and time
 * readouts of LA, LB and LC.
 *
 * Pure: no I/O, no globals.
 */
#ifndef OPENFSD_ATC_ERAMGEO_H
#define OPENFSD_ATC_ERAMGEO_H

#include <stddef.h>
#include <stdint.h>

#include "atc/facility.h"

/* The assigned altitude reached on this assignment, in feet, or 0. */
uint32_t nas_eram_level(uint32_t previous, uint32_t assigned, int has_alt, int feet);

/* Target symbols. */
enum {
    NAS_ESYM_PRIMARY = 0,       /* uncorrelated primary (strong) */
    NAS_ESYM_PRIMARY_WEAK = 1,
    NAS_ESYM_CORR_PRIMARY = 2,
    NAS_ESYM_BEACON = 3,        /* uncorrelated beacon (below the conflict alert floor) */
    NAS_ESYM_CORR_BEACON = 4,
    NAS_ESYM_REDUCED = 5,       /* correlated, in reduced separation airspace */
    NAS_ESYM_IDENT = 6,
    NAS_ESYM_MCI = 7,           /* Mode C intruder: uncorrelated, above the floor */
    NAS_ESYM_VFR = 8            /* code 1200 below the floor */
};

#define NAS_ECA_LOOKAHEAD_S 240    /* conflict alert: four minutes ahead */
#define NAS_ECA_LATERAL_NM 5.0     /* lateral minimum */
#define NAS_ECA_REDUCED_NM 3.0     /* both in reduced separation airspace */
#define NAS_ECA_VERTICAL_FT 1000   /* vertical minimum */
#define NAS_ECA_REDUCED_CEIL_FT 23000 /* reduced separation at or below FL230 */
#define NAS_ECA_LEVEL_FPM 300      /* slower than this is level flight */

#define NAS_ERAM_COAST_MS 300000u       /* a coasting track is dropped after this */
#define NAS_ERAM_ROUTE_MS 30000u        /* route lines go this long after the last one was added */
#define NAS_ERAM_ROUTE_GRACE_MS 5000u   /*   and their records this long after that */
#define NAS_ERAM_CA_MS 5000u            /* a conflict alert pass */
#define NAS_ERAM_NEAR_NM 10.0           /* QT: a location this near a target associates with it */
#define NAS_ERAM_CA_PAIR_NM 80.0        /* conflict alert: farther apart cannot close in four minutes */

/* An aircraft as conflict alert sees it. */
typedef struct {
    double lat, lon;
    int alt_ft;                    /* Mode C */
    double gs_kt, trk_deg;         /* ground speed and track */
    int vs_fpm;
    int db_alt_ft;                 /* the data block altitude (assigned or interim; 0 none) */
} nas_eca_ac;

/* The altitudes an aircraft may be at t seconds ahead, given the data
 * block altitude: a climb or descent levels off at it; level flight may
 * start towards it at any moment. */
void nas_eca_band(const nas_eca_ac *a, int t, double *lo, double *hi);
/* Is the pair predicted within lateral_nm and NAS_ECA_VERTICAL_FT of each
 * other at some second in [0, lookahead_s]? */
int nas_eca_conflict(const nas_eca_ac *a, const nas_eca_ac *b, double lateral_nm, int lookahead_s);

/* Is a point at alt_ft in reduced separation airspace: at or below FL230
 * and, when the ARTCC has ASR sites, inside one's range and below its
 * ceiling? */
int nas_eram_reduced(const nas_asr *sites, size_t n, double lat, double lon, int alt_ft);

/* A target's symbol (NAS_ESYM_*): standby transponders are
 * primaries (correlated when the track is); an ident is an identing
 * beacon; a correlated beacon is reduced separation in that airspace;
 * uncorrelated beacons above the conflict alert floor are Mode C
 * intruders, below it code 1200 is VFR. */
int nas_eram_symbol(int squawking, int ident, int correlated, int code_decimal, int alt_ft, int ca_floor_ft,
                    int reduced);

/* Readouts: "BRG 274 RNG 12.4" (T after the bearing when true), with
 * " GS 450 TIME 12.5" (minutes) when a speed is known. */
void nas_eram_range_text(double brg, int is_true, double nm, int gs_kt, char *out, size_t cap);
/* LC: the ground speed that reaches the fix at the time, and the change
 * from the present one: "SPD 470 +20". */
void nas_eram_speed_text(double nm, double seconds, int gs_kt, char *out, size_t cap);

#endif
