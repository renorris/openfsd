/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice between the client's windows and simulator link and the adapter library, which has the microphone, the headset
 * and the network: what the client sets goes to the library, and what the library says comes back as what the client's
 * lamps and windows understand. No Windows and no client in here: tests/talk_test.c runs it with a library of its own.
 * One thread, the client's main one; only talk_key_lost may come from any.
 *
 * Which setting comes from where:
 *   the client's sound page    microphone, headset and speaker, microphone volume, the volume of COM1 and COM2, radio effects,
 *                              HF squelch, and with the switch beside the radios: headset or speaker for each
 *   voice.conf (--voice)       automatic gain, volume of headset and speaker, side tone, latency; and a device for which
 *                              nothing was chosen in the client. Not its silence while the window is not in front: the
 *                              simulator is in front
 *   the simulator              the key (the push-to-talk keys of voice.conf do not count), frequencies, which radios
 *                              receive and transmit, and the volumes when the client lets the aircraft's knobs set them
 * The library reads voice.conf by itself and what it finds there replaces what it was told. So the client's
 * settings are told again after the file changed (talk_file). */
#ifndef XP_TALK_H
#define XP_TALK_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"

enum { TALK_RADIOS = 2 };                                   /* COM1 and COM2: the library's radios 0 and 1 */
enum { TALK_INPUT, TALK_HEADSET, TALK_SPEAKER, TALK_DEVICES };

/* ---- what the client says ------------------------------------------------- */
void talk_begin(oa *k, const char *settings_file);          /* before the client runs; the file may be NULL */
/* The end, also after a fault: no transmission, no microphone, and no call to the library after this one. library 0: it is
 * what failed, so not even this one. */
void talk_end(int library);
void talk_session(int online, int allowed, double now);     /* allowed 0: a kind of connection that has no voice */
void talk_page(int open, double now);                       /* its sound page is in front: the level meter runs */
void talk_tune(uint32_t radio, uint32_t hz);                /* 0: off */
void talk_transmit(uint32_t radio);                         /* the one radio that transmits */
void talk_gain(uint32_t radio, float gain);                 /* 0..1 */
float talk_volume(float gain, uint32_t khz, int effects);  /* that volume of the client as one of our radio, equally loud */
void talk_volume_as_given(int on);                         /* after talk_begin: the client's volumes are ours already */
void talk_on_headset(uint32_t radio, int on);
void talk_mic(float db);
void talk_effects(int on);
void talk_squelch(int on);
void talk_device(int which, const char *name, size_t n);    /* as the user sees it, UTF-8 */
void talk_key(int down, double now);                        /* repeated for as long as it is down */
void talk_key_lost(void);                                   /* any thread: the simulator is gone, and the key with it */
void talk_lost(void);                                       /* the connection was lost, even if it is back already */
/* ---- what the glue says --------------------------------------------------- */
void talk_event(const oa_event *ev, double now);
void talk_tick(double now);                                 /* often */
void talk_devices(const oa_audio_device *d, size_t n, double now); /* the answer to talk_ask_devices */
void talk_file(const char *text, size_t n, double now);     /* voice.conf, at the start and when it changed */
void talk_show_again(void);                                 /* the client's window is new: talk_show at the next tick */
/* ---- what the client asks ------------------------------------------------- */
int talk_heard(uint32_t radio);                             /* someone is heard on it */
double talk_level(void);                                    /* for its meter: 0..1 */

/* ---- what the glue does (voice.c, or a test) ------------------------------ */
void talk_client(int up);                                   /* the client's own "voice is connected" or "is not" */
/* For its windows. voice 0: this network has none. transmitting: bit n for radio n. page: there is a use for the sound page. */
void talk_show(int voice, uint32_t transmitting, int page, const char *text);
void talk_say(int error, const char *text);                 /* a line among the client's messages */
void talk_log(const char *text);
void talk_ask_devices(void);                                /* list them on a thread of its own */

#endif
