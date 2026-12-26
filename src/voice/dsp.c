/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/dsp.h"

#include <math.h>
#include <string.h>

float voice_peak(const float *x, size_t n)
{
    float p = 0.0f;
    size_t i;
    for (i = 0; i < n; i++) {
        float v = fabsf(x[i]);
        if (v > p)
            p = v;
    }
    return p;
}

float voice_rms(const float *x, size_t n)
{
    float s = 0.0f;
    size_t i;
    if (n == 0)
        return 0.0f;
    for (i = 0; i < n; i++)
        s += x[i] * x[i];
    return sqrtf(s / (float)n);
}

void voice_clean(float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!(x[i] > -16.0f && x[i] < 16.0f))
            x[i] = 0.0f;
}

void voice_highpass_run(voice_highpass *f, float *x, size_t n)
{
    /* Butterworth, 100 Hz at 48 kHz */
    static const float b0 = 0.99078670f, b1 = -1.98157340f, a1 = -1.98148851f, a2 = 0.98165828f;
    float z1 = f->z1, z2 = f->z2;
    size_t i;
    for (i = 0; i < n; i++) {
        float v = x[i] + 1e-15f; /* keeps denormal numbers away */
        float y = b0 * v + z1;
        z1 = b1 * v - a1 * y + z2;
        z2 = b0 * v - a2 * y;
        x[i] = y;
    }
    f->z1 = z1;
    f->z2 = z2;
}

/* ---- limiter ------------------------------------------------------------- */

#define LIMIT_SUB 120u

static float room_for(const float *x, size_t n, float top)
{
    float p = voice_peak(x, n);
    return p > top ? top / p : 1.0f;
}

/* A straight line up to top, then bent so that 1 is never passed: for a peak
 * at the very start of a block, which nobody saw coming. */
static float bend(float v, float top)
{
    float a = fabsf(v), over = a - top, room = 1.0f - top;
    if (over <= 0.0f)
        return v;
    a = top + room * over / (room + over);
    return v < 0.0f ? -a : a;
}

void voice_limiter_run(voice_limiter *l, float *x, size_t n)
{
    size_t i, j, m;
    float top = l->top, now = n > 0 ? room_for(x, n < LIMIT_SUB ? n : LIMIT_SUB, top) : 1.0f;
    for (i = 0; i < n; i += m) {
        float next = 1.0f, to, step;
        m = n - i < LIMIT_SUB ? n - i : LIMIT_SUB;
        if (i + m < n)
            next = room_for(x + i + m, n - i - m < LIMIT_SUB ? n - i - m : LIMIT_SUB, top);
        to = l->gain + (1.0f - l->gain) * (0.025f * (float)m / (float)LIMIT_SUB);
        if (to > 0.999f)
            to = 1.0f;
        if (to > now)
            to = now;
        if (to > next)
            to = next;
        if (to < 1.0f || l->gain < 1.0f) {
            step = (to - l->gain) / (float)m;
            for (j = 0; j < m; j++)
                x[i + j] = bend(x[i + j] * (l->gain + step * (float)(int)(j + 1)), top);
        }
        l->gain = to;
        now = next;
    }
}

/* ---- ears ------------------------------------------------------------------ */

#define GUARD 0.355f                 /* -9 dBFS */
#define GUARD_IN 32u                 /* samples to get down in */

void voice_guard_run(voice_guard *g, float *x, size_t n)
{
    float level = voice_rms(x, n), to = level > GUARD ? GUARD / level : 1.0f, step;
    size_t i, over = to < g->gain && n > GUARD_IN ? GUARD_IN : n;
    if (over == 0 || (to >= 1.0f && g->gain >= 1.0f))
        return;
    if (to > g->gain * 1.1f) /* back up: 40 dB a second */
        to = g->gain * 1.1f;
    step = (to - g->gain) / (float)(int)over;
    for (i = 0; i < n; i++)
        x[i] *= i < over ? g->gain + step * (float)(int)(i + 1u) : to;
    g->gain = to;
}

/* ---- automatic gain ------------------------------------------------------ */

#define AGC_TARGET 0.1f
#define AGC_MIN 0.316f
#define AGC_MAX 31.6f
#define AGC_QUIET 0.0018f        /* -55 dBFS: never speech */
#define AGC_NOISE 0.01f          /* the background is not brought over -40 dBFS */
#define AGC_UP 1.0069f           /* a frame: 3 dB a second */
#define AGC_DOWN 0.9550f         /* 20 dB a second */

void voice_agc_init(voice_agc *a)
{
    a->gain = 1.0f;
    a->power = 0.0f;
    a->floor = AGC_QUIET;
    a->speech = 0;
}

void voice_agc_run(voice_agc *a, float *x, size_t n, int on, int adapt)
{
    float level = voice_rms(x, n), want = a->gain, from = a->gain, step;
    size_t i;
    /* Down at once, up 3 dB a second: the quietest of the last seconds. */
    a->floor = level < a->floor ? level : a->floor * AGC_UP;
    if (a->floor < 1e-5f)
        a->floor = 1e-5f;
    if (a->floor > 0.03f)
        a->floor = 0.03f;
    a->speech = level > AGC_QUIET && level > 2.8f * a->floor; /* 9 dB */
    if (!on) {
        want = 1.0f;
    } else if (adapt && a->speech) {
        float p = level * level;
        if (a->power <= 0.0f)
            a->power = p;
        else
            a->power += (p - a->power) * (p > a->power ? 0.15f : 0.03f);
        want = AGC_TARGET / sqrtf(a->power);
        if (want * a->floor > AGC_NOISE)
            want = AGC_NOISE / a->floor;
        if (want > AGC_MAX)
            want = AGC_MAX;
        if (want < AGC_MIN)
            want = AGC_MIN;
    }
    if (want > a->gain * AGC_UP)
        want = a->gain * AGC_UP;
    if (want < a->gain * AGC_DOWN)
        want = a->gain * AGC_DOWN;
    step = n > 0 ? (want - from) / (float)n : 0.0f;
    for (i = 0; i < n; i++)
        x[i] *= from + step * (float)(int)(i + 1);
    a->gain = want;
}

/* ---- shorter and longer --------------------------------------------------- */

#define SEAM 240u                /* 5 ms */

/* out = a fading into b; out may be either. */
static void seam(float *out, const float *a, const float *b)
{
    size_t i;
    for (i = 0; i < SEAM; i++) {
        float w = ((float)(int)i + 0.5f) / (float)SEAM;
        out[i] = a[i] * (1.0f - w) + b[i] * w;
    }
}

void voice_drop(float *x, size_t n)
{
    seam(x, x, x + VOICE_CUT);
    memmove(x + SEAM, x + VOICE_CUT + SEAM, (n - VOICE_CUT - SEAM) * sizeof *x);
}

void voice_repeat(float *x, size_t n)
{
    float mid[SEAM];
    /* the first 10 ms, then what follows them fading into the start again */
    seam(mid, x + VOICE_CUT, x);
    memmove(x + VOICE_CUT + SEAM, x + SEAM, (n - SEAM) * sizeof *x);
    memcpy(x + VOICE_CUT, mid, sizeof mid);
}
