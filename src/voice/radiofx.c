/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Two receivers, computed at 12 kHz on complex samples (the signal around the
 * centre of the channel):
 *
 *   station: 350..2500 Hz -> compressor, 85 % clipper -> carrier, or one side band
 *   all stations + noise of constant power -> channel filter -> gain control
 *       AM:  envelope -> 350..2500 Hz
 *       SSB: mixed down by an oscillator that is a few Hz off
 *   -> squelch -> limiter
 *
 * A carrier's amplitude is set so that speech comes out with the ratio to the
 * noise that the server gave. The rest follows and is nowhere added as an
 * effect: noise that rises as the signal falls, because the gain control
 * holds the carrier; noise that breaks through where a weak carrier is
 * modulated down to nothing; the beat and the garbled speech of two carriers;
 * the click when a carrier goes, and the burst of noise until the squelch
 * shuts.
 *
 * AM, after ETSI EN 300 676-1 V1.5.2 for 8.33 kHz equipment: audio 350 to
 * 2500 Hz (7.4.4.3, 8.3), modulation 85 % (7.3), channel at least +-2.8 kHz
 * (8.5), gain control up in 40 ms and down in 50 (8.14). Carriers are within
 * 5 ppm, the tolerance of an aircraft's transmitter (ICAO Annex 10 III).
 * SSB: 300 to 2700 Hz (Annex 10 III, 2.4.1.5.1); two paths 0.5 to 2 ms apart
 * that turn against each other at 0.1 to 1 Hz (ITU-R F.1487, quiet to
 * disturbed). */
#include "voice/radiofx.h"

#include <math.h>
#include <string.h>

#define DOWN 4u             /* 48 to 12 kHz */
#define TAPS 32u
#define N12 (VOICE_FX_BLOCK_MAX / DOWN)
#define RATE12 12000.0f
#define SUB 30u             /* 2.5 ms: levels are worked out this often */

#define PI2 6.28318531f
#define BELL 2.6428e-5f     /* sqrt(3) / 65536: see bell() */
#define IN_MAX 4.0f         /* input and gain are held within this */
#define TINY 1e-12f         /* keeps filters away from denormal numbers; never heard */

#define SPEECH 0.212f       /* RMS modulation that the byte's ratio refers to: 30 %, the normal test
                             * signal (6.1.3), and what speech has once it is compressed */
#define COMP_LEVEL 0.35f    /* where the compressor holds a steady sound; speech with its gaps is 4 dB lower */
#define DEPTH 0.85f         /* the peaks */
#define COMP_MAX 11.0f      /* reaches down to -30 dBFS */
#define OUT 0.32f           /* full modulation; speech is then at -23 dBFS */

#define MUTE 192u           /* 4 ms until the squelch opens: the filters settle */
#define GATE_STEP (1.0f / 240.0f) /* 5 ms */
#define TAIL_HELD (VOICE_FX_TAIL - 240u)

#define AM_TOLERANCE 640.0f /* Hz: 5 ppm of 127 MHz */
#define KEYING 24u          /* 2 ms for a carrier to go */

#define SSB_CENTRE 1500.0f  /* the band is 300 to 2700 Hz */
#define SSB_MISTUNED 20.0f  /* Hz, at most */
#define SSB_FLOOR 6.6f      /* where the gain control ends: noise alone is 12 dB below speech */

/* Low pass for 48 <-> 12 kHz: flat to 3 kHz, 61 dB down from 9 kHz. The
 * second half mirrors the first. */
static const float k_taps[TAPS / 2] = {
    -0.00012230f, -0.00077353f, -0.00155555f, -0.00113627f, 0.00184595f, 0.00683802f, 0.01006153f, 0.00594392f,
    -0.00828846f, -0.02750457f, -0.03760415f, -0.02143522f, 0.03025100f, 0.10954170f, 0.19107112f, 0.24286682f};

/* ---- small mathematics --------------------------------------------------- */

/* A step of m samples towards a target, with a time constant of t samples. */
static float part(size_t m, float t)
{
    return (float)m / ((float)m + t);
}

/* Any float to one that can be worked with. */
static float tame(float x)
{
    if (x > IN_MAX)
        return IN_MAX;
    if (x < -IN_MAX)
        return -IN_MAX;
    return x == x ? x : 0.0f;
}

/* Series, exact to a float up to 1.8 rad, so that every platform makes the
 * same sound. */
static void sin_cos(float w, float *s, float *c)
{
    float q = w * w;
    *s = w * (1.0f - q / 6.0f * (1.0f - q / 20.0f * (1.0f - q / 42.0f * (1.0f - q / 72.0f *
         (1.0f - q / 110.0f * (1.0f - q / 156.0f))))));
    *c = 1.0f - q / 2.0f * (1.0f - q / 12.0f * (1.0f - q / 30.0f * (1.0f - q / 56.0f *
         (1.0f - q / 90.0f * (1.0f - q / 132.0f * (1.0f - q / 182.0f))))));
}

/* dB (0..80) to a factor of amplitude. */
static float factor(float db)
{
    float x = db * 0.166096405f, f, y; /* log2(10) / 20 */
    int i = (int)x;
    f = (x - (float)i) * 0.693147181f;
    y = 1.0f + f * (1.0f + f / 2.0f * (1.0f + f / 3.0f * (1.0f + f / 4.0f * (1.0f + f / 5.0f *
        (1.0f + f / 6.0f * (1.0f + f / 7.0f))))));
    for (; i > 0; i--)
        y *= 2.0f;
    return y;
}

static float snr_of(uint8_t quality)
{
    return VOICE_FX_SNR_EDGE + (float)(quality - VOICE_FX_Q_EDGE) *
           ((VOICE_FX_SNR_CLEAN - VOICE_FX_SNR_EDGE) / (float)(255u - VOICE_FX_Q_EDGE));
}

static float unit(uint32_t *rng) /* 0..1 */
{
    *rng = *rng * 1664525u + 1013904223u;
    return (float)(*rng >> 8) * (1.0f / 16777216.0f);
}

static float spread(uint32_t *rng) /* -1..1, nearly normal with a deviation of 1/3 */
{
    float a = unit(rng), b = unit(rng);
    return (a + b + unit(rng)) * (2.0f / 3.0f) - 1.0f;
}

/* Seeds and keys that are close give numbers that are not. */
static uint32_t scatter(uint32_t x)
{
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return x ^ (x >> 16);
}

/* Keeps an oscillator's amplitude at 1 against rounding. */
static void trim(float *re, float *im)
{
    float g = 1.5f - 0.5f * (*re * *re + *im * *im);
    *re *= g;
    *im *= g;
}

/* ---- filters -------------------------------------------------------------- */

typedef enum { LOW_PASS, HIGH_PASS } shape;

static void design(voice_biquad *f, shape kind, float hz, float q)
{
    float s, c, alpha, a0, edge;
    sin_cos(PI2 * hz / RATE12, &s, &c);
    alpha = s / (2.0f * q);
    a0 = 1.0f + alpha;
    edge = kind == LOW_PASS ? 1.0f - c : 1.0f + c;
    f->b0 = f->b2 = edge / 2.0f / a0;
    f->b1 = (kind == LOW_PASS ? edge : -edge) / a0;
    f->a1 = -2.0f * c / a0;
    f->a2 = (1.0f - alpha) / a0;
    f->z1 = f->z2 = 0.0f;
}

/* Butterworth, sixth and fourth order. */
static void low_pass6(voice_biquad *f, float hz)
{
    design(&f[0], LOW_PASS, hz, 0.5176f);
    design(&f[1], LOW_PASS, hz, 0.7071f);
    design(&f[2], LOW_PASS, hz, 1.9319f);
}

static void high_pass4(voice_biquad *f, float hz)
{
    design(&f[0], HIGH_PASS, hz, 0.5412f);
    design(&f[1], HIGH_PASS, hz, 1.3066f);
}

static void clear(voice_biquad *f, size_t filters)
{
    for (; filters > 0; filters--, f++)
        f->z1 = f->z2 = 0.0f;
}

static float pass(voice_biquad *f, float x)
{
    float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

/* Several filters one after another, sample by sample: the processor
 * overlaps the filters, which it cannot do with the samples of one. The
 * copies let the compiler keep them in registers. */
static void filter_tx(voice_biquad *f, float *x, size_t n)
{
    voice_biquad a = f[0], b = f[1];
    size_t i;
    for (i = 0; i < n; i++)
        x[i] = pass(&b, pass(&a, x[i]));
    f[0] = a;
    f[1] = b;
}

static void filter_af(voice_biquad *f, float *x, size_t n)
{
    voice_biquad a = f[0], b = f[1], c = f[2], d = f[3], e = f[4];
    size_t i;
    for (i = 0; i < n; i++)
        x[i] = pass(&e, pass(&d, pass(&c, pass(&b, pass(&a, x[i])))));
    f[0] = a;
    f[1] = b;
    f[2] = c;
    f[3] = d;
    f[4] = e;
}

static void filter_rf(voice_biquad f[2][3], float *re, float *im, size_t n)
{
    voice_biquad a = f[0][0], b = f[0][1], c = f[0][2], d = f[1][0], e = f[1][1], g = f[1][2];
    size_t i;
    for (i = 0; i < n; i++) {
        re[i] = pass(&c, pass(&b, pass(&a, re[i])));
        im[i] = pass(&g, pass(&e, pass(&d, im[i])));
    }
    f[0][0] = a;
    f[0][1] = b;
    f[0][2] = c;
    f[1][0] = d;
    f[1][1] = e;
    f[1][2] = g;
}

/* What the receiver's filters leave of white noise of power 1. */
static float noise_passed(voice_fx *fx)
{
    float x[SUB], none[SUB], sum = 0.0f;
    size_t i, j;
    for (i = 0; i < 16; i++) { /* 40 ms: long gone by then */
        memset(x, 0, sizeof x);
        memset(none, 0, sizeof none);
        if (i == 0)
            x[0] = 1.0f;
        filter_rf(fx->rf, x, none, SUB);
        if (fx->mode == VOICE_FX_VHF)
            filter_af(fx->af, x, SUB);
        for (j = 0; j < SUB; j++)
            sum += x[j] * x[j];
    }
    return sum; /* tune() clears the filters */
}

/* ---- state ---------------------------------------------------------------- */

/* Back to a receiver from which nothing is heard. */
static void hush(voice_fx *fx)
{
    clear(fx->rf[0], 3);
    clear(fx->rf[1], 3);
    clear(fx->af, 5);
    memset(fx->slot, 0, sizeof fx->slot);
    memset(fx->past, 0, sizeof fx->past);
    fx->tail_left = 0;
    fx->mute_left = MUTE;
    fx->was_open = 0;
    fx->level = fx->level_min;
    fx->gain = 0.0f;
    fx->crash = 0.0f;
    fx->strokes = 0;
    fx->gate = fx->mode == VOICE_FX_OFF ? 1.0f : 0.0f;
    fx->fresh = 1;
}

static void tune(voice_fx *fx)
{
    float passed;
    if (fx->mode == VOICE_FX_VHF) {
        low_pass6(fx->rf[0], 3100.0f);
        memcpy(fx->rf[1], fx->rf[0], sizeof fx->rf[1]);
        high_pass4(fx->af, 280.0f);
        low_pass6(fx->af + 2, 2700.0f);
        passed = noise_passed(fx);
        fx->per_snr = sqrtf(passed) / SPEECH;
        fx->level_min = 0.1f; /* there is always more noise than that */
    } else {
        low_pass6(fx->rf[0], 2700.0f - SSB_CENTRE);
        memcpy(fx->rf[1], fx->rf[0], sizeof fx->rf[1]);
        passed = noise_passed(fx);
        high_pass4(fx->af, 200.0f); /* the channel filter has made the band: this only rounds off */
        low_pass6(fx->af + 2, 3200.0f);
        fx->per_snr = 2.0f * sqrtf(passed) / SPEECH; /* half of a signal is in one side band */
        fx->level_min = SSB_FLOOR * sqrtf(2.0f * passed);
        sin_cos(PI2 * SSB_CENTRE / RATE12, &fx->mix_sin, &fx->mix_cos);
        fx->mix_re = 1.0f;
        fx->mix_im = 0.0f;
    }
    hush(fx);
}

static uint8_t known(voice_fx_mode mode)
{
    return mode == VOICE_FX_VHF || mode == VOICE_FX_HF || mode == VOICE_FX_HF_SQUELCH ? (uint8_t)mode
                                                                                     : (uint8_t)VOICE_FX_OFF;
}

void voice_fx_init(voice_fx *fx, voice_fx_mode mode, uint32_t seed)
{
    uint32_t i;
    memset(fx, 0, sizeof *fx);
    fx->rng = scatter(seed + 0x9e3779b9u);
    for (i = 0; i < 4; i++)
        fx->noise[i] = scatter(fx->rng + i * 0x9e3779b9u) | 1u; /* never 0 */
    fx->mode = fx->next = known(mode);
    fx->volume = fx->volume_to = 1.0f;
    fx->crash_gap = (uint32_t)(RATE12 * (0.5f + 3.0f * unit(&fx->rng)));
    tune(fx);
}

void voice_fx_set_mode(voice_fx *fx, voice_fx_mode mode)
{
    fx->next = known(mode);
}

static int squelched(const voice_fx *fx)
{
    return fx->mode == VOICE_FX_VHF || fx->mode == VOICE_FX_HF_SQUELCH;
}

void voice_fx_begin(voice_fx *fx, size_t n)
{
    size_t i;
    fx->n = n < VOICE_FX_BLOCK_MAX ? n : VOICE_FX_BLOCK_MAX;
    if (fx->next != fx->mode && (fx->gate <= 0.0f || (fx->mode == VOICE_FX_OFF && !fx->was_open))) {
        int silent = !fx->was_open; /* no speech to fade in */
        fx->mode = fx->next;
        tune(fx);
        if (!silent)
            fx->gate = 0.0f;
    }
    fx->n12 = (fx->phase + fx->n) / DOWN;
    fx->stations = fx->best = 0;
    for (i = 0; i < VOICE_FX_SLOTS; i++)
        fx->slot[i].used = 0;
    if (fx->mode == VOICE_FX_OFF) {
        memset(fx->mix, 0, fx->n * sizeof fx->mix[0]);
    } else {
        memset(fx->mix, 0, fx->n12 * sizeof fx->mix[0]);
        memset(fx->mix + N12, 0, fx->n12 * sizeof fx->mix[0]);
    }
}

/* ---- transmitters ----------------------------------------------------------- */

static voice_fx_slot *slot_for(voice_fx *fx, uint8_t quality, uint64_t station)
{
    voice_fx_slot *near = NULL, *empty = NULL;
    int gap = 256;
    size_t i;
    for (i = 0; i < VOICE_FX_SLOTS; i++) {
        voice_fx_slot *s = &fx->slot[i];
        int d = station != 0 ? 0 : s->quality > quality ? s->quality - quality : quality - s->quality;
        if (s->live && !s->used && s->station == station && d < gap) {
            near = s;
            gap = d;
        } else if (!s->live && empty == NULL) {
            empty = s;
        }
    }
    return near != NULL ? near : empty;
}

/* A transmitter that was not there before: its own small faults, and the way
 * to this listener. The faults of a station with a key come from the key
 * alone. The rest is drawn from the noise of the moment and the key, which is
 * the same in whatever order the stations of a block come. */
static void key(voice_fx *fx, voice_fx_slot *s, float snr, uint64_t station)
{
    uint32_t radio = scatter(scatter((uint32_t)station + 0x9e3779b9u) ^ (uint32_t)(station >> 32));
    uint32_t moment = scatter(radio ^ fx->noise[0]);
    uint32_t *own = station != 0 ? &radio : &fx->rng, *way = station != 0 ? &moment : &fx->rng;
    float hz;
    memset(s, 0, sizeof *s);
    s->snr = snr;
    if (fx->mode == VOICE_FX_VHF) {
        hz = AM_TOLERANCE * spread(own);
    } else {
        float g = 0.35f + 0.55f * unit(way); /* the second path */
        hz = SSB_MISTUNED * spread(own) - SSB_CENTRE;
        sin_cos(3.14159265f * (unit(way) - 0.5f), &s->path_im, &s->path_re);
        s->path_re *= g;
        s->path_im *= g;
        s->path_turn = 0.9f * unit(way);
        s->path_turn = PI2 * (0.1f + s->path_turn * unit(way)); /* 0.1 to 1 Hz */
        s->path_delay = 6u + (uint32_t)(18.0f * unit(way));     /* 0.5 to 2 ms */
    }
    sin_cos(3.14159265f * (unit(way) - 0.5f), &s->im, &s->re);
    sin_cos(PI2 * hz / RATE12, &s->turn_im, &s->turn_re);
    design(&s->tx[0], LOW_PASS, 2700.0f, 0.7071f);
    design(&s->tx[1], HIGH_PASS, 250.0f, 0.7071f);
}

/* 48 kHz to 12; returns nothing before the first full step. */
static void resample_down(const voice_fx *fx, voice_fx_slot *s, const float *pcm, float *x)
{
    float in[TAPS + VOICE_FX_BLOCK_MAX];
    size_t i, k, n = fx->n;
    memcpy(in, s->in, sizeof s->in);
    for (i = 0; i < n; i++)
        in[TAPS + i] = tame(pcm[i]) + TINY;
    for (i = 0; i < fx->n12; i++) {
        const float *p = in + (i + 1) * DOWN - fx->phase; /* its 32 samples */
        float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
        for (k = 0; k < TAPS / 2; k += 4) {
            a += k_taps[k] * (p[k] + p[TAPS - 1 - k]);
            b += k_taps[k + 1] * (p[k + 1] + p[TAPS - 2 - k]);
            c += k_taps[k + 2] * (p[k + 2] + p[TAPS - 3 - k]);
            d += k_taps[k + 3] * (p[k + 3] + p[TAPS - 4 - k]);
        }
        x[i] = a + b + c + d;
    }
    memcpy(s->in, in + n, sizeof s->in);
}

/* The speech processor of a transmitter: the same loudness for everybody,
 * and peaks cut at full modulation. */
static void modulate(voice_fx_slot *s, float *x, size_t n, int fresh)
{
    size_t i, j, m;
    filter_tx(s->tx, x, n);
    for (i = 0; i < n; i += m) {
        float power = 0.0f, comp, step;
        m = n - i < SUB ? n - i : SUB;
        for (j = 0; j < m; j++)
            power += x[i + j] * x[i + j];
        power /= (float)m;
        if (fresh && i == 0)
            s->power = power;
        else /* 5 ms up, 60 ms down */
            s->power += (power - s->power) * part(m, power > s->power ? 60.0f : 720.0f);
        comp = COMP_LEVEL / sqrtf(s->power + 1e-9f);
        if (comp > COMP_MAX)
            comp = COMP_MAX;
        if (fresh && i == 0)
            s->comp = comp;
        step = (comp - s->comp) / (float)m;
        for (j = 0; j < m; j++) {
            float v = x[i + j] * (s->comp + step * (float)(int)j);
            v = v > DEPTH ? DEPTH : v;
            x[i + j] = v < -DEPTH ? -DEPTH : v;
        }
        s->comp = comp;
    }
}

/* AM: the carrier goes up and down with the speech. */
static void send_am(voice_fx *fx, voice_fx_slot *s, const float *x, float amp0, float step)
{
    float *re = fx->mix, *im = fx->mix + N12, c = s->re, d = s->im;
    size_t i;
    for (i = 0; i < fx->n12; i++) {
        float a = (amp0 + step * (float)(int)i) * (1.0f + x[i]);
        float t = c * s->turn_re - d * s->turn_im;
        re[i] += a * c;
        im[i] += a * d;
        d = c * s->turn_im + d * s->turn_re;
        c = t;
    }
    s->re = c;
    s->im = d;
    trim(&s->re, &s->im);
}

/* SSB: speech moved down so that the side band lies around 0. It comes over
 * two paths; where they differ by half a wave a part of the band is gone,
 * and that part wanders. */
static void send_ssb(voice_fx *fx, voice_fx_slot *s, const float *x, float amp0, float step)
{
    float *re = fx->mix, *im = fx->mix + N12, c = s->re, d = s->im;
    float all[24 + N12], sn, cs, p = s->path_re, q = s->path_im, p1, q1, level;
    size_t i, n = fx->n12;
    memcpy(all, s->past, sizeof s->past);
    memcpy(all + 24, x, n * sizeof *x);
    memcpy(s->past, all + n, sizeof s->past);
    sin_cos(s->path_turn * (float)n / RATE12, &sn, &cs);
    p1 = p * cs - q * sn;
    q1 = p * sn + q * cs;
    level = 1.0f / sqrtf(1.0f + p * p + q * q); /* the same power on average */
    amp0 *= level;
    step *= level;
    p1 = (p1 - p) / (float)n;
    q1 = (q1 - q) / (float)n;
    for (i = 0; i < n; i++) {
        float a = amp0 + step * (float)(int)i, late = a * all[24 + i - s->path_delay];
        float u = a * all[24 + i] + (p + p1 * (float)(int)i) * late;
        float v = (q + q1 * (float)(int)i) * late;
        float t = c * s->turn_re - d * s->turn_im;
        re[i] += u * c - v * d;
        im[i] += u * d + v * c;
        d = c * s->turn_im + d * s->turn_re;
        c = t;
    }
    s->path_re = p + p1 * (float)n;
    s->path_im = q + q1 * (float)n;
    s->re = c;
    s->im = d;
    trim(&s->re, &s->im);
}

static void add_clear(voice_fx *fx, voice_fx_slot *s, const float *pcm, float gain)
{
    float g = s->live ? s->amp : gain, to, step;
    size_t i;
    to = g + (gain - g) * part(fx->n, 1440.0f);
    step = (to - g) / (float)fx->n;
    for (i = 0; i < fx->n; i++)
        fx->mix[i] += tame(pcm[i]) * (g + step * (float)(int)i);
    s->amp = to;
}

void voice_fx_add_from(voice_fx *fx, const float *pcm, uint8_t quality, float gain, uint64_t station)
{
    voice_fx_slot extra, *s;
    float x[N12 + 1], snr, amp0, amp;
    int fresh;
    if (quality == 0 || fx->n == 0)
        return;
    if (quality < VOICE_FX_Q_EDGE)
        quality = VOICE_FX_Q_EDGE;
    gain = tame(gain);
    gain = gain > 0.0f ? gain : 0.0f;
    s = slot_for(fx, quality, station);
    if (fx->mode == VOICE_FX_OFF) {
        if (s == NULL) { /* a crowd: this one does without gliding */
            s = &extra;
            s->live = 0;
        }
        add_clear(fx, s, pcm, gain);
    } else {
        if (s == NULL || gain <= 0.0f)
            return;
        snr = snr_of(quality);
        fresh = !s->live;
        if (fresh)
            key(fx, s, snr, station);
        else
            s->snr += (snr - s->snr) * part(fx->n, 2400.0f);
        amp = fx->per_snr * factor(s->snr);
        amp0 = fresh && fx->fresh ? amp : s->amp;
        resample_down(fx, s, pcm, x);
        if (fx->n12 > 0) {
            float step = (amp - amp0) / (float)fx->n12;
            modulate(s, x, fx->n12, fresh);
            if (fx->mode == VOICE_FX_VHF)
                send_am(fx, s, x, amp0, step);
            else
                send_ssb(fx, s, x, amp0, step);
            s->amp = amp;
        }
        if (quality > fx->best || (quality == fx->best && gain > fx->volume_to))
            fx->volume_to = gain;
    }
    if (quality > fx->best)
        fx->best = quality;
    s->station = station;
    s->quality = quality;
    s->live = s->used = 1;
    if (fx->stations < 255)
        fx->stations++;
}

void voice_fx_add(voice_fx *fx, const float *pcm, uint8_t quality, float gain)
{
    voice_fx_add_from(fx, pcm, quality, gain, 0);
}

/* ---- receiver ----------------------------------------------------------------- */

/* Carriers of stations that have stopped. */
static void unkey(voice_fx *fx)
{
    size_t i, k, n = fx->n12 < KEYING ? fx->n12 : KEYING;
    for (k = 0; k < VOICE_FX_SLOTS; k++) {
        voice_fx_slot *s = &fx->slot[k];
        if (s->used || !s->live)
            continue;
        s->live = 0;
        if (fx->mode != VOICE_FX_VHF)
            continue;
        for (i = 0; i < n; i++) {
            float a = s->amp * (1.0f - (float)(int)i / (float)KEYING);
            float t = s->re * s->turn_re - s->im * s->turn_im;
            fx->mix[i] += a * s->re;
            fx->mix[N12 + i] += a * s->im;
            s->im = s->re * s->turn_im + s->im * s->turn_re;
            s->re = t;
        }
    }
}

/* Lightning somewhere in the world: every few seconds a handful of strokes,
 * each dying away in 10 to 40 ms, 12 to 30 dB over the noise. */
static float crash_now(voice_fx *fx, size_t n)
{
    fx->crash *= 1.0f - part(n, fx->crash_decay);
    if (fx->crash < 1e-3f)
        fx->crash = 0.0f;
    if (fx->crash_gap > n) {
        fx->crash_gap -= (uint32_t)n;
        return fx->crash;
    }
    if (fx->strokes == 0)
        fx->strokes = 2u + (uint32_t)(5.0f * unit(&fx->rng));
    fx->strokes--;
    fx->crash = factor(12.0f + 18.0f * unit(&fx->rng) * unit(&fx->rng));
    fx->crash_decay = RATE12 * (0.010f + 0.030f * unit(&fx->rng));
    fx->crash_gap = (uint32_t)(RATE12 * (fx->strokes > 0 ? 0.015f + 0.070f * unit(&fx->rng)
                                                         : 0.8f + 6.0f * unit(&fx->rng)));
    return fx->crash;
}

/* Four random numbers of 16 bits: nearly normal, with a deviation of
 * 65536 / sqrt(3). */
static float bell(uint32_t a, uint32_t b)
{
    return (float)((int32_t)((a & 0xffffu) + (a >> 16) + (b & 0xffffu) + (b >> 16)) - 131070);
}

/* Noise of power 1 in each part, whatever the signal is. */
static void add_noise(voice_fx *fx)
{
    float *re = fx->mix, *im = fx->mix + N12, level = 1.0f + fx->crash;
    uint32_t r[4];
    size_t i, j, k, m;
    memcpy(r, fx->noise, sizeof r);
    for (i = 0; i < fx->n12; i += m) {
        float to, g, step;
        m = fx->n12 - i < SUB ? fx->n12 - i : SUB;
        to = fx->mode == VOICE_FX_VHF ? 1.0f : 1.0f + crash_now(fx, m);
        g = level * BELL;
        step = (to * BELL - g) / (float)m;
        for (j = 0; j < m; j++) {
            float v = g + step * (float)(int)j;
            for (k = 0; k < 4; k++) {
                r[k] ^= r[k] << 13;
                r[k] ^= r[k] >> 17;
                r[k] ^= r[k] << 5;
            }
            re[i + j] += v * bell(r[0], r[1]);
            im[i + j] += v * bell(r[2], r[3]);
        }
        level = to;
    }
    memcpy(fx->noise, r, sizeof r);
}

/* The envelope over its own mean: 1 is the carrier, the rest is sound. */
static void detect_am(voice_fx *fx, float *y)
{
    const float *re = fx->mix, *im = fx->mix + N12;
    size_t i, j, m, n = fx->n12;
    for (i = 0; i < n; i += m) {
        float mean = 0.0f, g0, step;
        m = n - i < SUB ? n - i : SUB;
        for (j = i; j < i + m; j++) {
            y[j] = sqrtf(re[j] * re[j] + im[j] * im[j]);
            mean += y[j];
        }
        mean /= (float)m;
        if (fx->fresh) /* still catching up as the squelch opens */
            fx->level = 0.5f * mean + fx->level_min;
        fx->fresh = 0;
        g0 = 1.0f / fx->level;
        /* 15 ms; after a carrier has gone, 7 */
        fx->level += (mean - fx->level) * part(m, mean < 0.5f * fx->level ? 84.0f : 180.0f);
        step = (1.0f / fx->level - g0) / (float)m;
        for (j = 0; j < m; j++)
            y[i + j] = y[i + j] * (g0 + step * (float)(int)j) - 1.0f;
    }
    filter_af(fx->af, y, n);
}

/* No carrier to hold on to: the gain follows the speech, down at once and up
 * slowly, so that the noise comes up between words. */
static void detect_ssb(voice_fx *fx, float *y)
{
    const float *re = fx->mix, *im = fx->mix + N12;
    float level[N12 / SUB], c = fx->mix_re, d = fx->mix_im, g0, g1, step;
    size_t i, j, k, m, n = fx->n12;
    if (n == 0)
        return;
    for (i = 0, k = 0; i < n; i += m, k++) {
        float now = 0.0f;
        m = n - i < SUB ? n - i : SUB;
        for (j = i; j < i + m; j++)
            now += re[j] * re[j] + im[j] * im[j];
        now = sqrtf(now / (float)m);
        if (now < fx->level_min)
            now = fx->level_min;
        if (fx->fresh || now > fx->level)
            fx->level = now;
        else
            fx->level += (now - fx->level) * part(m, 3600.0f); /* 0.3 s */
        fx->fresh = 0;
        level[k] = fx->level;
    }
    g0 = fx->gain > 0.0f ? fx->gain : 0.5f / level[0];
    for (i = 0, k = 0; i < n; i += m, k++) {
        m = n - i < SUB ? n - i : SUB;
        g1 = level[k]; /* down before the loud part begins, where that is known */
        if (i + m < n && level[k + 1] > g1)
            g1 = level[k + 1];
        g1 = 0.5f / g1;
        step = (g1 - g0) / (float)m;
        for (j = 0; j < m; j++) {
            float t = c * fx->mix_cos - d * fx->mix_sin;
            y[i + j] = (re[i + j] * c - im[i + j] * d) * (g0 + step * (float)(int)j);
            d = c * fx->mix_sin + d * fx->mix_cos;
            c = t;
        }
        g0 = g1;
    }
    fx->gain = g0;
    trim(&c, &d);
    fx->mix_re = c;
    fx->mix_im = d;
    filter_af(fx->af, y, n);
}

/* 12 kHz to 48, with the volume. */
static void resample_up(voice_fx *fx, const float *y, float *out, size_t n)
{
    float all[8 + N12], h[DOWN][8];
    float v = fx->volume, step;
    size_t i, k, at = fx->phase;
    memcpy(all, fx->past, sizeof fx->past);
    memcpy(all + 8, y, fx->n12 * sizeof *y);
    memcpy(fx->past, all + fx->n12, sizeof fx->past);
    for (i = 0; i < DOWN; i++) /* newest sample last */
        for (k = 0; k < 8; k++) {
            size_t t = i + DOWN * (7 - k);
            h[i][k] = OUT * (float)DOWN * k_taps[t < TAPS / 2 ? t : TAPS - 1 - t];
        }
    fx->volume += (fx->volume_to - v) * part(n, 1440.0f);
    step = (fx->volume - v) / (float)n;
    for (i = 0; i < n; i++) {
        const float *p, *q;
        at++;
        p = all + at / DOWN;
        q = h[at % DOWN];
        out[i] = (v + step * (float)(int)i) *
                 ((p[0] * q[0] + p[1] * q[1] + p[2] * q[2] + p[3] * q[3]) +
                  (p[4] * q[4] + p[5] * q[5] + p[6] * q[6] + p[7] * q[7]));
    }
    fx->phase = (uint8_t)(at % DOWN);
}

static void ramp(voice_fx *fx, float *x, size_t n, float step)
{
    float g = fx->gate;
    size_t i;
    if (step > 0.0f && g >= 1.0f)
        return;
    for (i = 0; i < n; i++) {
        g += step;
        g = g > 1.0f ? 1.0f : g;
        g = g < 1e-4f ? 0.0f : g; /* what rounding leaves of the last step is nothing: the gate is shut */
        x[i] *= g;
    }
    fx->gate = g;
}

static void gate(voice_fx *fx, float *x, size_t n)
{
    size_t held = n, mute = 0;
    if (fx->next != fx->mode) { /* down to nothing within this block, or in 5 ms */
        ramp(fx, x, n, n > 240u ? -1.0f / (float)n : -GATE_STEP);
        if (n > 240u)
            fx->gate = 0.0f;
        return;
    }
    if (fx->mode != VOICE_FX_OFF && fx->mute_left > 0) {
        mute = fx->mute_left < n ? fx->mute_left : n;
        fx->mute_left -= (uint32_t)mute;
        memset(x, 0, mute * sizeof *x);
    }
    if (squelched(fx) && fx->stations == 0) {
        held = fx->tail_left < n ? fx->tail_left : n;
        fx->tail_left -= (uint32_t)held;
    }
    if (held > mute)
        ramp(fx, x + mute, held - mute, GATE_STEP);
    ramp(fx, x + held, n - held, -GATE_STEP);
}

/* Straight up to 0.75, then bending towards 1 and never over it. */
static void limit(float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        float a = fabsf(x[i]), u = a > 0.75f ? (a - 0.75f) * 4.0f : 0.0f;
        float y = 0.75f + 0.25f * (u / (1.0f + u));
        y = a > 0.75f ? y : a;
        x[i] = x[i] < 0.0f ? -y : y;
    }
}

void voice_fx_end(voice_fx *fx, float *out)
{
    size_t n = fx->n, i;
    int open = fx->stations > 0;
    if (n == 0)
        return;
    fx->n = 0; /* until the next voice_fx_begin */
    if (squelched(fx)) {
        if (open) {
            fx->tail_left = TAIL_HELD;
        } else if (fx->gate <= 0.0f && fx->tail_left == 0) {
            memset(out, 0, n * sizeof *out);
            fx->was_open = 0;
            return;
        }
    }
    if (fx->mode == VOICE_FX_OFF) {
        for (i = 0; i < VOICE_FX_SLOTS; i++)
            fx->slot[i].live = fx->slot[i].used;
        memcpy(out, fx->mix, n * sizeof *out);
    } else {
        float y[N12 + 1];
        if (fx->fresh && open)
            fx->volume = fx->volume_to;
        unkey(fx);
        add_noise(fx);
        filter_rf(fx->rf, fx->mix, fx->mix + N12, fx->n12);
        if (fx->mode == VOICE_FX_VHF)
            detect_am(fx, y);
        else
            detect_ssb(fx, y);
        resample_up(fx, y, out, n);
    }
    gate(fx, out, n);
    limit(out, n);
    fx->was_open = (uint8_t)open;
    if (!open && squelched(fx) && fx->gate <= 0.0f && fx->tail_left == 0)
        hush(fx);
}

/* The ratios for 6, 8 .. 26 dB; from 28 dB on it is 1. */
float voice_fx_ratio(uint8_t quality)
{
    static const float k_ratio[] = {0.415f, 0.429f, 0.445f, 0.463f, 0.484f, 0.508f, 0.536f,
                                    0.570f, 0.612f, 0.675f, 0.836f, 1.0f};
    float x;
    int i;
    if (quality == 0)
        return 0.0f;
    if (quality < VOICE_FX_Q_EDGE)
        quality = VOICE_FX_Q_EDGE;
    x = (snr_of(quality) - VOICE_FX_SNR_EDGE) / 2.0f;
    if (x >= 11.0f)
        return 1.0f;
    i = (int)x;
    return k_ratio[i] + (k_ratio[i + 1] - k_ratio[i]) * (x - (float)i);
}
