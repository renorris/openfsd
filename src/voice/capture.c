/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/capture.h"

#include <string.h>

void voice_capture_init(voice_capture *c)
{
    memset(c, 0, sizeof *c);
    voice_agc_init(&c->agc);
    c->lim.gain = 1.0f;
    c->lim.top = 0.8f; /* -2 dBFS: Opus overshoots a little */
    c->gain = 1.0f;
}

size_t voice_capture_fill(voice_capture *c, const float *pcm, size_t n)
{
    size_t room = VOICE_FRAME - c->have;
    if (n > room)
        n = room;
    memcpy(c->frame + c->have, pcm, n * sizeof *pcm);
    c->have += (uint32_t)n;
    return n;
}

void voice_capture_level(voice_capture *c, float gain, int agc, int adapt)
{
    float step = (gain - c->gain) / (float)VOICE_FRAME;
    size_t i;
    voice_clean(c->frame, VOICE_FRAME);
    for (i = 0; i < VOICE_FRAME; i++)
        c->frame[i] *= c->gain + step * (float)(int)(i + 1u);
    c->gain = gain;
    voice_highpass_run(&c->hp, c->frame, VOICE_FRAME);
    voice_agc_run(&c->agc, c->frame, VOICE_FRAME, agc, adapt);
    voice_limiter_run(&c->lim, c->frame, VOICE_FRAME);
}

void voice_capture_next(voice_capture *c, int keep)
{
    c->have = 0;
    if (!keep)
        return;
    memcpy(c->kept[c->at], c->frame, sizeof c->frame);
    c->speech[c->at] = (uint8_t)(c->agc.speech != 0);
    c->at = (c->at + 1u) % VOICE_KEEP;
    if (c->nkept < VOICE_KEEP)
        c->nkept++;
}

uint32_t voice_capture_past(const voice_capture *c, uint32_t max)
{
    uint32_t n = max < c->nkept ? max : c->nkept;
    while (n > 0 && !c->speech[(c->at + VOICE_KEEP - n) % VOICE_KEEP])
        n--;
    return n;
}

const float *voice_capture_kept(const voice_capture *c, uint32_t n, uint32_t i)
{
    return c->kept[(c->at + VOICE_KEEP - n + i) % VOICE_KEEP];
}

void voice_capture_forget(voice_capture *c)
{
    c->nkept = 0;
}

void voice_capture_drop(voice_capture *c)
{
    c->nkept = c->have = 0;
    memset(c->kept, 0, sizeof c->kept);
    memset(c->frame, 0, sizeof c->frame);
}
