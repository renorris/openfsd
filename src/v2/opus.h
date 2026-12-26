/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Is this an Opus packet a radio may send? Reads the framing of RFC 6716
 * section 3 (table of contents, frame count, frame lengths, padding) and
 * nothing of the compressed audio, so the server can forward voice without
 * decoding or changing it. Pure. A packet that passes is well formed and
 * within the limits; what it sounds like only a decoder can tell.
 *
 * Frames of 0 and 1 bytes are legal in every mode: the encoder had nothing to
 * send (DTX) or the frame was lost on the way. A decoder conceals them, and
 * libopus ignores the one byte. largest <= 1 says that a whole packet is like
 * that. The server treats such a packet as any other of the transmission: it
 * forwards it (a listener would take the gap for loss), and it counts towards
 * the rate and length limits, as it keeps the frequency busy like speech does.
 * It never ends a transmission. */
#ifndef OPENFSD_V2_OPUS_H
#define OPENFSD_V2_OPUS_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define V2_OPUS_FRAME_MAX 1275u /* RFC 6716, R2 */

typedef struct {
    uint8_t config;      /* 0..31, the mode, bandwidth and frame size */
    uint8_t stereo;
    uint8_t frames;      /* 1..48 */
    uint8_t vbr;         /* code 3 with lengths */
    uint32_t us;         /* duration of the whole packet, microseconds */
    uint16_t padding;    /* bytes, the counting bytes included; 65535 for more */
    uint16_t largest;    /* bytes of the largest frame */
} v2_opus_info;

/* 0, or -1 when the packet breaks a rule of RFC 6716 section 3.4 (R1..R7).
 * out may be NULL, and is written only when the packet is well formed. */
int v2_opus_parse(slice pkt, v2_opus_info *out);

/* 0 when the packet is well formed, mono, unpadded, lasts exactly us
 * microseconds and is at most max_bytes long; -1 otherwise.
 *
 * An encoder at a constant bitrate (libopus with OPUS_SET_VBR(0)) pads many
 * of its packets, and those do not pass: senders use VBR, constrained or not,
 * and give the encoder no more room than max_bytes, or send what
 * v2_opus_unpad makes of a packet. */
int v2_opus_check(slice pkt, uint32_t us, size_t max_bytes);

/* The same packet without padding, for senders whose encoder pads: the
 * frames' bytes unchanged, the framing rewritten in its shortest form.
 * Returns the length written, never more than pkt.n; 0 when the packet is
 * malformed or cap is too small, and then nothing is written. out may equal
 * pkt.p; other overlaps are not allowed. */
size_t v2_opus_unpad(slice pkt, uint8_t *out, size_t cap);

#endif
