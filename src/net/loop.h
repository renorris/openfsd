/* Single-threaded readiness event loop over poll() / WSAPoll().
 *
 * Callbacks may add or remove any socket, including their own, while the
 * loop is dispatching. A removed socket gets no further callbacks in that
 * iteration, and a socket added during dispatch (even one reusing a just
 * closed descriptor number) is first polled in the next iteration.
 *
 * Always loop_remove before closing a socket. An entry whose socket was
 * closed anyway (POLLNVAL) gets one LOOP_ERROR callback and is removed.
 */
#ifndef OPENFSD_NET_LOOP_H
#define OPENFSD_NET_LOOP_H

#include "net/sock.h"

#define LOOP_READ 1u
#define LOOP_WRITE 2u
#define LOOP_ERROR 4u /* hang-up or error; always reported */

typedef struct loop loop;
typedef void (*loop_cb)(loop *l, sock_t s, unsigned events, void *ud);

loop *loop_new(void);
void loop_free(loop *l);

int loop_add(loop *l, sock_t s, unsigned events, loop_cb cb, void *ud);
int loop_set_events(loop *l, sock_t s, unsigned events);
void loop_remove(loop *l, sock_t s);

/* Wait up to timeout_ms (-1 = forever) and dispatch ready sockets.
 * Returns the number of callbacks run, or -1 on a poll error. */
int loop_run_once(loop *l, int timeout_ms);

/* Monotonic clock in milliseconds. */
long long loop_now_ms(void);

#endif
