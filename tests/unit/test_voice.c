/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* src/voice/: rings, signal processing, codec, jitter buffer, mixer. The
 * engine as a whole, over a simulated network: test_voice_engine.c. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"
#include "harness.h"
#include "voice/bridge.h"
#include "voice/capture.h"
#include "voice/codec.h"
#include "voice/dsp.h"
#include "voice/jitter.h"
#include "voice/mixer.h"
#include "voice/ring.h"

void suite_voice(void);
void voice_engine_tests(void); /* test_voice_engine.c */

#define TAU 6.283185307179586

static uint32_t rnd(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

static float unit(uint32_t *s) { return (float)(rnd(s) >> 8) / 16777216.0f; }

static void tone(float *x, size_t n, double hz, double amp, size_t from)
{
    size_t i;
    for (i = 0; i < n; i++)
        x[i] = (float)(amp * sin(TAU * hz * (double)(from + i) / 48000.0));
}

/* The amplitude of hz in x. */
static double amp_of(const float *x, size_t n, double hz)
{
    double re = 0, im = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        re += (double)x[i] * cos(TAU * hz * (double)i / 48000.0);
        im += (double)x[i] * sin(TAU * hz * (double)i / 48000.0);
    }
    return 2.0 * sqrt(re * re + im * im) / (double)n;
}

/* ---- rings ----------------------------------------------------------------- */

static void test_ring(void)
{
    voice_ring r;
    voice_pcm p;
    uint32_t i, in = 0, out = 0;
    float x[40], y[40];
    T_CASE("voice ring");
    T_ASSERT(voice_ring_init(&r, 12, 3) == -1); /* not a power of two */
    voice_ring_free(&r);
    T_ASSERT(voice_ring_init(&r, 12, 4) == 0);
    T_ASSERT(voice_ring_front(&r) == NULL);
    r.at.head.v = r.at.tail.v = 0xfffffffeu; /* across the wrap of the counters */
    for (i = 0; i < 4; i++) {
        uint32_t *q = voice_ring_reserve(&r);
        T_ASSERT(q != NULL);
        if (q != NULL)
            *q = i;
        voice_ring_commit(&r);
    }
    T_ASSERT(voice_ring_reserve(&r) == NULL);
    for (i = 0; i < 4; i++) {
        const uint32_t *q = voice_ring_front(&r);
        T_ASSERT(q != NULL && *q == i);
        voice_ring_drop(&r);
    }
    T_ASSERT(voice_ring_front(&r) == NULL);
    voice_ring_free(&r);

    T_CASE("voice pcm ring");
    T_ASSERT(voice_pcm_init(&p, 64) == 0);
    p.at.head.v = p.at.tail.v = 0xffffffd0u;
    for (i = 0; i < 200; i++) {
        size_t k, n = 1 + i % 37, got;
        for (k = 0; k < n; k++)
            x[k] = (float)(in + k);
        in += (uint32_t)voice_pcm_write(&p, x, n);
        got = voice_pcm_read(&p, y, 1 + i % 29);
        for (k = 0; k < got; k++)
            T_ASSERT(y[k] == (float)(out + k));
        out += (uint32_t)got;
        T_EQ_INT(voice_pcm_ready(&p), in - out);
    }
    T_ASSERT(voice_pcm_ready(&p) <= 64);
    voice_pcm_free(&p);
}

/* Two real threads on one ring: what ThreadSanitizer is for. */
typedef struct {
    voice_ring r;
    voice_pcm p;
    uint32_t n;
} pair;

static void ring_writer(void *arg)
{
    pair *t = arg;
    uint32_t i = 0, k = 0;
    float x[96];
    while (i < t->n || k < t->n) {
        uint32_t *q = i < t->n ? voice_ring_reserve(&t->r) : NULL;
        if (q != NULL) {
            q[0] = i;
            q[1] = ~i;
            voice_ring_commit(&t->r);
            i++;
        }
        if (k < t->n) {
            uint32_t m = 1 + k % 96, j;
            if (m > t->n - k)
                m = t->n - k;
            for (j = 0; j < m; j++)
                x[j] = (float)((k + j) & 0xffffu);
            k += (uint32_t)voice_pcm_write(&t->p, x, m);
        }
    }
}

static void test_ring_threads(void)
{
    static pair t;
    thread_t th;
    uint32_t i = 0, k = 0, j, bad = 0;
    float y[128];
    T_CASE("voice rings between two threads");
    t.n = 200000;
    T_ASSERT(voice_ring_init(&t.r, 2 * sizeof(uint32_t), 16) == 0 && voice_pcm_init(&t.p, 1024) == 0);
    T_ASSERT(thread_start(&th, ring_writer, &t) == 0);
    while (i < t.n || k < t.n) {
        const uint32_t *q = voice_ring_front(&t.r);
        uint32_t got;
        if (q != NULL) {
            bad += q[0] != i || q[1] != ~i;
            voice_ring_drop(&t.r);
            i++;
        }
        got = (uint32_t)voice_pcm_read(&t.p, y, 1 + k % 128);
        for (j = 0; j < got; j++)
            bad += y[j] != (float)((k + j) & 0xffffu);
        k += got;
    }
    thread_join(th);
    T_EQ_INT(bad, 0);
    voice_ring_free(&t.r);
    voice_pcm_free(&t.p);
}

/* A tone from one device to another whose clock is off: no gap, no click. */
static void bridge_run(double ppm, size_t in_block, size_t out_block)
{
    voice_bridge b;
    static float x[1024], y[1024];
    double t_in = 0, t_out = 0.003;
    size_t made = 0, holes = 0, n = 0, most = 0;
    float last = 0, step = 0;
    T_ASSERT(voice_bridge_init(&b) == 0);
    while (t_out < 60.0) {
        if (t_in <= t_out) {
            tone(x, in_block, 440, 0.5, made);
            voice_bridge_write(&b, x, in_block);
            made += in_block;
            t_in += (double)in_block / 48000.0;
        } else {
            size_t i;
            memset(y, 0, sizeof y);
            voice_bridge_mix(&b, y, out_block, 1.0f);
            for (i = 0; i < out_block; i++, n++) {
                float d = fabsf(y[i] - last);
                if (n > 4800 && d > step)
                    step = d;
                if (n > 4800 && fabsf(y[i]) < 1e-9f && fabsf(last) < 1e-9f)
                    holes++;
                last = y[i];
            }
            if (n > 48000u * 5u && voice_pcm_ready(&b.ring) > most)
                most = voice_pcm_ready(&b.ring);
            t_out += (double)out_block / (48000.0 * (1.0 + ppm * 1e-6));
        }
    }
    T_EQ_INT(holes, 0);
    T_ASSERT(step < 0.032f); /* 440 Hz at 0.5: at most 0.0288 a sample, +0.5 % */
    T_ASSERT(most <= in_block + (in_block > out_block ? in_block : out_block) + 1000u);
    voice_bridge_free(&b);
}

static void test_bridge(void)
{
    T_CASE("voice bridge: second device slower");
    bridge_run(-2000, 480, 480);
    T_CASE("voice bridge: second device faster, odd blocks");
    bridge_run(2000, 441, 1024);
}

/* ---- signal processing --------------------------------------------------------- */

static void test_dsp(void)
{
    static float x[48000], y[1440];
    voice_highpass hp;
    voice_limiter lim;
    voice_guard g;
    size_t i;
    float p;

    T_CASE("voice high-pass");
    memset(&hp, 0, sizeof hp);
    tone(x, 48000, 30, 0.5, 0);
    voice_highpass_run(&hp, x, 48000);
    T_ASSERT(amp_of(x + 24000, 24000, 30) < 0.06);
    memset(&hp, 0, sizeof hp);
    tone(x, 48000, 400, 0.5, 0);
    voice_highpass_run(&hp, x, 48000);
    T_ASSERT(fabs(amp_of(x + 24000, 24000, 400) - 0.5) < 0.01);

    T_CASE("voice limiter");
    lim.gain = 1.0f;
    lim.top = 0.9f;
    tone(x, 48000, 500, 0.8, 0);
    tone(x + 9600, 9600, 500, 9.0, 9600);
    for (i = 0; i < 48000; i += 480)
        voice_limiter_run(&lim, x + i, 480);
    T_ASSERT(voice_peak(x, 48000) < 1.0f);
    T_ASSERT(fabs(amp_of(x, 9600, 500) - 0.8) < 0.01);         /* untouched before, */
    T_ASSERT(amp_of(x + 14400, 4800, 500) > 0.8);              /* full during, */
    T_ASSERT(fabs(amp_of(x + 38400, 9600, 500) - 0.8) < 0.02); /* and after */

    T_CASE("voice guard");
    g.gain = 1.0f;
    for (i = 0; i < 48000; i++)
        x[i] = i % 7 < 3 ? 1.0f : -1.0f;
    for (i = 0; i < 48000; i += 960)
        voice_guard_run(&g, x + i, 960);
    T_ASSERT(voice_rms(x + 64, 960 - 64) < 0.37f && voice_rms(x + 24000, 960) < 0.37f);
    tone(x, 48000, 500, 0.45, 0);
    for (i = 0; i < 48000; i += 960)
        voice_guard_run(&g, x + i, 960);
    T_ASSERT(fabs(amp_of(x + 24000, 24000, 500) - 0.45) < 0.01);

    T_CASE("voice cleaning");
    x[0] = (float)NAN;
    x[1] = (float)INFINITY;
    x[2] = -1e20f;
    x[3] = 0.5f;
    voice_clean(x, 4);
    T_ASSERT(x[0] == 0.0f && x[1] == 0.0f && x[2] == 0.0f && x[3] == 0.5f);

    T_CASE("voice drop and repeat");
    for (i = 0; i < 960; i++)
        y[i] = (float)(int)i;
    voice_drop(y, 960);
    T_ASSERT(y[0] < 2.0f && y[479] == 959.0f);
    for (p = 0, i = 1; i < 480; i++)
        p = y[i] - y[i - 1] > p ? y[i] - y[i - 1] : p;
    T_ASSERT(p < 4.0f); /* 480 spread over the 240 of the seam */
    for (i = 0; i < 960; i++)
        y[i] = (float)(int)i;
    voice_repeat(y, 960);
    T_ASSERT(y[0] == 0.0f && y[479] == 479.0f && y[1439] == 959.0f);
    for (p = 0, i = 1; i < 1440; i++)
        p = fabsf(y[i] - y[i - 1]) > p ? fabsf(y[i] - y[i - 1]) : p;
    T_ASSERT(p < 4.0f);
}

static double agc_run(double speech, double noise, int seconds, voice_agc *a)
{
    static float x[960];
    uint32_t s = 7;
    double sum = 0;
    int i, k, n = 0;
    voice_agc_init(a);
    for (i = 0; i < seconds * 50; i++) {
        int talk = i % 50 < 30; /* 0.6 s of every second */
        tone(x, 960, 300, talk ? speech * sqrt(2.0) : 0.0, (size_t)i * 960u);
        for (k = 0; k < 960; k++)
            x[k] += (float)noise * (unit(&s) - 0.5f) * 3.46f;
        voice_agc_run(a, x, 960, 1, 1);
        if (talk && i > seconds * 25) {
            sum += voice_rms(x, 960);
            n++;
        }
    }
    return sum / n;
}

static void test_agc(void)
{
    voice_agc a;
    double v;
    T_CASE("voice gain: quiet speech comes up");
    v = agc_run(0.01, 0.0001, 30, &a);
    T_ASSERT(v > 0.075 && v < 0.13);
    T_CASE("voice gain: loud speech comes down");
    v = agc_run(0.4, 0.0001, 20, &a);
    T_ASSERT(v > 0.075 && v < 0.14);
    T_CASE("voice gain: noise alone is left alone");
    (void)agc_run(0.0, 0.004, 20, &a);
    T_ASSERT(a.gain < 1.5f && a.gain > 0.7f);
    T_CASE("voice gain: not more than the background allows");
    (void)agc_run(0.02, 0.004, 30, &a);
    T_ASSERT(a.gain * 0.004f < 0.011f);
}

/* ---- codec ------------------------------------------------------------------------ */

/* The second coding: the beat of two carriers with noise there and back, the
 * difference far below it. */
/* The decoder of a client runs on from one transmission to the next, or starts
 * anew with each: the first packet must not lean on what was before. */
static void test_local_begins(void)
{
    enum { BEGINS = 1500, LONG = 8 };
    float x[960], y[960], z[960];
    uint8_t p[VOICE_LOCAL_MAX];
    voice_encoder *e = voice_encoder_new_local(VOICE_LOCAL_BITRATE);
    voice_decoder *on = voice_decoder_new(), *anew = voice_decoder_new();
    uint32_t rng = 7;
    int b, k, i, bad = 0, loud = 0, apart = 0;
    T_CASE("voice codec: local, a transmission begins without a bang");
    T_ASSERT(e != NULL && on != NULL && anew != NULL);
    for (b = 0; b < BEGINS; b++) {
        float hz = 300.0f + (float)(b * 37 % 2400), level = 0.02f + 0.3f * (float)(b % 7) / 7.0f, top = 0.0f, was = 0.0f;
        voice_encoder_reset(e);
        voice_decoder_reset(anew);
        for (k = 0; k < LONG; k++) {
            int n;
            for (i = 0; i < 960; i++) {
                float up = k == 0 ? (float)i / 960.0f : k == LONG - 1 ? 1.0f - (float)i / 960.0f : 1.0f; /* the squelch */
                rng = rng * 1664525u + 1013904223u;
                x[i] = level * up * sinf(6.2831853f * hz * (float)(k * 960 + i) / 48000.0f) +
                       0.1f * up * ((float)(rng >> 8) / 8388608.0f - 1.0f);
                was = fabsf(x[i]) > was ? fabsf(x[i]) : was;
            }
            n = voice_encode_local(e, x, p, sizeof p);
            bad += n <= 0 || voice_decode_local(on, p, (size_t)n, y) != 0 || voice_decode_local(anew, p, (size_t)n, z) != 0;
            for (i = 0; i < 960; i++) {
                top = fabsf(y[i]) > top ? fabsf(y[i]) : top;
                if (k == LONG - 1 && fabsf(y[i] - z[i]) > 0.02f) {
                    apart++;
                    break;
                }
            }
        }
        loud += top > was + 0.15f;
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(loud, 0);
    T_EQ_INT(apart, 0);
    voice_encoder_free(e);
    voice_decoder_free(on);
    voice_decoder_free(anew);
}

static void test_local(void)
{
    static float x[960 * 50], y[960 * 50];
    static uint8_t p[VOICE_LOCAL_MAX];
    voice_encoder *e = voice_encoder_new_local(VOICE_LOCAL_BITRATE);
    voice_decoder *d = voice_decoder_new();
    uint32_t rng = 9;
    double xx = 0, dd = 0;
    size_t i, most = 0;
    int k, bad = 0;
    T_CASE("voice codec: local, coded a second time");
    T_ASSERT(e != NULL && d != NULL);
    tone(x, 960 * 50, 620, 0.2, 0);
    for (i = 0; i < 960 * 50; i++)
        x[i] += 0.1f * sinf((float)(TAU * 1240.0 / 48000.0 * (double)i)) + 0.01f * (unit(&rng) - 0.5f);
    for (k = 0; k < 50; k++) {
        int n = voice_encode_local(e, x + k * 960, p, sizeof p);
        most = n > (int)most ? (size_t)n : most;
        /* a client's decoder: ours takes no more than VOICE_OPUS_MAX */
        bad += n <= (int)VOICE_OPUS_MAX || voice_packet_ok(p, (size_t)n) ||
               voice_decode_local(d, p, (size_t)n, y + k * 960) != 0;
    }
    T_ASSERT(bad == 0 && most > 300 && most <= VOICE_LOCAL_MAX);
    for (i = 9600; i + VOICE_LOCAL_DELAY < 960 * 50; i++) {
        double diff = (double)y[i + VOICE_LOCAL_DELAY] - (double)x[i];
        xx += (double)x[i] * (double)x[i];
        dd += diff * diff;
    }
    T_ASSERT(10.0 * log10(xx / dd) > 30.0);
    T_EQ_INT(voice_encode_local(e, x, p, 1) > 1, 0);
    voice_encoder_free(e);
    voice_decoder_free(d);
}

static void test_codec(void)
{
    static float x[960], y[48000];
    voice_encoder *e = voice_encoder_new(16000, 5);
    voice_decoder *d = voice_decoder_new();
    uint8_t p[VOICE_OPUS_MAX];
    uint32_t s = 99;
    int i, k, n, most = 0, sum = 0, bad = 0, refused = 0, tame = 1;
    double wild;
    if (e == NULL || d == NULL) {
        T_ASSERT(0);
        voice_encoder_free(e);
        voice_decoder_free(d);
        return;
    }
    T_CASE("voice codec: a tone there and back");
    for (i = 0; i < 50; i++) {
        tone(x, 960, 700, 0.3, (size_t)i * 960u);
        n = voice_encode(e, x, p);
        T_ASSERT(n > 0 && voice_packet_ok(p, (size_t)n) && !voice_packet_empty(p, (size_t)n));
        T_EQ_INT(voice_decode(d, p, (size_t)n, y + i * 960), 0);
    }
    T_ASSERT(fabs(amp_of(y + 24000, 24000, 700) - 0.3) < 0.06);

    T_CASE("voice codec: loud noise stays within a packet's size");
    for (i = 0; i < 100; i++) {
        for (k = 0; k < 960; k++)
            x[k] = 2.0f * unit(&s) - 1.0f;
        n = voice_encode(e, x, p);
        T_ASSERT(n > 0 && voice_packet_ok(p, (size_t)(n > 0 ? n : 0)));
        most = n > most ? n : most;
        sum += n;
    }
    T_ASSERT(most <= (int)VOICE_OPUS_MAX && sum / 100 < 60);

    test_local();
    test_local_begins();

    T_CASE("voice codec: what may not reach the decoder");
    p[0] = 0x48; /* SILK, wideband, 20 ms, one frame */
    T_ASSERT(voice_packet_ok(p, 40) && voice_packet_ok(p, 1) && voice_packet_empty(p, 1) &&
             voice_packet_empty(p, 2) && !voice_packet_empty(p, 3));
    T_ASSERT(!voice_packet_ok(p, 0) && !voice_packet_ok(p, VOICE_OPUS_MAX + 1u));
    p[0] = 0x4c; /* stereo */
    T_ASSERT(!voice_packet_ok(p, 40));
    p[0] = 0x58; /* 60 ms */
    T_ASSERT(!voice_packet_ok(p, 40));

    T_CASE("voice codec: well formed nonsense stays within -1..1");
    for (i = 0; i < 6000; i++) {
        size_t len = 1 + rnd(&s) % VOICE_OPUS_MAX, j;
        for (j = 0; j < len; j++)
            p[j] = (uint8_t)rnd(&s);
        p[0] &= 0xf8u; /* mono, one frame */
        if (!voice_packet_ok(p, len))
            continue;
        n++;
        refused += voice_decode(d, p, len, y) != 0;
        if (i % 5 == 0)
            voice_conceal(d, y + 960, 480);
        for (k = 0; k < (i % 5 == 0 ? 1440 : 960); k++)
            bad += !(y[k] >= -1.0f && y[k] <= 1.0f);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(refused > 0); /* some went far over; they are silent */
    T_CASE("voice codec: and speech after it is right again");
    voice_encoder_reset(e);
    voice_decoder_reset(d);
    for (i = 0; i < 50; i++) {
        tone(x, 960, 700, 0.3, (size_t)i * 960u);
        n = voice_encode(e, x, p);
        tame &= voice_decode(d, p, (size_t)n, y + i * 960) == 0;
    }
    wild = amp_of(y + 24000, 24000, 700);
    T_ASSERT(tame && fabs(wild - 0.3) < 0.06);
    voice_encoder_free(e);
    voice_decoder_free(d);
}

/* ---- jitter buffer -------------------------------------------------------------------- */

/* A datagram whose Opus packets say which frame they are. */
static voice_rx dgram(uint16_t seq, unsigned frames)
{
    voice_rx p;
    unsigned i;
    memset(&p, 0, sizeof p);
    p.tx = 1;
    p.seq = seq;
    p.nframes = (uint8_t)frames;
    p.flags = frames == 0 ? VOICE_F_END : 0;
    p.nheard = 1;
    p.heard[0].quality = 255;
    for (i = 0; i < frames; i++) {
        uint16_t v = (uint16_t)(seq + i);
        p.len[i] = 3;
        p.opus[i][0] = 0x48;
        p.opus[i][1] = (uint8_t)(v >> 8);
        p.opus[i][2] = (uint8_t)v;
    }
    return p;
}

static int number_of(const voice_step *s)
{
    return s->slot == NULL ? -1 : s->slot->opus[1] << 8 | s->slot->opus[2];
}

typedef struct {
    voice_jitter j;
    voice_path path;
    voice_counts c;
} jb;

static void jb_put(jb *b, uint16_t seq, unsigned frames, int64_t at)
{
    voice_rx p = dgram(seq, frames);
    voice_jitter_put(&b->j, &b->path, &b->c, &p, at);
}

static voice_step jb_step(jb *b, int64_t play)
{
    return voice_jitter_step(&b->j, &b->c, voice_jitter_target(&b->j, &b->path, 10000), play);
}

static void jb_init(jb *b)
{
    memset(b, 0, sizeof *b);
    voice_jitter_init(&b->j);
    voice_path_init(&b->path);
}

static void test_jitter(void)
{
    static jb b;
    voice_step s;
    int64_t t = 5000000;
    int i, k, late;

    T_CASE("voice jitter: starts after the target, in order, across the wrap");
    jb_init(&b);
    jb_put(&b, 65534, 1, t);
    s = jb_step(&b, t);
    T_ASSERT(s.what == VOICE_WAIT && s.us == VOICE_DELAY_NEW_US);
    for (i = 1; i < 8; i++)
        jb_put(&b, (uint16_t)(65534 + i), 1, t + i * 20000);
    for (i = 0; i < 8; i++) {
        s = jb_step(&b, t + 40000 + i * 20000);
        T_ASSERT(s.what == VOICE_PLAY);
        T_EQ_INT(number_of(&s), (65534 + i) & 0xffff);
    }
    T_EQ_INT(b.j.delay, 40000);
    T_EQ_INT(b.c.lost + b.c.late + b.c.duplicate, 0);

    T_CASE("voice jitter: nothing there: waits, and the wait becomes delay");
    for (k = 0; k < 3; k++) {
        s = jb_step(&b, t + 200000 + k * 10000);
        T_ASSERT(s.what == VOICE_LATE && s.us == 10000);
    }
    jb_put(&b, 6, 1, t + 225000);
    s = jb_step(&b, t + 230000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 6 && b.j.delay == 70000);
    T_CASE("voice jitter: concealed time stands for frames that prove lost");
    for (k = 0; k < 2; k++)
        T_ASSERT(jb_step(&b, t + 250000 + k * 10000).what == VOICE_LATE);
    jb_put(&b, 8, 1, t + 265000); /* 7 never came, and has had its 20 ms */
    s = jb_step(&b, t + 270000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 8 && b.c.lost == 1 && b.j.delay == 70000);
    jb_put(&b, 7, 1, t + 271000);
    T_EQ_INT(b.c.late, 1);
    T_CASE("voice jitter: END: over when all is played, its copies change nothing");
    jb_put(&b, 9, 1, t + 280000);
    for (k = 0; k < 3; k++)
        jb_put(&b, 10, 0, t + 280000 + k * 20000);
    T_ASSERT(jb_step(&b, t + 290000).what == VOICE_PLAY);
    T_ASSERT(jb_step(&b, t + 310000).what == VOICE_OVER && !b.j.timed_out);

    T_CASE("voice jitter: overtaking and duplicates");
    jb_init(&b);
    jb_put(&b, 101, 1, t);
    jb_put(&b, 100, 1, t + 3000);
    jb_put(&b, 103, 1, t + 40000);
    jb_put(&b, 102, 1, t + 41000);
    jb_put(&b, 102, 1, t + 42000);
    for (i = 0; i < 4; i++) {
        s = jb_step(&b, t + 60000 + i * 20000);
        T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 100 + i);
    }
    T_ASSERT(b.c.duplicate == 1 && b.c.lost == 0 && b.c.frames == 4);

    T_CASE("voice jitter: a copy replaces the frame whose datagram was lost");
    jb_init(&b);
    jb_put(&b, 10, 1, t);
    for (i = 1; i < 30; i++)
        if (i % 3 != 0)
            jb_put(&b, (uint16_t)(9 + i), 2, t + i * 20000);
    for (i = 0; i < 29; i++) {
        s = jb_step(&b, t + 60000 + i * 20000);
        T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 10 + i);
    }
    T_ASSERT(b.c.copies == 9 && b.c.lost == 0 && b.c.duplicate == 0 && b.c.late == 0);
    T_ASSERT(voice_jitter_target(&b.j, &b.path, 10000) == 20000 + 20000); /* waits for the copy */

    T_CASE("voice jitter: lost without a copy, later ones there");
    jb_init(&b);
    for (i = 0; i < 10; i++)
        if (i != 4 && i != 5)
            jb_put(&b, (uint16_t)i, 1, t + i * 20000);
    for (i = 0; i < 10; i++) {
        s = jb_step(&b, t + 40000 + i * 20000);
        T_ASSERT(s.what == (i == 4 || i == 5 ? VOICE_LOST : VOICE_PLAY));
    }
    T_EQ_INT(b.c.lost, 2);

    T_CASE("voice jitter: END lost");
    for (k = 0; (s = jb_step(&b, t + 240000 + k * 10000)).what == VOICE_LATE; k++)
        T_ASSERT(k < 100);
    T_ASSERT(s.what == VOICE_OVER && b.j.timed_out && k * 10000 == VOICE_GONE_US);

    T_CASE("voice jitter: a hole makes up for a delay that is too long");
    jb_init(&b);
    for (i = 0; i < 10; i++)
        if (i < 4 || i > 6)
            jb_put(&b, (uint16_t)i, 1, t + i * 20000);
    for (i = 0; i < 4; i++)
        T_ASSERT(jb_step(&b, t + 40000 + i * 20000 + (i == 3 ? 70000 : 0)).what == VOICE_PLAY);
    T_ASSERT(b.j.delay == 110000 && jb_step(&b, t + 190000).what == VOICE_LOST);
    s = jb_step(&b, t + 210000); /* one of the three is filled, the others are skipped */
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 7 && b.c.lost == 3 && b.j.delay == 70000);

    T_CASE("voice jitter: more than it can hold; numbers that jump");
    jb_init(&b);
    for (i = 0; i < 60; i++)
        jb_put(&b, (uint16_t)i, 1, t + i * 20000);
    s = jb_step(&b, t + 60 * 20000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 60 - (int)VOICE_SLOTS);
    T_EQ_INT(b.c.dropped, 60 - (int)VOICE_SLOTS);
    jb_put(&b, 5000, 1, t + 60 * 20000);
    s = jb_step(&b, t + 60 * 20000 + 100000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 5000);
    jb_put(&b, 40000, 1, t + 61 * 20000);
    s = jb_step(&b, t + 60 * 20000 + 200000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 40000);

    T_CASE("voice jitter: the target covers 95 of 100, whole transmissions");
    jb_init(&b);
    T_EQ_INT(voice_jitter_target(&b.j, &b.path, 10000), VOICE_DELAY_NEW_US);
    for (i = 0; i < 100; i++) /* one in ten 45 ms late */
        jb_put(&b, (uint16_t)i, 1, t + i * 20000 + (i % 10 == 9 ? 45000 : 0));
    late = voice_path_late(&b.path);
    T_EQ_INT(late, 50000);
    voice_jitter_init(&b.j); /* the next transmission starts with that */
    T_EQ_INT(voice_jitter_target(&b.j, &b.path, 10000), 60000);
    for (i = 0; i < 100; i++) /* one in 25: not worth waiting for */
        jb_put(&b, (uint16_t)i, 1, t + 9000000 + i * 20000 + (i % 25 == 24 ? 45000 : 0));
    T_EQ_INT(voice_path_late(&b.path), 0);
    T_EQ_INT(voice_jitter_target(&b.j, &b.path, 10000), VOICE_DELAY_MIN_US);
    for (i = 0; i < 100; i++)
        voice_path_note(&b.path, 400000);
    T_EQ_INT(voice_jitter_target(&b.j, &b.path, 10000), VOICE_DELAY_MAX_US);

    T_CASE("voice jitter: malformed");
    {
        voice_rx p = dgram(1, 1);
        uint32_t before = b.c.malformed;
        p.nheard = 9;
        voice_jitter_put(&b.j, &b.path, &b.c, &p, t);
        p = dgram(1, 1);
        p.nframes = 3;
        voice_jitter_put(&b.j, &b.path, &b.c, &p, t);
        p = dgram(1, 2);
        p.len[1] = 5000;
        voice_jitter_put(&b.j, &b.path, &b.c, &p, t);
        p = dgram(1, 1);
        p.opus[0][0] = 0x4b;
        voice_jitter_put(&b.j, &b.path, &b.c, &p, t);
        p = dgram(1, 1);
        p.heard[0].radio = VOICE_RADIOS;
        voice_jitter_put(&b.j, &b.path, &b.c, &p, t);
        T_EQ_INT(b.c.malformed - before, 5);
    }

    T_CASE("voice jitter: handed on in order for another buffer");
    jb_init(&b);
    jb_put(&b, 1, 1, t);
    s = voice_jitter_take(&b.j, &b.c, 20000, t);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 1);
    T_ASSERT(voice_jitter_take(&b.j, &b.c, 20000, t).what == VOICE_WAIT);
    jb_put(&b, 3, 1, t + 40000);
    s = voice_jitter_take(&b.j, &b.c, 20000, t + 45000);
    T_ASSERT(s.what == VOICE_WAIT && s.us == 15000);
    T_ASSERT(voice_jitter_take(&b.j, &b.c, 20000, t + 60000).what == VOICE_LOST);
    s = voice_jitter_take(&b.j, &b.c, 20000, t + 60000);
    T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == 3);
    jb_put(&b, 5, 2, t + 100000); /* 4 is late, not lost */
    jb_put(&b, 4, 1, t + 105000);
    for (i = 4; i < 7; i++) {
        s = voice_jitter_take(&b.j, &b.c, 20000, t + 105000);
        T_ASSERT(s.what == VOICE_PLAY && number_of(&s) == i);
    }
    T_ASSERT(voice_jitter_take(&b.j, &b.c, 20000, t + 105000 + VOICE_GONE_US).what == VOICE_OVER);
}

/* Whatever arrives in whatever order: every frame once at most, in order, and it ends. */
static void test_jitter_random(void)
{
    static jb b;
    uint32_t seed;
    T_CASE("voice jitter: random arrivals");
    for (seed = 1; seed <= 300; seed++) {
        uint32_t r = seed * 7919u;
        int64_t t = 1000000, play = 1000000;
        int i, last = -1, steps = 0, over = 0;
        uint16_t first = (uint16_t)rnd(&r);
        jb_init(&b);
        for (i = 0; i < 400; i++) {
            uint16_t seq = (uint16_t)(first + i + (int)(rnd(&r) % 9u) - 4);
            jb_put(&b, seq, rnd(&r) % 40u == 0 && i > 300 ? 0 : 1 + rnd(&r) % 2u, t + (int64_t)(rnd(&r) % 60000u));
            t += (int64_t)(rnd(&r) % 40000u);
            while (play < t && !over) {
                voice_step s = jb_step(&b, play);
                if (s.what == VOICE_OVER) {
                    over = 1;
                    break;
                }
                if (s.what == VOICE_PLAY) {
                    int n = (uint16_t)(number_of(&s) - first + 1000);
                    T_ASSERT(n > last || n < last - 500); /* less: it started anew */
                    last = n;
                }
                T_ASSERT(s.us > 0);
                play += s.us;
            }
            if (over)
                break;
        }
        while (!over && steps++ < 200) {
            voice_step s = jb_step(&b, play);
            over = s.what == VOICE_OVER;
            play += s.us;
        }
        T_ASSERT(over);
    }
}

/* ---- mixer --------------------------------------------------------------------------------- */

static void mix_blocks(voice_mixer *m, unsigned radio, float amp, float *hs, float *sp, size_t blocks)
{
    static float x[480];
    size_t i;
    for (i = 0; i < blocks; i++) {
        voice_mixer_begin(m, 480);
        tone(x, 480, 1000, amp, i * 480);
        voice_mixer_add(m, radio, x, 255, 1);
        voice_mixer_end(m, NULL, 1.0f, 1.0f, hs + i * 480, sp + i * 480);
    }
}

static float roughest(const float *x, size_t n)
{
    float most = 0;
    size_t i;
    for (i = 1; i < n; i++)
        if (fabsf(x[i] - x[i - 1]) > most)
            most = fabsf(x[i] - x[i - 1]);
    return most;
}

static void test_mixer(void)
{
    static voice_mixer m;
    static float hs[48000], sp[48000], x[480];
    voice_mix_radio r;
    size_t i, k;
    memset(&r, 0, sizeof r);
    r.rx = 1;
    r.fx = VOICE_FX_OFF;
    r.gain = 1.0f;

    T_CASE("voice mixer: volume and output");
    voice_mixer_init(&m, 1);
    voice_mixer_set(&m, 3, &r);
    mix_blocks(&m, 3, 0.2f, hs, sp, 20);
    T_ASSERT(fabs(amp_of(hs + 4800, 4800, 1000) - 0.2) < 0.01 && voice_peak(sp, 9600) == 0.0f);
    r.gain = 0.5f;
    voice_mixer_set(&m, 3, &r);
    mix_blocks(&m, 3, 0.2f, hs, sp, 20);
    T_ASSERT(fabs(amp_of(hs + 4800, 4800, 1000) - 0.1) < 0.01);
    T_ASSERT(roughest(hs, 9600) < 0.03f);
    r.speaker = 1;
    voice_mixer_set(&m, 3, &r);
    mix_blocks(&m, 3, 0.2f, hs, sp, 20);
    T_ASSERT(voice_peak(hs + 960, 8640) == 0.0f && fabs(amp_of(sp + 4800, 4800, 1000) - 0.1) < 0.01);
    T_ASSERT(roughest(hs, 9600) < 0.03f && roughest(sp, 9600) < 0.03f);
    T_CASE("voice mixer: mute, and off");
    r.muted = 1;
    voice_mixer_set(&m, 3, &r);
    mix_blocks(&m, 3, 0.2f, hs, sp, 20);
    T_ASSERT(voice_peak(sp + 480, 9120) == 0.0f && voice_peak(sp, 480) > 0.02f && roughest(sp, 9600) < 0.03f);
    r.muted = r.rx = 0;
    voice_mixer_set(&m, 3, &r);
    mix_blocks(&m, 3, 0.2f, hs, sp, 5);
    T_ASSERT(voice_peak(sp, 2400) == 0.0f && voice_peak(hs, 2400) == 0.0f);

    T_CASE("voice mixer: all radios at once stay within 1");
    voice_mixer_init(&m, 1);
    r.rx = 1;
    r.speaker = 0;
    r.gain = 1.0f;
    for (i = 0; i < VOICE_RADIOS; i++)
        voice_mixer_set(&m, (unsigned)i, &r);
    for (k = 0; k < 20; k++) {
        voice_mixer_begin(&m, 480);
        for (i = 0; i < VOICE_RADIOS; i++) {
            tone(x, 480, 300.0 + 50.0 * (double)i, 0.6, k * 480);
            voice_mixer_add(&m, (unsigned)i, x, 255, i + 1);
        }
        voice_mixer_end(&m, NULL, 1.0f, 1.0f, hs + k * 480, sp + k * 480);
    }
    T_ASSERT(voice_peak(hs, 9600) <= 1.0f && voice_peak(hs, 9600) > 0.5f);

    T_CASE("voice mixer: a radio at volume 1 is what voice_fx makes, sample for sample");
    {
        static voice_fx fx;
        static float y[480];
        size_t differ = 0;
        voice_mixer_init(&m, 5);
        r.fx = VOICE_FX_VHF;
        voice_mixer_set(&m, 2, &r);
        voice_mixer_begin(&m, 480);
        voice_mixer_end(&m, NULL, 1.0f, 1.0f, hs, sp);
        fx = m.fx[2];
        for (k = 0; k < 100; k++) {
            voice_mixer_begin(&m, 480);
            voice_fx_begin(&fx, 480);
            if (k < 80) {
                tone(x, 480, 700, k % 9 < 5 ? 0.8 : 0.05, k * 480);
                voice_mixer_add(&m, 2, x, 120, 7);
                voice_fx_add_from(&fx, x, 120, 1.0f, 7);
            }
            voice_mixer_end(&m, NULL, 1.0f, 1.0f, hs, sp);
            voice_fx_end(&fx, y);
            differ += memcmp(hs, y, sizeof y) != 0;
        }
        T_ASSERT(differ == 0 && voice_peak(y, 480) < 0.01f);
    }

    T_CASE("voice mixer: VHF closes after its tail");
    voice_mixer_init(&m, 1);
    r.fx = VOICE_FX_VHF;
    voice_mixer_set(&m, 0, &r);
    mix_blocks(&m, 0, 0.2f, hs, sp, 20);
    T_ASSERT(amp_of(hs + 4800, 4800, 1000) > 0.05);
    for (k = 0; k < 20; k++) {
        voice_mixer_begin(&m, 480);
        voice_mixer_end(&m, NULL, 1.0f, 1.0f, hs + k * 480, sp + k * 480);
    }
    T_ASSERT(voice_peak(hs, 960) > 0.01f && voice_peak(hs + 7200, 2400) < 1e-4f);
}

void suite_voice(void)
{
    test_ring();
    test_ring_threads();
    test_bridge();
    test_dsp();
    test_agc();
    test_codec();
    test_jitter();
    test_jitter_random();
    test_mixer();
    voice_engine_tests();
}
