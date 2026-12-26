/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What voice.h does, without Windows: between the client's glue, the library
 * and the window. voice.c calls it under its fault guards and gives it a
 * lock; the tests do the same with stand-ins. One instance.
 *
 * vc_lock is never held while a callback of the client runs. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICECORE_H
#define OPENFSD_ADAPTERS_NATIVE_VOICECORE_H

#include "voice.h"
#include "voiceview.h"
#include "voicewav.h"

/* Given by the caller. */
void vc_lock(void);
void vc_unlock(void);
void vc_wake(void);               /* vc_apply is wanted on the home thread. Any thread; the lock is not held */
uint32_t vc_now(void);            /* ms, any beginning */

/* ---- on the home thread -------------------------------------------------- */

/* saved: the window's file (vv_load). The library's voice has been started, or could not be: why, "" when it was. */
void vc_begin(const oan_voice_client *c, oa *k, const char *saved, size_t n, const char *why);
void vc_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere);
void vc_event(const oa_event *ev);
uint32_t vc_freqs(uint32_t primary, uint32_t out[VL_FREQS]);
void vc_talkers(int row, char *out, size_t cap);
/* Tells the library and the client what changed: the frequencies first, then the radios, then the recording. */
void vc_apply(void);

/* ---- on the window's thread ---------------------------------------------- */

/* The user's keys to talk, from the text of voice.conf: "Left Ctrl or Mouse 4", "" none. */
void vc_keys(const char *conf, size_t n, char *out, size_t cap);
/* All that is shown, except what only the window knows: broken, key, top, hint. */
void vc_look(vv_state *v, vlist *l);
/* Voice is over, after a fault or because the adapter is off: from now on neither vc_look nor vc_talk asks the library. */
void vc_over(void);
/* A switch, or a button of a station. */
void vc_press(int id, int index);
void vc_talk(int on);             /* the window's button to talk, held or let go */
/* The frequency typed to add: 1 added, 0 not (the notice says why). */
int vc_add(const char *text);
/* A recording read from path (r's memory is taken over), or why it cannot be used. */
void vc_atis_file(const char *path, vwav_recording *r, uint32_t seconds, const char *why);
int vc_atis_runs(void);
/* Starts it on the typed frequency, or stops it. */
void vc_atis_run(const char *khz);
void vc_atis_path(char *out, size_t cap);
void vc_notice(const char *text); /* shown for some seconds */

void vc_place(vv_place *p);
void vc_set_place(const vv_place *p); /* place, size, small and top; the rest is not the window's */
/* The file's text when something in it has changed since the last time and nothing more did for 2 s, or now; else 0. */
size_t vc_save(char *out, size_t cap, int now);

#endif
