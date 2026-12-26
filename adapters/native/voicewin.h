/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice window: Win32 around voiceview.c, on a thread of its own, so that
 * neither holds up the other: a client that is busy still lets the user see who
 * talks, and a window that waits for a file never stops the client. voice.c
 * starts it. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICEWIN_H
#define OPENFSD_ADAPTERS_NATIVE_VOICEWIN_H

#include "guard.h"

/* ---- voicewin.c ---------------------------------------------------------- */

/* The thread. arg: not NULL for the dark colours. */
DWORD WINAPI oan_voicewin_thread(void *arg);
/* The process ends: the window goes, and with it the thread. Any thread. */
void oan_voicewin_close(void);

/* ---- voice.c, for the window --------------------------------------------- */

enum { VOICE_RUNS = 0, VOICE_BROKEN = 1, VOICE_OFF = 2, VOICE_ENDS = 3 }; /* 1: a fault in our part; 2: the whole adapter is off */
int oan_voice_condition(void);
/* Often: what has to be done from this thread. */
void oan_voice_tick(void);
/* After every message, outside VOICE_TRY: when voice is over, everything of it is stopped. 0: it is not; 1: the window
 * may still say so; 2: nor does that work any more. */
int oan_voice_check(void);
/* The keys to talk, for the user; "" none. */
const char *oan_voice_keys(void);
/* A recording for the ATIS from this file: reads and encodes it, which can take a second. */
void oan_voice_recording(const wchar_t *path);
/* The guard for this thread's work: like OAN_TRY, but a fault ends voice, not
 * the adapter. After the first one the window may still say so; after a second
 * nothing here runs any more. */
#define VOICE_TRY                                                                         \
    {                                                                                     \
        oan_soft voice_s_ __attribute__((cleanup(oan_voice_guard_end)));                  \
        if (oan_voice_guard_begin(&voice_s_) && oan_guard_mark(&voice_s_.g) == 0)
#define VOICE_END \
    }             \
    (void)0
int oan_voice_guard_begin(oan_soft *s);
void oan_voice_guard_end(oan_soft *s);

#endif
