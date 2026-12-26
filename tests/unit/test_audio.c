/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* src/audio/: which device a stream has and when (a fake backend and time
 * passed in), the null and file devices, push-to-talk (a fake source), and
 * the voice thread. No test opens a device of the computer. */
#include "harness.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "audio/audio.h"
#include "audio/wavout.h"
#include "audio/backend.h"
#include "audio/ptt.h"
#include "audio/vthread.h"
#include "core/atomic.h"
#include "core/log.h"
#include "net/loop.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/voice.h"

/* A text with its values. */
static char filled[512];
#define FILLED(...) ((void)text_snprintf(filled, sizeof filled, __VA_ARGS__), filled)

#define SEC 1000000u

/* ---- a fake sound system --------------------------------------------------------- */

#define FAKES 6

typedef struct {
    audio_devinfo info[FAKES];
    size_t n;
    int started, dead;        /* dead: list fails */
    int no_start;
    audio_err refuse;         /* open answers this */
    int mute;                 /* opened devices never call back */
    int opens, closes, input_opens, lists;
    char last[AUDIO_ID_MAX];
    uint32_t block;
    struct {
        int used, alive;
        audio_stream stream;
        audio_port *port;
        char id[AUDIO_ID_MAX];
    } dev[8];
} fake;

static fake *the_fake; /* close and alive get only the device */

static audio_err fake_start(void *arg, void **ctx)
{
    fake *f = arg;
    if (f->no_start)
        return AUDIO_ERR_OTHER;
    f->started++;
    *ctx = f;
    return AUDIO_OK;
}

static void fake_stop(void *ctx)
{
    fake *f = ctx;
    size_t i;
    for (i = 0; i < 8; i++)
        T_ASSERT(!f->dev[i].used); /* devices are closed before */
    f->started--;
}

static int fake_list(void *ctx, audio_devinfo *out, size_t max)
{
    fake *f = ctx;
    f->lists++;
    if (f->dead)
        return -1;
    T_ASSERT(f->n <= max);
    memcpy(out, f->info, f->n * sizeof *out);
    return (int)f->n;
}

static audio_err fake_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    fake *f = ctx;
    size_t i;
    T_ASSERT(f != NULL && f->started == 1);
    f->opens++;
    f->input_opens += w->stream == AUDIO_INPUT;
    f->block = w->block;
    memcpy(f->last, w->id, sizeof f->last);
    if (f->refuse != AUDIO_OK)
        return f->refuse;
    for (i = 0; i < f->n && strcmp(f->info[i].id, w->id) != 0; i++) {
    }
    if (i == f->n)
        return AUDIO_ERR_GONE;
    memcpy(out->name, f->info[i].name, sizeof out->name);
    out->latency_us = w->block * w->blocks * 1000u / 48u;
    for (i = 0; i < 8 && f->dev[i].used; i++) {
    }
    T_ASSERT(i < 8);
    f->dev[i].used = f->dev[i].alive = 1;
    f->dev[i].stream = w->stream;
    f->dev[i].port = w->port;
    memcpy(f->dev[i].id, w->id, sizeof f->dev[i].id);
    *dev = &f->dev[i];
    return AUDIO_OK;
}

static void fake_close(void *dev)
{
    size_t i;
    for (i = 0; i < 8; i++)
        if (dev == &the_fake->dev[i])
            the_fake->dev[i].used = 0;
    the_fake->closes++;
}

static int fake_alive(void *dev)
{
    size_t i;
    for (i = 0; i < 8; i++)
        if (dev == &the_fake->dev[i])
            return the_fake->dev[i].alive;
    return 0;
}

static const audio_backend fake_backend = {"fake",    fake_start, fake_stop,  fake_list,
                                           fake_open, fake_close, fake_alive, NULL};

static void fake_add(fake *f, const char *id, const char *name, int input, int def)
{
    audio_devinfo *d = &f->info[f->n++];
    memset(d, 0, sizeof *d);
    memcpy(d->id, id, strlen(id));
    memcpy(d->name, name, strlen(name));
    d->input = (uint8_t)input;
    d->is_default = (uint8_t)def;
}

static void fake_remove(fake *f, const char *id)
{
    size_t i;
    for (i = 0; i < f->n; i++)
        if (strcmp(f->info[i].id, id) == 0) {
            memmove(&f->info[i], &f->info[i + 1], (f->n - i - 1) * sizeof f->info[0]);
            f->n--;
            return;
        }
}

static void fake_default(fake *f, const char *id, int input)
{
    size_t i;
    for (i = 0; i < f->n; i++)
        if (f->info[i].input == input)
            f->info[i].is_default = strcmp(f->info[i].id, id) == 0;
}

/* What the callbacks saw. */
typedef struct {
    size_t heard, played;
    size_t biggest;
    float level;              /* the microphone gives it, the outputs play it */
    float got;                /* the last sample heard */
    unsigned streams;
    int notified;
    size_t unclean;           /* samples that were not silence before */
    a32 n;                    /* samples, for tests with threads */
} seen;

static void on_mic(void *ud, const float *pcm, size_t n)
{
    seen *s = ud;
    s->heard += n;
    s->got = pcm[n - 1];
    if (n > s->biggest)
        s->biggest = n;
    a32_add(&s->n, (uint32_t)n);
}

static void on_play(void *ud, audio_stream out, float *pcm, size_t n)
{
    seen *s = ud;
    size_t i, loud = 0;
    s->played += n;
    s->streams |= 1u << out;
    if (n > s->biggest)
        s->biggest = n;
    for (i = 0; i < n; i++) {
        loud += pcm[i] > 0.0f || pcm[i] < 0.0f;
        pcm[i] = s->level;
    }
    s->unclean += loud;
    a32_add(&s->n, (uint32_t)n);
}

static void on_notify(void *ud) { ((seen *)ud)->notified++; }

/* Lets the fake devices run and the time pass, 10 ms at a time. */
static uint64_t pass(audio *a, fake *f, uint64_t now, uint64_t us, float mic)
{
    uint64_t end = now + us;
    float pcm[480];
    size_t i;
    for (; now < end; now += 10000) {
        for (i = 0; i < 8; i++) {
            size_t k;
            if (!f->dev[i].used || !f->dev[i].alive || f->mute)
                continue;
            for (k = 0; k < 480; k++)
                pcm[k] = mic;
            if (f->dev[i].stream == AUDIO_INPUT)
                audio_port_capture(f->dev[i].port, pcm, 480);
            else
                audio_port_play(f->dev[i].port, pcm, 480);
        }
        (void)audio_poll(a, now);
    }
    return now;
}

static audio_event want_event(audio *a, audio_event_type type)
{
    audio_event e;
    memset(&e, 0, sizeof e);
    while (audio_next_event(a, &e))
        if (e.type == type)
            return e;
    t_fail(__FILE__, __LINE__, "event %d did not come", (int)type);
    return e;
}

static int no_event(audio *a)
{
    audio_event e;
    while (audio_next_event(a, &e))
        if (e.type != AUDIO_EV_LIST)
            return 0;
    return 1;
}

static audio_state state_of(audio *a, audio_stream s)
{
    audio_status st;
    audio_get_status(a, s, &st);
    return st.state;
}

static audio *new_fake(fake *f, seen *s)
{
    audio_config c;
    memset(f, 0, sizeof *f);
    memset(s, 0, sizeof *s);
    memset(&c, 0, sizeof c);
    the_fake = f;
    c.backend = &fake_backend;
    c.backend_arg = f;
    c.manual = 1;
    c.capture = on_mic;
    c.play = on_play;
    c.notify = on_notify;
    c.ud = s;
    return audio_new(&c);
}

static void test_streams(void)
{
    fake f;
    seen s;
    audio *a = new_fake(&f, &s);
    audio_devinfo list[8];
    audio_status st;
    audio_event e;
    uint64_t now = 1000 * SEC;
    int looks;

    T_CASE("nothing is touched before it is used");
    fake_add(&f, "mic1", "Desk microphone", 1, 1);
    fake_add(&f, "out1", "Desk speakers", 0, 1);
    fake_add(&f, "out2", "USB headset", 0, 0);
    T_ASSERT(a != NULL);
    T_ASSERT(audio_poll(a, now) == UINT64_MAX);
    T_EQ_INT(f.started, 0);

    T_CASE("list");
    T_EQ_INT(audio_list(a, list, 8, 0), 0);
    (void)audio_poll(a, now);
    want_event(a, AUDIO_EV_LIST);
    T_EQ_INT(s.notified, 1);
    T_EQ_INT(audio_list(a, list, 8, 0), 3);
    T_EQ_STR(list[2].name, "USB headset");
    T_EQ_INT(f.opens, 0);
    (void)audio_poll(a, now);

    T_CASE("listening does not open the microphone");
    s.level = 0.5f;
    audio_use(a, AUDIO_HEADSET, 1);
    T_EQ_INT(audio_select(a, AUDIO_SPEAKER, "out2"), 0);
    audio_use(a, AUDIO_SPEAKER, 1);
    (void)audio_poll(a, now);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_OPENING); /* no block came yet */
    now = pass(a, &f, now, SEC, 0.25f);
    audio_get_status(a, AUDIO_HEADSET, &st);
    T_EQ_INT(st.state, AUDIO_ON);
    T_EQ_INT(st.follows_default, 1);
    T_EQ_STR(st.name, "Desk speakers");
    T_EQ_STR(st.id, "out1");
    T_EQ_INT(st.latency_us, 20000);
    audio_get_status(a, AUDIO_SPEAKER, &st);
    T_EQ_STR(st.name, "USB headset");
    T_EQ_INT(st.follows_default, 0);
    T_EQ_INT(s.streams, (1u << AUDIO_HEADSET) | (1u << AUDIO_SPEAKER));
    T_EQ_INT(f.input_opens, 0);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_OFF);
    e = want_event(a, AUDIO_EV_OPENED);
    T_EQ_INT(e.stream, AUDIO_HEADSET);
    T_EQ_STR(e.text, FILLED(TE(voice_log_opened_headset), "Desk speakers"));
    want_event(a, AUDIO_EV_OPENED);
    T_EQ_INT(s.unclean, 0);

    T_CASE("microphone");
    audio_use(a, AUDIO_INPUT, 1);
    now = pass(a, &f, now, SEC, 0.25f);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    T_ASSERT(s.heard > 40000 && s.got > 0.24f && s.got < 0.26f);
    T_EQ_INT(f.opens, 3);

    T_CASE("silent microphone");
    now = pass(a, &f, now, 6 * SEC, 0.0f);
    audio_get_status(a, AUDIO_INPUT, &st);
    T_EQ_INT(st.state, AUDIO_ON);
    T_EQ_INT(st.silent, 1);
    T_ASSERT(st.text[0] != '\0');
    now = pass(a, &f, now, SEC, 0.1f);
    audio_get_status(a, AUDIO_INPUT, &st);
    T_EQ_INT(st.silent, 0);
    T_EQ_STR(st.text, "");

    T_CASE("the default changes: only who follows it moves");
    T_EQ_INT(f.closes, 0);
    fake_default(&f, "out2", 0);
    now = pass(a, &f, now, 3 * SEC, 0.1f);
    audio_get_status(a, AUDIO_HEADSET, &st);
    T_EQ_STR(st.id, "out2");
    T_EQ_INT(st.state, AUDIO_ON);
    T_EQ_INT(f.closes, 1);
    e = want_event(a, AUDIO_EV_DEFAULT);
    T_EQ_INT(e.stream, AUDIO_HEADSET);
    fake_default(&f, "out1", 0);
    now = pass(a, &f, now, 3 * SEC, 0.1f);
    want_event(a, AUDIO_EV_DEFAULT);

    T_CASE("a chosen device goes: its stream waits for it");
    fake_remove(&f, "out2");
    now = pass(a, &f, now, 5 * SEC, 0.1f);
    e = want_event(a, AUDIO_EV_LOST);
    T_EQ_INT(e.stream, AUDIO_SPEAKER);
    T_EQ_STR(e.text, FILLED(TE(voice_device_lost_speaker), "USB headset"));
    T_ASSERT(no_event(a)); /* told once */
    audio_get_status(a, AUDIO_SPEAKER, &st);
    T_EQ_INT(st.state, AUDIO_MISSING);
    T_EQ_STR(st.text, T(voice_device_not_connected_speaker));
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    fake_add(&f, "out2", "USB headset", 0, 0);
    now = pass(a, &f, now, 3 * SEC, 0.1f);
    T_EQ_INT(state_of(a, AUDIO_SPEAKER), AUDIO_ON);
    e = want_event(a, AUDIO_EV_OPENED);
    T_EQ_INT(e.stream, AUDIO_SPEAKER);

    T_CASE("latency: all are opened again");
    f.opens = 0;
    audio_set_latency(a, AUDIO_LATENCY_LOW);
    now = pass(a, &f, now, SEC, 0.1f);
    T_EQ_INT(f.opens, 3);
    T_EQ_INT(f.block, 240);
    audio_set_latency(a, AUDIO_LATENCY_LOW);
    now = pass(a, &f, now, SEC, 0.1f);
    T_EQ_INT(f.opens, 3);

    T_CASE("another choice moves the stream");
    T_EQ_INT(audio_select(a, AUDIO_SPEAKER, ""), 0);
    now = pass(a, &f, now, SEC, 0.1f);
    audio_get_status(a, AUDIO_SPEAKER, &st);
    T_EQ_STR(st.id, "out1");
    T_EQ_INT(st.follows_default, 1);
    T_EQ_INT(audio_select(a, AUDIO_SPEAKER, "with blank"), -1);
    T_EQ_INT(audio_select(a, AUDIO_STREAMS, ""), -1);

    T_CASE("off closes, and nothing is watched any more");
    audio_use(a, AUDIO_INPUT, 0);
    audio_use(a, AUDIO_HEADSET, 0);
    audio_use(a, AUDIO_SPEAKER, 0);
    looks = f.lists;
    T_ASSERT(audio_poll(a, now) == UINT64_MAX);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_OFF);
    T_EQ_INT(f.lists, looks);
    audio_use(a, AUDIO_INPUT, 1);
    (void)audio_poll(a, now);
    audio_free(a); /* checks in fake_stop that it is closed */
    T_EQ_INT(f.started, 0);
}

static void test_trouble(void)
{
    fake f;
    seen s;
    audio *a = new_fake(&f, &s);
    audio_status st;
    audio_event e;
    uint64_t now = 50 * SEC;
    int opens;

    T_CASE("no microphone: listening works");
    fake_add(&f, "out1", "Speakers", 0, 1);
    audio_use(a, AUDIO_INPUT, 1);
    audio_use(a, AUDIO_HEADSET, 1);
    now = pass(a, &f, now, 7 * SEC, 0.0f);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    audio_get_status(a, AUDIO_INPUT, &st);
    T_EQ_INT(st.state, AUDIO_MISSING);
    T_EQ_STR(st.text, T(voice_device_no_microphone));
    e = want_event(a, AUDIO_EV_FAILED);
    T_EQ_INT(e.stream, AUDIO_INPUT);
    want_event(a, AUDIO_EV_OPENED);
    T_ASSERT(no_event(a));
    fake_add(&f, "mic", "Microphone", 1, 1); /* one is plugged in */
    now = pass(a, &f, now, 3 * SEC, 0.1f);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    e = want_event(a, AUDIO_EV_OPENED);
    T_EQ_INT(e.stream, AUDIO_INPUT);

    T_CASE("a device stops by itself and is opened again");
    f.dev[0].alive = f.dev[1].alive = 0;
    now = pass(a, &f, now, SEC, 0.1f);
    want_event(a, AUDIO_EV_LOST);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    while (audio_next_event(a, &e)) {
    }

    T_CASE("a device says that it stopped");
    opens = f.opens;
    audio_port_lost(f.dev[0].port);
    now = pass(a, &f, now, SEC, 0.1f);
    T_EQ_INT(f.opens, opens + 1);
    want_event(a, AUDIO_EV_LOST);
    want_event(a, AUDIO_EV_OPENED);

    T_CASE("a long gap between polls is no stall");
    now += 3600u * (uint64_t)SEC;
    opens = f.opens;
    now = pass(a, &f, now, SEC, 0.1f);
    T_EQ_INT(f.opens, opens);
    T_ASSERT(no_event(a));

    T_CASE("blocks stop coming");
    f.mute = 1;
    now = pass(a, &f, now, 4 * SEC, 0.1f);
    want_event(a, AUDIO_EV_LOST);
    f.mute = 0;
    now = pass(a, &f, now, 6 * SEC, 0.1f);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    while (audio_next_event(a, &e)) {
    }

    T_CASE("the sound system goes and comes back");
    f.dead = 1;
    now = pass(a, &f, now, 4 * SEC, 0.1f);
    T_EQ_INT(f.started, 0);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_FAILED);
    want_event(a, AUDIO_EV_LOST);
    f.dead = 0;
    now = pass(a, &f, now, 6 * SEC, 0.1f);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    audio_free(a);

    T_CASE("not allowed, busy: said once for each reason");
    a = new_fake(&f, &s);
    fake_add(&f, "mic", "Microphone", 1, 1);
    f.refuse = AUDIO_ERR_DENIED;
    audio_use(a, AUDIO_INPUT, 1);
    now = pass(a, &f, now, 12 * SEC, 0.1f);
    T_ASSERT(f.opens >= 2 && f.opens <= 4);
    audio_get_status(a, AUDIO_INPUT, &st);
    T_EQ_INT(st.state, AUDIO_FAILED);
    T_ASSERT(st.denied);
    T_EQ_STR(st.text, T(voice_device_denied_microphone));
    want_event(a, AUDIO_EV_FAILED);
    T_ASSERT(no_event(a));
    f.refuse = AUDIO_ERR_BUSY;
    now = pass(a, &f, now, 6 * SEC, 0.1f);
    e = want_event(a, AUDIO_EV_FAILED);
    T_EQ_STR(e.text, TE(voice_device_busy_microphone));
    f.refuse = AUDIO_OK;
    f.mute = 1; /* opens, but gives nothing */
    now = pass(a, &f, now, 10 * SEC, 0.1f);
    e = want_event(a, AUDIO_EV_FAILED);
    T_EQ_STR(e.text, FILLED(TE(voice_device_failed_why_microphone), TE(voice_device_no_life)));
    T_ASSERT(no_event(a));
    f.mute = 0;
    now = pass(a, &f, now, 6 * SEC, 0.1f);
    want_event(a, AUDIO_EV_OPENED);
    audio_free(a);

    T_CASE("no sound system");
    a = new_fake(&f, &s);
    f.no_start = 1;
    fake_add(&f, "out1", "Speakers", 0, 1);
    audio_use(a, AUDIO_HEADSET, 1);
    now = pass(a, &f, now, SEC, 0.0f);
    audio_get_status(a, AUDIO_HEADSET, &st);
    T_EQ_INT(st.state, AUDIO_FAILED);
    T_EQ_STR(st.text, FILLED(T(voice_device_failed_why_headset), T(voice_device_no_answer)));
    f.no_start = 0;
    (void)pass(a, &f, now, 6 * SEC, 0.0f);
    T_EQ_INT(state_of(a, AUDIO_HEADSET), AUDIO_ON);
    audio_free(a);
}

static void test_blocks(void)
{
    fake f;
    seen s;
    audio *a = new_fake(&f, &s);
    float big[2500];
    size_t i;
    T_CASE("big blocks are cut, bad samples do not get out");
    fake_add(&f, "out", "Speakers", 0, 1);
    audio_use(a, AUDIO_HEADSET, 1);
    (void)audio_poll(a, SEC);
    s.level = 7.0f;
    audio_port_play(f.dev[0].port, big, 2500);
    T_EQ_INT(s.played, 2500);
    T_EQ_INT(s.biggest, AUDIO_BLOCK_MAX);
    T_ASSERT(big[0] <= 1.0f && big[2499] >= 1.0f);
    s.level = (float)strtod("nan", NULL);
    audio_port_play(f.dev[0].port, big, 100);
    T_ASSERT(big[50] >= 0.0f && big[50] <= 0.0f);
    s.level = -3.0f;
    audio_port_play(f.dev[0].port, big, 100);
    T_ASSERT(big[50] >= -1.0f && big[50] <= -1.0f);
    for (i = 0; i < 2500; i++)
        big[i] = 0.5f;
    audio_port_capture(f.dev[0].port, big, 2500);
    T_EQ_INT(s.heard, 2500);
    audio_free(a);
}

/* ---- null and files ---------------------------------------------------------------- */

static void write_wav(const char *path, unsigned kind, unsigned ch, unsigned bits, uint32_t rate, const uint8_t *data,
                      size_t n)
{
    uint8_t h[52];
    size_t i;
    FILE *w = fopen(path, "wb");
    uint32_t v[9];
    static const uint8_t size[9] = {4, 2, 2, 4, 4, 2, 2, 0, 0};
    uint8_t *p = h + 16;
    T_ASSERT(w != NULL);
    if (w == NULL)
        return;
    memset(h, 0, sizeof h);
    memcpy(h, "RIFF\0\0\0\0WAVEfmt ", 16);
    v[0] = 16;
    v[1] = kind;
    v[2] = ch;
    v[3] = rate;
    v[4] = rate * ch * bits / 8;
    v[5] = ch * bits / 8;
    v[6] = bits;
    for (i = 0; i < 7; i++) {
        uint8_t k;
        for (k = 0; k < size[i]; k++)
            *p++ = (uint8_t)(v[i] >> (8 * k));
    }
    memcpy(p, "data", 4);
    for (i = 0; i < 4; i++)
        p[4 + i] = (uint8_t)(n >> (8 * i));
    fwrite(h, 1, 44, w);
    fwrite(data, 1, n, w);
    fclose(w);
}

static void test_devices(void)
{
    seen s;
    audio_config c;
    audio *a;
    audio_status st;
    audio_devinfo list[4];
    uint64_t now = 7 * SEC, next;
    /* two channels of 16 bits: 0.5 and 0.25 */
    static const uint8_t stereo[8] = {0x00, 0x40, 0x00, 0x20, 0x00, 0xc0, 0x00, 0xe0};
    static const uint8_t f32[4] = {0x00, 0x00, 0x00, 0xbf}; /* -0.5 */
    static const uint8_t s24[3] = {0x00, 0x00, 0xc0};       /* -0.5 */
    uint8_t head[44 + 4800];
    FILE *f;
    size_t n, i;

    T_CASE("null device");
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    c.backend = &audio_backend_null;
    c.capture = on_mic;
    c.play = on_play;
    c.ud = &s;
    c.manual = 1;
    a = audio_new(&c);
    (void)audio_list(a, list, 4, 0);
    (void)audio_poll(a, now);
    T_EQ_INT(audio_list(a, list, 4, 0), 2);
    audio_use(a, AUDIO_INPUT, 1);
    audio_use(a, AUDIO_HEADSET, 1);
    next = audio_poll(a, now);
    T_ASSERT(next > now && next <= now + 10000);
    for (n = 0; n < 100; n++)
        next = audio_poll(a, now += 10000);
    T_EQ_INT(s.heard, 48000);
    T_EQ_INT(s.played, 48000);
    T_ASSERT(next <= now + 10000);
    T_EQ_INT(state_of(a, AUDIO_INPUT), AUDIO_ON);
    (void)audio_poll(a, now += 5 * SEC); /* what is long past is not made up for */
    T_EQ_INT(s.played, 48480);
    T_EQ_INT(audio_select(a, AUDIO_HEADSET, "file:build/unit-audio-x.wav"), 0); /* files are for tests only */
    (void)audio_poll(a, now += 10000);
    T_ASSERT(state_of(a, AUDIO_HEADSET) != AUDIO_ON);
    audio_free(a);
    f = fopen("build/unit-audio-x.wav", "rb");
    T_ASSERT(f == NULL);

    T_CASE("files beside the backend's devices");
    write_wav("build/unit audio.wav", 1, 2, 16, 48000, stereo, sizeof stereo);
    memset(&s, 0, sizeof s);
    s.level = 0.5f;
    c.test_devices = 1;
    a = audio_new(&c);
    T_EQ_INT(audio_select(a, AUDIO_INPUT, "file:build/unit%20audio.wav"), 0);
    T_EQ_INT(audio_select(a, AUDIO_SPEAKER, "file:build/unit%2Daudio-out.wav"), 0);
    audio_use(a, AUDIO_INPUT, 1);
    audio_use(a, AUDIO_SPEAKER, 1);
    audio_use(a, AUDIO_HEADSET, 1);
    for (n = 0; n <= 5; n++)
        (void)audio_poll(a, now += 10000);
    T_EQ_INT(s.heard, 2400);
    T_ASSERT(s.got > -0.3751f && s.got < -0.3749f); /* the mean of its channels */
    audio_get_status(a, AUDIO_INPUT, &st);
    T_EQ_STR(st.name, "unit audio.wav");
    T_EQ_INT(s.streams, (1u << AUDIO_HEADSET) | (1u << AUDIO_SPEAKER));
    audio_free(a);
    f = fopen("build/unit-audio-out.wav", "rb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        n = fread(head, 1, sizeof head, f);
        T_EQ_INT(n, sizeof head);
        T_EQ_INT(fgetc(f), EOF);
        fclose(f);
        T_ASSERT(memcmp(head, "RIFF", 4) == 0 && head[40] == (4800 & 255) && head[41] == 4800 >> 8);
        T_EQ_INT(head[44] | head[45] << 8, 16384); /* 0.5 */
    }

    T_CASE("formats, and what is not one");
    write_wav("build/unit audio.wav", 3, 1, 32, 48000, f32, sizeof f32);
    for (n = 0; n < 6; n++) {
        static const char *const text[6] = {"", "", "48 kHz", "not a WAV", "no sound", "cannot be read"};
        if (n == 1)
            write_wav("build/unit audio.wav", 1, 1, 24, 48000, s24, sizeof s24);
        if (n == 2)
            write_wav("build/unit audio.wav", 1, 1, 16, 44100, s24, 2);
        if (n == 3 && (f = fopen("build/unit audio.wav", "wb")) != NULL) {
            for (now += SEC; ftell(f) < 100;)
                fputc('R', f);
            fclose(f);
        }
        if (n == 4)
            write_wav("build/unit audio.wav", 1, 1, 16, 48000, s24, 0);
        if (n == 5)
            remove("build/unit audio.wav");
        memset(&s, 0, sizeof s);
        a = audio_new(&c);
        T_EQ_INT(audio_select(a, AUDIO_INPUT, "file:build/unit%20audio.wav"), 0);
        audio_use(a, AUDIO_INPUT, 1);
        for (i = 0; i < 3; i++)
            (void)audio_poll(a, now += 10000);
        audio_get_status(a, AUDIO_INPUT, &st);
        if (n < 2) {
            T_EQ_INT(st.state, AUDIO_ON);
            T_ASSERT(s.got > -0.5001f && s.got < -0.4999f);
        } else {
            T_EQ_INT(st.state, AUDIO_FAILED);
            T_ASSERT(strstr(st.text, text[n]) != NULL);
        }
        audio_free(a);
    }
    remove("build/unit-audio-out.wav");
}

/* The file of n samples: their number by its length, or -1 when the header does not say the same. */
static long wav_len(const char *path, int16_t *pcm, size_t cap)
{
    FILE *f = fopen(path, "rb");
    uint8_t h[44], b[2];
    long n = 0, said;
    if (f == NULL || fread(h, 1, sizeof h, f) != sizeof h) {
        if (f != NULL)
            fclose(f);
        return -1;
    }
    said = (long)(h[40] | (uint32_t)h[41] << 8 | (uint32_t)h[42] << 16 | (uint32_t)h[43] << 24);
    for (; fread(b, 1, 2, f) == 2; n++)
        if ((size_t)n < cap)
            pcm[n] = (int16_t)(uint16_t)(b[0] | b[1] << 8);
    fclose(f);
    return said == 2 * n ? n : -1;
}

static void test_wavout(void)
{
    static const char path[] = "build/unit-wavout.wav";
    static float x[48000];
    static int16_t y[48000 * 3];
    static const float odd[6] = {2.0f, -2.0f, 1.0f, -1.0f, 0.0f, 0.5f};
    float nan6[6];
    wavout *w;
    size_t i, wrong = 0;
    long n;
    T_CASE("a recording has every sample, in its place");
    for (i = 0; i < 48000; i++)
        x[i] = (float)((int)(i % 20011) - 10000) / 32767.0f;
    w = wavout_open(path);
    T_ASSERT(w != NULL);
    for (n = 0; w != NULL && n < 3; n++)
        for (i = 0; i < 48000; i += 480)
            wavout_put(w, x + i, 480);
    wavout_close(w);
    T_EQ_INT(wav_len(path, y, 48000 * 3), 48000 * 3);
    for (i = 0; i < 48000 * 3; i++)
        wrong += y[i] != (int)(i % 48000 % 20011) - 10000;
    T_EQ_INT(wrong, 0);

    T_CASE("a recording of what is too loud, or no number");
    w = wavout_open(path);
    T_ASSERT(w != NULL);
    memcpy(nan6, odd, sizeof nan6);
    nan6[4] = nanf("");
    if (w != NULL)
        wavout_put(w, nan6, 6);
    wavout_close(w);
    T_EQ_INT(wav_len(path, y, 6), 6);
    T_ASSERT(y[0] == 32767 && y[1] == -32767 && y[2] == 32767 && y[3] == -32767 && y[4] == -32767 && y[5] == 16384);

    T_CASE("a recording that gets more than the disk takes stays a good file");
    w = wavout_open(path);
    T_ASSERT(w != NULL);
    for (i = 0; w != NULL && i < 40; i++)
        wavout_put(w, x, 48000); /* 40 seconds in no time: some of it may be left out */
    wavout_close(w);
    n = wav_len(path, y, 48000);
    T_ASSERT(n >= 480000 && n <= 40 * 48000);
    T_ASSERT(y[0] == -10000 && y[47999] == 47999 % 20011 - 10000);

    T_CASE("a recording where none can be");
    T_ASSERT(wavout_open("build/no such directory/x.wav") == NULL);
    wavout_close(NULL);
    remove(path);
}

static void test_threaded(void)
{
    seen s;
    audio_config c;
    audio *a;
    audio_devinfo list[4];
    int i;
    T_CASE("with the device thread");
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    c.backend = &audio_backend_null;
    c.play = on_play;
    c.ud = &s;
    a = audio_new(&c);
    T_ASSERT(a != NULL);
    if (a == NULL)
        return;
    T_EQ_INT(audio_list(a, list, 4, 5000), 2);
    audio_use(a, AUDIO_HEADSET, 1);
    for (i = 0; i < 500 && a32_load(&s.n) < 4800; i++)
        thread_sleep_ms(10);
    T_ASSERT(a32_load(&s.n) >= 4800);
    audio_free(a);
    a = audio_new(&c); /* ends at once, too */
    audio_free(a);
    audio_free(NULL);
}

static void test_names(void)
{
    char out[8];
    T_CASE("names");
    audio_copy_name(out, sizeof out, "a\tb\xc3\xa9", 5);
    T_EQ_STR(out, "a b\xc3\xa9");
    audio_copy_name(out, sizeof out, "abcdef\xc3\xa9", 8); /* never half a character */
    T_EQ_STR(out, "abcdef");
    audio_copy_name(out, sizeof out, "a\xc3", 2);
    T_EQ_STR(out, "a?");
    audio_copy_name(out, sizeof out, "\n b \n", 5);
    T_EQ_STR(out, "b");
}

/* ---- push-to-talk ---------------------------------------------------------------------- */

typedef struct {
    uint8_t key[PTT_KEY_MAX + 1], mouse[16];
    uint8_t asked[PTT_KEY_MAX + 1];
    ptt_joy joy[2];
    char want[PTT_BINDINGS_MAX][PTT_ID_MAX];
    size_t nwant;
    int all, opened;
} keys;

static void *keys_open(void *arg)
{
    ((keys *)arg)->opened++;
    return arg;
}

static void keys_close(void *ctx) { ((keys *)ctx)->opened--; }

static int keys_down(void *ctx, ptt_kind kind, unsigned code)
{
    keys *k = ctx;
    if (kind == PTT_MOUSE)
        return k->mouse[code];
    k->asked[code] = 1;
    return k->key[code];
}

static void keys_want(void *ctx, const char ids[][PTT_ID_MAX], size_t n, int all)
{
    keys *k = ctx;
    k->nwant = n;
    k->all = all;
    memcpy(k->want, ids, n * sizeof k->want[0]);
}

static const ptt_joy *keys_joy(void *ctx, size_t i) { return i < 2 ? &((keys *)ctx)->joy[i] : NULL; }

static int keys_label(void *ctx, unsigned key, char *out, size_t cap)
{
    (void)ctx;
    (void)cap;
    if (key != 59)
        return 0;
    memcpy(out, "\xc3\x96", 3); /* a German keyboard */
    return 1;
}

static const ptt_source fake_keys = {keys_open, keys_close, keys_down, keys_want, NULL, keys_joy, keys_label};

static ptt_binding binding(const char *text)
{
    ptt_binding b;
    memset(&b, 0, sizeof b);
    T_EQ_INT(ptt_parse(slice_cstr(text), &b), 0);
    return b;
}

/* Polls for `us` in steps of 5 ms and gives the last state. */
static ptt_state hold(ptt *p, uint64_t *now, uint64_t us)
{
    ptt_state st;
    uint64_t end = *now + us;
    do
        ptt_poll(p, *now += PTT_POLL_US, &st);
    while (*now < end);
    return st;
}

static void test_ptt_text(void)
{
    static const char *const good[] = {
        "tx key LeftCtrl",       "tx mouse 4",           "radio2 joy 044f:b10a 5 T.16000M",
        "radio32 key F13",       "radio1 key A",         "tx key 7",
        "tx key Num5",           "tx key NumEnter",      "tx key Grave",
        "tx joy 044f:b10a:2 256", "tx key RightAlt",     "tx joy 231d:0200 1 VKB \xe2\x9c\x88 stick, left",
    };
    static const char *const bad[] = {
        "",           "tx",           "tx key",         "tx key Any",     "tx key A B",   "radio0 key A",
        "radio33 key A", "tx mouse 1", "tx mouse 9",    "tx joy a 0",     "tx joy a 257", "tx joy a",
        "rx key A",   "radio key A",  "tx key 77",      "tx pedal 1",
        "tx joy 0123456789012345678901234567890123456789012345678 1",
    };
    ptt_binding b, list[4];
    char out[PTT_TEXT_MAX], id[PTT_ID_MAX], long_text[PTT_LIST_TEXT_MAX];
    size_t i;
    unsigned code;
    T_CASE("binding text");
    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        b = binding(good[i]);
        T_EQ_INT(ptt_format(&b, out, sizeof out), strlen(good[i]));
        T_EQ_STR(out, good[i]);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memset(&b, 7, sizeof b);
        T_ASSERT(ptt_parse(slice_cstr(bad[i]), &b) == -1);
        T_EQ_INT(b.code, 0x0707);
    }
    b = binding("  TX   KEY  leftctrl ");
    T_EQ_INT(b.code, PTT_KEY_LEFT_CTRL);
    T_EQ_INT(b.action, PTT_SELECTED);
    b = binding("radio2 joy 044f:b10a 5 T.16000M");
    T_EQ_INT(b.action, 1);
    T_EQ_STR(b.joy, "044f:b10a");
    T_EQ_STR(b.name, "T.16000M");
    T_EQ_INT(ptt_format(&b, out, 10), 0); /* does not fit */
    T_EQ_STR(out, "");
    for (code = 0; code < 500; code++) { /* every key there is comes back */
        ptt_binding k;
        memset(&k, 0, sizeof k);
        k.kind = PTT_KEY;
        k.action = 31;
        k.code = (uint16_t)code;
        if (!ptt_valid(&k))
            continue;
        T_ASSERT(code <= PTT_KEY_MAX && ptt_format(&k, out, sizeof out) > 0);
        b = binding(out);
        T_EQ_INT(b.code, code);
    }

    T_CASE("lists");
    T_EQ_INT(ptt_parse_list(slice_cstr("tx key A; nonsense ;radio1 mouse 3;;tx joy 1:2 3 a b"), list, 4), 3);
    T_EQ_STR(list[2].name, "a b");
    memcpy(list[2].name, "a;\n", 4);
    T_EQ_INT(ptt_format_list(list, 3, long_text, sizeof long_text), strlen(long_text));
    T_EQ_STR(long_text, "tx key A; radio1 mouse 3; tx joy 1:2 3 a,");
    T_EQ_INT(ptt_parse_list(slice_cstr(long_text), list, 2), 2);
    T_EQ_INT(ptt_parse_list(slice_cstr(""), list, 2), 0);
    list[1].kind = 9;
    T_EQ_INT(ptt_format_list(list, 2, long_text, sizeof long_text), 0);

    T_CASE("labels");
#define LABEL(text, want)                            \
    do {                                             \
        b = binding(text);                           \
        T_ASSERT(ptt_label(NULL, &b, out, sizeof out) > 0); \
        T_EQ_STR(out, want);                         \
    } while (0)
    LABEL("tx key LeftCtrl", T(voice_key_left_ctrl));
    LABEL("tx key PageUp", T(voice_key_page_up));
    LABEL("tx key Num5", FILLED(T(voice_key_num_digit), 5u));
    LABEL("tx key F13", "F13");
    LABEL("tx key Q", "Q");
    LABEL("tx key Semicolon", ";");
    LABEL("tx key Space", T(voice_key_space));
    LABEL("tx mouse 4", FILLED(T(voice_key_mouse), 4u));
    LABEL("tx joy 044f:b10a 5 T.16000M", FILLED(T(voice_key_joystick), "T.16000M", 5u));
    LABEL("tx joy 044f:b10a 5", FILLED(T(voice_key_joystick_nameless), "044f:b10a", 5u));

    T_CASE("joystick ids");
    ptt_joy_id("030000004f0400000ab1000000000000", 1, id);
    T_EQ_STR(id, "044f:b10a");
    ptt_joy_id("030000004F0400000AB1000011010000", 12, id);
    T_EQ_STR(id, "044f:b10a:12");
    ptt_joy_id("05000000576972656c65737320436f6e", 2, id);
    T_EQ_STR(id, "guid-05000000576972656c65737320436f6e:2");
}

static void test_ptt(void)
{
    static keys k;
    ptt_config c;
    ptt *p;
    ptt_binding b[3], got;
    ptt_state st;
    uint64_t now = SEC;
    char out[32];
    unsigned i, asked;

    memset(&k, 0, sizeof k);
    memset(&c, 0, sizeof c);
    c.source = &fake_keys;
    c.source_arg = &k;
    c.limit_us = 10 * SEC;
    p = ptt_new(&c);
    T_ASSERT(p != NULL && k.opened == 1);

    T_CASE("press and release");
    b[0] = binding("tx key LeftCtrl");
    b[1] = binding("radio2 mouse 4");
    b[2] = binding("radio3 joy 044f:b10a 5 Stick");
    T_EQ_INT(ptt_bind(p, b, 3), 0);
    T_EQ_INT(k.nwant, 1);
    T_EQ_STR(k.want[0], "044f:b10a");
    st = hold(p, &now, 0);
    T_ASSERT(!st.selected && st.radios == 0);
    k.key[341] = 1;
    st = hold(p, &now, 0); /* in the very next poll */
    T_ASSERT(st.selected && st.radios == 0);
    k.mouse[4] = 1;
    st = hold(p, &now, 0);
    T_ASSERT(st.selected && st.radios == 2);
    k.key[341] = 0;
    st = hold(p, &now, 0); /* 5 ms without contact: a worn button */
    T_ASSERT(st.selected);
    k.key[341] = 1;
    st = hold(p, &now, 0);
    T_ASSERT(st.selected);
    k.key[341] = k.mouse[4] = 0;
    st = hold(p, &now, 15000);
    T_ASSERT(!st.selected && st.radios == 0);

    T_CASE("only bound keys are looked at");
    for (i = asked = 0; i <= PTT_KEY_MAX; i++)
        asked += k.asked[i];
    T_EQ_INT(asked, 1);

    T_CASE("joystick: gone means released, and back means released first");
    memcpy(k.joy[1].id, "044f:b10a", 10);
    st = hold(p, &now, 0);
    k.joy[1].down[0] = 1 << 4;
    st = hold(p, &now, 0);
    T_EQ_INT(st.radios, 4);
    k.joy[1].id[0] = '\0';
    st = hold(p, &now, 0);
    T_EQ_INT(st.radios, 0);
    k.joy[1].id[0] = '0';
    st = hold(p, &now, 50000);
    T_EQ_INT(st.radios, 0);
    k.joy[1].down[0] = 0;
    st = hold(p, &now, 0);
    k.joy[1].down[0] = 0x1f;
    st = hold(p, &now, 0);
    T_EQ_INT(st.radios, 4);
    k.joy[1].down[0] = 0;
    st = hold(p, &now, 20000);

    T_CASE("the limit");
    k.key[341] = 1;
    st = hold(p, &now, 9 * SEC);
    T_ASSERT(st.selected && !st.cut);
    st = hold(p, &now, 2 * SEC);
    T_ASSERT(!st.selected && st.cut);
    k.key[341] = 0;
    st = hold(p, &now, 20000);
    T_ASSERT(!st.selected && st.cut);
    k.key[341] = 1;
    st = hold(p, &now, 0);
    T_ASSERT(st.selected && !st.cut);

    T_CASE("release and new bindings: held keys count from the next press on");
    ptt_release(p);
    st = hold(p, &now, 100000);
    T_ASSERT(!st.selected);
    k.key[341] = 0;
    st = hold(p, &now, 0);
    k.key[341] = 1;
    st = hold(p, &now, 0);
    T_ASSERT(st.selected);
    T_EQ_INT(ptt_bind(p, b, 1), 0);
    T_EQ_INT(k.nwant, 0);
    st = hold(p, &now, 100000);
    T_ASSERT(!st.selected);
    k.key[341] = 0;
    b[1].code = 1; /* the left button */
    T_EQ_INT(ptt_bind(p, b, 2), -1);
    T_EQ_INT(ptt_bind(p, b, PTT_BINDINGS_MAX + 1), -1);

    T_CASE("learning");
    T_EQ_INT(ptt_learned(p, &got), -1);
    k.key[300] = 1; /* held all the time */
    k.joy[1].down[3] = 1;
    ptt_learn(p, 1);
    T_EQ_INT(k.all, 1);
    st = hold(p, &now, 100000);
    T_ASSERT(st.learning);
    T_EQ_INT(ptt_learned(p, &got), 0);
    k.key[341] = 1; /* the bound one: no transmission */
    st = hold(p, &now, 0);
    T_ASSERT(!st.selected);
    st = hold(p, &now, 60000);
    T_EQ_INT(ptt_learned(p, &got), 1);
    T_EQ_INT(got.kind, PTT_KEY);
    T_EQ_INT(got.code, 341);
    T_EQ_INT(got.action, PTT_SELECTED);
    T_EQ_INT(ptt_learned(p, &got), -1);
    T_EQ_INT(k.all, 0);
    st = hold(p, &now, 60000);
    T_ASSERT(!st.selected && !st.learning); /* still held from binding it */
    k.key[341] = 0;
    st = hold(p, &now, 0);

    T_CASE("learning: AltGr, mouse, joystick, Escape, time");
    ptt_learn(p, 1);
    st = hold(p, &now, 0);
    k.key[341] = 1;
    st = hold(p, &now, 10000);
    k.key[346] = 1;
    st = hold(p, &now, 0);
    T_EQ_INT(ptt_learned(p, &got), 1);
    T_EQ_INT(got.code, 346);
    k.key[341] = k.key[346] = 0;
    ptt_learn(p, 1);
    st = hold(p, &now, 0);
    k.mouse[1] = 1; /* for clicking */
    st = hold(p, &now, 0);
    T_EQ_INT(ptt_learned(p, &got), 0);
    k.mouse[5] = 1;
    st = hold(p, &now, 0);
    T_EQ_INT(ptt_learned(p, &got), 1);
    T_ASSERT(got.kind == PTT_MOUSE && got.code == 5);
    ptt_learn(p, 1);
    st = hold(p, &now, 0);
    memcpy(k.joy[1].name, "Stick", 6);
    k.joy[1].down[3] = 0x81;
    st = hold(p, &now, 0);
    T_EQ_INT(ptt_learned(p, &got), 1);
    T_ASSERT(got.kind == PTT_JOY && got.code == 32);
    T_EQ_STR(got.joy, "044f:b10a");
    T_EQ_STR(got.name, "Stick");
    T_ASSERT(ptt_valid(&got));
    ptt_learn(p, 1);
    st = hold(p, &now, 0);
    k.key[256] = 1;
    st = hold(p, &now, 0);
    T_ASSERT(ptt_learned(p, &got) == -1);
    k.key[256] = 0;
    ptt_learn(p, 1);
    st = hold(p, &now, 14 * SEC);
    T_EQ_INT(ptt_learned(p, &got), 0);
    st = hold(p, &now, 2 * SEC);
    T_EQ_INT(ptt_learned(p, &got), -1);
    ptt_learn(p, 1);
    ptt_learn(p, 0);
    T_EQ_INT(ptt_learned(p, &got), -1);

    T_CASE("labels as on this keyboard");
    b[0] = binding("tx key Semicolon");
    T_ASSERT(ptt_label(p, &b[0], out, sizeof out) > 0);
    T_EQ_STR(out, "\xc3\x96");
    ptt_free(p);
    T_EQ_INT(k.opened, 0);
    ptt_free(NULL);
}

static void on_wake(void *ud) { ++*(int *)ud; }

static void test_ptt_fed(void)
{
    ptt_config c;
    ptt *p;
    ptt_binding b[2], got;
    ptt_state st;
    uint64_t now = SEC;
    int woken = 0;
    unsigned char buttons[6] = {0};
    memset(&c, 0, sizeof c);
    c.wake = on_wake;
    c.ud = &woken;
    p = ptt_new(&c);
    b[0] = binding("tx key Space");
    b[1] = binding("radio1 joy 044f:b10a 6");
    T_EQ_INT(ptt_bind(p, b, 2), 0);
    st = hold(p, &now, 0);

    T_CASE("keys from the window");
    ptt_feed(p, PTT_KEY, 32, 1);
    T_EQ_INT(woken, 1);
    st = hold(p, &now, 100000);
    T_ASSERT(st.selected);
    ptt_feed_unfocus(p);
    st = hold(p, &now, 20000);
    T_ASSERT(!st.selected);
    ptt_feed(p, PTT_KEY, 32, 1); /* shorter than a poll */
    ptt_feed(p, PTT_KEY, 32, 0);
    st = hold(p, &now, 0);
    T_ASSERT(st.selected);
    st = hold(p, &now, 20000);
    T_ASSERT(!st.selected);
    ptt_feed(p, PTT_KEY, 5000, 1);
    ptt_feed(p, PTT_MOUSE, 50, 1);

    T_CASE("joysticks from GLFW");
    woken = 0;
    ptt_feed_joy(p, "044f:b10a", "Stick", buttons, 6);
    T_EQ_INT(woken, 0);
    st = hold(p, &now, 0);
    buttons[5] = 1;
    ptt_feed_joy(p, "044f:b10a", "Stick", buttons, 6);
    T_EQ_INT(woken, 1);
    st = hold(p, &now, 0);
    T_EQ_INT(st.radios, 1);
    ptt_feed_joy(p, "044f:b10a", "Stick", NULL, 0);
    st = hold(p, &now, 0);
    T_EQ_INT(st.radios, 0);
    ptt_feed_joy(p, "", "x", buttons, 6);
    ptt_feed_joy(p, "a b", "x", buttons, 6);

    T_CASE("learning from the window");
    ptt_learn(p, 1);
    st = hold(p, &now, 0);
    ptt_feed(p, PTT_MOUSE, 4, 1);
    ptt_feed(p, PTT_MOUSE, 4, 0);
    st = hold(p, &now, 0);
    T_EQ_INT(ptt_learned(p, &got), 1);
    T_ASSERT(got.kind == PTT_MOUSE && got.code == 4);
    ptt_free(p);
}

/* ---- the voice thread ---------------------------------------------------------------------- */

typedef struct {
    a32 steps, woken, begun, ended, late;
    uint64_t due;
    uint32_t period;
} work;

static void work_begin(void *ud) { a32_store(&((work *)ud)->begun, 1); }
static void work_end(void *ud) { a32_store(&((work *)ud)->ended, 1); }

static uint64_t work_step(void *ud, uint64_t now, int woken)
{
    work *w = ud;
    a32_add(&w->steps, 1);
    if (woken)
        a32_add(&w->woken, 1);
    else if (w->due != 0 && now < w->due)
        a32_add(&w->late, 1); /* before its time */
    w->due = now + w->period;
    return w->due;
}

/* The two together: the window's thread feeds a key, the voice thread polls. */
typedef struct {
    ptt *p;
    vthread *t;
    a32 talking;
} talk;

static uint64_t talk_step(void *ud, uint64_t now, int woken)
{
    talk *w = ud;
    ptt_state st;
    (void)woken;
    ptt_poll(w->p, now, &st);
    a32_store(&w->talking, st.selected);
    return now + PTT_POLL_US;
}

static int talks(talk *w, uint32_t want)
{
    int i;
    for (i = 0; i < 1000 && a32_load(&w->talking) != want; i++)
        thread_sleep_ms(2);
    return a32_load(&w->talking) == want;
}

static void test_talk(void)
{
    static talk w;
    ptt_config c;
    vthread_config v;
    ptt_binding b = binding("tx key Space");
    int i;
    T_CASE("push-to-talk on the voice thread");
    memset(&w, 0, sizeof w);
    memset(&c, 0, sizeof c);
    memset(&v, 0, sizeof v);
    w.p = ptt_new(&c);
    T_EQ_INT(ptt_bind(w.p, &b, 1), 0);
    v.step = talk_step;
    v.ud = &w;
    w.t = vthread_start(&v);
    T_ASSERT(w.p != NULL && w.t != NULL);
    if (w.t != NULL) {
        thread_sleep_ms(20);
        for (i = 0; i < 5; i++) {
            ptt_feed(w.p, PTT_KEY, 32, 1);
            vthread_wake(w.t);
            T_ASSERT(talks(&w, 1));
            ptt_feed(w.p, PTT_KEY, 32, 0);
            vthread_wake(w.t);
            T_ASSERT(talks(&w, 0));
        }
        vthread_stop(w.t);
    }
    ptt_free(w.p);
}

static void test_vthread(void)
{
    static work w;
    vthread_config c;
    vthread *t;
    vwake *k;
    uint64_t t0;
    int i;
    T_CASE("waiting");
    k = vwake_new(1);
    T_ASSERT(k != NULL);
    if (k == NULL)
        return;
    vwake_signal(k);
    vwake_signal(k);
    T_EQ_INT(vwake_wait(k, UINT64_MAX), 1);
    t0 = (uint64_t)loop_now_us();
    T_EQ_INT(vwake_wait(k, t0 + 20000), 0); /* two signals are one */
    T_ASSERT((uint64_t)loop_now_us() >= t0 + 20000);
    T_EQ_INT(vwake_wait(k, 0), 0);
    vwake_signal(k);
    T_EQ_INT(vwake_wait(k, 0), 1);
    vwake_free(k);
    vwake_free(NULL);

    T_CASE("steps");
    memset(&w, 0, sizeof w);
    memset(&c, 0, sizeof c);
    w.period = 5000;
    c.begin = work_begin;
    c.step = work_step;
    c.end = work_end;
    c.ud = &w;
    t = vthread_start(&c);
    T_ASSERT(t != NULL);
    if (t == NULL)
        return;
    for (i = 0; i < 500 && a32_load(&w.steps) < 20; i++)
        thread_sleep_ms(5);
    T_ASSERT(a32_load(&w.steps) >= 20 && a32_load(&w.begun) == 1);
    T_EQ_INT(a32_load(&w.late), 0);
    vthread_wake(t);
    for (i = 0; i < 500 && a32_load(&w.woken) == 0; i++)
        thread_sleep_ms(5);
    T_ASSERT(a32_load(&w.woken) > 0);
    vthread_stop(t);
    T_EQ_INT(a32_load(&w.ended), 1);
    vthread_stop(NULL);
}

/* audio_no_devices, which tests/unit/main.c calls first of all. */
static void no_play(void *ud, audio_stream out, float *pcm, size_t n)
{
    (void)out;
    (void)pcm;
    (void)a32_add(&((a32 *)ud)[0], n > 0);
}
static void no_capture(void *ud, const float *pcm, size_t n)
{
    (void)pcm;
    (void)a32_add(&((a32 *)ud)[1], n > 0);
}

static void test_no_devices(void)
{
    static const audio_stream all[] = {AUDIO_INPUT, AUDIO_HEADSET, AUDIO_SPEAKER};
    static const char *const ids[] = {"", "no-such-device"};
    static a32 blocks[2];
    audio_devinfo d[4];
    audio_config c;
    audio_status st;
    audio_opened got;
    audio_want w;
    audio *a;
    void *ctx = NULL, *dev = NULL;
    size_t i, k;
    int j;
    T_CASE("no device of this computer is opened");
    log_set_level(LOG_ERROR); /* the refusals */
    T_EQ_INT(audio_backend_system.start(NULL, &ctx), AUDIO_ERR_DENIED);
    T_ASSERT(ctx == NULL);
    if (ctx != NULL) /* never go on with a sound system that answers */
        return;
    memset(&w, 0, sizeof w);
    memset(&got, 0, sizeof got);
    for (k = 0; k < 3; k++)
        for (i = 0; i < 2; i++) {
            w.stream = all[k];
            w.id = ids[i];
            T_EQ_INT(audio_backend_system.open(NULL, &w, &dev, &got), AUDIO_ERR_DENIED);
            T_ASSERT(dev == NULL);
        }
    memset(&c, 0, sizeof c); /* as a client has it: the system's devices */
    c.play = no_play;
    c.capture = no_capture;
    c.ud = blocks;
    c.test_devices = 1;
    for (i = 0; i < 2; i++) {
        a = audio_new(&c);
        T_ASSERT(a != NULL);
        for (k = 0; k < 3; k++) {
            T_EQ_INT(audio_select(a, all[k], ids[i]), 0);
            audio_use(a, all[k], 1);
        }
        for (k = 0; k < 3; k++) {
            for (j = 0; j < 500; j++) {
                audio_get_status(a, all[k], &st);
                if (st.state != AUDIO_OFF)
                    break;
                thread_sleep_ms(2);
            }
            T_ASSERT(st.state == AUDIO_FAILED || st.state == AUDIO_MISSING);
            T_ASSERT(st.id[0] == '\0' && st.name[0] == '\0' && st.text[0] != '\0');
        }
        T_EQ_INT(audio_list(a, d, 4, 200), 0);
        thread_sleep_ms(60);
        T_EQ_INT(a32_load(&blocks[0]) + a32_load(&blocks[1]), 0);
        /* the others work beside it */
        T_EQ_INT(audio_select(a, AUDIO_INPUT, "null"), 0);
        T_EQ_INT(audio_select(a, AUDIO_HEADSET, "file:build/no-devices.wav"), 0);
        for (j = 0; j < 500 && (a32_load(&blocks[0]) == 0 || a32_load(&blocks[1]) == 0); j++)
            thread_sleep_ms(2);
        T_ASSERT(a32_load(&blocks[0]) > 0 && a32_load(&blocks[1]) > 0);
        audio_free(a);
        a32_store(&blocks[0], 0);
        a32_store(&blocks[1], 0);
        T_EQ_INT(remove("build/no-devices.wav"), 0);
    }
    log_set_level(LOG_WARN);
}

/* ---- the last way to stop the streams -------------------------------------- */

#define GUARDED 6
typedef struct { a32 refs, runs, stops, bad; } st;
static st g_st[GUARDED];
static int g_during;              /* what happens while a stream is being stopped: 1 it closes, 2 stopped again */
static void st_look(st *s)
{
    if (a32_load(&s->refs) == 0)
        (void)a32_add(&s->bad, 1); /* used after it was freed */
}
static void st_hold(void *s)
{
    st_look(s);
    (void)a32_add(&((st *)s)->refs, 1);
}
static void st_release(void *s)
{
    st_look(s);
    (void)a32_add(&((st *)s)->refs, (uint32_t)-1);
}
static void st_stop(void *arg)
{
    st *s = arg;
    int what = g_during;
    st_look(s);
    if (what != 0)
        g_during = 0;
    a32_store(&s->runs, 0);
    (void)a32_add(&s->stops, 1);
    if (what == 1) {
        audio_stream_closed(s);
        st_release(s);        /* the device's own; ours is still there */
    } else if (what == 2)
        oa_sound_stop();
    st_look(s);
}
static const audio_stream_ops ST = {st_hold, st_release, st_stop};
static st *st_open(unsigned i)
{
    a32_store(&g_st[i].refs, 1);  /* the device's own */
    a32_store(&g_st[i].runs, 1);
    audio_stream_opened(&g_st[i]);
    return &g_st[i];
}
static void st_close(st *s)
{
    audio_stream_closed(s);
    st_release(s);
}
static uint32_t refs(unsigned i) { return a32_load(&g_st[i].refs); }

static a32 g_st_end;
static void st_stops(void *arg)
{
    (void)arg;
    while (a32_load(&g_st_end) == 0)
        oa_sound_stop();
}

static void test_stop(void)
{
    st *a, *b;
    unsigned i, k, n;
    uint32_t stops = 0;
    thread_t t;
    memset(g_st, 0, sizeof g_st);
    audio_stream_test(&ST);
    T_CASE("the last way to stop the streams: each one is held once, and let go");
    audio_stream_opened(NULL);
    audio_stream_closed(NULL);
    oa_sound_stop(); /* none is open */
    T_ASSERT(audio_stream_stopped());
    audio_stream_test(&ST);
    T_ASSERT(!audio_stream_stopped());
    a = st_open(0);
    b = st_open(1);
    T_EQ_INT(refs(0), 2);
    audio_stream_closed(a);
    audio_stream_closed(a); /* only once */
    T_EQ_INT(refs(0), 1);
    oa_sound_stop();
    T_ASSERT(a32_load(&g_st[0].runs) == 1 && a32_load(&g_st[1].runs) == 0); /* the closed one is not touched */
    oa_sound_stop();
    T_EQ_INT(a32_load(&g_st[1].stops), 2);
    T_EQ_INT(refs(1), 2); /* stopped, but not let go: that is for whoever closes it */
    st_close(b);
    T_EQ_INT(refs(1), 0);
    st_release(a);

    T_CASE("the last way to stop the streams: closed, and stopped again, in the middle of it");
    a = st_open(2);
    g_during = 1;
    oa_sound_stop();
    T_EQ_INT(refs(2), 0);
    a = st_open(2); /* its place is free again */
    g_during = 2;
    oa_sound_stop();
    T_EQ_INT(a32_load(&g_st[2].stops), 2);
    T_EQ_INT(refs(2), 2);
    st_close(a);

    T_CASE("the last way to stop the streams: more than there is room for");
    for (i = 0; i < 40; i++) {
        a32_store(&g_st[3].refs, 1);
        for (k = 0; k < 12; k++)
            audio_stream_opened(&g_st[3]);
        T_EQ_INT(refs(3), 9);
        for (k = 0; k < 12; k++)
            audio_stream_closed(&g_st[3]);
        T_EQ_INT(refs(3), 1);
    }

    T_CASE("the last way to stop the streams: opened and closed on one thread, stopped on two others");
    a32_store(&g_st_end, 0);
    T_EQ_INT(thread_start(&t, st_stops, NULL), 0);
    for (n = 0; n < 20000; n++) {
        i = 4 + n % 2;
        a = st_open(i);
        if (n % 3 == 0)
            oa_sound_stop();
        if (n % 64 == 0)
            thread_sleep_ms(1);
        st_close(a);
        for (k = 0; k < 100000 && refs(i) != 0; k++) /* one that is being stopped is let go a moment later */
            thread_sleep_ms(0);
        if (refs(i) != 0)
            break;
    }
    T_EQ_INT(n, 20000);
    a32_store(&g_st_end, 1);
    thread_join(t);
    for (i = 0; i < GUARDED; i++) {
        T_EQ_INT(a32_load(&g_st[i].bad), 0);
        stops += a32_load(&g_st[i].stops);
    }
    T_ASSERT(stops > 5000);
    audio_stream_test(NULL);
}

void suite_audio(void); /* suites.h */
void suite_audio(void)
{
    log_level before = log_get_level();
    log_set_level(LOG_WARN);
    test_no_devices();
    test_stop();
    test_names();
    test_streams();
    test_trouble();
    test_blocks();
    test_devices();
    test_wavout();
    test_threaded();
    test_ptt_text();
    test_ptt();
    test_ptt_fed();
    test_vthread();
    test_talk();
    log_set_level(before);
}
