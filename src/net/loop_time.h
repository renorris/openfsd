/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* For the backends of the event loop only: the first member of each one's
 * struct loop, behind loop_part and loop_get_times (loop.h). */
#ifndef OPENFSD_NET_LOOP_TIME_H
#define OPENFSD_NET_LOOP_TIME_H

#include "net/loop.h"

typedef struct {
    loop_times sum;
    long long at_us; /* the time up to here is in sum; 0: not begun */
    unsigned part;   /* what it goes to from here on */
} loop_clock;

/* Around the call that waits for sockets. The time in it is LOOP_T_WAIT,
 * unless the loop only looks (timeout_ms 0). wait_done leaves the error of
 * that call as it was. */
unsigned loop_wait_begin(loop *l, int timeout_ms);
void loop_wait_done(loop *l, unsigned was);

#endif
