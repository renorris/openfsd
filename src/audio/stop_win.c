/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The last way to stop the sound streams: platform code (AGENTS.md).
 *
 * An adapter that catches a fault inside the library ends the library's
 * threads, and with them everything that would close the devices. Windows
 * goes on recording then, and shows the microphone as in use, until the
 * client ends. So each open stream has a reference here that is ours alone,
 * and oa_sound_stop stops them all, whatever state the library is in.
 *
 * It takes none of the library's locks. The table has one of its own, held
 * for a few assignments and never while a stream is called: no fault and no
 * wait in between, so whoever has it always gives it back. The counting is
 * the same everywhere, for the tests; only WASAPI's streams come here. */
#include "audio/backend.h"
#include "core/atomic.h"
#include "core/thread.h"

#define STREAMS 8u                /* three are in use, and one more while a device changes */

static struct {
    void *stream;
    int busy;                     /* oa_sound_stop is calling it, without the lock */
    int closed;                   /* meanwhile: oa_sound_stop lets go of it */
} table[STREAMS];
static a32 table_lock, stopped;

#ifdef _WIN32

#define COBJMACROS
#include <windows.h>
/* needs windows.h */
#include <audioclient.h>

static void hold(void *s) { (void)IAudioClient_AddRef((IAudioClient *)s); }
static void let_go(void *s) { (void)IAudioClient_Release((IAudioClient *)s); }
static void stop(void *s) { (void)IAudioClient_Stop((IAudioClient *)s); } /* from any thread, also twice */
static const audio_stream_ops wasapi = {hold, let_go, stop};
static const audio_stream_ops *const system_ops = &wasapi, *ops = &wasapi;

#else

static const audio_stream_ops *const system_ops = NULL, *ops = NULL; /* nothing comes here */

#endif

static void lock(void)
{
    while (a32_swap(&table_lock, 1) != 0)
        thread_sleep_ms(0);
}
static void unlock(void) { (void)a32_swap(&table_lock, 0); }

void audio_stream_test(const audio_stream_ops *o)
{
    ops = o != NULL ? o : system_ops;
    a32_store(&stopped, 0);
}

int audio_stream_stopped(void) { return a32_load(&stopped) != 0; }

void audio_stream_opened(void *s)
{
    size_t i;
    if (s == NULL || ops == NULL)
        return;
    ops->hold(s);
    lock();
    for (i = 0; i < STREAMS && table[i].stream != NULL; i++) {
    }
    if (i < STREAMS)
        table[i].stream = s;
    unlock();
    if (i == STREAMS)
        ops->release(s);
}

void audio_stream_closed(void *s)
{
    size_t i;
    int mine = 0;
    if (s == NULL || ops == NULL)
        return;
    lock();
    for (i = 0; i < STREAMS && (table[i].stream != s || table[i].closed); i++) {
    }
    if (i < STREAMS) {
        if (table[i].busy) {
            table[i].closed = 1;
        } else {
            table[i].stream = NULL;
            mine = 1;
        }
    }
    unlock();
    if (mine)
        ops->release(s);
}

void oa_sound_stop(void)
{
    size_t i;
    a32_store(&stopped, 1);
    if (ops == NULL)
        return;
    for (i = 0; i < STREAMS; i++) {
        void *s;
        int last;
        lock();
        s = table[i].busy ? NULL : table[i].stream;
        if (s != NULL)
            table[i].busy = 1;
        unlock();
        if (s == NULL)
            continue;
        ops->stop(s);
        lock();
        last = table[i].closed;
        if (last)
            table[i].stream = NULL;
        table[i].busy = table[i].closed = 0;
        unlock();
        if (last)
            ops->release(s);
    }
}
