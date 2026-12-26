/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which device each stream has, and when it is opened, closed and opened
 * again. All decisions are made in audio_poll, on the device thread, with the
 * time passed in; backends do the work. The callers' wishes, the status, the
 * events and the list are copies under one mutex, which is never held while a
 * backend works and never taken in a callback. */
#include "audio/audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "audio/vthread.h"
#include "core/atomic.h"
#include "core/log.h"
#include "net/loop.h"
#include "text/voice.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define WATCH_US 2000000u     /* a new look at the devices while a stream is in use */
#define CHECK_US 500000u      /* are the open ones still running? */
#define REOPEN_US 300000u     /* after a device went away: the system needs a moment */
#define RETRY_US 5000000u     /* after one could not be opened */
#define STALL_US 3000000u     /* no block for this long: it does not work (any more) */
#define SILENT_US 4000000u
#define NEVER UINT64_MAX

struct audio_port {
    audio *a;
    audio_stream stream;
    a32 blocks;               /* callbacks so far */
    a32 loud;                 /* the microphone gave a sample that was not 0 */
    a32 lost;
};

/* What the callers want of a stream (under the mutex). */
typedef struct {
    int use;
    uint32_t change;          /* counts selections and latencies */
    char id[AUDIO_ID_MAX];
} wish;

/* What it has: the device thread's alone. */
typedef struct {
    wish want;
    uint32_t change;          /* that the open device was opened for */
    const audio_backend *be;
    void *dev;
    char id[AUDIO_ID_MAX];    /* of dev, or of the one it had last */
    int follows;              /* dev is the system default of that time */
    int sounded;              /* a block came since it was opened */
    uint32_t blocks;
    uint64_t block_us, loud_us;
    uint64_t next_us;         /* not opened before */
    audio_err told;           /* the reason told last: once is enough */
    int moved;                /* the next opening is a change of default */
} stream;

struct audio {
    audio_config cfg;
    const audio_backend *be;
    audio_port port[AUDIO_STREAMS];

    /* the device thread */
    stream s[AUDIO_STREAMS];
    void *ctx;
    int started;
    uint64_t start_us;        /* the backend is not started before */
    uint64_t watch_us;
    uint64_t last_us;         /* the poll before */
    audio_devinfo *found;     /* AUDIO_LIST_MAX */
    size_t nfound;
    int changed;              /* somebody is to be told */
    audio_status now[AUDIO_STREAMS];

    mutex_t mu;
    wish wish[AUDIO_STREAMS];
    audio_latency latency;
    int want_list;
    audio_status status[AUDIO_STREAMS];
    audio_event ev[AUDIO_EVENTS_MAX];
    size_t ev_first, ev_n;
    audio_devinfo *list;      /* AUDIO_LIST_MAX */
    size_t nlist;
    uint32_t list_no;         /* counts looks */

    vwake *wake;
    thread_t thread;
    int threaded;
    a32 stopping;
};

/* ---- callbacks ------------------------------------------------------------- */

void audio_port_capture(audio_port *p, const float *pcm, size_t n)
{
    const audio_config *c = &p->a->cfg;
    size_t i;
    for (i = 0; i < n; i++)
        if (pcm[i] > 0.0f || pcm[i] < 0.0f) {
            a32_store(&p->loud, 1);
            break;
        }
    a32_add(&p->blocks, 1);
    while (n > 0 && c->capture != NULL) {
        size_t k = n < AUDIO_BLOCK_MAX ? n : AUDIO_BLOCK_MAX;
        c->capture(c->ud, pcm, k);
        pcm += k;
        n -= k;
    }
}

void audio_port_play(audio_port *p, float *pcm, size_t n)
{
    const audio_config *c = &p->a->cfg;
    size_t i;
    for (i = 0; i < n; i++)
        pcm[i] = 0.0f;
    a32_add(&p->blocks, 1);
    while (n > 0 && c->play != NULL) {
        size_t k = n < AUDIO_BLOCK_MAX ? n : AUDIO_BLOCK_MAX;
        c->play(c->ud, p->stream, pcm, k);
        for (i = 0; i < k; i++) { /* not a number: silence */
            if (!(pcm[i] >= -1.0f))
                pcm[i] = pcm[i] < 0.0f ? -1.0f : 0.0f;
            else if (pcm[i] > 1.0f)
                pcm[i] = 1.0f;
        }
        pcm += k;
        n -= k;
    }
}

void audio_port_lost(audio_port *p)
{
    a32_store(&p->lost, 1);
    if (p->a->wake != NULL)
        vwake_signal(p->a->wake);
}

/* ---- words ----------------------------------------------------------------- */

void audio_copy_name(char *out, size_t cap, const char *in, size_t n)
{
    size_t len = 0;
    while (n > 0) {
        unsigned char c = (unsigned char)*in;
        size_t k = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0, i;
        int ok = k > 0 && k <= n;
        for (i = 1; ok && i < k; i++)
            ok = ((unsigned char)in[i] & 0xc0) == 0x80;
        if (!ok)
            k = 1;
        if (len + k >= cap)
            break;
        if (!ok || c <= 0x20 || c == 0x7f) {
            if (c >= 0x80 || len > 0)
                out[len++] = c < 0x80 ? ' ' : '?';
        } else {
            memcpy(out + len, in, k);
            len += k;
        }
        in += k;
        n -= k;
    }
    while (len > 0 && out[len - 1] == ' ')
        len--;
    out[len] = '\0';
}

static void copy(char *out, size_t cap, const char *in)
{
    size_t n = strlen(in);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, in, n);
    out[n] = '\0';
}

/* A text with a form for each stream; args: the rest of text_snprintf's. */
#define SAY1(out, cap, lang, s, key, arg) \
    (void)((s) == AUDIO_INPUT     ? text_snprintf(out, cap, TL(lang, key##_microphone), arg) \
           : (s) == AUDIO_HEADSET ? text_snprintf(out, cap, TL(lang, key##_headset), arg)    \
                                  : text_snprintf(out, cap, TL(lang, key##_speaker), arg))
#define SAY(out, cap, lang, s, key) \
    copy(out, cap, (s) == AUDIO_INPUT     ? TL(lang, key##_microphone) \
                   : (s) == AUDIO_HEADSET ? TL(lang, key##_headset)    \
                                          : TL(lang, key##_speaker))

/* The same for the log. */
#define SAY1_LOG(out, cap, s, key, arg) \
    (void)((s) == AUDIO_INPUT     ? text_snprintf(out, cap, TE(key##_microphone), arg) \
           : (s) == AUDIO_HEADSET ? text_snprintf(out, cap, TE(key##_headset), arg)    \
                                  : text_snprintf(out, cap, TE(key##_speaker), arg))

/* Why a stream has no device. */
static void why(char *out, size_t cap, text_lang l, audio_stream s, int chosen, audio_err err, const audio_opened *got)
{
    switch (err) {
    case AUDIO_OK: out[0] = '\0'; break;
    case AUDIO_ERR_GONE:
        if (chosen)
            SAY(out, cap, l, s, voice_device_not_connected);
        else
            copy(out, cap, s == AUDIO_INPUT ? TL(l, voice_device_no_microphone) : TL(l, voice_device_no_output));
        break;
    case AUDIO_ERR_DENIED: SAY(out, cap, l, s, voice_device_denied); break;
    case AUDIO_ERR_BUSY: SAY(out, cap, l, s, voice_device_busy); break;
    case AUDIO_ERR_OTHER: {
        const char *detail = got->why != NULL ? text_get(l, got->why) : got->detail;
        if (detail[0] != '\0')
            SAY1(out, cap, l, s, voice_device_failed_why, detail);
        else
            SAY(out, cap, l, s, voice_device_failed);
        break;
    }
    }
}

/* ---- for the callers --------------------------------------------------------- */

static void tell(audio *a, audio_event_type type, audio_stream s, const char *text)
{
    audio_event *e;
    mutex_lock(&a->mu);
    if (a->ev_n == AUDIO_EVENTS_MAX) {
        a->ev_first = (a->ev_first + 1) % AUDIO_EVENTS_MAX;
        a->ev_n--;
    }
    e = &a->ev[(a->ev_first + a->ev_n++) % AUDIO_EVENTS_MAX];
    e->type = type;
    e->stream = s;
    copy(e->text, sizeof e->text, text);
    mutex_unlock(&a->mu);
    a->changed = 1;
    if (text[0] != '\0')
        log_info(TE(voice_log_event), text);
}

int audio_next_event(audio *a, audio_event *out)
{
    int got = 0;
    mutex_lock(&a->mu);
    if (a->ev_n > 0) {
        *out = a->ev[a->ev_first];
        a->ev_first = (a->ev_first + 1) % AUDIO_EVENTS_MAX;
        a->ev_n--;
        got = 1;
    }
    mutex_unlock(&a->mu);
    return got;
}

void audio_get_status(audio *a, audio_stream s, audio_status *out)
{
    memset(out, 0, sizeof *out);
    if ((unsigned)s >= AUDIO_STREAMS)
        return;
    mutex_lock(&a->mu);
    *out = a->status[s];
    mutex_unlock(&a->mu);
}

static void prod(audio *a)
{
    if (a->wake != NULL)
        vwake_signal(a->wake);
}

int audio_select(audio *a, audio_stream s, const char *id)
{
    const char *p;
    if ((unsigned)s >= AUDIO_STREAMS)
        return -1;
    if (id == NULL)
        id = "";
    for (p = id; *p != '\0'; p++)
        if (*p <= 0x20 || *p >= 0x7f || *p == ';' || *p == '"')
            return -1;
    if ((size_t)(p - id) >= AUDIO_ID_MAX)
        return -1;
    mutex_lock(&a->mu);
    if (strcmp(a->wish[s].id, id) != 0) {
        copy(a->wish[s].id, sizeof a->wish[s].id, id);
        a->wish[s].change++;
    }
    mutex_unlock(&a->mu);
    prod(a);
    return 0;
}

void audio_use(audio *a, audio_stream s, int on)
{
    if ((unsigned)s >= AUDIO_STREAMS)
        return;
    mutex_lock(&a->mu);
    a->wish[s].use = on != 0;
    mutex_unlock(&a->mu);
    prod(a);
}

void audio_set_latency(audio *a, audio_latency l)
{
    int i;
    if ((unsigned)l > AUDIO_LATENCY_SAFE)
        l = AUDIO_LATENCY_NORMAL;
    mutex_lock(&a->mu);
    if (a->latency != l) {
        a->latency = l;
        for (i = 0; i < AUDIO_STREAMS; i++)
            a->wish[i].change++;
    }
    mutex_unlock(&a->mu);
    prod(a);
}

size_t audio_list(audio *a, audio_devinfo *out, size_t max, unsigned wait_ms)
{
    size_t n;
    uint32_t before;
    uint64_t until = (uint64_t)loop_now_us() + (uint64_t)wait_ms * 1000u;
    mutex_lock(&a->mu);
    a->want_list = 1;
    before = a->list_no;
    mutex_unlock(&a->mu);
    prod(a);
    for (;;) {
        int fresh;
        mutex_lock(&a->mu);
        fresh = a->list_no != before;
        if (fresh || !a->threaded || (uint64_t)loop_now_us() >= until) {
            n = a->nlist < max ? a->nlist : max;
            if (n > 0)
                memcpy(out, a->list, n * sizeof *out);
            mutex_unlock(&a->mu);
            return n;
        }
        mutex_unlock(&a->mu);
        thread_sleep_ms(5);
    }
}

/* ---- the device thread ------------------------------------------------------- */

static const audio_backend *backend_for(const audio *a, const char *id)
{
    if (a->cfg.test_devices) {
        if (strcmp(id, "null") == 0)
            return &audio_backend_null;
        if (strncmp(id, "file:", 5) == 0)
            return &audio_backend_file;
    }
    return a->be;
}

/* 1 when the backend runs. */
static int start(audio *a, uint64_t now)
{
    if (a->started)
        return 1;
    if (now < a->start_us)
        return 0;
    a->ctx = NULL;
    if (a->be->start != NULL && a->be->start(a->cfg.backend_arg, &a->ctx) != AUDIO_OK) {
        a->start_us = now + RETRY_US;
        return 0;
    }
    a->started = 1;
    return 1;
}

static void close_stream(audio *a, audio_stream s)
{
    stream *t = &a->s[s];
    if (t->dev == NULL)
        return;
    t->be->close(t->dev);
    t->dev = NULL;
}

/* Its devices are closed before. */
static void stop(audio *a)
{
    if (a->started && a->be->stop != NULL)
        a->be->stop(a->ctx);
    a->started = 0;
    a->ctx = NULL;
}

static const audio_devinfo *in_list(const audio *a, const char *id, int input)
{
    size_t i;
    for (i = 0; i < a->nfound; i++)
        if (a->found[i].input == input && strcmp(a->found[i].id, id) == 0)
            return &a->found[i];
    return NULL;
}

/* The device this stream should have now: NULL when there is none. "" is one
 * the system chooses, where it does not say which its default is. */
static const char *target(const audio *a, audio_stream s)
{
    const stream *t = &a->s[s];
    int input = s == AUDIO_INPUT, any = 0;
    size_t i;
    if (t->want.id[0] != '\0') {
        if (backend_for(a, t->want.id) != a->be || a->be->list == NULL)
            return t->want.id;
        return in_list(a, t->want.id, input) != NULL ? t->want.id : NULL;
    }
    for (i = 0; i < a->nfound; i++) {
        if (a->found[i].input != input)
            continue;
        any = 1;
        if (a->found[i].is_default)
            return a->found[i].id;
    }
    return any ? "" : NULL;
}

static void set_state(audio *a, audio_stream s, audio_state st)
{
    if (a->now[s].state != st) {
        a->now[s].state = st;
        a->changed = 1;
    }
}

static void no_device(audio *a, audio_stream s, audio_err err, const audio_opened *got)
{
    stream *t = &a->s[s];
    audio_status *st = &a->now[s];
    why(st->text, sizeof st->text, text_lang_now, s, t->want.id[0] != '\0', err, got);
    st->denied = err == AUDIO_ERR_DENIED;
    st->id[0] = st->name[0] = '\0';
    st->latency_us = 0;
    st->silent = 0;
    set_state(a, s, err == AUDIO_ERR_GONE ? AUDIO_MISSING : AUDIO_FAILED);
    if (t->told != err) {
        char text[AUDIO_TEXT_MAX];
        t->told = err;
        why(text, sizeof text, TEXT_ENGLISH, s, t->want.id[0] != '\0', err, got);
        tell(a, AUDIO_EV_FAILED, s, text);
    }
}

static void open_stream(audio *a, audio_stream s, const char *id, uint64_t now)
{
    static const uint32_t block[3] = {480, 240, 960}, blocks[3] = {2, 2, 3};
    stream *t = &a->s[s];
    audio_want w;
    audio_opened got;
    audio_err err;
    audio_latency l;
    mutex_lock(&a->mu);
    l = a->latency;
    mutex_unlock(&a->mu);
    memset(&got, 0, sizeof got);
    if (id != t->id)
        copy(t->id, sizeof t->id, id);
    t->be = backend_for(a, t->id);
    t->follows = t->want.id[0] == '\0';
    t->change = t->want.change;
    a32_store(&a->port[s].lost, 0);
    a32_store(&a->port[s].loud, 0);
    t->blocks = a32_load(&a->port[s].blocks);
    t->sounded = 0;
    t->block_us = t->loud_us = now;
    a->now[s].follows_default = (uint8_t)t->follows;
    w.stream = s;
    w.id = t->id;
    w.block = block[l];
    w.blocks = blocks[l];
    w.port = &a->port[s];
    w.now_us = now;
    err = t->be->open(t->be == a->be ? a->ctx : NULL, &w, &t->dev, &got);
    if (err != AUDIO_OK) {
        t->dev = NULL;
        t->next_us = now + (err == AUDIO_ERR_GONE ? WATCH_US : RETRY_US);
        no_device(a, s, err, &got);
        return;
    }
    copy(a->now[s].id, sizeof a->now[s].id, t->id);
    copy(a->now[s].name, sizeof a->now[s].name, got.name);
    a->now[s].latency_us = got.latency_us;
    a->now[s].silent = 0;
    a->changed = 1;
    set_state(a, s, AUDIO_OPENING);
}

static void lost(audio *a, audio_stream s, uint64_t now)
{
    char text[AUDIO_TEXT_MAX];
    stream *t = &a->s[s];
    int worked = t->sounded;
    close_stream(a, s);
    if (!worked) { /* opened, but never gave or took a block */
        audio_opened got;
        memset(&got, 0, sizeof got);
        got.why = TR(voice_device_no_life);
        t->next_us = now + RETRY_US;
        no_device(a, s, AUDIO_ERR_OTHER, &got);
        return;
    }
    SAY1(text, sizeof text, TEXT_ENGLISH, s, voice_device_lost, a->now[s].name);
    SAY1(a->now[s].text, sizeof a->now[s].text, text_lang_now, s, voice_device_lost, a->now[s].name);
    a->now[s].id[0] = a->now[s].name[0] = '\0';
    a->now[s].latency_us = 0;
    a->now[s].silent = 0;
    set_state(a, s, AUDIO_MISSING);
    t->next_us = now + REOPEN_US;
    t->told = AUDIO_ERR_GONE; /* this says that it is gone */
    tell(a, AUDIO_EV_LOST, s, text);
}

/* The first block came: only now does it work. */
static void works(audio *a, audio_stream s)
{
    char text[AUDIO_TEXT_MAX];
    stream *t = &a->s[s];
    t->sounded = 1;
    t->told = AUDIO_OK;
    a->now[s].text[0] = '\0';
    set_state(a, s, AUDIO_ON);
    if (t->moved)
        SAY1_LOG(text, sizeof text, s, voice_log_moved, a->now[s].name);
    else
        SAY1_LOG(text, sizeof text, s, voice_log_opened, a->now[s].name);
    tell(a, t->moved ? AUDIO_EV_DEFAULT : AUDIO_EV_OPENED, s, text);
    t->moved = 0;
}

/* Is the open device still running? */
static void check(audio *a, audio_stream s, uint64_t now)
{
    stream *t = &a->s[s];
    audio_port *p = &a->port[s];
    uint32_t blocks = a32_load(&p->blocks);
    if (blocks != t->blocks) {
        t->blocks = blocks;
        t->block_us = now;
        if (!t->sounded)
            works(a, s);
    }
    if (a32_load(&p->lost) != 0 || (t->be->alive != NULL && !t->be->alive(t->dev)) || now - t->block_us >= STALL_US) {
        lost(a, s, now);
        return;
    }
    if (s == AUDIO_INPUT) {
        int silent;
        if (a32_swap(&p->loud, 0) != 0)
            t->loud_us = now;
        silent = now - t->loud_us >= SILENT_US;
        if (silent != a->now[s].silent) {
            a->now[s].silent = (uint8_t)silent;
            copy(a->now[s].text, sizeof a->now[s].text, silent ? T(voice_device_silent) : "");
            a->changed = 1;
        }
    }
}

static int same_list(const audio *a)
{
    size_t i;
    if (a->nlist != a->nfound)
        return 0;
    for (i = 0; i < a->nfound; i++) {
        const audio_devinfo *x = &a->list[i], *y = &a->found[i];
        if (x->input != y->input || x->is_default != y->is_default || strcmp(x->id, y->id) != 0 ||
            strcmp(x->name, y->name) != 0)
            return 0;
    }
    return 1;
}

/* A new look at what is there. */
static void look(audio *a, uint64_t now, int asked)
{
    int n = 0, news, s;
    if (start(a, now) && a->be->list != NULL) {
        n = a->be->list(a->ctx, a->found, AUDIO_LIST_MAX);
        if (n < 0) { /* its sound server ended, say: start over */
            for (s = 0; s < AUDIO_STREAMS; s++)
                if (a->s[s].dev != NULL && a->s[s].be == a->be)
                    lost(a, (audio_stream)s, now);
            stop(a);
            a->start_us = now + REOPEN_US;
            n = 0;
        }
    }
    a->nfound = (size_t)n;
    mutex_lock(&a->mu); /* only this thread writes the list: reading it needs no lock */
    news = !same_list(a);
    if (news && n > 0)
        memcpy(a->list, a->found, (size_t)n * sizeof *a->list);
    a->nlist = (size_t)n;
    a->list_no++;
    mutex_unlock(&a->mu);
    if (news || asked)
        tell(a, AUDIO_EV_LIST, AUDIO_INPUT, "");
}

uint64_t audio_poll(audio *a, uint64_t now_us)
{
    uint64_t next = NEVER;
    int s, asked, using = 0, fresh = 0, need = 0;

    mutex_lock(&a->mu);
    for (s = 0; s < AUDIO_STREAMS; s++)
        a->s[s].want = a->wish[s];
    asked = a->want_list;
    a->want_list = 0;
    mutex_unlock(&a->mu);

    /* Nobody looked for a while (the computer slept): that is no stall. */
    if (now_us - a->last_us > WATCH_US)
        for (s = 0; s < AUDIO_STREAMS; s++)
            a->s[s].block_us = a->s[s].loud_us = now_us;
    a->last_us = now_us;

    /* What ends: no longer wanted, wanted differently, or gone by itself. */
    for (s = 0; s < AUDIO_STREAMS; s++) {
        stream *t = &a->s[s];
        if (t->want.use)
            using = 1;
        if (t->dev != NULL && (!t->want.use || t->change != t->want.change))
            close_stream(a, (audio_stream)s);
        if (!t->want.use) {
            if (a->now[s].state != AUDIO_OFF) {
                memset(&a->now[s], 0, sizeof a->now[s]);
                a->changed = 1;
            }
            t->next_us = 0;
            t->told = AUDIO_OK;
            t->moved = 0;
            continue;
        }
        if (t->change != t->want.change) { /* another choice: at once, whatever failed before */
            t->change = t->want.change;
            t->next_us = 0;
            t->told = AUDIO_OK;
            t->moved = 0;
        }
        if (t->dev != NULL)
            check(a, (audio_stream)s, now_us);
        if (t->dev == NULL && now_us >= t->next_us)
            need = 1; /* opening goes by what is there now */
    }

    if (asked || (using && (need || now_us >= a->watch_us))) {
        look(a, now_us, asked);
        a->watch_us = now_us + WATCH_US;
        fresh = 1;
    }

    for (s = 0; s < AUDIO_STREAMS; s++) {
        stream *t = &a->s[s];
        const char *id;
        if (!t->want.use)
            continue;
        if (fresh) {
            id = target(a, (audio_stream)s);
            if (t->dev != NULL && id != NULL && t->follows && t->id[0] != '\0' && id[0] != '\0' && strcmp(id, t->id) != 0) {
                close_stream(a, (audio_stream)s);
                t->moved = 1;
                t->next_us = 0;
            } else if (t->dev != NULL && id == NULL && t->be == a->be) {
                lost(a, (audio_stream)s, now_us); /* before the device itself says so */
            } else if (t->dev == NULL && t->told != AUDIO_OK && id != NULL && strcmp(id, t->id) != 0) {
                t->next_us = 0; /* there is another one now: no need to wait */
            }
            if (t->dev == NULL && now_us >= t->next_us) {
                if (id != NULL)
                    open_stream(a, (audio_stream)s, id, now_us);
                else {
                    audio_opened none;
                    memset(&none, 0, sizeof none);
                    none.why = TR(voice_device_no_answer);
                    a->now[s].follows_default = t->want.id[0] == '\0';
                    no_device(a, (audio_stream)s, a->started || a->be->start == NULL ? AUDIO_ERR_GONE : AUDIO_ERR_OTHER,
                              &none);
                    t->next_us = now_us + WATCH_US;
                }
            }
        }
        if (t->dev != NULL && t->be->pump != NULL) {
            uint64_t due = t->be->pump(t->dev, now_us);
            if (due < next)
                next = due;
        }
        if (t->dev != NULL && t->sounded && now_us + CHECK_US < next)
            next = now_us + CHECK_US;
        if (t->dev != NULL && !t->sounded && now_us + 20000u < next)
            next = now_us + 20000u; /* it is opening: say soon that it works */
        if (t->dev == NULL && t->next_us < next)
            next = t->next_us;
    }
    if (using && a->watch_us < next)
        next = a->watch_us;

    mutex_lock(&a->mu);
    memcpy(a->status, a->now, sizeof a->status);
    mutex_unlock(&a->mu);
    if (a->changed) {
        a->changed = 0;
        if (a->cfg.notify != NULL)
            a->cfg.notify(a->cfg.ud);
    }
    return next;
}

static void finish(audio *a)
{
    int s;
    for (s = 0; s < AUDIO_STREAMS; s++)
        close_stream(a, (audio_stream)s);
    stop(a);
}

static void device_thread(void *arg)
{
    audio *a = arg;
    while (a32_load(&a->stopping) == 0)
        (void)vwake_wait(a->wake, audio_poll(a, (uint64_t)loop_now_us()));
    finish(a);
}

audio *audio_new(const audio_config *cfg)
{
    audio *a = calloc(1, sizeof *a);
    int s;
    if (a == NULL)
        return NULL;
    a->cfg = *cfg;
    a->be = cfg->backend != NULL ? cfg->backend : &audio_backend_system;
    a->found = calloc(AUDIO_LIST_MAX, sizeof *a->found);
    a->list = calloc(AUDIO_LIST_MAX, sizeof *a->list);
    a->threaded = !cfg->manual;
    if (a->threaded)
        a->wake = vwake_new(0);
    for (s = 0; s < AUDIO_STREAMS; s++) {
        a->port[s].a = a;
        a->port[s].stream = (audio_stream)s;
    }
    mutex_init(&a->mu);
    if (a->found == NULL || a->list == NULL || (a->threaded && a->wake == NULL) ||
        (a->threaded && thread_start(&a->thread, device_thread, a) != 0)) {
        a->threaded = 0;
        audio_free(a);
        return NULL;
    }
    return a;
}

void audio_free(audio *a)
{
    if (a == NULL)
        return;
    if (a->threaded) {
        a32_store(&a->stopping, 1);
        vwake_signal(a->wake);
        thread_join(a->thread);
    } else
        finish(a);
    vwake_free(a->wake);
    mutex_destroy(&a->mu);
    free(a->found);
    free(a->list);
    free(a);
}
