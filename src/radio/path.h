/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How well one radio hears another, from physics: a link budget from the
 * transmitter's power to the signal-to-noise ratio of the sound the listener
 * gets. The server uses it to decide who receives a transmission and sends
 * the result along as one byte; the listener's client makes the sound of it.
 * No audio here. Pure: no I/O, no clock, no allocation; safe on any number of
 * threads.
 *
 *   SNR = power + antennas - path loss - noise power + demodulation gain
 *
 * VHF (AM, 30 MHz and up): free-space loss over the slant distance, and the
 * diffraction loss of ITU-R P.526 (delta-Bullington: the knife edge of the
 * terrain profile and the spherical earth of 4/3 radius). There is no built-in
 * range: a signal is clean nearly to the horizon and is gone soon after it.
 * Noise: thermal, the receiver's own, and the outside noise of ITU-R P.372.
 * HF (SSB, below 30 MHz): ground wave and the ionosphere, radio/hf.h.
 *
 * The loss is the same both ways. The SNR is not: a ground station has more
 * power, and other noise around it, than an aircraft. */
#ifndef OPENFSD_RADIO_PATH_H
#define OPENFSD_RADIO_PATH_H

#include <stddef.h>
#include <stdint.h>

#include "radio/terrain.h"

/* The byte on the wire: SNR in dB, linear between the ends. */
#define RADIO_Q_NONE 0u     /* not received */
#define RADIO_Q_EDGE 26u    /* RADIO_SNR_EDGE: the squelch just opens */
#define RADIO_Q_CLEAN 255u  /* RADIO_SNR_CLEAN or better */
#define RADIO_SNR_EDGE 6.0f
#define RADIO_SNR_CLEAN 40.0f
#define RADIO_SNR_HYST 2.0f /* an open squelch closes this much lower */

typedef struct {
    uint32_t lat, lon;  /* binary angles of v2/motion.h */
    int32_t alt_cm;     /* antenna, above mean sea level */
    uint8_t ground;     /* a ground station: its power, antenna, noise */
} radio_pos;

/* What the ionosphere depends on besides the place. */
typedef struct {
    int64_t unix_s;     /* UTC */
    float ssn;          /* smoothed sunspot number, 0..200 */
} radio_env;

typedef enum {
    RADIO_HEARD = 0,
    RADIO_FAR,          /* too weak at this distance, over the horizon included */
    RADIO_TERRAIN,      /* the ground between them: a smooth earth would do */
    RADIO_SKIP,         /* HF: no hop comes down here, or the frequency goes through */
    RADIO_ABSORBED      /* HF: lost in the daylight D layer */
} radio_why;

typedef struct {
    uint8_t quality;    /* RADIO_Q_NONE, or RADIO_Q_EDGE..RADIO_Q_CLEAN */
    uint8_t why;        /* radio_why */
    uint32_t dist_cm;   /* along the ground, saturating */
    float snr_db;       /* not clamped: for hysteresis */
    float loss_db;      /* the path's, all in all */
    float terrain_db;   /* what the terrain adds to it, 0 for none */
} radio_link;

/* t NULL: a smooth earth. env NULL: noon-to-midnight means and a middling
 * sun. Physics alone decides how far a signal carries, on every frequency. */
void radio_path(const terrain *t, const radio_env *env, const radio_pos *tx, const radio_pos *rx,
                uint32_t freq_hz, radio_link *out);

/* n receivers of one transmitter: the same results as radio_path, sharing
 * what depends on the transmitter alone. */
void radio_path_many(const terrain *t, const radio_env *env, const radio_pos *tx, uint32_t freq_hz,
                     const radio_pos *rx, size_t n, radio_link *out);

/* A bound, cheap and never too small: beyond it nothing is ever received
 * between these heights, whatever the terrain. UINT32_MAX for HF. */
uint32_t radio_reach_cm(const radio_pos *tx, int32_t rx_alt_cm, int rx_ground, uint32_t freq_hz);

/* The byte of an SNR; open: the listener already hears it (hysteresis). */
uint8_t radio_quality(float snr_db, int open);
float radio_snr(uint8_t quality);
/* A signal relayed by a cross-coupled station: the noise of both paths adds. */
uint8_t radio_quality_relay(uint8_t a, uint8_t b);

#endif
