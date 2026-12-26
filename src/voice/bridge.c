/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/bridge.h"

#include <string.h>

#define BRIDGE_SAMPLES 16384u        /* 340 ms */
#define SPARE 240.0f
#define PART 256u

int voice_bridge_init(voice_bridge *b)
{
    memset(b, 0, sizeof *b);
    return voice_pcm_init(&b->ring, BRIDGE_SAMPLES);
}

void voice_bridge_free(voice_bridge *b)
{
    voice_pcm_free(&b->ring);
}

void voice_bridge_write(voice_bridge *b, const float *x, size_t n)
{
    if (n > a32_load(&b->block) && n <= BRIDGE_SAMPLES / 4u)
        a32_store(&b->block, (uint32_t)n);
    (void)voice_pcm_write(&b->ring, x, n);
}

/* n <= PART samples at `rate`; how many could be made. */
static size_t part(voice_bridge *b, float *out, size_t n, float rate, float gain)
{
    float in[PART + 8u];
    /* frac + n * rate samples are passed; one of them may be b->b already */
    size_t want = (size_t)(b->frac + (float)(int)n * rate), got, used = 0, i;
    got = voice_pcm_read(&b->ring, in, want < PART + 8u ? want : PART + 8u);
    for (i = 0; i < n; i++) {
        b->frac += rate;
        while (b->frac >= 1.0f) {
            if (used == got)
                return i;
            b->a = b->b;
            b->b = in[used++];
            b->frac -= 1.0f;
        }
        out[i] += gain * (b->a + (b->b - b->a) * b->frac);
    }
    return n;
}

void voice_bridge_mix(voice_bridge *b, float *out, size_t n, float gain)
{
    size_t ready = voice_pcm_ready(&b->ring), done = 0;
    uint32_t block = a32_load(&b->block);
    float keep = (float)(int)(block > n ? block : (uint32_t)n) + SPARE;
    float off = (float)(int)ready - (float)(int)n - keep, rate;

    if (!b->flowing) {
        if (off < 0.0f)
            return;
        b->flowing = 1;
        b->a = b->b = b->frac = 0.0f;
        b->off = 0.0f;
        (void)voice_pcm_read(&b->ring, NULL, (size_t)off); /* old ones */
    } else if (off > 4800.0f) {
        (void)voice_pcm_read(&b->ring, NULL, (size_t)off);
        b->off = 0.0f;
    } else {
        b->off += (off - b->off) * 0.05f;
    }
    rate = 1.0f + b->off / 48000.0f;
    if (rate > 1.005f)
        rate = 1.005f;
    if (rate < 0.995f)
        rate = 0.995f;
    while (done < n) {
        size_t k = n - done < PART ? n - done : PART;
        size_t made = part(b, out + done, k, rate, gain);
        done += k;
        if (made < k) { /* the writer stopped */
            b->flowing = 0;
            return;
        }
    }
}
