/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which event-loop backend this build uses. Defines exactly one of
 * LOOP_EPOLL, LOOP_KQUEUE, LOOP_POLL; -DOPENFSD_LOOP_POLL forces the last.
 * Includes nothing, so a backend can set feature macros after it. */
#ifndef OPENFSD_NET_LOOP_IMPL_H
#define OPENFSD_NET_LOOP_IMPL_H

#if !defined(OPENFSD_LOOP_POLL) && defined(__linux__)
#define LOOP_EPOLL 1
#elif !defined(OPENFSD_LOOP_POLL) && \
    (defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || \
     defined(__DragonFly__))
#define LOOP_KQUEUE 1
#else
#define LOOP_POLL 1
#endif

/* Most events taken from the kernel in one pass (epoll, kqueue). Sockets
 * still ready are reported again on the next pass. */
#define LOOP_BATCH 1024

#endif
