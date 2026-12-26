/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher's page "Voice" without its drawing (ui_launcher.c): the
 * settings in DIR/voice.conf (voice/conf.h), the sound devices there are, the
 * tests of microphone, headset and speaker, and the push-to-talk keys.
 *
 * The launcher is the only program that writes voice.conf. It does so a
 * moment after the last change; whoever has voice sees the new file and
 * follows.
 *
 * Nothing here waits for a device: that is done on the device thread of
 * audio/audio.h, and gvo_step looks at how far it is. The microphone is
 * opened by gvo_test(GVO_TEST_MIC) and by nothing else, and closed as soon as
 * the recording is over.
 *
 * A test of the microphone records up to GVO_TAKE_S seconds as a client
 * sends them (gain, filter, Opus) and plays them as another one hears them,
 * with the sound of a radio unless that is switched off.
 *
 * OPENFSD_CLIENT_AUDIO=test (tests, screenshots) has no sound: a silent
 * microphone, and "file:PATH" (audio/dev_file.c) allowed as a device.
 * "test:mic", "test:headset", "test:speaker" and "test:key" also press that
 * button (launcher.c). */
#ifndef OPENFSD_GUI_VOICESET_H
#define OPENFSD_GUI_VOICESET_H

#include <stddef.h>
#include <stdint.h>

#include "audio/audio.h"
#include "audio/ptt.h"
#include "voice/conf.h"

#define GVO_TAKE_S 4u
#define GVO_TEXT_MAX 400u

enum { GVO_TEST_NONE = 0, GVO_TEST_MIC, GVO_TEST_HEADSET, GVO_TEST_SPEAKER };
/* What a test is doing. */
enum { GVO_IDLE = 0, GVO_OPENING, GVO_RECORDING, GVO_PLAYING };
enum { GVO_WINDOWS = 0, GVO_MACOS, GVO_LINUX };

/* The choices for one stream: [0] is the system's device. */
#define GVO_CHOICES (AUDIO_LIST_MAX + 2u)
typedef struct {
    voice_conf_device dev;     /* what the settings get */
    char text[AUDIO_NAME_MAX + 32u];
} gvo_choice;
typedef struct {
    gvo_choice c[GVO_CHOICES];
    int n, sel;
    int gone;                  /* the chosen one is not connected */
} gvo_choices;

typedef struct {
    voice_conf conf;
    gvo_choices dev[AUDIO_STREAMS];
    char key[PTT_BINDINGS_MAX][PTT_TEXT_MAX]; /* the bindings' names */
    int learning;              /* "press a key or button" */
    int held;                  /* one of them is held now */
    int test, phase;           /* GVO_TEST_*, GVO_IDLE.. */
    float level;               /* 0..1, for a meter */
    float done;                /* 0..1, of the recording or of what is played */
    int note_of;               /* the test the note is about; GVO_TEST_NONE: the keys */
    int bad;                   /* it is a problem */
    char note[GVO_TEXT_MAX];
    int unsaved;               /* voice.conf cannot be read or written */
} gvo_view;

typedef struct {
    const char *dir;           /* the settings directory; NULL: nothing is kept */
    int os;                    /* GVO_WINDOWS.. */
    const audio_backend *backend; /* NULL: the computer's devices */
    int test_devices;          /* also "null" and "file:PATH" */
    const ptt_source *keys;    /* NULL: only what the window sees (gvo_key, gvo_joy) */
    int manual;                /* tests: gvo_step does the device thread's work */
} gvo_config;

typedef struct gvo gvo;

/* Reads the settings; looks at no device yet. NULL: out of memory. */
gvo *gvo_new(const gvo_config *cfg);
/* Writes what is not written yet, and closes the devices. */
void gvo_free(gvo *g);

/* The page is shown (follow the devices and keys) or not (stop everything). */
void gvo_show(gvo *g, int on, uint64_t now_us);
/* What is due. now_us: loop_now_us. 1: the view changed. */
int gvo_step(gvo *g, uint64_t now_us);
/* A test runs, or keys are watched: step every 20 ms or so. */
int gvo_busy(const gvo *g);
/* 1: a recording is in memory. It goes a moment after the test, whatever ended it. */
int gvo_keeps(const gvo *g);
const gvo_view *gvo_look(const gvo *g);

/* The user changed the settings: they count at once and are saved soon. */
void gvo_set(gvo *g, const voice_conf *c, uint64_t now_us);
/* Save now, before a client is started. 0, or -1. */
int gvo_flush(gvo *g);
/* DIR/voice.conf. 0, or -1: no directory, or too long. */
int gvo_path(const gvo *g, char *out, size_t cap);

/* Begin a test, in place of another; GVO_TEST_NONE: stop it. */
void gvo_test(gvo *g, int test, uint64_t now_us);

/* "Press a key or button": the next one is added to the keys. */
void gvo_learn(gvo *g, int on);
/* From the window: a key or mouse button (ptt_feed). 1: it is for the keys
 * page and nothing else should take it. */
int gvo_key(gvo *g, ptt_kind kind, unsigned code, int down);
void gvo_unfocus(gvo *g);
/* Joysticks are wanted from the window: gvo_joy for each, all the time. */
int gvo_wants_joys(const gvo *g);
void gvo_joy(gvo *g, const char *guid, unsigned nth, const char *name, const unsigned char *buttons, size_t n);

/* ---- pure ------------------------------------------------------------------ */

/* The choices for a stream: the system's, the devices of its kind, and the
 * chosen one also when it is not connected. looked: found is known. */
void gvo_choose(gvo_choices *out, const audio_devinfo *found, size_t n, int looked, const voice_conf_device *chosen,
                int input);
/* A peak of samples as a meter shows it: -54 dB and less is 0, full scale 1. */
float gvo_meter(float peak);
/* What to say when the microphone gives nothing but silence, and where the
 * system is told to allow it. */
const char *gvo_allow(int os);

#endif
