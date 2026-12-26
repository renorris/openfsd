/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A microphone that gives silence and outputs that throw everything away, at
 * the speed of real ones: for tests, and for computers without sound. */
#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "audio/paced.h"
#include "text/voice.h"

typedef struct {
    audio_stream stream;
    audio_port *port;
    paced pace;
} null_dev;

static int null_list(void *ctx, audio_devinfo *out, size_t max)
{
    const char *none = T(voice_device_none);
    size_t i;
    (void)ctx;
    if (max < 2)
        return -1;
    memset(out, 0, 2 * sizeof *out);
    for (i = 0; i < 2; i++) {
        memcpy(out[i].id, "null", 5);
        audio_copy_name(out[i].name, sizeof out[i].name, none, strlen(none));
        out[i].input = i == 0;
        out[i].is_default = 1;
    }
    return 2;
}

static audio_err null_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    null_dev *d = calloc(1, sizeof *d);
    (void)ctx;
    if (d == NULL)
        return AUDIO_ERR_OTHER;
    d->stream = w->stream;
    d->port = w->port;
    paced_start(&d->pace, w->block, w->now_us);
    audio_copy_name(out->name, sizeof out->name, T(voice_device_none), strlen(T(voice_device_none)));
    out->latency_us = paced_latency_us(&d->pace);
    *dev = d;
    return AUDIO_OK;
}

static void null_close(void *dev) { free(dev); }

static uint64_t null_pump(void *dev, uint64_t now_us)
{
    null_dev *d = dev;
    float pcm[AUDIO_BLOCK_MAX];
    size_t n;
    while ((n = paced_due(&d->pace, now_us)) > 0) {
        if (d->stream == AUDIO_INPUT) {
            memset(pcm, 0, sizeof pcm);
            audio_port_capture(d->port, pcm, n);
        } else
            audio_port_play(d->port, pcm, n);
    }
    return paced_next_us(&d->pace);
}

const audio_backend audio_backend_null = {"null", NULL, NULL, null_list, null_open, null_close, NULL, null_pump};
