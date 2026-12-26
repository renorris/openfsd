/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the adapter library: joins the engine (voice/engine.h), the session
 * (client/client.h) and the client's calls (adapter.h). No thread, clock,
 * device or file of its own: those are in voicerun.c, and the tests run this
 * on a simulated network. Time is passed in, one steady clock for all calls.
 *
 * THREADS, by the engine's roles. The library's thread is the network and
 * takes the engine's events; whoever calls avoice_next (mode OPUS) or
 * avoice_play is the playback, whoever calls avoice_send or avoice_capture
 * the capture. All of them go in and out through a gate of atomics: once
 * avoice_close has shut it and everybody is out, the engine can go. What they
 * share beside the engine lies under one mutex that is held only to copy;
 * avoice_capture, avoice_play, avoice_ptt and avoice_keys do not even take
 * that. The hub's mutex is taken by the library's thread alone, for events. */
#ifndef OPENFSD_ADAPTER_VOICE_H
#define OPENFSD_ADAPTER_VOICE_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "adapter/hub.h"
#include "audio/audio.h"
#include "audio/ptt.h"
#include "client/client.h"
#include "voice/conf.h"
#include "voice/engine.h"

typedef struct avoice avoice;

typedef struct {
    hub *h;                    /* the events go there */
    /* The library's thread has something to do. From any thread, sound
     * callbacks too: it must not lock or wait. */
    void (*poke)(void *ud);
    /* Something is there for avoice_next: the library's thread. */
    void (*frames)(void *ud);
    /* Only one program per computer has voice for an account. Take it: 1, 0
     * while another has it, -1 while that is not known, 2 when it has not been
     * known for so long that voice begins without (after both poke comes, and it
     * is asked again); or let it go. The library's thread. NULL: free. */
    int (*own)(void *ud, uint32_t cid, int take);
    void *ud;
} avoice_config;

avoice *avoice_new(const avoice_config *cfg); /* NULL: out of memory */
void avoice_free(avoice *av);                 /* after avoice_close, and nobody calls any more */

/* The user's settings, from the file or from oa_voice_set. */
typedef struct {
    voice_settings engine;
    uint8_t latency;                          /* audio_latency */
    uint8_t effects, hf_squelch, mute_unfocused;
    char dev[AUDIO_STREAMS][AUDIO_ID_MAX];
    size_t nptt;
    ptt_binding ptt[PTT_BINDINGS_MAX];
} avoice_settings;
void avoice_settings_conf(const voice_conf *c, avoice_settings *out);
int avoice_settings_abi(const oa_voice_settings *in, avoice_settings *out); /* 0, or -1: not valid */

/* ---- one thread at a time: whoever starts and stops --------------------------- */

/* A sentence, or NULL: it runs. */
const char *avoice_open(avoice *av, const oa_voice_config *cfg);
/* What is being said ends now; avoice_quiet: the network has all of it. */
void avoice_finish(avoice *av);
int avoice_quiet(const avoice *av);
/* Shuts the gate. avoice_close waits until everybody is out and frees the
 * engine; between the two whoever waits for frames has to be woken. */
void avoice_shut(avoice *av);
void avoice_close(avoice *av);
int avoice_is_open(const avoice *av);

/* ---- any thread ----------------------------------------------------------------- */

void avoice_set(avoice *av, const avoice_settings *s);
void avoice_focus(avoice *av, int in_front);
int avoice_radios(avoice *av, const oa_radios *r);
int avoice_sites(avoice *av, const oa_sites *s);
int avoice_loop(avoice *av, int nth, const oa_recording *r);
void avoice_ptt(avoice *av, uint32_t radios, int on);      /* oa_ptt */
void avoice_keys(avoice *av, uint32_t radios);             /* the settings' keys, as they are now */
void avoice_get_status(avoice *av, oa_voice_status *out);

int avoice_send(avoice *av, uint32_t radios, const void *opus, size_t len, int last, uint64_t now);
/* 1, 0: nothing before *due (or the next avoice_config.frames), -1: shut. */
int avoice_next(avoice *av, oa_voice_frame *out, uint64_t now, uint64_t *due);
void avoice_capture(avoice *av, const float *pcm, size_t n, uint64_t now);
void avoice_capture_gap(avoice *av); /* the microphone gives nothing any more: forget what it heard */
int avoice_talking(avoice *av); /* a transmission is not over yet: it needs samples to end */
/* These two in mode PCM only, for the client: */
void avoice_put(avoice *av, const float *pcm, size_t n, uint64_t now);
void avoice_get(avoice *av, float *headset, float *speaker, size_t n, uint64_t now);
/* speaker NULL: headset has both. Silence while voice is not running. */
void avoice_play(avoice *av, float *headset, float *speaker, size_t n, uint64_t now);

/* ---- the library's thread ---------------------------------------------------------- */

/* The session as core.c sees it. */
typedef struct {
    v2c *c;                    /* NULL: none */
    int up;                    /* the client has a session, also while it reconnects; not a held one */
    int online;                /* and it is connected now */
    uint32_t cid;
    /* Whose session this is: 1 and *out, or 0 while it is not known. */
    int (*who)(void *ud, uint64_t sid, oa_peer *out);
    void *ud;
} avoice_session;

void avoice_attach(avoice *av, v2c *c);       /* another client core: it was told nothing yet */
/* Everything due. When to call again at the latest. */
uint64_t avoice_poll(avoice *av, const avoice_session *s, uint64_t now);
void avoice_packet(avoice *av, const v2_voice_down *d, uint64_t now);
void avoice_talk(avoice *av, const v2_voice_talk *t, uint64_t now);

/* For voicerun.c, as of the last poll. */
typedef struct {
    int mode;                  /* OA_VOICE_*, 0: not started */
    int live;                  /* the session has voice, and here; also while it reconnects */
    int online;                /* and it is connected now */
    int tx;                    /* a radio transmits */
    int test;                  /* the user tests the microphone */
    unsigned lost;             /* rises when the session goes: let go of all keys */
} avoice_needs;
void avoice_get_needs(const avoice *av, avoice_needs *out);
/* What is wrong with the devices, and which are in use. */
void avoice_devices(avoice *av, int problems, const char *text, const char *const name[AUDIO_STREAMS]);

#endif
