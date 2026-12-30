/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Winds aloft out of a weather model's file: GRIB edition 2, as NOAA's GFS
 * has it. PURE, and the bytes are not trusted: whatever they say, the work and
 * the memory are bounded.
 *
 * Of the messages in it those are taken that are the wind (u, v) or the
 * temperature on one of the pressure levels of wind.h, on a grid of latitudes
 * and longitudes around the whole world, of any width. Others are passed over.
 * Numbers may be packed simply (template 5.0) or in groups with differences
 * (5.2, 5.3); a file with JPEG, PNG or CCSDS in it is refused.
 *
 * Format: WMO manual on codes, FM 92 GRIB edition 2; the templates at
 * https://www.nco.ncep.noaa.gov/pmb/docs/grib2/grib2_doc/
 */
#ifndef OPENFSD_SWEATBOX_WINDGRIB_H
#define OPENFSD_SWEATBOX_WINDGRIB_H

#include "core/slice.h"
#include "sweatbox/wind.h"

#define SBX_GRIB_POINTS_MAX (1440u * 721u) /* a quarter of a degree */
#define SBX_GRIB_FIELDS_MAX 64u            /* winds and temperatures in a file */

enum {
    SBX_GRIB_OK = 0,
    SBX_GRIB_NOT,        /* no GRIB file, or cut off */
    SBX_GRIB_DAMAGED,
    SBX_GRIB_PACKING,    /* packed in a way that is not read here */
    SBX_GRIB_REGION,     /* not a grid of the whole world by latitude and longitude */
    SBX_GRIB_NO_WIND,    /* fewer than two levels with wind */
    SBX_GRIB_TIMES,      /* of more than one time */
    SBX_GRIB_MEMORY
};
/* SBX_GRIB_*; the grid is the caller's (one reference) when it is OK, else *out is NULL. */
int sbx_grib_winds(slice file, sbx_windgrid **out);

/* Which bytes of such a file are needed, by its index (".idx", as NOAA puts one beside each of its files):
 *     356:22131193:d=2026122900:UGRD:500 mb:12 hour fcst:
 * from and to: the first and the last byte; to UINT64_MAX: up to the end. Neighbours are one piece. How many, 0: nothing of it. */
#define SBX_GRIB_PIECES_MAX (SBX_WG_LEVELS * SBX_WG_WHAT)
typedef struct {
    uint64_t from, to;
} sbx_grib_piece;
size_t sbx_grib_pieces(slice index, sbx_grib_piece out[SBX_GRIB_PIECES_MAX]);

#endif
