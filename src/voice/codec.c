/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/codec.h"

#include <opus.h>
#include <stdlib.h>
#include <string.h>

#include "v2/opus.h"

#define ABSURD 4.0f                  /* speech overshoots full scale a little, never by this */

struct voice_encoder {
    OpusEncoder *opus;
    int begins;                      /* the next packet is the first */
};

struct voice_decoder {
    OpusDecoder *opus;
};

static int within(int v, int min, int max)
{
    return v < min ? min : v > max ? max : v;
}

/* What both kinds have in common. */
static voice_encoder *make_encoder(int application, int bitrate, int complexity)
{
    voice_encoder *e = calloc(1, sizeof *e);
    int err = 0;
    if (e == NULL)
        return NULL;
    e->opus = opus_encoder_create((opus_int32)VOICE_RATE, 1, application, &err);
    if (e->opus == NULL || err != OPUS_OK) {
        voice_encoder_free(e);
        return NULL;
    }
    (void)opus_encoder_ctl(e->opus, OPUS_SET_BITRATE(bitrate));
    (void)opus_encoder_ctl(e->opus, OPUS_SET_COMPLEXITY(complexity));
    (void)opus_encoder_ctl(e->opus, OPUS_SET_VBR(1)); /* constant: pads, and servers refuse that */
    (void)opus_encoder_ctl(e->opus, OPUS_SET_DTX(0)); /* the frequency is taken, speech or not */
    (void)opus_encoder_ctl(e->opus, OPUS_SET_INBAND_FEC(0));
    /* Without this it spends bits on what no radio lets through. */
    (void)opus_encoder_ctl(e->opus, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND));
    e->begins = 1;
    return e;
}

voice_encoder *voice_encoder_new(int32_t bitrate, int complexity)
{
    voice_encoder *e = make_encoder(OPUS_APPLICATION_VOIP, within((int)bitrate, 6000, 64000),
                                    within(complexity, 0, 10));
    if (e != NULL)
        (void)opus_encoder_ctl(e->opus, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    return e;
}

voice_encoder *voice_encoder_new_local(int32_t bitrate)
{
    return make_encoder(OPUS_APPLICATION_RESTRICTED_LOWDELAY, within((int)bitrate, 64000, 256000), 5);
}

void voice_encoder_free(voice_encoder *e)
{
    if (e == NULL)
        return;
    if (e->opus != NULL)
        opus_encoder_destroy(e->opus);
    free(e);
}

void voice_encoder_reset(voice_encoder *e)
{
    (void)opus_encoder_ctl(e->opus, OPUS_RESET_STATE); /* the settings stay */
    e->begins = 1;
}

int voice_encode(voice_encoder *e, const float *pcm, uint8_t out[VOICE_OPUS_MAX])
{
    int n = opus_encode_float(e->opus, pcm, (int)VOICE_FRAME, out, (opus_int32)VOICE_OPUS_MAX);
    return n > 0 ? n : -1;
}

int voice_encode_local(voice_encoder *e, const float *pcm, uint8_t *out, size_t cap)
{
    int n;
    /* The low-delay mode may code how loud a packet is as the difference to
     * the one before, also in the first after a reset: to nothing, here. The
     * client's decoder has the end of the last transmission there, and would
     * begin with a bang of several times full scale. */
    if (e->begins)
        (void)opus_encoder_ctl(e->opus, OPUS_SET_PREDICTION_DISABLED(1));
    n = opus_encode_float(e->opus, pcm, (int)VOICE_FRAME, out,
                          (opus_int32)(cap < VOICE_LOCAL_MAX ? cap : VOICE_LOCAL_MAX));
    if (e->begins)
        (void)opus_encoder_ctl(e->opus, OPUS_SET_PREDICTION_DISABLED(0));
    e->begins = e->begins && n <= 0;
    return n > 0 ? n : -1;
}

voice_decoder *voice_decoder_new(void)
{
    voice_decoder *d = calloc(1, sizeof *d);
    int err = 0;
    if (d == NULL)
        return NULL;
    d->opus = opus_decoder_create((opus_int32)VOICE_RATE, 1, &err);
    if (d->opus == NULL || err != OPUS_OK) {
        voice_decoder_free(d);
        return NULL;
    }
    return d;
}

int voice_decode_local(voice_decoder *d, const uint8_t *p, size_t n, float *out)
{
    return opus_decode_float(d->opus, p, (opus_int32)n, out, (int)VOICE_FRAME, 0) == (int)VOICE_FRAME ? 0 : -1;
}

void voice_decoder_free(voice_decoder *d)
{
    if (d == NULL)
        return;
    if (d->opus != NULL)
        opus_decoder_destroy(d->opus);
    free(d);
}

void voice_decoder_reset(voice_decoder *d)
{
    (void)opus_decoder_ctl(d->opus, OPUS_RESET_STATE);
}

int voice_packet_ok(const uint8_t *p, size_t n)
{
    return n > 0 && v2_opus_check(slice_make((const char *)p, n), (uint32_t)VOICE_FRAME_US, VOICE_OPUS_MAX) == 0;
}

int voice_packet_empty(const uint8_t *p, size_t n)
{
    v2_opus_info in;
    return v2_opus_parse(slice_make((const char *)p, n), &in) == 0 && in.largest <= 1;
}

/* Holds x within -1..1, no matter what it is; the largest that was there. */
static float hold(float *x, size_t n)
{
    float most = 0.0f;
    size_t i;
    for (i = 0; i < n; i++) {
        float v = x[i];
        if (!(v >= -1.0f && v <= 1.0f)) {
            float a = v > 0.0f ? v : v < 0.0f ? -v : 2.0f * ABSURD; /* the last: not a number */
            if (a > most)
                most = a;
            x[i] = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : 0.0f;
        }
    }
    return most;
}

void voice_conceal(voice_decoder *d, float *out, size_t n)
{
    if (opus_decode_float(d->opus, NULL, 0, out, (int)n, 0) != (int)n)
        memset(out, 0, n * sizeof *out);
    (void)hold(out, n);
}

int voice_decode(voice_decoder *d, const uint8_t *p, size_t n, float *out)
{
    if (voice_packet_ok(p, n) &&
        opus_decode_float(d->opus, p, (opus_int32)n, out, (int)VOICE_FRAME, 0) == (int)VOICE_FRAME &&
        hold(out, VOICE_FRAME) <= ABSURD)
        return 0;
    voice_decoder_reset(d);
    memset(out, 0, VOICE_FRAME * sizeof *out);
    return -1;
}
