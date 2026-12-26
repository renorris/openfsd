/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voicewav.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"

#define OUT_RATE 48000u
#define PEAK 0.7f

static uint32_t le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | p[n];
    return v;
}

/* All channels of one moment as one sample. */
static float sample(const vwav *w, int64_t i)
{
    const uint8_t *p;
    uint32_t c;
    int32_t sum = 0;
    if (i < 0 || i >= (int64_t)w->samples)
        return 0.0f;
    p = w->pcm + (size_t)i * w->channels * 2u;
    for (c = 0; c < w->channels; c++, p += 2)
        sum += (int32_t)le(p, 2) - (p[1] >= 0x80u ? 65536 : 0);
    return (float)sum / (32768.0f * (float)w->channels);
}

static int refuse(char *why, size_t cap, const char *text)
{
    (void)snprintf(why, cap, "%s", text);
    return -1;
}

int vwav_open(vwav *w, const void *file, size_t n, char *why, size_t cap)
{
    const uint8_t *p = file, *data = NULL, *end = p + n;
    uint32_t bits = 0, format = 0, i;
    size_t bytes = 0;
    float peak = 0.0f;
    memset(w, 0, sizeof *w);
    if (n < 12u || memcmp(p, "RIFF", 4) != 0 || memcmp(p + 8, "WAVE", 4) != 0)
        return refuse(why, cap, T(adapters_voice_recording_not_wav));
    for (p += 12; (size_t)(end - p) >= 8u && data == NULL;) {
        size_t left = (size_t)(end - p) - 8u, size = le(p + 4, 4);
        if (memcmp(p, "data", 4) == 0) {
            data = p + 8;
            bytes = size < left ? size : left; /* a program that was stopped leaves a wrong size */
        } else if (size > left) {
            break;
        } else if (memcmp(p, "fmt ", 4) == 0 && size >= 16u) {
            format = le(p + 8, 2);
            w->channels = le(p + 10, 2);
            w->rate = le(p + 12, 4);
            bits = le(p + 22, 2);
            if (format == 0xfffeu && size >= 26u)
                format = le(p + 32, 2);
        }
        p += 8u + size + (size & 1u && size < left);
    }
    if (data == NULL || format == 0)
        return refuse(why, cap, T(adapters_voice_recording_damaged));
    if (format != 1u || bits != 16u || w->channels < 1u || w->channels > 2u || w->rate < 8000u || w->rate > 96000u)
        return refuse(why, cap, T(adapters_voice_recording_other_format));
    w->pcm = data;
    w->samples = (uint32_t)(bytes / (2u * w->channels));
    if (w->samples > w->rate * VWAV_SECONDS)
        return refuse(why, cap, T(adapters_voice_recording_too_long));
    for (i = 0; i < w->samples; i++) {
        float v = fabsf(sample(w, i));
        if (v > peak)
            peak = v;
    }
    if (w->samples < w->rate / 2u || peak < 0.003f)
        return refuse(why, cap, T(adapters_voice_recording_no_sound));
    w->gain = peak >= PEAK ? 1.0f : PEAK / peak < 4.0f ? PEAK / peak : 4.0f;
    w->frames = (uint32_t)(((uint64_t)w->samples * OUT_RATE + (uint64_t)w->rate * VWAV_FRAME - 1u) /
                           ((uint64_t)w->rate * VWAV_FRAME));
    return 0;
}

/* ---- to 48 kHz ----------------------------------------------------------- */

#define ZEROS 16                  /* zero crossings of the filter on each side */
#define STEPS 256                 /* of its table, for each of them */

static float kernel[ZEROS * STEPS + 2];

static void make_kernel(void)
{
    int i;
    if (kernel[0] != 0.0f)
        return;
    for (i = ZEROS * STEPS; i >= 0; i--) { /* the first one last: then the others are there */
        double x = (double)i / STEPS, pi = 3.14159265358979323846;
        double window = 0.5 + 0.5 * cos(pi * x / ZEROS);
        kernel[i] = (float)(i == 0 ? 1.0 : sin(pi * x) / (pi * x) * window);
    }
}

void vwav_frame(const vwav *w, uint32_t i, float out[VWAV_FRAME])
{
    /* the filter ends a little below half of the lower rate */
    double cut = 0.94 * (w->rate < OUT_RATE ? 1.0 : (double)OUT_RATE / w->rate), reach = ZEROS / cut;
    uint32_t k;
    make_kernel();
    for (k = 0; k < VWAV_FRAME; k++) {
        uint64_t at = (uint64_t)i * VWAV_FRAME + k;
        float v = 0.0f;
        if (w->rate == OUT_RATE) {
            v = sample(w, (int64_t)at);
        } else {
            double pos = (double)at * w->rate / OUT_RATE;
            int64_t j = (int64_t)ceil(pos - reach), last = (int64_t)floor(pos + reach);
            for (; j <= last; j++) {
                double x = fabs(pos - (double)j) * cut * STEPS;
                int t = (int)x;
                float f = (float)(x - t);
                if (t < ZEROS * STEPS)
                    v += sample(w, j) * (kernel[t] + (kernel[t + 1] - kernel[t]) * f);
            }
            v *= (float)cut;
        }
        v *= w->gain;
        out[k] = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
    }
}

int vwav_record(const vwav *w, vwav_encode encode, void *ud, vwav_recording *out)
{
    float pcm[VWAV_FRAME];
    uint32_t i;
    memset(out, 0, sizeof *out);
    out->data = malloc((size_t)w->frames * VWAV_PACKET_MAX);
    out->len = malloc((size_t)w->frames * sizeof out->len[0]);
    for (i = 0; out->data != NULL && out->len != NULL && i < w->frames; i++) {
        int n;
        vwav_frame(w, i, pcm);
        n = encode(ud, pcm, out->data + out->bytes);
        if (n < 1 || n > (int)VWAV_PACKET_MAX)
            break;
        out->len[i] = (uint16_t)n;
        out->bytes += (size_t)n;
    }
    out->npackets = i;
    if (i > 0 && i == w->frames)
        return 0;
    vwav_free(out);
    return -1;
}

void vwav_free(vwav_recording *r)
{
    free(r->data);
    free(r->len);
    memset(r, 0, sizeof *r);
}
