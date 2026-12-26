/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What was received to what is heard: per radio one voice_fx for all stations
 * on it, a volume, and headset or speaker; then one limiter for each of the
 * two. Changes of volume, output and muting take one block and make no click.
 * After voice_fx nothing is added to the sound: one radio at volume 1 comes
 * out as voice_fx made it, sample for sample, and the limiter only steps in
 * when more than full scale would come out.
 *
 * For each block of up to VOICE_FX_BLOCK_MAX samples: voice_mixer_begin,
 * voice_mixer_add for each radio a station is heard on, voice_mixer_end. */
#ifndef OPENFSD_VOICE_MIXER_H
#define OPENFSD_VOICE_MIXER_H

#include "voice/dsp.h"
#include "voice/packet.h"
#include "voice/radiofx.h"

typedef struct {
    uint8_t rx;                      /* switched on */
    uint8_t muted;                   /* goes on, unheard */
    uint8_t speaker;                 /* not the headset */
    uint8_t fx;                      /* voice_fx_mode */
    float gain;
} voice_mix_radio;

typedef struct {
    voice_mix_radio want[VOICE_RADIOS];
    float gain[VOICE_RADIOS];        /* now */
    uint8_t speaker[VOICE_RADIOS];   /* now */
    uint8_t begun[VOICE_RADIOS];     /* in this block */
    uint32_t tail[VOICE_RADIOS];     /* samples it is still heard for */
    uint8_t open[VOICE_RADIOS];      /* voice_mixer_radio: was heard in the last block */
    uint32_t seed;
    size_t n;
    voice_limiter lim[2];
    voice_fx fx[VOICE_RADIOS];
} voice_mixer;

void voice_mixer_init(voice_mixer *m, uint32_t seed);
void voice_mixer_set(voice_mixer *m, unsigned radio, const voice_mix_radio *r);
void voice_mixer_begin(voice_mixer *m, size_t n);
/* key: who transmits, the same for as long as it does. */
void voice_mixer_add(voice_mixer *m, unsigned radio, const float *pcm, uint8_t quality, uint64_t key);
/* Writes both outputs. side: added to the headset (sidetone), or NULL. */
void voice_mixer_end(voice_mixer *m, const float *side, float headset_gain, float speaker_gain,
                     float *headset, float *speaker);

/* Instead of voice_mixer_end, for a program that mixes by itself: one radio
 * alone, once for each radio; volume, mute and output do not count.
 * VOICE_MIX_SHUT:
 * nothing is heard, out is not written; _LAST: out is the last of it, the
 * squelch tail is over (or the radio was switched off). VOICE_FX_HF is never
 * shut while the radio is on. */
enum { VOICE_MIX_SHUT = 0, VOICE_MIX_OPEN = 1, VOICE_MIX_LAST = 2 };
int voice_mixer_radio(voice_mixer *m, unsigned radio, float *out);

#endif
