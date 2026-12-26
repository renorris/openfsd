/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Opus as voice uses it: 48 kHz mono, one 20 ms frame in a packet, speech at
 * 16 kbit/s (about 38 bytes a frame, more or less as the sound needs),
 * nothing above 8 kHz. The only file that includes Opus.
 *
 * Opus' own in-band FEC is off: at this rate the encoder never adds any.
 * What protects against loss is a copy of a frame in the next datagram.
 *
 * Memory is taken in _new; nothing else allocates. An encoder or a decoder
 * belongs to one thread at a time. */
#ifndef OPENFSD_VOICE_CODEC_H
#define OPENFSD_VOICE_CODEC_H

#include <stddef.h>
#include <stdint.h>

#include "voice/packet.h"

/* Samples by which encoder and decoder together delay the sound: 6.5 ms. */
#define VOICE_CODEC_DELAY 312u

typedef struct voice_encoder voice_encoder;
typedef struct voice_decoder voice_decoder;

/* bitrate 6000..64000, complexity 0..10. NULL: no memory. */
voice_encoder *voice_encoder_new(int32_t bitrate, int complexity);
void voice_encoder_free(voice_encoder *e);
void voice_encoder_reset(voice_encoder *e);      /* before a new transmission */
/* One frame of VOICE_FRAME samples, -1..1. Its bytes, 1..VOICE_OPUS_MAX, or -1. */
int voice_encode(voice_encoder *e, const float *pcm, uint8_t out[VOICE_OPUS_MAX]);

/* For the way from this library to a client on the same computer that takes
 * only Opus: finished sound of a radio is coded once more, and that must not
 * be heard. Opus' low-delay mode without its bands over 8 kHz, where neither
 * a radio nor the codec above leaves anything: there all the bits go to what
 * can be heard. bitrate 64000..256000. At 160000 what it adds is about 40 dB
 * under the sound of a radio, and more bits do not lower that; at 128000 it is
 * less than 1 dB more, in the worst band 3. The first packet after _new or
 * _reset can be decoded whatever the decoder had before. */
#define VOICE_LOCAL_MAX 1275u        /* bytes */
#define VOICE_LOCAL_DELAY 120u       /* samples: 2.5 ms */
#define VOICE_LOCAL_BITRATE 160000
voice_encoder *voice_encoder_new_local(int32_t bitrate);
/* One frame of VOICE_FRAME samples; its bytes, or -1 (cap too small). */
int voice_encode_local(voice_encoder *e, const float *pcm, uint8_t *out, size_t cap);
/* And back, as the client does it: for our own packets only, nothing is held
 * or checked. 0, or -1. */
int voice_decode_local(voice_decoder *d, const uint8_t *p, size_t n, float *out);

voice_decoder *voice_decoder_new(void);
void voice_decoder_free(voice_decoder *d);
void voice_decoder_reset(voice_decoder *d);
/* Whether p is a packet the decoder may see: well formed, mono, 20 ms, at
 * most VOICE_OPUS_MAX bytes. */
int voice_packet_ok(const uint8_t *p, size_t n);
/* Whether such a packet has no sound in it: the encoder had nothing to send. */
int voice_packet_empty(const uint8_t *p, size_t n);
/* Writes VOICE_FRAME samples, -1..1 whatever the packet: a well formed one
 * can still decode to millions of times full scale. 0, or -1: nothing that
 * was ever spoken (over 4 times full scale, not a packet as above, refused by
 * the decoder); out is silence then and the decoder starts anew. */
int voice_decode(voice_decoder *d, const uint8_t *p, size_t n, float *out);
/* What could have been there: n samples, 480 or VOICE_FRAME, -1..1. */
void voice_conceal(voice_decoder *d, float *out, size_t n);

#endif
