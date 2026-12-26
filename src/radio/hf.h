/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HF propagation, 2 to 30 MHz: path loss and outside noise from the place of
 * both ends, the sun and the frequency. Pure, like radio/path.h, which calls
 * it. A compact model of the physics, not a forecast:
 *   - the sun's zenith angle at the control points, from UTC and the date;
 *   - critical frequencies of the E and F2 layers, heights, and the geometry
 *     of 1..n hops: a hop returns only below its maximum usable frequency,
 *     which makes the skip zone, and the bands that work by day and by night;
 *   - absorption in the sunlit D layer, about 1 / f^2, once per hop;
 *   - free-space spreading over the slant path and loss at each ground bounce;
 *   - the ground wave over sea or land for the first few hundred km;
 *   - atmospheric, galactic and man-made noise (ITU-R P.372). */
#ifndef OPENFSD_RADIO_HF_H
#define OPENFSD_RADIO_HF_H

#include <stdint.h>

#include "radio/path.h"

typedef struct {
    float loss_db;      /* of all modes together, by power; 999 when there is none */
    float noise_fa_db;  /* outside noise at the receiver, dB above kT0 */
    uint8_t hops;       /* the best mode's; 0: ground wave */
    uint8_t why;        /* what the sky wave suffers from, if it turns out too weak: RADIO_SKIP,
                         * RADIO_ABSORBED, or RADIO_HEARD for neither. The power decides if it does. */
    float muf_mhz;      /* of the path, for tests and diagnosis */
    float absorption_db;
} hf_result;

/* dist_km along the great circle; sea: the share of the path over water, 0..1.
 * env NULL: the evening of an equinox and a middling sun. */
void hf_path(const radio_env *env, const radio_pos *tx, const radio_pos *rx, double dist_km, float sea,
             float freq_mhz, hf_result *out);

/* The same in parts, for many paths at a time: the sky depends on the moment
 * alone (it is good for a minute), an end on its place besides. listens: also
 * the noise there, which hf_between needs of rx. The caller has the memory;
 * the fields are hf.c's. */
typedef struct {
    float layer[42][16];
    float storm[8][40];
    float sun[4][3];
    float ut_c, ut_s, season, winter, ssn, foe4, foe4_night;
} hf_sky;

typedef struct {
    float at[3];
    uint32_t lat, lon;
    float alt_km, fof2, storm[4];
    uint8_t ground;
} hf_end;

void hf_sky_at(const radio_env *env, hf_sky *sky);
void hf_end_at(const hf_sky *sky, const radio_pos *pos, int listens, hf_end *end);
void hf_between(const hf_sky *sky, const hf_end *tx, const hf_end *rx, double dist_km, float sea, float freq_mhz,
                hf_result *out);

#endif
