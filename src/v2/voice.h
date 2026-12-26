/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 VOICE datagram bodies (V2_DGRAM_VOICE), both directions, and the framing
 * of a LOOP_PUT recording. The byte layouts are specified in
 * docs/protocol-v2-voice.md with examples from tests/fixtures/v2/voice/.
 *
 *   client -> server   flags | gen | radio mask | seq | frames
 *   server -> client   flags | {radio, quality} x 1..8 | tx | seq | frames
 *                      '------------ head -----------'  '--- tail ---'
 *
 * Both end in the same bytes, the tail. So a server that forwards a datagram
 * writes a head of a few bytes for each listener and sends the tail of the
 * client's own body behind it, as it came: nothing of the audio is copied or
 * built again.
 *
 * Two frames in one datagram are the loss protection: the frame sent before,
 * once more, and the new one. Datagrams then overlap, and whoever receives
 * them drops the frames it has (v2_voice_run_add). A server does this for the
 * listeners that lose packets, so there are up to two tails for a frame, each
 * made once for everybody who gets it (v2_voice_forward).
 *
 * PURE module: no I/O, no allocation, no mutable globals. Decoders accept
 * exactly what the encoders write. Whether a frame is an Opus packet they do
 * not look at: v2/opus.h does. */
#ifndef OPENFSD_V2_VOICE_H
#define OPENFSD_V2_VOICE_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

#define V2_VOICE_FRAME_MS 20u     /* one frame, and one step of seq */
#define V2_VOICE_FRAME_MAX 160u   /* bytes of one Opus packet; at least 1 */
#define V2_VOICE_HEARD_MAX 8u     /* {radio, quality} pairs in one datagram */
#define V2_VOICE_QUALITY_MIN 26u  /* 6 dB, the edge of reception; 255: 40 dB or better */
#define V2_VOICE_END_COPIES 3u    /* times an END is sent, V2_VOICE_FRAME_MS apart */

/* The flags byte. */
#define V2_VOICE_F_END 0x01u      /* the transmission is over; no frames */
#define V2_VOICE_F_TWO 0x02u      /* frames seq and seq + 1, the first with its length in front */
#define V2_VOICE_F_HEARD 0x1Cu    /* from a server: pairs - 1 */
#define V2_VOICE_F_COUPLED 0x20u  /* from a server: heard through cross-coupling only */

#define V2_VOICE_HEAD_MAX (1u + 2u * V2_VOICE_HEARD_MAX + 2u)
#define V2_VOICE_TAIL_MAX (2u + 2u + 2u * V2_VOICE_FRAME_MAX)
#define V2_VOICE_UP_MAX (1u + 1u + 5u + V2_VOICE_TAIL_MAX)
#define V2_VOICE_DOWN_MAX (V2_VOICE_HEAD_MAX + V2_VOICE_TAIL_MAX)

typedef struct {
    uint16_t seq;     /* of the first frame; of an END: the frame that would have come next */
    uint8_t n;        /* frames: 1 or 2; 0: this is an END */
    slice frame[2];   /* Opus packets, 1..V2_VOICE_FRAME_MAX bytes; the second is seq + 1 */
} v2_voice_audio;

/* From a client. */
typedef struct {
    uint8_t gen;      /* of the RADIO_SET that radios refers to */
    uint32_t radios;  /* bit i: transmitted on radio i; never 0 */
    v2_voice_audio audio;
    slice tail;       /* decode only: seq and frames as they came, for v2_voice_put_head */
} v2_voice_up;

typedef struct {
    uint8_t radio;    /* the listener's, 0..31 */
    uint8_t quality;  /* V2_VOICE_QUALITY_MIN..255 */
} v2_voice_heard;

/* From a server. */
typedef struct {
    uint16_t tx;      /* the server's number for the transmission; never 0 */
    uint8_t coupled;
    uint8_t nheard;   /* 1..V2_VOICE_HEARD_MAX */
    v2_voice_heard heard[V2_VOICE_HEARD_MAX]; /* no radio twice; the sender puts the best first */
    v2_voice_audio audio;
} v2_voice_down;

/* 0, or -1 when malformed (*out is then undefined). Slices borrow from p. */
int v2_voice_up_decode(const uint8_t *p, size_t n, v2_voice_up *out);
int v2_voice_down_decode(const uint8_t *p, size_t n, v2_voice_down *out);

/* A client's body, at most V2_VOICE_UP_MAX bytes: its length, or 0 when it
 * does not fit in cap or a value is out of range. */
size_t v2_voice_up_encode(uint8_t *p, size_t cap, uint8_t gen, uint32_t radios, const v2_voice_audio *a);

/* A server's body is a head and a tail, one behind the other. The head is the
 * listener's own, at most V2_VOICE_HEAD_MAX bytes; frames is the tail's
 * v2_voice_audio.n. The tail is the same for every listener: v2_voice_up.tail,
 * or v2_voice_put_tail for audio and ENDs of the server's own. Both return
 * the length, or 0 as above. */
size_t v2_voice_put_head(uint8_t *p, size_t cap, uint16_t tx, unsigned frames, int coupled,
                         const v2_voice_heard *heard, size_t nheard);
size_t v2_voice_put_tail(uint8_t *p, size_t cap, const v2_voice_audio *a);

/* The frames of one transmission that came so far: what is new in a datagram,
 * and the newest frame itself, for the copy in the next one. */
#define V2_VOICE_RUN_FRAMES 32u /* a frame this much older than the newest is late */

typedef struct {
    uint32_t seen;    /* bit i: frame top - i came; 0: none did yet */
    uint16_t top;     /* the newest frame's number */
    uint8_t len;
    uint8_t frame[V2_VOICE_FRAME_MAX]; /* the newest frame */
} v2_voice_run;

void v2_voice_run_init(v2_voice_run *r); /* at the start of each transmission */
/* Take in a's frames. Bit i of the result: a->frame[i] is new; the others came
 * before, or are late. An END has no frames and changes nothing. */
unsigned v2_voice_run_add(v2_voice_run *r, const v2_voice_audio *a);

/* The tails a server sends for one datagram it got. With p NULL there is no
 * such tail, and every listener gets the other one. */
typedef struct {
    slice one;        /* a single frame (or END): head with one_frames */
    slice two;        /* the newest frame and the one before it: head with 2 frames */
    uint8_t one_frames;
    uint8_t mem[V2_VOICE_TAIL_MAX];
} v2_voice_tails;

/* 1 with at least one tail in *out, or 0 when there is nothing new to send.
 * The tails borrow from a, tail and *out. tail is a's own (v2_voice_up.tail).
 *   one frame came:      one is tail; two has the frame before it in front, if that came
 *   two came, one new:   one is the new frame; two is tail, if the new one is the second
 *   two came, both new:  only two, tail: everybody misses both
 *   END:                 only one, tail; whether it is the first the caller knows */
int v2_voice_forward(v2_voice_run *r, const v2_voice_audio *a, slice tail, v2_voice_tails *out);

/* A sender's own copy: 1 and *out = the frame before a's and a's, when a has
 * one frame and r has the one before it; else 0. Ask before v2_voice_run_add
 * takes a in. */
int v2_voice_with_copy(const v2_voice_run *r, const v2_voice_audio *a, v2_voice_audio *out);

/* seq arithmetic, across the wrap: a comes after b. Numbers 32768 apart are
 * neither way. How far: v2_seq_diff(a, b) (v2/motion.h), -32768..32767. */
int v2_voice_newer(uint16_t a, uint16_t b);

/* A LOOP_PUT recording: Opus packets of V2_VOICE_FRAME_MS, each behind its
 * length. next: 1 (frame set, *pos moved past it; start at 0), 0 at the end,
 * -1 malformed. put: 0, or -1 when the frame is empty or too long or b is
 * full; nothing is appended then. */
int v2_voice_rec_next(slice rec, size_t *pos, slice *frame);
int v2_voice_rec_put(buf *b, slice frame);

#endif
