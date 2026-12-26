/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The vendored voice libraries, as the Makefile builds them: Opus carries a
 * tone with the settings voice uses (48 kHz mono, 20 ms, 16 kbit/s VBR),
 * conceals a lost frame and survives damaged packets, and miniaudio's null
 * device runs. What comes out of Opus differs between compilers and
 * processors: levels and frequencies are compared, never samples. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <opus.h>

#include "audio/ma.h"
#include "core/thread.h"
#include "harness.h"
#include "suites.h"

enum {
    RATE = 48000,
    FRAME = RATE / 50, /* 20 ms */
    FRAMES = 50,
    LOST = 25,        /* the frame that does not arrive */
    PACKET_MAX = 400, /* 16 kbit/s are 40 bytes a frame */
    LONGEST = RATE * 120 / 1000
};

typedef struct packet {
    unsigned char b[PACKET_MAX];
    opus_int32 n;
} packet;

static const double TWO_PI = 6.283185307179586;

static double rms(const float *x, int n)
{
    double sum = 0;
    int i;
    for (i = 0; i < n; i++)
        sum += (double)x[i] * (double)x[i];
    return sqrt(sum / n);
}

/* The level (RMS) of the part of x that has this frequency. */
static double level_at(const float *x, int n, double hz)
{
    double re = 0, im = 0;
    int i;
    for (i = 0; i < n; i++) {
        re += (double)x[i] * cos(TWO_PI * hz * i / (double)RATE);
        im += (double)x[i] * sin(TWO_PI * hz * i / (double)RATE);
    }
    return sqrt(2 * (re * re + im * im)) / n;
}

/* Frames before change have the frequency hz, the others after_hz. */
static void tone(float *pcm, int frames, double hz, int change, double after_hz)
{
    double phase = 0;
    int i;
    for (i = 0; i < frames * FRAME; i++) {
        pcm[i] = (float)(0.3 * sin(phase));
        phase += TWO_PI * (i < change * FRAME ? hz : after_hz) / (double)RATE;
    }
}

static OpusEncoder *encoder(void)
{
    int err = -1;
    OpusEncoder *e = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
    T_EQ_INT(err, OPUS_OK);
    if (e == NULL)
        return NULL;
    T_EQ_INT(opus_encoder_ctl(e, OPUS_SET_BITRATE(16000)), OPUS_OK);
    T_EQ_INT(opus_encoder_ctl(e, OPUS_SET_VBR(1)), OPUS_OK);
    T_EQ_INT(opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5)), OPUS_OK);
    T_EQ_INT(opus_encoder_ctl(e, OPUS_SET_DTX(0)), OPUS_OK);
    return e;
}

static OpusDecoder *decoder(void)
{
    int err = -1;
    OpusDecoder *d = opus_decoder_create(RATE, 1, &err);
    T_EQ_INT(err, OPUS_OK);
    return d;
}

static void encode(const float *pcm, packet *out, int frames)
{
    OpusEncoder *e = encoder();
    int i;
    for (i = 0; i < frames; i++) {
        out[i].n = e == NULL ? 0 : opus_encode_float(e, pcm + i * FRAME, FRAME, out[i].b, PACKET_MAX);
        T_ASSERT(out[i].n > 0);
        if (out[i].n < 1)
            out[i].n = 1;
    }
    if (e != NULL)
        opus_encoder_destroy(e);
}

static float g_in[FRAMES * FRAME], g_out[FRAMES * FRAME];
static packet g_pkt[FRAMES];

static void test_tone(void)
{
    OpusDecoder *d;
    double in, out;
    long bytes = 0;
    int i;
    T_CASE("codec: a tone through Opus");
    T_ASSERT(strstr(opus_get_version_string(), "1.6.1") != NULL);
    tone(g_in, FRAMES, 440, FRAMES, 440);
    encode(g_in, g_pkt, FRAMES);
    d = decoder();
    if (d == NULL)
        return;
    for (i = 0; i < FRAMES; i++) {
        bytes += g_pkt[i].n;
        T_EQ_INT(opus_packet_get_samples_per_frame(g_pkt[i].b, RATE), FRAME);
        T_EQ_INT(opus_decode_float(d, g_pkt[i].b, g_pkt[i].n, g_out + i * FRAME, FRAME, 0), FRAME);
    }
    opus_decoder_destroy(d);
    T_ASSERT(bytes > 1000 && bytes < 3000); /* one second at 16 kbit/s: 2000 */
    /* the second half: the codec has settled */
    in = rms(g_in + FRAMES / 2 * FRAME, FRAMES / 2 * FRAME);
    out = rms(g_out + FRAMES / 2 * FRAME, FRAMES / 2 * FRAME);
    T_ASSERT(out > in * 0.8 && out < in * 1.25);                                      /* 2 dB */
    T_ASSERT(level_at(g_out + FRAMES / 2 * FRAME, FRAMES / 2 * FRAME, 440) > out * 0.95); /* and it is the tone */
}

/* One frame does not arrive: the decoder goes on with the tone, and is back
 * where it would have been soon after. */
static void test_lost(void)
{
    const float *x;
    OpusDecoder *d;
    int i;
    T_CASE("codec: a lost frame is concealed");
    tone(g_in, FRAMES, 440, FRAMES, 440);
    encode(g_in, g_pkt, FRAMES);
    d = decoder();
    if (d == NULL)
        return;
    for (i = 0; i < FRAMES; i++)
        T_EQ_INT(opus_decode_float(d, i == LOST ? NULL : g_pkt[i].b, i == LOST ? 0 : g_pkt[i].n, g_out + i * FRAME, FRAME, 0),
                 FRAME);
    opus_decoder_destroy(d);
    x = g_out + LOST * FRAME; /* the tone has 0.21; what stands in for it is quieter */
    T_ASSERT(level_at(x, FRAME, 440) > 0.05 && rms(x, FRAME) < 0.3);
    x = g_out + (LOST + 5) * FRAME;
    T_ASSERT(level_at(x, FRAME, 440) > 0.17 && rms(x, FRAME) < 0.25);
}

/* Packets come from the network: whatever is in them, the decoder says so or
 * makes some sound, and stays usable (make asan looks at its memory). */
static void test_damaged(void)
{
    static float pcm[LONGEST];
    OpusDecoder *d;
    uint32_t r = 1;
    int i, k, n, refused = 0, wrong = 0;
    T_CASE("codec: damaged packets");
    tone(g_in, FRAMES, 440, FRAMES / 2, 700);
    encode(g_in, g_pkt, FRAMES);
    d = decoder();
    if (d == NULL)
        return;
    for (i = 0; i < 3000; i++) {
        packet q = g_pkt[i % FRAMES];
        for (k = 0; k < 1 + i % 5; k++) {
            r = r * 1664525u + 1013904223u;
            q.b[(r >> 8) % (i % 3 == 0 ? 2u : (uint32_t)q.n)] ^= (unsigned char)(r >> 24);
        }
        if (i % 4 == 0)
            q.n = (opus_int32)((r >> 10) % (uint32_t)q.n) + 1;
        n = opus_decode_float(d, q.b, q.n, pcm, i % 2 == 0 ? LONGEST : FRAME, 0);
        if (n < 0)
            refused++;
        else if (n > LONGEST || (i % 2 != 0 && n > FRAME))
            wrong++;
    }
    T_ASSERT(refused > 0);
    T_EQ_INT(wrong, 0);
    T_EQ_INT(opus_decoder_ctl(d, OPUS_RESET_STATE), OPUS_OK);
    T_EQ_INT(opus_decode_float(d, g_pkt[0].b, g_pkt[0].n, pcm, FRAME, 0), FRAME);
    opus_decoder_destroy(d);
}

typedef struct heard {
    mutex_t mu;
    unsigned long frames;
    int silent; /* what the microphone gave */
} heard;

static void on_audio(ma_device *dev, void *out, const void *in, ma_uint32 frames)
{
    heard *h = dev->pUserData;
    const float *x = in;
    ma_uint32 i;
    int silent = 1;
    for (i = 0; x != NULL && i < frames; i++)
        if (fabs((double)x[i]) > 0)
            silent = 0;
    memset(out, 0, frames * sizeof(float));
    mutex_lock(&h->mu);
    h->frames += frames;
    h->silent = h->silent && silent && x != NULL;
    mutex_unlock(&h->mu);
}

static void test_null_device(void)
{
    static const ma_backend only[] = {ma_backend_null};
    static ma_context ctx; /* static: they are large */
    static ma_device dev;
    ma_device_config c;
    ma_device_info *out = NULL, *in = NULL;
    ma_uint32 nout = 0, nin = 0;
    unsigned long frames = 0;
    heard h;
    int i, silent;
    T_CASE("codec: miniaudio's null device");
    T_EQ_STR(ma_version_string(), "0.11.26");
    T_EQ_INT(ma_context_init(only, 1, NULL, &ctx), MA_SUCCESS);
    T_EQ_INT(ctx.backend, ma_backend_null);
    T_EQ_INT(ma_context_get_devices(&ctx, &out, &nout, &in, &nin), MA_SUCCESS);
    T_ASSERT(nout == 1 && nin == 1);
    mutex_init(&h.mu);
    h.frames = 0;
    h.silent = 1;
    c = ma_device_config_init(ma_device_type_duplex);
    c.sampleRate = RATE;
    c.capture.format = c.playback.format = ma_format_f32;
    c.capture.channels = c.playback.channels = 1;
    c.periodSizeInMilliseconds = 10;
    c.dataCallback = on_audio;
    c.pUserData = &h;
    T_EQ_INT(ma_device_init(&ctx, &c, &dev), MA_SUCCESS);
    T_EQ_INT(ma_device_start(&dev), MA_SUCCESS);
    for (i = 0; i < 1000 && frames < FRAME; i++) { /* it runs in real time: 20 ms and a little */
        thread_sleep_ms(5);
        mutex_lock(&h.mu);
        frames = h.frames;
        mutex_unlock(&h.mu);
    }
    T_EQ_INT(ma_device_stop(&dev), MA_SUCCESS);
    ma_device_uninit(&dev);
    mutex_lock(&h.mu);
    silent = h.silent;
    mutex_unlock(&h.mu);
    T_ASSERT(frames >= FRAME);
    T_EQ_INT(silent, 1);
    mutex_destroy(&h.mu);
    T_EQ_INT(ma_context_uninit(&ctx), MA_SUCCESS);
}

void suite_codec(void)
{
    test_tone();
    test_lost();
    test_damaged();
    test_null_device();
}
