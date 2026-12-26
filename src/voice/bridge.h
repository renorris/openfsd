/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Samples from one sound device's thread to another's. Each device has its
 * own clock, so the ring between them would slowly run full or empty: the
 * reader reads up to 0.5 % faster or slower, which nobody hears, and keeps it
 * at one block of the larger side plus 5 ms. */
#ifndef OPENFSD_VOICE_BRIDGE_H
#define OPENFSD_VOICE_BRIDGE_H

#include "voice/ring.h"

typedef struct {
    voice_pcm ring;
    a32 block;                       /* largest block written */
    /* the reader's */
    float a, b, frac;                /* the two samples around the place reached */
    float off;                       /* samples too many in the ring, smoothed */
    int flowing;
} voice_bridge;

int voice_bridge_init(voice_bridge *b);  /* 0, or -1: no memory */
void voice_bridge_free(voice_bridge *b);
/* Writer: what does not fit is lost. May stop and go on at any time. */
void voice_bridge_write(voice_bridge *b, const float *x, size_t n);
/* Reader: adds n samples times gain to out; nothing while none come. */
void voice_bridge_mix(voice_bridge *b, float *out, size_t n, float gain);

#endif
