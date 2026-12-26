/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* RFC 6716 section 3; R1..R7 are the rules of its section 3.4. */
#include "v2/opus.h"

#include <string.h>

#define PACKET_US_MAX 120000u /* R5 */

/* The frame count byte of a code 3 packet. */
#define COUNT_VBR 0x80u
#define COUNT_PADDED 0x40u
#define COUNT_FRAMES 0x3Fu

/* One frame of each configuration (table 2), microseconds. */
static const uint16_t frame_us[32] = {
    10000, 20000, 40000, 60000, /* SILK, narrowband */
    10000, 20000, 40000, 60000, /* mediumband */
    10000, 20000, 40000, 60000, /* wideband */
    10000, 20000,               /* hybrid, super-wideband */
    10000, 20000,               /* fullband */
    2500,  5000,  10000, 20000, /* CELT, narrowband */
    2500,  5000,  10000, 20000, /* wideband */
    2500,  5000,  10000, 20000, /* super-wideband */
    2500,  5000,  10000, 20000, /* fullband */
};

/* What is between at and end is still to be read: lengths, then frames. */
typedef struct {
    const uint8_t *p;
    size_t at, end;
} span;

/* The padding of a code 3 packet: counting bytes here, as many bytes as they
 * say at the end. 255 stands for 254 and one more counting byte. */
static int cut_padding(span *s)
{
    size_t count, n;
    do {
        if (s->at == s->end)
            return -1;
        count = s->p[s->at++];
        n = count == 255u ? 254u : count;
        if (n > s->end - s->at)
            return -1;
        s->end -= n;
    } while (count == 255u);
    return 0;
}

/* Frames with lengths in front of them: all but the last one, which is what
 * remains. The largest one's length goes to *largest. */
static int sum_lengths(span *s, unsigned frames, size_t *largest)
{
    size_t sum = 0, max = 0, n;
    while (--frames > 0) {
        if (s->at == s->end)
            return -1;
        n = s->p[s->at++];
        if (n >= 252u) {
            if (s->at == s->end)
                return -1;
            n += 4u * (size_t)s->p[s->at++];
        }
        sum += n;
        if (n > max)
            max = n;
    }
    if (sum > s->end - s->at)
        return -1;
    n = s->end - s->at - sum;
    *largest = n > max ? n : max;
    return 0;
}

/* v2_opus_parse, and where things are: the frames' bytes in *body, their
 * lengths, if it has any, from *lengths up to there. */
static int read_packet(slice pkt, v2_opus_info *out, span *body, size_t *lengths)
{
    span s;
    unsigned toc, count = 0, frames = 1;
    uint32_t us;
    size_t largest, padding = 0;
    s.p = (const uint8_t *)pkt.p;
    s.at = *lengths = 1;
    s.end = pkt.n;
    if (pkt.n < 1) /* R1 */
        return -1;
    toc = s.p[0];
    us = frame_us[toc >> 3];
    largest = pkt.n - 1u;
    switch (toc & 3u) {
    case 0: /* one frame */
        break;
    case 1: /* two of the same size */
        frames = 2;
        if (largest % 2u != 0) /* R3 */
            return -1;
        largest /= 2u;
        break;
    case 2: /* two, the first with its length */
        frames = 2;
        if (sum_lengths(&s, frames, &largest) != 0) /* R4 */
            return -1;
        break;
    default: /* a counted number, of the same size or with lengths */
        if (pkt.n < 2) /* R6, R7 */
            return -1;
        count = s.p[s.at++];
        frames = count & COUNT_FRAMES;
        if (frames == 0 || frames * us > PACKET_US_MAX) /* R5 */
            return -1;
        if ((count & COUNT_PADDED) != 0) {
            if (cut_padding(&s) != 0) /* R6, R7 */
                return -1;
            padding = s.at - 2u + (pkt.n - s.end);
        }
        *lengths = s.at;
        if ((count & COUNT_VBR) != 0) {
            if (sum_lengths(&s, frames, &largest) != 0) /* R7 */
                return -1;
        } else {
            largest = s.end - s.at;
            if (largest % frames != 0) /* R6 */
                return -1;
            largest /= frames;
        }
        break;
    }
    if (largest > V2_OPUS_FRAME_MAX) /* R2 */
        return -1;
    out->config = (uint8_t)(toc >> 3);
    out->stereo = (uint8_t)(toc >> 2 & 1u);
    out->frames = (uint8_t)frames;
    out->vbr = (uint8_t)((count & COUNT_VBR) != 0);
    out->us = frames * us;
    out->padding = (uint16_t)(padding < UINT16_MAX ? padding : UINT16_MAX);
    out->largest = (uint16_t)largest;
    *body = s;
    return 0;
}

int v2_opus_parse(slice pkt, v2_opus_info *out)
{
    v2_opus_info in;
    span body;
    size_t lengths;
    if (read_packet(pkt, &in, &body, &lengths) != 0)
        return -1;
    if (out != NULL)
        *out = in;
    return 0;
}

int v2_opus_check(slice pkt, uint32_t us, size_t max_bytes)
{
    v2_opus_info in;
    if (pkt.n > max_bytes || v2_opus_parse(pkt, &in) != 0)
        return -1;
    return in.us == us && !in.stereo && in.padding == 0 ? 0 : -1;
}

size_t v2_opus_unpad(slice pkt, uint8_t *out, size_t cap)
{
    v2_opus_info in;
    span body;
    size_t lengths, from, n, head;
    int same;
    uint8_t toc;
    if (read_packet(pkt, &in, &body, &lengths) != 0)
        return 0;
    /* Frames of one size need no lengths. The lengths of others have one
     * encoding only, so they stay as they are, next to the frames. */
    same = body.end - body.at == (size_t)in.frames * in.largest;
    from = same ? body.at : lengths;
    n = body.end - from;
    head = in.frames > 2 ? 2 : 1;
    if (head + n > cap)
        return 0;
    toc = (uint8_t)(body.p[0] & ~3u);
    /* In place these bytes move towards the start, if at all: the new head is
     * never longer than what was in front of them. */
    memmove(out + head, body.p + from, n);
    if (in.frames > 2) {
        out[0] = (uint8_t)(toc | 3u);
        out[1] = (uint8_t)(in.frames | (same ? 0u : COUNT_VBR));
    } else {
        out[0] = (uint8_t)(toc | (in.frames == 1 ? 0u : same ? 1u : 2u));
    }
    return head + n;
}
