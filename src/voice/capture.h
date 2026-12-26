/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The microphone: samples of any block size to frames of 20 ms, cleaned and
 * levelled, and the last frames before the key was pressed. It runs all the
 * time the microphone is open, so that levels are right and the past is known
 * when somebody presses the key. */
#ifndef OPENFSD_VOICE_CAPTURE_H
#define OPENFSD_VOICE_CAPTURE_H

#include "voice/dsp.h"
#include "voice/packet.h"

#define VOICE_KEEP 5u                /* frames */

typedef struct {
    voice_highpass hp;
    voice_agc agc;
    voice_limiter lim;
    float gain;                      /* the user's, as applied at the end of the last frame */
    uint32_t have;
    uint32_t nkept, at;              /* frames in kept, and where the next one goes */
    uint8_t speech[VOICE_KEEP];
    float frame[VOICE_FRAME];
    float kept[VOICE_KEEP][VOICE_FRAME];
} voice_capture;

void voice_capture_init(voice_capture *c);
/* Takes up to a full frame, says how many samples. c->have == VOICE_FRAME:
 * call voice_capture_level, use c->frame, then voice_capture_next. */
size_t voice_capture_fill(voice_capture *c, const float *pcm, size_t n);
void voice_capture_level(voice_capture *c, float gain, int agc, int adapt);
/* keep: as one that may be wanted when the key is pressed. */
void voice_capture_next(voice_capture *c, int keep);

/* The key was pressed: how many of the frames kept, at most max, are to go
 * first. Starts with the first that has speech, so usually none do: whatever
 * is sent from the past, the listener's buffer has to catch up with. */
uint32_t voice_capture_past(const voice_capture *c, uint32_t max);
/* The i-th of the last n frames kept; and none are kept any more. */
const float *voice_capture_kept(const voice_capture *c, uint32_t n, uint32_t i);
void voice_capture_forget(voice_capture *c);
void voice_capture_drop(voice_capture *c); /* and the frame that is not full yet; none of it stays in memory */

#endif
