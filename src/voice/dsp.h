/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Small signal processing for both directions: what is done to the
 * microphone, limiters, and pauses made a little shorter or longer. Mono
 * float samples at 48 kHz. Pure. */
#ifndef OPENFSD_VOICE_DSP_H
#define OPENFSD_VOICE_DSP_H

#include <stddef.h>

float voice_peak(const float *x, size_t n);
float voice_rms(const float *x, size_t n);
/* Not-a-number and absurd values, as broken drivers and packets give them, to 0. */
void voice_clean(float *x, size_t n);

/* 100 Hz, second order: hum, breath, knocks on the desk. */
typedef struct {
    float z1, z2;
} voice_highpass;
void voice_highpass_run(voice_highpass *f, float *x, size_t n);

/* Keeps every sample within -1..1: what would pass `top` is turned down
 * before the peak, if that is in the same block, and back up in about 0.1 s.
 * Changes nothing, not one bit, while no peak passes top. Start: gain 1. */
typedef struct {
    float gain;
    float top;       /* 0.5..1 */
} voice_limiter;
void voice_limiter_run(voice_limiter *l, float *x, size_t n);

/* Ears: holds what one station sends to -9 dBFS over a frame, from its first
 * sample on. Speech that was levelled stays under that; noise at full scale,
 * by malice or a broken client, comes 9 dB down instead of all at once. */
typedef struct {
    float gain;      /* start: 1 */
} voice_guard;
void voice_guard_run(voice_guard *g, float *x, size_t n);

/* Automatic gain: brings speech to -20 dBFS, by -10 to +30 dB, 3 dB a second
 * up and 20 down. It moves only on speech (well over the background), so
 * pauses do not pump up the noise. One call a frame (20 ms). */
typedef struct {
    float gain;      /* applied now */
    float power;     /* of the speech, smoothed; 0: none heard yet */
    float floor;     /* level of the background */
    int speech;      /* this frame is speech */
} voice_agc;
void voice_agc_init(voice_agc *a);
/* on 0: gain 1. adapt 0: hold the gain. */
void voice_agc_run(voice_agc *a, float *x, size_t n, int on, int adapt);

/* A frame of n samples with VOICE_CUT (10 ms) dropped, or that much of it
 * repeated, and the seam faded over 5 ms. For quiet parts: in speech it would
 * be heard. n >= 2 * VOICE_CUT; voice_repeat needs room for VOICE_CUT more. */
#define VOICE_CUT 480u
void voice_drop(float *x, size_t n);
void voice_repeat(float *x, size_t n);

#endif
