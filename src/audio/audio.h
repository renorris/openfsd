/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sound devices for voice: one microphone and up to two outputs (headset,
 * speaker), 48 kHz mono float. For the adapter library and the GUI client;
 * never in the server.
 *
 *     audio_config c = {0};
 *     c.capture = on_mic; c.play = on_play; c.ud = me;
 *     audio *a = audio_new(&c);
 *     audio_select(a, AUDIO_INPUT, "");        "" follows the system default
 *     audio_use(a, AUDIO_HEADSET, 1);          listen
 *     audio_use(a, AUDIO_INPUT, 1);            only now is the microphone opened
 *     ...
 *     audio_free(a);
 *
 * One "device thread" of the library's own does everything that can take time
 * or needs COM: listing, opening, closing, opening again. No call here opens
 * a device on the caller's thread or touches its COM state, so a client's UI
 * thread may use all of it; only audio_free and audio_list with a wait block.
 *
 * The three streams are independent. Without a microphone (or without leave
 * to use it) the outputs work, and the other way round.
 *
 * A stream in use looks after itself: when its device goes away, or the
 * system default it follows changes, it opens the right one again, as soon as
 * there is one, and says so (audio_next_event, audio_get_status). A device
 * the user chose is never replaced by another: its stream waits for it. */
#ifndef OPENFSD_AUDIO_AUDIO_H
#define OPENFSD_AUDIO_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#define AUDIO_RATE 48000u
#define AUDIO_BLOCK_MAX 960u  /* most samples in one callback: 20 ms */
#define AUDIO_ID_MAX 256u     /* with the NUL */
#define AUDIO_NAME_MAX 128u
#define AUDIO_TEXT_MAX 256u
#define AUDIO_LIST_MAX 64u    /* devices listed, inputs and outputs together */

typedef enum {
    AUDIO_INPUT = 0,          /* the microphone */
    AUDIO_HEADSET = 1,
    AUDIO_SPEAKER = 2,
    AUDIO_STREAMS = 3
} audio_stream;

/* How much is buffered. Shorter is quicker but crackles sooner on a busy
 * computer. A system or driver that cannot do it gives the nearest it can;
 * audio_status.latency_us says what came out. */
typedef enum {
    AUDIO_LATENCY_NORMAL = 0, /* 10 ms blocks, 20 ms buffered */
    AUDIO_LATENCY_LOW = 1,    /* 5 ms, 10 ms */
    AUDIO_LATENCY_SAFE = 2    /* 20 ms, 60 ms */
} audio_latency;

typedef enum {
    AUDIO_OFF = 0,            /* not in use */
    AUDIO_OPENING = 1,
    AUDIO_ON = 2,
    AUDIO_MISSING = 3,        /* the device is not there; opened when it comes */
    AUDIO_FAILED = 4          /* it is, but could not be opened; tried again every few seconds */
} audio_state;

typedef struct {
    /* Stable over restarts and the same in every program of this user: fit for a
     * settings file (visible ASCII, no blanks, no ';' or '"'). Compare as text. */
    char id[AUDIO_ID_MAX];
    char name[AUDIO_NAME_MAX]; /* UTF-8, for the user */
    uint8_t input;             /* 1 microphone, 0 output (headset or speaker) */
    uint8_t is_default;        /* the system default of its kind */
} audio_devinfo;

typedef struct {
    audio_state state;
    uint8_t follows_default;   /* no device is chosen */
    /* The microphone is open but has given nothing but digital silence for some
     * seconds: muted in hardware, or the system keeps it from us (macOS does it
     * this way when the user said no). */
    uint8_t silent;
    uint8_t denied;            /* the system does not let this program use it */
    uint32_t latency_us;       /* buffering of the device as opened, about */
    char id[AUDIO_ID_MAX];     /* the device in use; "" when none */
    char name[AUDIO_NAME_MAX]; /* its name; "" when none */
    char text[AUDIO_TEXT_MAX]; /* what is wrong, a sentence for the user in their language; "" when nothing is */
} audio_status;

typedef enum {
    AUDIO_EV_OPENED = 1,       /* works, for the first time or again */
    AUDIO_EV_LOST = 2,         /* the device went away */
    AUDIO_EV_DEFAULT = 3,      /* the system default changed, and the stream with it */
    AUDIO_EV_FAILED = 4,       /* cannot be opened; told once for each reason */
    AUDIO_EV_LIST = 5          /* a new device list is there (audio_list) */
} audio_event_type;

typedef struct {
    audio_event_type type;
    audio_stream stream;
    char text[AUDIO_TEXT_MAX]; /* a sentence for the log, in English; "" for AUDIO_EV_LIST */
} audio_event;

/* Called on the sound system's threads, every few milliseconds, each stream on
 * its own: capture and the two plays can run at the same moment. n is 1 to
 * AUDIO_BLOCK_MAX and differs from call to call. They must not lock, allocate,
 * free, log, do file or network work or call audio_*: copy to or from a ring
 * (voice/ring.h) and wake the voice thread (vthread_wake).
 * play fills all n samples, which are silence before; values beyond -1..1 are
 * clipped. */
typedef void (*audio_capture_fn)(void *ud, const float *pcm, size_t n);
typedef void (*audio_play_fn)(void *ud, audio_stream out, float *pcm, size_t n);
/* On the device thread, when there is an event or a status changed: only pass
 * it on (wake a loop, post a message). May be NULL. */
typedef void (*audio_notify_fn)(void *ud);

typedef struct audio_backend audio_backend; /* backend.h */

/* The computer's devices: WASAPI, Core Audio, PulseAudio or ALSA (dev_ma.c). */
extern const audio_backend audio_backend_system;
/* A silent microphone and outputs that throw everything away (dev_null.c). */
extern const audio_backend audio_backend_null;
/* WAV files (dev_file.c). The id says which: "file:PATH". As the microphone it
 * is read again and again from the start; as an output it is written (16 bits,
 * mono). Microphone files: 48 kHz, 16, 24 or 32 bits or float, any channels
 * (their mean is taken). It lists no devices. */
extern const audio_backend audio_backend_file;

typedef struct {
    audio_capture_fn capture; /* NULL: thrown away */
    audio_play_fn play;       /* NULL: silence */
    audio_notify_fn notify;
    void *ud;                 /* for all three */
    const audio_backend *backend; /* NULL: audio_backend_system */
    void *backend_arg;        /* for the backend's start */
    /* 1: audio_select also takes "null" and "file:PATH", beside the backend's
     * devices: for tests on machines without a microphone. Leave it 0 otherwise,
     * as it lets a settings file name files to write. */
    uint8_t test_devices;
    uint8_t manual;           /* 1: no device thread; the caller runs audio_poll (tests) */
} audio_config;

typedef struct audio audio;

/* From now on this process opens none of the computer's devices, neither to
 * listen nor to play, the system default included, and does not even ask which
 * there are: every try fails with a line in the log. "null" and "file:PATH"
 * work. There is no way back. For test programs, to be called before anything
 * else: whatever is wrong with them, they do not listen to a room. */
void audio_no_devices(void);

/* Starts nothing but the device thread; no device is opened or looked at.
 * NULL: out of memory or threads. */
audio *audio_new(const audio_config *cfg);
/* Closes all streams and ends the device thread; no callback is running or
 * comes after it. Can take as long as the driver needs (a second is much).
 * Never from a callback or DllMain. NULL is allowed. */
void audio_free(audio *a);

/* The calls below may come from any thread except the callbacks. They take
 * effect a moment later, on the device thread. */

/* Which device a stream uses: an id of audio_list, or NULL or "" for the
 * system default, followed when it changes. It need not be there yet. A
 * stream in use moves over. 0, or -1 (no such stream, not an id). */
int audio_select(audio *a, audio_stream s, const char *id);
/* 1: open its device and keep it open; 0: close it. Off at the start. The
 * microphone is opened by this call and by nothing else: make it when voice
 * is really used, since the system shows (and asks) that it is. */
void audio_use(audio *a, audio_stream s, int on);
/* Streams in use are opened again with it. */
void audio_set_latency(audio *a, audio_latency l);

void audio_get_status(audio *a, audio_stream s, audio_status *out);
/* 1: the oldest event; 0: none. The last AUDIO_EVENTS_MAX are kept. */
#define AUDIO_EVENTS_MAX 16u
int audio_next_event(audio *a, audio_event *out);

/* The devices there are, at most max of them; returns how many. Asks for a
 * new look and waits up to wait_ms for it; 0 does not wait but gives the last
 * list (AUDIO_EV_LIST tells when the new one is there). Opens no device. */
size_t audio_list(audio *a, audio_devinfo *out, size_t max, unsigned wait_ms);

/* What the device thread does all the time; with cfg.manual the caller does.
 * now_us: a clock that only goes forward (loop_now_us). Returns when to call
 * it next at the latest. */
uint64_t audio_poll(audio *a, uint64_t now_us);

#endif
