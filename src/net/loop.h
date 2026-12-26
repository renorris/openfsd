/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Single-threaded readiness event loop: epoll on Linux, kqueue on macOS and
 * the BSDs, poll()/WSAPoll() elsewhere (and anywhere with
 * -DOPENFSD_LOOP_POLL). Level-triggered on every backend: a socket that
 * stays ready is reported on every pass.
 *
 * With epoll and kqueue a pass costs the sockets that are ready, not the
 * sockets that are open, and every call below is O(1).
 *
 * Callbacks may add or remove any socket, including their own, while the
 * loop is dispatching. A removed socket gets no further callbacks in that
 * pass, and a socket added during dispatch (even one reusing a just closed
 * descriptor number) is first reported in the next pass. A socket gets at
 * most one callback per pass.
 *
 * Always loop_remove before closing a socket. For one closed anyway, poll
 * reports LOOP_ERROR once and drops the entry; epoll and kqueue never hear
 * of it again (the kernel forgets a closed descriptor), and the stale entry
 * is replaced when its number is next added.
 */
#ifndef OPENFSD_NET_LOOP_H
#define OPENFSD_NET_LOOP_H

#include "net/sock.h"

#define LOOP_READ 1u
#define LOOP_WRITE 2u
/* Hang-up or error, delivered with LOOP_READ. Reported whenever the socket
 * is watched for reading or writing; poll and epoll also report it for a
 * socket watched for neither. */
#define LOOP_ERROR 4u

typedef struct loop loop;
typedef void (*loop_cb)(loop *l, sock_t s, unsigned events, void *ud);

loop *loop_new(void);
void loop_free(loop *l);
/* "epoll", "kqueue" or "poll". */
const char *loop_backend(void);

int loop_add(loop *l, sock_t s, unsigned events, loop_cb cb, void *ud);
int loop_set_events(loop *l, sock_t s, unsigned events);
void loop_remove(loop *l, sock_t s);

/* Wait up to timeout_ms (-1 = forever) and dispatch ready sockets.
 * Returns the number of callbacks run, or -1 if the wait failed. Returns 0
 * at once when no socket is registered. */
int loop_run_once(loop *l, int timeout_ms);

/* Where the time of the loop's thread goes. Every moment belongs to one part,
 * so the parts together are the time that has passed: it waits, or it does
 * what loop_part was told last. Costs one look at the clock per change. */
enum {
    LOOP_T_OTHER,    /* what has no part of its own */
    LOOP_T_WAIT,     /* nothing to do: waiting for a socket or the next deadline */
    LOOP_T_RECEIVE,  /* v2 datagrams: read, decrypted, their messages handled */
    LOOP_T_INTEREST, /* who sees whom */
    LOOP_T_SNAPSHOT, /* building and sending each client's snapshot */
    LOOP_T_SEND,     /* the v2 transport's other datagrams: messages, ACKs, retransmissions */
    LOOP_T_VOICE,
    LOOP_T_FSD,      /* plaintext FSD, and the bridge to it */
    LOOP_T_WEB,      /* the HTTP server */
    LOOP_T_N
};
typedef struct {
    unsigned long long us[LOOP_T_N];
    unsigned long long passes; /* of loop_run_once */
} loop_times;

/* From now on the thread works on this part. Returns the part before, to go
 * back to: parts nest. Loop thread only; l may be NULL (nothing is counted). */
unsigned loop_part(loop *l, unsigned part);
/* All of it until now; zeros for a NULL loop. Loop thread only. */
void loop_get_times(loop *l, loop_times *out);
/* "wait", "receive"...: a label for metrics. */
const char *loop_part_name(unsigned part);

/* Monotonic clock in milliseconds. */
long long loop_now_ms(void);
/* The same clock in microseconds, for timing short operations. Thread-safe. */
long long loop_now_us(void);
/* Unix time in microseconds: the system's clock, which can be set or slewed. */
long long loop_unix_us(void);

#endif
