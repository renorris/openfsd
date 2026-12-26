/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/stream.h"

#include <string.h>

#define SETTLE 3u                    /* frames: a decoder is wrong for about 60 ms */
#define HOLD_US 40000                /* concealment at full volume, */
#define FADED_US 100000              /* gone here */
#define TOO_MUCH_US 20000            /* off the target by this: put right where it is quiet */
#define TOO_LITTLE_US (-10000)

int voice_stream_init(voice_stream *s)
{
    memset(s, 0, sizeof *s);
    s->dec = voice_decoder_new();
    return s->dec != NULL ? 0 : -1;
}

void voice_stream_free(voice_stream *s)
{
    voice_decoder_free(s->dec);
    s->dec = NULL;
}

void voice_stream_start(voice_stream *s, uint32_t tx, int middle)
{
    voice_decoder_reset(s->dec);
    voice_jitter_init(&s->jb);
    s->tx = tx;
    s->key = 0;
    s->live = 1;
    s->sounding = 0;
    s->settle = middle ? SETTLE : 0;
    s->flags = s->nheard = 0;
    s->heard_at = 0;
    s->on = 0;
    s->nadded = 0;
    s->vol = middle ? 0.0f : 1.0f;
    s->loud = 0.0f;
    s->guard.gain = 1.0f;
    s->dry_us = 0;
    s->have = s->at = 0;
}

/* The volume in a straight line from where it is, over the whole piece. */
static void glide(voice_stream *s, float to, size_t n)
{
    float step = (to - s->vol) / (float)n;
    size_t i;
    if (s->vol >= 1.0f && to >= 1.0f)
        return;
    for (i = 0; i < n; i++)
        s->pcm[i] *= s->vol + step * (float)(int)(i + 1u);
    s->vol = to;
}

static void fade_out(float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        x[i] *= (float)(int)(n - i) / (float)n;
}

/* Is this frame a pause? 20 dB under the speech; the further the delay is
 * off, the less of a pause will do. */
static int quiet(voice_stream *s, int64_t off_us)
{
    float level = voice_rms(s->pcm, VOICE_FRAME), limit = 0.1f;
    s->loud = level > s->loud ? level : s->loud * 0.997f;
    if (off_us > 120000)
        limit = 0.3f;
    else if (off_us > 60000)
        limit = 0.2f;
    return level < 0.001f || level < limit * s->loud;
}

/* Nothing to decode: what could have been there, softer the longer it lasts. */
static void fill_in(voice_stream *s, int32_t us)
{
    uint32_t n = us >= VOICE_FRAME_US ? VOICE_FRAME : VOICE_FRAME / 2u;
    int32_t before = s->dry_us;
    s->have = n;
    s->concealed_ms += (uint32_t)us / 1000u;
    if (before >= FADED_US) {
        memset(s->pcm, 0, n * sizeof *s->pcm);
        s->vol = 0.0f;
        return;
    }
    s->dry_us += us;
    voice_conceal(s->dec, s->pcm, n);
    voice_guard_run(&s->guard, s->pcm, n);
    if (s->dry_us > HOLD_US) {
        float to = 1.0f - (float)(s->dry_us - HOLD_US) / (float)(FADED_US - HOLD_US);
        glide(s, to < 0.0f ? 0.0f : to < s->vol ? to : s->vol, n);
    } else {
        glide(s, s->vol, n);
    }
}

static void play(voice_stream *s, voice_counts *c, int32_t target, const voice_slot *f)
{
    int64_t off = voice_jitter_excess(&s->jb, target);
    s->flags = f->flags;
    s->nheard = f->nheard;
    memcpy(s->heard, f->heard, sizeof s->heard);
    s->heard_at = f->at;
    s->sounding = 1;
    if (voice_packet_empty(f->opus, f->len)) { /* the transmission goes on without sound */
        fill_in(s, VOICE_FRAME_US);
        return;
    }
    if (voice_decode(s->dec, f->opus, f->len, s->pcm) != 0)
        c->malformed++;
    s->dry_us = 0;
    s->have = VOICE_FRAME;
    voice_guard_run(&s->guard, s->pcm, VOICE_FRAME);
    if (quiet(s, off)) {
        if (off > TOO_MUCH_US) {
            voice_drop(s->pcm, VOICE_FRAME);
            s->have -= VOICE_CUT;
        } else if (off < TOO_LITTLE_US) {
            voice_repeat(s->pcm, VOICE_FRAME);
            s->have += VOICE_CUT;
        }
    }
    if (s->settle > 0) {
        s->settle--;
        glide(s, 1.0f - (float)s->settle / (float)SETTLE, s->have);
    } else {
        glide(s, 1.0f, s->have);
    }
    if (s->jb.end != 0 && s->jb.next >= s->jb.end)
        fade_out(s->pcm + s->have - 240u, 240u);
}

int voice_stream_pull(voice_stream *s, voice_counts *c, int32_t target, int64_t play_at, float *out, size_t n)
{
    size_t done = 0;
    while (done < n) {
        size_t k = s->have - s->at;
        if (k > 0) {
            if (k > n - done)
                k = n - done;
            memcpy(out + done, s->pcm + s->at, k * sizeof *out);
            s->at += (uint32_t)k;
        } else {
            voice_step st = voice_jitter_step(&s->jb, c, target, play_at + (int64_t)done * 125 / 6);
            s->have = s->at = 0;
            switch (st.what) {
            case VOICE_PLAY:
                play(s, c, target, st.slot);
                break;
            case VOICE_LOST:
            case VOICE_LATE:
                fill_in(s, st.us);
                break;
            case VOICE_WAIT:
                k = (size_t)st.us * 6u / 125u + 1u;
                if (k > n - done)
                    k = n - done;
                memset(out + done, 0, k * sizeof *out);
                break;
            case VOICE_OVER:
            default:
                memset(out + done, 0, (n - done) * sizeof *out);
                s->live = 0;
                return 0;
            }
        }
        done += k;
    }
    return 1;
}
