/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An ATIS from a WAV file: 16-bit PCM of any usual rate becomes the Opus
 * packets that oa_voice_loop takes. Pure: the file's bytes in, the encoder a
 * function. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICEWAV_H
#define OPENFSD_ADAPTERS_NATIVE_VOICEWAV_H

#include <stddef.h>
#include <stdint.h>

#define VWAV_SECONDS 60u
#define VWAV_FILE_MAX (24u * 1024u * 1024u)   /* 60 s of stereo at 96 kHz, and some tags */
#define VWAV_FRAME 960u                       /* 20 ms at 48 kHz */
#define VWAV_PACKET_MAX 160u

typedef struct {
    const uint8_t *pcm;                       /* in the file's bytes, which must stay */
    uint32_t samples;                         /* of each channel */
    uint32_t rate, channels;
    uint32_t frames;                          /* of 20 ms, the last one filled up with silence */
    float gain;                               /* a quiet recording is made louder, at most four times */
} vwav;

/* 0, or -1 with a sentence for the user. */
int vwav_open(vwav *w, const void *file, size_t n, char *why, size_t cap);
/* Frame i as 48 kHz mono, -1..1. */
void vwav_frame(const vwav *w, uint32_t i, float out[VWAV_FRAME]);

typedef struct {
    uint8_t *data;
    uint16_t *len;
    uint32_t npackets;
    size_t bytes;
} vwav_recording;

/* One frame to a packet: its bytes, 1..VWAV_PACKET_MAX, or -1. */
typedef int (*vwav_encode)(void *ud, const float *pcm, uint8_t out[VWAV_PACKET_MAX]);
/* The whole recording, malloc'd. 0, or -1. */
int vwav_record(const vwav *w, vwav_encode encode, void *ud, vwav_recording *out);
void vwav_free(vwav_recording *r);

#endif
