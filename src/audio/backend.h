/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What stands behind audio.h: where devices come from. audio.c decides which
 * device a stream has and when; a backend lists, opens and closes. Everything
 * here is called on the device thread, one call at a time, except where it
 * says otherwise. Private to src/audio/ and its tests. */
#ifndef OPENFSD_AUDIO_BACKEND_H
#define OPENFSD_AUDIO_BACKEND_H

#include "audio/audio.h"
#include "core/text.h"

/* Where an open device's blocks go: one per stream, as old as the audio. */
typedef struct audio_port audio_port;

/* Called by the device from any thread, at most one at a time for a port,
 * between open and the return of close. n may be any number. They neither
 * lock nor allocate. */
void audio_port_capture(audio_port *p, const float *pcm, size_t n);
void audio_port_play(audio_port *p, float *pcm, size_t n);
/* The device stopped by itself. */
void audio_port_lost(audio_port *p);

typedef enum {
    AUDIO_OK = 0,
    AUDIO_ERR_GONE,           /* no such device (any more) */
    AUDIO_ERR_DENIED,         /* the system does not allow it */
    AUDIO_ERR_BUSY,           /* another program has it for itself */
    AUDIO_ERR_OTHER
} audio_err;

typedef struct {
    audio_stream stream;
    const char *id;           /* from list; "": the system chooses */
    uint32_t block;           /* wished samples in a block */
    uint32_t blocks;          /* and blocks in the buffer */
    audio_port *port;
    uint64_t now_us;
} audio_want;

typedef struct {
    char name[AUDIO_NAME_MAX];
    uint32_t latency_us;
    text_ref why;             /* of an error, for the end of a sentence; NULL: detail */
    char detail[96];          /* the system's words for it; may be "" */
} audio_opened;

struct audio_backend {
    const char *name;
    /* Before all else; tried again later when it fails. NULL: nothing to start. */
    audio_err (*start)(void *arg, void **ctx);
    void (*stop)(void *ctx);
    /* How many devices were written to out; -1: failed, and the backend is
     * stopped and started again. NULL: none to list. */
    int (*list)(void *ctx, audio_devinfo *out, size_t max);
    /* Opens and starts it. */
    audio_err (*open)(void *ctx, const audio_want *w, void **dev, audio_opened *out);
    void (*close)(void *dev); /* no callback runs or comes when it returns */
    int (*alive)(void *dev);  /* NULL: always */
    /* For devices without a thread of their own: does what is due by now_us and
     * returns when it wants to be called next. NULL for the others. */
    uint64_t (*pump)(void *dev, uint64_t now_us);
};

/* ---- stop_win.c: when nothing else of the library runs any more ----------- */

/* A stream of the system's is open, before it is started: it is held (counted)
 * until audio_stream_closed, which comes before the device is closed. NULL:
 * nothing. Any thread. */
void audio_stream_opened(void *s);
void audio_stream_closed(void *s);
/* Stops every stream there is. It only calls their Stop: no lock of the
 * library's, nothing is closed or freed, and it may come at any time, from any
 * thread, again and again. Only after a fault in the library: a device that is
 * opened from then on is closed again at once. The adapters look for it by
 * this name in the DLL; it is not part of adapter.h. */
#if defined(_WIN32) && defined(OA_BUILD_DLL)
__declspec(dllexport)
#endif
void oa_sound_stop(void);
int audio_stream_stopped(void);   /* oa_sound_stop was called */

typedef struct {
    void (*hold)(void *s);
    void (*release)(void *s);
    void (*stop)(void *s);
} audio_stream_ops;
/* For the tests: streams of their own (NULL: the system's again), and
 * oa_sound_stop never happened. */
void audio_stream_test(const audio_stream_ops *o);

/* Copies UTF-8 for the user: control characters become blanks, those at the
 * ends go, and a character is never cut in two. cap > 0. */
void audio_copy_name(char *out, size_t cap, const char *in, size_t n);

#endif
