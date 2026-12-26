/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* VOICE datagram bodies and recordings (voice.h). Integers are little-endian,
 * as in the other datagram bodies; varints are those of the messages. */
#include "v2/voice.h"

#include <string.h>

#include "v2/motion.h"
#include "v2/msg.h"

#define HEARD_SHIFT 2u

static const slice NOTHING = {NULL, 0};

static int frame_ok(slice f) { return f.p != NULL && f.n >= 1 && f.n <= V2_VOICE_FRAME_MAX; }

/* ---- reading ---------------------------------------------------------------- */

/* A frame with its length in front. */
static int get_frame(const uint8_t *p, size_t n, size_t *at, slice *f)
{
    uint64_t len;
    if (v2_msg_get_varint(p, n, at, &len) != V2_MSG_OK || len < 1 || len > V2_VOICE_FRAME_MAX || len > n - *at)
        return -1;
    f->p = (const char *)p + *at;
    f->n = (size_t)len;
    *at += f->n;
    return 0;
}

/* What both bodies end in: seq and the frames, up to the end. */
static int get_tail(const uint8_t *p, size_t n, unsigned flags, v2_voice_audio *a)
{
    size_t at = 2;
    if (n < 2)
        return -1;
    a->seq = (uint16_t)(p[0] | (unsigned)p[1] << 8);
    a->n = 0;
    a->frame[0] = NOTHING;
    a->frame[1] = NOTHING;
    if (flags & V2_VOICE_F_END)
        return (flags & V2_VOICE_F_TWO) == 0 && n == 2 ? 0 : -1;
    if ((flags & V2_VOICE_F_TWO) && get_frame(p, n, &at, &a->frame[a->n++]) != 0)
        return -1;
    a->frame[a->n].p = (const char *)p + at;
    a->frame[a->n].n = n - at;
    return frame_ok(a->frame[a->n++]) ? 0 : -1;
}

int v2_voice_up_decode(const uint8_t *p, size_t n, v2_voice_up *out)
{
    uint64_t radios;
    size_t at = 2;
    if (n < 5 || (p[0] & ~(V2_VOICE_F_END | V2_VOICE_F_TWO)) != 0)
        return -1;
    if (v2_msg_get_varint(p, n, &at, &radios) != V2_MSG_OK || radios == 0 || radios > UINT32_MAX)
        return -1;
    out->gen = p[1];
    out->radios = (uint32_t)radios;
    out->tail.p = (const char *)p + at;
    out->tail.n = n - at;
    return get_tail(p + at, n - at, p[0], &out->audio);
}

int v2_voice_down_decode(const uint8_t *p, size_t n, v2_voice_down *out)
{
    uint32_t seen = 0;
    size_t i, at = 1;
    if (n < 1 || (p[0] & ~(V2_VOICE_F_END | V2_VOICE_F_TWO | V2_VOICE_F_HEARD | V2_VOICE_F_COUPLED)) != 0)
        return -1;
    out->coupled = (p[0] & V2_VOICE_F_COUPLED) != 0;
    out->nheard = (uint8_t)(((p[0] & V2_VOICE_F_HEARD) >> HEARD_SHIFT) + 1u);
    if (n < 1u + 2u * (size_t)out->nheard + 2u)
        return -1;
    for (i = 0; i < out->nheard; i++, at += 2) {
        unsigned radio = p[at];
        if (radio >= V2_MAX_RADIOS || (seen >> radio & 1u) || p[at + 1] < V2_VOICE_QUALITY_MIN)
            return -1;
        seen |= (uint32_t)1 << radio;
        out->heard[i].radio = (uint8_t)radio;
        out->heard[i].quality = p[at + 1];
    }
    out->tx = (uint16_t)(p[at] | (unsigned)p[at + 1] << 8);
    at += 2;
    return out->tx != 0 ? get_tail(p + at, n - at, p[0], &out->audio) : -1;
}

/* ---- writing ----------------------------------------------------------------- */

/* END and TWO for this many frames. */
static uint8_t frame_flags(unsigned frames)
{
    return (uint8_t)(frames == 0 ? V2_VOICE_F_END : frames == 2 ? V2_VOICE_F_TWO : 0u);
}

static size_t put_varint(uint8_t *p, uint32_t v)
{
    size_t n = 0;
    while (v >= 0x80u) {
        p[n++] = (uint8_t)(v | 0x80u);
        v >>= 7;
    }
    p[n++] = (uint8_t)v;
    return n;
}

size_t v2_voice_put_tail(uint8_t *p, size_t cap, const v2_voice_audio *a)
{
    size_t need = 2, at = 2;
    unsigned i;
    if (a->n > 2)
        return 0;
    for (i = 0; i < a->n; i++) {
        if (!frame_ok(a->frame[i]))
            return 0;
        need += a->frame[i].n;
    }
    if (a->n == 2)
        need += v2_msg_varint_len(a->frame[0].n);
    if (need > cap)
        return 0;
    p[0] = (uint8_t)(a->seq & 0xFFu);
    p[1] = (uint8_t)(a->seq >> 8);
    if (a->n == 2)
        at += put_varint(p + at, (uint32_t)a->frame[0].n);
    for (i = 0; i < a->n; i++) {
        memcpy(p + at, a->frame[i].p, a->frame[i].n);
        at += a->frame[i].n;
    }
    return at;
}

size_t v2_voice_up_encode(uint8_t *p, size_t cap, uint8_t gen, uint32_t radios, const v2_voice_audio *a)
{
    size_t at = 2u + v2_msg_varint_len(radios), tail;
    if (radios == 0 || cap < at)
        return 0;
    tail = v2_voice_put_tail(p + at, cap - at, a);
    if (tail == 0)
        return 0;
    p[0] = frame_flags(a->n);
    p[1] = gen;
    (void)put_varint(p + 2, radios);
    return at + tail;
}

size_t v2_voice_put_head(uint8_t *p, size_t cap, uint16_t tx, unsigned frames, int coupled,
                         const v2_voice_heard *heard, size_t nheard)
{
    uint32_t seen = 0;
    size_t i, at = 1;
    if (tx == 0 || frames > 2 || nheard < 1 || nheard > V2_VOICE_HEARD_MAX || cap < 1u + 2u * nheard + 2u)
        return 0;
    for (i = 0; i < nheard; i++) {
        unsigned radio = heard[i].radio;
        if (radio >= V2_MAX_RADIOS || (seen >> radio & 1u) || heard[i].quality < V2_VOICE_QUALITY_MIN)
            return 0;
        seen |= (uint32_t)1 << radio;
        p[at++] = heard[i].radio;
        p[at++] = heard[i].quality;
    }
    p[0] = (uint8_t)(frame_flags(frames) | (nheard - 1u) << HEARD_SHIFT | (coupled ? V2_VOICE_F_COUPLED : 0u));
    p[at++] = (uint8_t)(tx & 0xFFu);
    p[at++] = (uint8_t)(tx >> 8);
    return at;
}

/* ---- a transmission ------------------------------------------------------------- */

void v2_voice_run_init(v2_voice_run *r)
{
    r->seen = 0;
    r->top = 0;
    r->len = 0;
}

static int run_add(v2_voice_run *r, uint16_t seq, slice f)
{
    int32_t ahead = r->seen != 0 ? v2_seq_diff(seq, r->top) : 1;
    if (ahead <= 0) {
        uint32_t bit;
        if (ahead <= -(int32_t)V2_VOICE_RUN_FRAMES)
            return 0;
        bit = (uint32_t)1 << (uint32_t)-ahead;
        if (r->seen & bit)
            return 0;
        r->seen |= bit;
        return 1;
    }
    r->seen = ahead < (int32_t)V2_VOICE_RUN_FRAMES ? r->seen << ahead | 1u : 1u;
    r->top = seq;
    r->len = (uint8_t)f.n;
    memcpy(r->frame, f.p, f.n);
    return 1;
}

unsigned v2_voice_run_add(v2_voice_run *r, const v2_voice_audio *a)
{
    unsigned i, fresh = 0;
    for (i = 0; i < a->n && i < 2; i++)
        if (frame_ok(a->frame[i]) && run_add(r, (uint16_t)(a->seq + i), a->frame[i]))
            fresh |= 1u << i;
    return fresh;
}

int v2_voice_with_copy(const v2_voice_run *r, const v2_voice_audio *a, v2_voice_audio *out)
{
    if (a->n != 1 || r->seen == 0 || v2_seq_diff(a->seq, r->top) != 1)
        return 0;
    out->seq = r->top;
    out->n = 2;
    out->frame[0].p = (const char *)r->frame;
    out->frame[0].n = r->len;
    out->frame[1] = a->frame[0];
    return 1;
}

int v2_voice_forward(v2_voice_run *r, const v2_voice_audio *a, slice tail, v2_voice_tails *out)
{
    v2_voice_audio made;
    slice built = NOTHING;
    unsigned fresh;
    int copy;
    out->one = NOTHING;
    out->two = NOTHING;
    out->one_frames = a->n != 0;
    if (a->n == 0) {
        out->one = tail;
        return 1;
    }
    /* What run_add takes in replaces the kept frame, so the copy is written first. */
    copy = v2_voice_with_copy(r, a, &made);
    if (copy) {
        built.p = (const char *)out->mem;
        built.n = v2_voice_put_tail(out->mem, sizeof out->mem, &made);
    }
    fresh = v2_voice_run_add(r, a);
    if (fresh == 0)
        return 0;
    if (a->n == 1) {
        out->one = tail;
        if (built.n != 0)
            out->two = built;
        return 1;
    }
    if (fresh != 1)
        out->two = tail;
    if (fresh != 3) {
        unsigned i = fresh >> 1;
        made.seq = (uint16_t)(a->seq + i);
        made.n = 1;
        made.frame[0] = a->frame[i];
        out->one.p = (const char *)out->mem;
        out->one.n = v2_voice_put_tail(out->mem, sizeof out->mem, &made);
    }
    return 1;
}

/* ---- sequence numbers, recordings ---------------------------------------------- */

int v2_voice_newer(uint16_t a, uint16_t b) { return v2_seq_diff(a, b) > 0; }

int v2_voice_rec_next(slice rec, size_t *pos, slice *frame)
{
    if (*pos >= rec.n)
        return 0;
    return get_frame((const uint8_t *)rec.p, rec.n, pos, frame) == 0 ? 1 : -1;
}

int v2_voice_rec_put(buf *b, slice frame)
{
    size_t start = b->len;
    if (b->err || !frame_ok(frame))
        return -1;
    v2_msg_put_varint(b, frame.n);
    buf_put(b, frame.p, frame.n);
    if (b->err) {
        b->len = start;
        return -1;
    }
    return 0;
}
