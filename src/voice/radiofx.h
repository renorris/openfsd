/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a received transmission sounds like: the listener's side of voice.
 * The server says how good the signal is, as the signal-to-noise ratio of the
 * sound (radio/path.h); this is the transmitter's audio stage and the
 * receiver, computed on the carrier and its noise. One voice_fx per radio.
 * Blocks of mono float samples at 48 kHz.
 * Pure: no I/O, no clock, no allocation, no globals; the noise comes from the
 * seed. Runs on an audio thread, so its time per block is bounded.
 *
 * For each block: voice_fx_begin, voice_fx_add once per station heard, then
 * voice_fx_end, which writes the result. A block without a station ends the
 * transmission: the squelch tail (60 ms) follows. All calls for one voice_fx
 * come from one thread. */
#ifndef OPENFSD_VOICE_RADIOFX_H
#define OPENFSD_VOICE_RADIOFX_H

#include <stddef.h>
#include <stdint.h>

#define VOICE_FX_RATE 48000u
#define VOICE_FX_BLOCK_MAX 960u /* 20 ms */
#define VOICE_FX_TAIL 2880u     /* what is heard after the last block with a station */
#define VOICE_FX_SLOTS 8u       /* stations at once; a radio mode leaves out any more */

/* The quality byte in dB, linear between the ends; the same as RADIO_SNR_*. */
#define VOICE_FX_Q_EDGE 26u
#define VOICE_FX_SNR_EDGE 6.0f
#define VOICE_FX_SNR_CLEAN 40.0f

typedef enum {
    VOICE_FX_OFF = 0, /* clear audio; stations are only mixed */
    VOICE_FX_VHF = 1, /* AM, 8.33 kHz equipment */
    VOICE_FX_HF = 2,  /* SSB; noise between transmissions too */
    VOICE_FX_HF_SQUELCH = 3 /* SSB, silent between transmissions */
} voice_fx_mode;

typedef struct {
    float b0, b1, b2, a1, a2, z1, z2;
} voice_biquad;

/* One transmitter, from block to block. Without a key the nearest quality of
 * the last block is taken for the same station. */
typedef struct {
    uint64_t station;          /* its key, 0 without one */
    uint8_t live, used, quality;
    float snr;                 /* dB, gliding */
    float amp;                 /* of the carrier, or gain in VOICE_FX_OFF, at the end of the last block */
    float power, comp;         /* speech compressor: smoothed mean square, gain */
    float re, im, turn_re, turn_im;    /* phase of the carrier, and its step per sample */
    float path_re, path_im, path_turn; /* HF: phase and level of the second path; turn in rad/s */
    uint32_t path_delay;       /* HF: samples at 12 kHz */
    voice_biquad tx[2];        /* the transmitter's audio band */
    float in[32];              /* 48 kHz, for the resampling filter */
    float past[24];            /* 12 kHz, for the second path */
} voice_fx_slot;

typedef struct {
    uint8_t mode, next;        /* voice_fx_mode; they differ while the old one fades out */
    uint8_t stations;          /* added to this block */
    uint8_t was_open;          /* the last block had a station: a tail follows its end */
    uint8_t best;              /* best quality in this block */
    uint8_t fresh;             /* nothing was heard before this block */
    uint8_t phase;             /* 48 kHz samples since the last one at 12 kHz */
    uint32_t rng, noise[4];
    uint32_t mute_left;        /* samples until the squelch opens */
    uint32_t tail_left;        /* samples of the tail still to come, without its fade */
    float gate;                /* 0..1 on everything: squelch and changes of mode */
    float volume, volume_to;   /* gain of the best station */
    float level;               /* gain control: what it takes the signal's level to be */
    float level_min;           /* the gain does not go up further than for this */
    float gain;                /* HF: the gain control's, at the end of the last block */
    float per_snr;             /* amplitude of a carrier at 0 dB */
    float mix_re, mix_im, mix_cos, mix_sin; /* HF: the receiver's oscillator */
    float crash;               /* HF: level of a lightning crash */
    float crash_decay;
    uint32_t crash_gap, strokes; /* samples to the next stroke, strokes left */
    voice_biquad rf[2][3];     /* the channel filter, for both parts */
    voice_biquad af[5];        /* the receiver's audio band */
    voice_fx_slot slot[VOICE_FX_SLOTS];
    float past[8];             /* 12 kHz, for the resampling filter */
    size_t n, n12;             /* samples of this block, at 48 and 12 kHz */
    float mix[VOICE_FX_BLOCK_MAX]; /* VOICE_FX_OFF: the sum; else both parts at 12 kHz */
} voice_fx;

void voice_fx_init(voice_fx *fx, voice_fx_mode mode, uint32_t seed);
void voice_fx_set_mode(voice_fx *fx, voice_fx_mode mode); /* takes effect without a click */

void voice_fx_begin(voice_fx *fx, size_t n);              /* n <= VOICE_FX_BLOCK_MAX */
/* quality as the server sent it: 26 (6 dB) .. 255 (40 dB); 0 is not heard.
 * pcm: speech at about -20 dBFS; the transmitter's compressor evens out 10 dB
 * around that. gain: with VOICE_FX_OFF the station's own; otherwise all that
 * is heard together has the gain of the best station, noise included, and a
 * station with gain 0 is not there.
 * station: any number but 0 that stands for the transmitter, the same for
 * every listener and every time (a session's id). How far its carrier is off
 * comes from that alone, so all who hear two stations at once hear the same
 * beat, and a radio is known by its sound. The order within a block does not
 * matter. */
void voice_fx_add_from(voice_fx *fx, const float *pcm, uint8_t quality, float gain, uint64_t station);
/* The same for a station that is not known (key 0): its carrier is another one
 * each time it transmits, and the same order from block to block helps to tell
 * such stations apart. */
void voice_fx_add(voice_fx *fx, const float *pcm, uint8_t quality, float gain);
void voice_fx_end(voice_fx *fx, float *out);              /* out: n samples, within -1..1 */

/* For clients with an effect of their own that is driven by a ratio from 0.1
 * (the edge) to 1: the ratio at which their noise is as far below the speech
 * as the byte says. It rises with quality; 0 for 0. */
float voice_fx_ratio(uint8_t quality);

#endif
