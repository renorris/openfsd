/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* For the backends of the event loop only: the first two members of each
 * one's struct loop, behind loop_part and loop_get_times, and behind
 * loop_wake and loop_on_woke (loop.h). */
#ifndef OPENFSD_NET_LOOP_TIME_H
#define OPENFSD_NET_LOOP_TIME_H

#include "net/loop.h"

/* Behind loop_busy_pct: the times of the last looks, LOAD_STEP_US apart or
 * more, so the first to the last are 250 ms. */
#define LOAD_STEP_US 50000
#define LOAD_LOOKS 6u
typedef struct {
    struct {
        long long at_us, idle_us, cpu_us;
    } look[LOAD_LOOKS];
    unsigned n; /* looks since the start */
    unsigned pct;
} loop_load;

/* cpu_us: what the thread has worked in all, or -1 if the system does not say. */
unsigned loop_load_look(loop_load *ld, long long now_us, long long idle_us, long long cpu_us);
int loop_load_due(const loop_load *ld, long long now_us);

typedef struct {
    loop_times sum;
    long long at_us; /* the time up to here is in sum; 0: not begun */
    unsigned part;   /* what it goes to from here on */
    int fresh;       /* somebody asked for the time (loop_look): nothing was done since at_us */
    int quiet;       /* the last wait ended at at_us, and nothing was ready */
    loop_load load;
} loop_clock;

typedef struct {
    int on;
    sock_t s[2];     /* [0] is in the loop, loop_wake writes to [1] */
    loop_woke_fn woke;
    void *woke_ud;
} loop_waker;

typedef struct {     /* how each struct loop begins */
    loop_clock clock;
    loop_waker waker;
} loop_head;

/* Around the call that waits for sockets. The time in it is LOOP_T_WAIT,
 * unless the loop only looks (timeout_ms 0). wait_done leaves the error of
 * that call as it was; n is what it returned. */
unsigned loop_wait_begin(loop *l, int timeout_ms);
void loop_wait_done(loop *l, unsigned was, int n);
/* In loop_free, while the loop still works. */
void loop_waker_close(loop *l);

#endif
