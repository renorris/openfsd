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

/* For a loop that sleeps for a long time: after loop_wakeable (once, 0 or -1)
 * loop_wake ends the wait that is on or else the next one, at once. Call it
 * after setting whatever the loop looks at between two waits: a flag alone,
 * set just before the loop goes to sleep, would wait for the next deadline.
 * From any thread, and from a signal handler; errno stays as it was. Without
 * loop_wakeable, or for NULL, it does nothing. */
int loop_wakeable(loop *l);
void loop_wake(loop *l);

/* fn runs after every wait of the loop, before any callback: what has to be
 * put right before the first work after a sleep. now_us: when the wait ended
 * (loop_now_us). NULL: none. */
typedef void (*loop_woke_fn)(void *ud, long long now_us);
void loop_on_woke(loop *l, loop_woke_fn fn, void *ud);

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
    LOOP_T_SWEATBOX, /* training aircraft: simulating them, and what their operators see */
    LOOP_T_N
};
typedef struct {
    unsigned long long us[LOOP_T_N];
    unsigned long long passes; /* of loop_run_once */
} loop_times;

/* From now on the thread works on this part. Returns the part before, to go
 * back to: parts nest. Loop thread only; l may be NULL (nothing is counted). */
unsigned loop_part(loop *l, unsigned part);
/* Back to the part before, for one that found nothing to do: next to no time
 * has passed, so nobody looks at the clock again. */
void loop_part_none(loop *l, unsigned was);
/* The time (loop_now_us) for what is done right now, counted as loop_part
 * counts it, so that nobody looks at the clock twice in a row for nothing:
 *   loop_look     looks. Whatever was done before, this is the time now.
 *   loop_time_us  the last look's time if nothing was done since: straight
 *                 after loop_look, and straight after a wait in which nothing
 *                 was ready. Otherwise it looks. A callback or a change of
 *                 part in between is seen here; other work is not: after some
 *                 of it, and to measure how long something takes, look.
 *   loop_last_us  the last look's time, however old: when this part began, or
 *                 when the one before it ended.
 *   loop_time_ms  loop_time_us for whoever compares with loop_now_ms.
 * Loop thread only; for a NULL loop each of them reads the clock. */
long long loop_look(loop *l);
long long loop_time_us(loop *l);
long long loop_time_ms(loop *l);
long long loop_last_us(const loop *l);
/* All of it until now; zeros for a NULL loop. Loop thread only. */
void loop_get_times(loop *l, loop_times *out);
/* How busy the loop's thread is, in percent: the share of the last quarter of
 * a second (some eight snapshot ticks) in which it worked. Not waiting for
 * sockets, and not blocked either (a disk, a CPU that others have): neither is
 * a load that another thread could take. Loop thread only, once a pass, after
 * loop_run_once: it reads no clock but that thread's own, 20 times a second. */
unsigned loop_busy_pct(loop *l);
/* "wait", "receive"...: a label for metrics. */
const char *loop_part_name(unsigned part);

/* Monotonic clock in milliseconds. */
long long loop_now_ms(void);
/* The same clock in microseconds, on every system: what one of them stamped may
 * be compared with the other. Thread-safe. */
long long loop_now_us(void);
/* Unix time in microseconds: the system's clock, which can be set or slewed. */
long long loop_unix_us(void);

#endif
