/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Magnetic variation from the World Magnetic Model (WMM2025, valid 2025.0
 * to 2030.0; the model and its coefficients are in the public domain,
 * published by NOAA NCEI and the British Geological Survey): radials and
 * bearings controllers read are magnetic.
 *
 * Pure: no I/O, no globals.
 */
#ifndef OPENFSD_ATC_MAGVAR_H
#define OPENFSD_ATC_MAGVAR_H

#include <stdint.h>

/* The declination at a point (degrees, east positive) at sea level on a
 * date given as a decimal year (2026.5); years outside the model's span
 * are clamped to it. */
double nas_magvar(double lat, double lon, double year);
/* The same at a height above the ellipsoid (km). */
double nas_magvar_km(double lat, double lon, double alt_km, double year);
/* A unix time as a decimal year. */
double nas_decimal_year(int64_t unix_s);
/* A true bearing as magnetic at a point (0 <= result < 360). */
double nas_true_to_mag(double true_deg, double lat, double lon, double year);

#endif
