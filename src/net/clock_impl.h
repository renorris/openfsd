/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* For clock.c and its test. */
#ifndef OPENFSD_NET_CLOCK_IMPL_H
#define OPENFSD_NET_CLOCK_IMPL_H

#ifndef _WIN32

#include <time.h>

typedef int (*clock_get_fn)(clockid_t, struct timespec *);

/* The clocks are read with this from now on, and with the C library's function
 * when it does not give 0. NULL: with what clock.c finds, as from the start.
 * No other thread may read them meanwhile. */
void clock_use(clock_get_fn fn);

#endif
#endif
