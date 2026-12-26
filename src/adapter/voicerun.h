/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice on a real computer: sound devices, push-to-talk, the voice thread, the
 * settings file and the lock that gives one program an account's voice, around
 * voice.h. Mode DEVICES:
 *
 *   microphone's callback -> ring -> voice thread: engine -> library's thread
 *   headset's callback   <- ring <- voice thread: engine <- library's thread
 *
 * The callbacks copy and wake; everything else is the voice thread's. The ring
 * to the headset holds one block of the device, more only after it ran dry. */
#ifndef OPENFSD_ADAPTER_VOICERUN_H
#define OPENFSD_ADAPTER_VOICERUN_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/voice.h"

typedef struct vrun vrun;

/* poke: avoice_config.poke. state_dir may be NULL. NULL: out of memory. */
vrun *vrun_new(hub *h, void (*poke)(void *ud), void *ud, const char *state_dir);
void vrun_free(vrun *r); /* after vrun_stop, the library's thread and its core */
avoice *vrun_voice(vrun *r);

/* The client's threads: the calls of adapter.h. */
int vrun_start(vrun *r, const oa_voice_config *cfg, char *err, size_t cap);
void vrun_stop(vrun *r);
int vrun_next(vrun *r, oa_voice_frame *out, int timeout_ms);
int vrun_set(vrun *r, const oa_voice_settings *s);
void vrun_learn(vrun *r, int on);
size_t vrun_devices(oa_audio_device *out, size_t cap);

/* The library's thread, after acore_poll: devices, settings file, keys being
 * learned. Returns when to call again at the latest. */
uint64_t vrun_poll(vrun *r, uint64_t now);

/* For tests: a sound system of their own in place of the computer's, and a call
 * at the moments where the client's thread and the library's can meet. Before
 * vrun_start; *t stays the caller's. */
enum {
    VRUN_AT_OPEN = 1,   /* vrun_start: voice is on, the devices are not there yet */
    VRUN_AT_DEVICES,    /* vrun_start: they are, and nobody was told */
    VRUN_AT_CHOSEN      /* vrun_poll: the settings were read, no device was touched */
};
typedef struct {
    const audio_backend *backend;
    void *backend_arg;
    void (*at)(void *ud, int where);
    void *ud;
} vrun_test;
void vrun_set_test(vrun *r, const vrun_test *t);

#endif
