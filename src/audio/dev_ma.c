/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The computer's own devices, through miniaudio: WASAPI (shared mode), Core
 * Audio, PulseAudio (PipeWire answers for it) or ALSA. The only file besides
 * ma_impl.c that sees miniaudio.
 *
 * miniaudio initialises COM on the thread that makes its context and leaves
 * it so. All of this therefore runs on audio.c's device thread, and COM on no
 * thread of the program we are in; the threads miniaudio starts are its own.
 *
 * Devices are always opened by their id, the system default too (audio.c
 * looks it up). miniaudio's own change of a running device to a new default is
 * not used: it does it inside the system's notification, where closing the
 * device at the same moment can hang. */
#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "audio/ma.h"
#include "core/atomic.h"
#include "core/log.h"
#include "text/voice.h"

typedef struct {
    ma_context ma;
    /* What the last look found, in the order of its result. */
    ma_device_id raw[AUDIO_LIST_MAX];
    audio_devinfo info[AUDIO_LIST_MAX];
    size_t n;
} sys;

typedef struct {
    ma_device ma;
    audio_port *port;
    int input;
    a32 closing;
    void *stream;             /* for audio_stream_opened; NULL: not WASAPI's */
} sys_dev;

static audio_err err_of(ma_result r)
{
    switch (r) {
    case MA_SUCCESS:
        return AUDIO_OK;
    case MA_NO_DEVICE:
    case MA_DOES_NOT_EXIST:
        return AUDIO_ERR_GONE;
    case MA_ACCESS_DENIED:
        return AUDIO_ERR_DENIED;
    case MA_BUSY:
    case MA_ALREADY_IN_USE:
        return AUDIO_ERR_BUSY;
    default:
        return AUDIO_ERR_OTHER;
    }
}

/* audio_no_devices. Everything that reaches the computer's sound goes through
 * the two places that ask here, right before they would. */
static a32 g_none, g_said;

void audio_no_devices(void) { a32_store(&g_none, 1); }

static int none_allowed(const char *line)
{
    if (a32_load(&g_none) == 0)
        return 0;
    if (a32_swap(&g_said, 1) == 0) /* it is tried again and again */
        log_warn("%s", line);
    return 1;
}

static audio_err sys_start(void *arg, void **ctx)
{
    static const ma_backend order[] = {ma_backend_wasapi, ma_backend_coreaudio, ma_backend_pulseaudio, ma_backend_alsa};
    ma_context_config c = ma_context_config_init();
    sys *s = calloc(1, sizeof *s);
    ma_result r;
    (void)arg;
    if (none_allowed(TE(voice_log_refused_system))) {
        free(s);
        return AUDIO_ERR_DENIED;
    }
    if (s == NULL)
        return AUDIO_ERR_OTHER;
    c.pulse.pApplicationName = "openfsd";
    r = ma_context_init(order, sizeof order / sizeof order[0], &c, &s->ma);
    if (r != MA_SUCCESS) {
        log_debug(TE(voice_log_no_system), ma_result_description(r));
        free(s);
        return AUDIO_ERR_OTHER;
    }
    log_debug(TE(voice_log_system), ma_get_backend_name(s->ma.backend));
    *ctx = s;
    return AUDIO_OK;
}

static void sys_stop(void *ctx)
{
    sys *s = ctx;
    ma_context_uninit(&s->ma);
    free(s);
}

/* The system's name for a device as an id: what an id may not have as %XX, and
 * a long one cut, with a hash of the whole. Only ever compared, never undone. */
static void make_id(const sys *s, const ma_device_id *raw, char *out)
{
    static const char digit[] = "0123456789abcdef";
    const char *kind = "alsa:", *text = raw->alsa;
    char ascii[sizeof raw->wasapi / sizeof raw->wasapi[0] + 1];
    size_t n, max = 0;
    uint64_t hash = 14695981039346656037u;
    if (s->ma.backend == ma_backend_wasapi) {
        size_t i;
        for (i = 0; i + 1 < sizeof ascii && raw->wasapi[i] != 0; i++)
            ascii[i] = (char)(raw->wasapi[i] < 0x7f ? raw->wasapi[i] : '?');
        ascii[i] = '\0';
        kind = "wasapi:";
        text = ascii;
        max = sizeof ascii;
    } else if (s->ma.backend == ma_backend_coreaudio) {
        kind = "coreaudio:";
        text = raw->coreaudio;
        max = sizeof raw->coreaudio;
    } else if (s->ma.backend == ma_backend_pulseaudio) {
        kind = "pulse:";
        text = raw->pulse;
        max = sizeof raw->pulse;
    } else
        max = sizeof raw->alsa;
    n = strlen(kind);
    memcpy(out, kind, n);
    for (; max > 0 && *text != '\0'; text++, max--) {
        unsigned char c = (unsigned char)*text;
        hash = (hash ^ c) * 1099511628211u;
        if (n > AUDIO_ID_MAX - 1 - 17 - 3)
            continue;
        if (c <= 0x20 || c >= 0x7f || c == '%' || c == ';' || c == '"') {
            out[n++] = '%';
            out[n++] = digit[c >> 4];
            out[n++] = digit[c & 15];
        } else
            out[n++] = (char)c;
    }
    if (n > AUDIO_ID_MAX - 1 - 17 - 3) {
        int i;
        out[n++] = '#';
        for (i = 60; i >= 0; i -= 4)
            out[n++] = digit[(hash >> i) & 15];
    }
    out[n] = '\0';
}

/* PulseAudio offers "what is being played" as an input: no microphone. */
static int is_monitor(const sys *s, const ma_device_info *d)
{
    size_t n = strlen(d->id.pulse);
    return s->ma.backend == ma_backend_pulseaudio && n > 8 && strcmp(d->id.pulse + n - 8, ".monitor") == 0;
}

static void add(sys *s, const ma_device_info *d, int input)
{
    audio_devinfo *i;
    if (s->n == AUDIO_LIST_MAX || (input && is_monitor(s, d)))
        return;
    i = &s->info[s->n];
    memset(i, 0, sizeof *i);
    s->raw[s->n] = d->id;
    make_id(s, &d->id, i->id);
    audio_copy_name(i->name, sizeof i->name, d->name, strlen(d->name));
    i->input = (uint8_t)input;
    i->is_default = d->isDefault != 0;
    s->n++;
}

/* On macOS a headset that is the default output is also marked as the default
 * input, whether it is or not. The true one is always marked, so where there
 * are two, it is the one that is not the default output. */
static void one_default_input(sys *s)
{
    size_t i, j, marked = 0;
    for (i = 0; i < s->n; i++)
        marked += s->info[i].input && s->info[i].is_default;
    if (marked < 2)
        return;
    for (i = 0; i < s->n; i++)
        for (j = 0; j < s->n; j++)
            if (s->info[i].input && !s->info[j].input && s->info[j].is_default && strcmp(s->info[i].id, s->info[j].id) == 0)
                s->info[i].is_default = 0;
}

static int sys_list(void *ctx, audio_devinfo *out, size_t max)
{
    sys *s = ctx;
    ma_device_info *play = NULL, *capture = NULL;
    ma_uint32 nplay = 0, ncapture = 0, i;
    ma_result r = ma_context_get_devices(&s->ma, &play, &nplay, &capture, &ncapture);
    s->n = 0;
    if (r != MA_SUCCESS) {
        log_debug(TE(voice_log_no_list), ma_result_description(r));
        return -1;
    }
    /* ALSA can have dozens of outputs: they must not crowd out the microphones. */
    for (i = 0; i < ncapture && i < AUDIO_LIST_MAX / 2; i++)
        add(s, &capture[i], 1);
    for (i = 0; i < nplay; i++)
        add(s, &play[i], 0);
    one_default_input(s);
    if (s->n > max)
        s->n = max;
    if (s->n > 0)
        memcpy(out, s->info, s->n * sizeof *out);
    return (int)s->n;
}

static void on_data(ma_device *ma, void *out, const void *in, ma_uint32 n)
{
    sys_dev *d = ma->pUserData;
    if (d->input)
        audio_port_capture(d->port, in, n);
    else
        audio_port_play(d->port, out, n);
}

static void on_notice(const ma_device_notification *e)
{
    sys_dev *d = e->pDevice->pUserData;
    if (e->type == ma_device_notification_type_stopped && a32_load(&d->closing) == 0)
        audio_port_lost(d->port);
}

static void sys_close(void *dev)
{
    sys_dev *d = dev;
    a32_store(&d->closing, 1);
    audio_stream_closed(d->stream);
    ma_device_uninit(&d->ma);
    free(d);
}

/* miniaudio's words for the end of a sentence. */
static void detail_of(ma_result r, char *out, size_t cap)
{
    const char *text = ma_result_description(r);
    size_t n = strlen(text);
    while (n > 0 && text[n - 1] == '.')
        n--;
    audio_copy_name(out, cap, text, n);
}

static audio_err sys_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    sys *s = ctx;
    int input = w->stream == AUDIO_INPUT;
    ma_device_config c = ma_device_config_init(input ? ma_device_type_capture : ma_device_type_playback);
    const ma_device_id *id = NULL;
    ma_result r;
    sys_dev *d;
    size_t i;
    if (none_allowed(input ? TE(voice_log_refused_microphone) : TE(voice_log_refused_output)))
        return AUDIO_ERR_DENIED;
    if (s == NULL)
        return AUDIO_ERR_OTHER;
    for (i = 0; i < s->n && id == NULL; i++)
        if (s->info[i].input == input && strcmp(s->info[i].id, w->id) == 0) {
            id = &s->raw[i];
            memcpy(out->name, s->info[i].name, sizeof out->name);
        }
    if (id == NULL && w->id[0] != '\0')
        return AUDIO_ERR_GONE;
    d = calloc(1, sizeof *d);
    if (d == NULL)
        return AUDIO_ERR_OTHER;
    d->port = w->port;
    d->input = input;
    c.sampleRate = AUDIO_RATE;
    c.periodSizeInFrames = w->block;
    c.periods = w->blocks;
    c.performanceProfile = ma_performance_profile_low_latency;
    c.noFixedSizedCallback = MA_TRUE;     /* another buffer, for equal blocks nobody needs */
    c.noPreSilencedOutputBuffer = MA_TRUE; /* the port does it */
    c.dataCallback = on_data;
    c.notificationCallback = on_notice;
    c.pUserData = d;
    c.capture.pDeviceID = input ? id : NULL;
    c.capture.format = ma_format_f32;
    c.capture.channels = 1;
    c.playback.pDeviceID = input ? NULL : id;
    c.playback.format = ma_format_f32;
    c.playback.channels = 1;
    c.wasapi.usage = ma_wasapi_usage_pro_audio; /* MMCSS for its thread */
    c.wasapi.noAutoStreamRouting = MA_TRUE;
    c.pulse.pStreamNamePlayback = T(voice_device_stream);
    c.pulse.pStreamNameCapture = T(voice_device_stream);
    r = ma_device_init(&s->ma, &c, &d->ma);
    if (r != MA_SUCCESS) {
        detail_of(r, out->detail, sizeof out->detail);
        free(d);
        return err_of(r);
    }
#ifdef MA_SUPPORT_WASAPI
    if (s->ma.backend == ma_backend_wasapi)
        d->stream = input ? d->ma.wasapi.pAudioClientCapture : d->ma.wasapi.pAudioClientPlayback;
#endif
    audio_stream_opened(d->stream);
    r = ma_device_start(&d->ma);
    if (r != MA_SUCCESS || audio_stream_stopped()) {
        detail_of(r, out->detail, sizeof out->detail);
        sys_close(d);
        return r != MA_SUCCESS ? err_of(r) : AUDIO_ERR_OTHER;
    }
    {
        ma_uint32 period = input ? d->ma.capture.internalPeriodSizeInFrames : d->ma.playback.internalPeriodSizeInFrames;
        ma_uint32 rate = input ? d->ma.capture.internalSampleRate : d->ma.playback.internalSampleRate;
        ma_uint32 periods = input || s->ma.backend == ma_backend_coreaudio ? 1 : d->ma.playback.internalPeriods;
        if (rate > 0)
            out->latency_us = (uint32_t)((uint64_t)period * periods * 1000000u / rate);
        if (input)
            log_debug(TE(voice_log_input_open), (unsigned)periods, (unsigned)period, (unsigned)rate);
        else
            log_debug(TE(voice_log_output_open), (unsigned)periods, (unsigned)period, (unsigned)rate);
    }
    if (out->name[0] == '\0') { /* the system chose */
        char name[MA_MAX_DEVICE_NAME_LENGTH + 1];
        size_t n = 0;
        if (ma_device_get_name(&d->ma, input ? ma_device_type_capture : ma_device_type_playback, name, sizeof name, &n) ==
            MA_SUCCESS)
            audio_copy_name(out->name, sizeof out->name, name, strlen(name));
    }
    *dev = d;
    return AUDIO_OK;
}

static int sys_alive(void *dev)
{
    sys_dev *d = dev;
    return ma_device_get_state(&d->ma) == ma_device_state_started;
}

const audio_backend audio_backend_system = {"system",  sys_start, sys_stop,  sys_list,
                                            sys_open, sys_close, sys_alive, NULL};
