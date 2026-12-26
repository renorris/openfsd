/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice for a native client that has none of its own: the library has the
 * microphone, the headset and the keys to talk (OA_VOICE_DEVICES), the
 * client's own list of frequencies says what its radios are tuned to, and a
 * small window beside the client has the rest. WITH=voice in adapter.conf
 * links it (build.sh).
 *
 * What a client's glue does:
 *   on_start      oan_voice_begin(&client)
 *   client.poll   reads the client's list and gives it to oan_voice_rows
 *   client.announce, and wherever else the glue calls oa_set_controller:
 *                 takes the frequencies from oan_voice_freqs
 *   on_event      oan_voice_event(ev), for every event
 *   on_disabled   oan_voice_off()
 *   on_shutdown   oan_voice_end()
 * All of it on the home thread, except that oan_voice_end may come from any.
 *
 * On a network without voice nothing is seen of it, and the client works as
 * always. A fault in here, or in a callback, switches voice off and nothing
 * else: the session goes on. Nothing is ever changed in the client's list. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICE_H
#define OPENFSD_ADAPTERS_NATIVE_VOICE_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "voicelist.h"

/* The callbacks run on the home thread. */
typedef struct {
    const char *name;             /* the client's */
    const char *const *list_says; /* TR(key), what its own list does for voice: a sentence or two at the window's foot */
    const char *const *no_primary; /* TR(key), how to get a primary frequency there: a sentence or two */
    int dark;                     /* the window's colours */
    void (*poll)(void);           /* five times a second */
    void (*announce)(void);       /* oan_voice_freqs has changed: oa_set_controller */
    /* The rest may be NULL. For a client that shows, or tells its plug-ins, who is heard: */
    void (*receive)(int row, int on);          /* a row of its list: the first begins, the last has ended */
    void (*transmit)(int primary, int on);     /* the own voice; primary: on the primary frequency, perhaps on others too */
    void (*heard)(const char *callsigns);      /* everyone talking now, "EIN123:BAW12", "" nobody; at every change */
} oan_voice_client;

/* c must stay valid. */
void oan_voice_begin(const oan_voice_client *c);
/* The client's list as it is now, up to VL_MAX rows. primary: 0 none.
 * anywhere: 0, or OAN_VOICE_ bits: this session may transmit without one (an
 * observer, a supervisor); the network takes no recordings from it (an observer). */
enum { OAN_VOICE_ANYWHERE = 1, OAN_VOICE_NO_RECORDING = 2 };
void oan_voice_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere);
void oan_voice_event(const oa_event *ev);
/* For oa_controller: primary, and behind it the others that voice needs.
 * Returns how many; without voice, or before oan_voice_begin, only primary. */
uint32_t oan_voice_freqs(uint32_t primary, uint32_t out[VL_FREQS]);
/* Who is heard on a row of the client's list now: "" nobody. */
void oan_voice_talkers(int row, char *out, size_t cap);
void oan_voice_off(void);
void oan_voice_end(void);

#endif
