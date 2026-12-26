/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/mixer.h"

#include <string.h>

void voice_mixer_init(voice_mixer *m, uint32_t seed)
{
    unsigned r;
    memset(m, 0, sizeof *m);
    m->seed = seed;
    for (r = 0; r < VOICE_RADIOS; r++)
        voice_fx_init(&m->fx[r], VOICE_FX_VHF, seed + r * 2654435761u);
    m->lim[0].gain = m->lim[1].gain = 1.0f;
    m->lim[0].top = m->lim[1].top = 1.0f;
}

void voice_mixer_set(voice_mixer *m, unsigned radio, const voice_mix_radio *r)
{
    if (radio >= VOICE_RADIOS)
        return;
    if (r->rx && !m->want[radio].rx) { /* switched on: nothing of what was before */
        m->seed = m->seed * 1664525u + 1013904223u;
        voice_fx_init(&m->fx[radio], (voice_fx_mode)r->fx, m->seed);
        m->tail[radio] = 0;
    } else if (r->fx != m->want[radio].fx) {
        voice_fx_set_mode(&m->fx[radio], (voice_fx_mode)r->fx);
    }
    m->want[radio] = *r;
}

void voice_mixer_begin(voice_mixer *m, size_t n)
{
    m->n = n < VOICE_FX_BLOCK_MAX ? n : VOICE_FX_BLOCK_MAX;
    memset(m->begun, 0, sizeof m->begun);
}

static void open_radio(voice_mixer *m, unsigned radio)
{
    if (!m->begun[radio]) {
        m->begun[radio] = 1;
        voice_fx_begin(&m->fx[radio], m->n);
    }
}

void voice_mixer_add(voice_mixer *m, unsigned radio, const float *pcm, uint8_t quality, uint64_t key)
{
    if (radio >= VOICE_RADIOS || !m->want[radio].rx)
        return;
    open_radio(m, radio);
    voice_fx_add_from(&m->fx[radio], pcm, quality, 1.0f, key);
    /* after this block; without an effect one more, in which nothing is */
    m->tail[radio] = (uint32_t)m->n + (m->want[radio].fx == VOICE_FX_OFF ? VOICE_FX_BLOCK_MAX : VOICE_FX_TAIL);
}

/* Radio r's sound of this block into x, if it has any. */
static int render(voice_mixer *m, unsigned r, float *x)
{
    const voice_mix_radio *w = &m->want[r];
    if (m->tail[r] > 0 || (w->fx == VOICE_FX_HF && (w->rx || m->gain[r] > 0.0f))) /* HF: its noise */
        open_radio(m, r);
    m->tail[r] = m->tail[r] < m->n ? 0 : m->tail[r] - (uint32_t)m->n;
    if (!m->begun[r])
        return 0;
    voice_fx_end(&m->fx[r], x);
    return 1;
}

static void ramp(float *x, size_t n, float from, float to)
{
    float step = (to - from) / (float)n;
    size_t i;
    for (i = 0; i < n; i++)
        x[i] *= from + step * (float)(int)(i + 1u);
}

int voice_mixer_radio(voice_mixer *m, unsigned radio, float *out)
{
    const voice_mix_radio *w;
    int on, more;
    if (radio >= VOICE_RADIOS || m->n == 0)
        return VOICE_MIX_SHUT;
    w = &m->want[radio];
    on = w->rx != 0;
    if (!on)
        m->tail[radio] = 0;
    if (m->open[radio]) /* at least a last one */
        open_radio(m, radio);
    m->gain[radio] = on ? 1.0f : 0.0f;
    if (!render(m, radio, out))
        return VOICE_MIX_SHUT;
    if (!on)
        ramp(out, m->n, 1.0f, 0.0f);
    more = on && (m->tail[radio] > 0 || w->fx == VOICE_FX_HF);
    m->open[radio] = (uint8_t)more;
    return more ? VOICE_MIX_OPEN : VOICE_MIX_LAST;
}

static void finish(voice_limiter *l, float *x, size_t n, float gain)
{
    size_t i;
    if (gain < 1.0f || gain > 1.0f)
        for (i = 0; i < n; i++)
            x[i] *= gain;
    voice_limiter_run(l, x, n);
}

void voice_mixer_end(voice_mixer *m, const float *side, float headset_gain, float speaker_gain,
                     float *headset, float *speaker)
{
    float x[VOICE_FX_BLOCK_MAX];
    size_t i, n = m->n;
    unsigned r;
    if (n == 0)
        return;
    memset(headset, 0, n * sizeof *headset);
    memset(speaker, 0, n * sizeof *speaker);
    for (r = 0; r < VOICE_RADIOS; r++) {
        const voice_mix_radio *w = &m->want[r];
        float to = w->rx && !w->muted ? w->gain : 0.0f, step, *out;
        if (m->speaker[r] != w->speaker) {
            if (m->gain[r] > 0.0f)
                to = 0.0f;               /* leave one before going to the other */
            else
                m->speaker[r] = w->speaker;
        }
        if (!render(m, r, x)) {
            m->gain[r] = to;
            continue;
        }
        out = m->speaker[r] ? speaker : headset;
        step = (to - m->gain[r]) / (float)n;
        for (i = 0; i < n; i++)
            out[i] += x[i] * (m->gain[r] + step * (float)(int)(i + 1u));
        m->gain[r] = to;
    }
    if (side != NULL)
        for (i = 0; i < n; i++)
            headset[i] += side[i];
    finish(&m->lim[0], headset, n, headset_gain);
    finish(&m->lim[1], speaker, n, speaker_gain);
}
