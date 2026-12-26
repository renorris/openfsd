/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a voice datagram says, as plain structs, and the sizes everything in
 * voice/ shares. How it is written on the wire is v2/voice.h's business.
 *
 * seq counts frames of 20 ms. A datagram may carry two: seq and seq + 1. The
 * first may be one that was sent before; it is a copy, byte for byte, and
 * whoever has it already ignores it. So one lost datagram costs nothing. */
#ifndef OPENFSD_VOICE_PACKET_H
#define OPENFSD_VOICE_PACKET_H

#include <stdint.h>

#define VOICE_RATE 48000u
#define VOICE_FRAME 960u         /* samples of an Opus frame: 20 ms */
#define VOICE_FRAME_US 20000
#define VOICE_OPUS_MAX 160u      /* bytes of one, the most the server lets through */
#define VOICE_RADIOS 32u
#define VOICE_HEARD_MAX 8u       /* radios one datagram is heard on */

#define VOICE_F_END 1u           /* the transmission is over; no audio, sent three times */
#define VOICE_F_COUPLED 2u       /* heard through cross-coupling only */

typedef struct {
    uint8_t radio, quality;      /* quality 26 (the edge) .. 255 */
} voice_heard;

/* From the server: 20 or 40 ms of one transmission. */
typedef struct {
    uint32_t tx;                 /* the server's number for the transmission */
    uint16_t seq;                /* of the first frame; with VOICE_F_END: of the one that would come next */
    uint8_t flags;
    uint8_t nframes;             /* 1 or 2; 0 with VOICE_F_END */
    uint8_t nheard;              /* 1..VOICE_HEARD_MAX, best first */
    voice_heard heard[VOICE_HEARD_MAX];
    uint16_t len[2];
    uint8_t opus[2][VOICE_OPUS_MAX];
} voice_rx;

/* To the server. */
typedef struct {
    uint32_t radios;             /* bit n: radio n */
    uint16_t seq;                /* these as in voice_rx */
    uint8_t flags;
    uint8_t nframes;
    uint8_t gen;                 /* of the radio table it was spoken on */
    uint16_t len[2];
    uint8_t opus[2][VOICE_OPUS_MAX];
} voice_tx;

#endif
