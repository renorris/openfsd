/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice thread: it runs the engine and asks for push-to-talk between the
 * device callbacks and the network's thread. A step is due at a time to the
 * millisecond, or at once when somebody wakes it.
 *
 *     static uint64_t step(void *ud, uint64_t now, int woken)
 *     {
 *         ptt_poll(ptt, now, &st);
 *         ... encode, decode, mix, fill rings ...
 *         return now + PTT_POLL_US;
 *     }
 *
 * Priority: MMCSS "Pro Audio" on Windows, the user-interactive class on macOS,
 * SCHED_RR on Linux where the user may have it; without, a normal thread.
 * COM is not initialised here and nothing here needs it. Not from DllMain. */
#ifndef OPENFSD_AUDIO_VTHREAD_H
#define OPENFSD_AUDIO_VTHREAD_H

#include <stdint.h>

/* A wait that others can end. */
typedef struct vwake vwake;
/* fine: 1 for waits to about 1 ms; 0 where 16 ms late does not matter. */
vwake *vwake_new(int fine);
void vwake_free(vwake *w);
/* Any thread, device callbacks too: takes no lock, never waits, and costs a
 * system call only when the waiter has not been woken already. */
void vwake_signal(vwake *w);
/* One thread only. 1: woken since the last call; 0: it is until_us
 * (loop_now_us). All that was written before the signal is seen. */
int vwake_wait(vwake *w, uint64_t until_us);

typedef struct vthread vthread;

typedef struct {
    void (*begin)(void *ud);  /* on the thread, first; may be NULL */
    /* now_us is loop_now_us. Returns the time of the next step at the latest;
     * vthread_wake brings it forward. */
    uint64_t (*step)(void *ud, uint64_t now_us, int woken);
    void (*end)(void *ud);    /* on the thread, last; may be NULL */
    void *ud;
} vthread_config;

/* NULL: no thread or memory. */
vthread *vthread_start(const vthread_config *cfg);
/* As vwake_signal. */
void vthread_wake(vthread *t);
/* Ends it after the step it is in, and waits for that. Not from the thread. */
void vthread_stop(vthread *t);
/* 1 when the system gave it a raised priority; known once it runs. */
int vthread_raised(const vthread *t);

#endif
