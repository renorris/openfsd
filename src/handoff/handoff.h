/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A handoff: another openfsd, on another machine, becomes this server, and
 * its clients go there without anybody noticing (docs/handoff.md).
 *
 *   giver     the server that runs now (--handoff on). Lives beside the v2
 *             server, on whose port the other one connects.
 *   taker     the one that takes over (--take-over). Gets the database before
 *             the server starts, and says when it may open its doors.
 *   redirect  what is left of the giver afterwards: it sends clients that
 *             come late, or start with the old address, to the new one.
 *
 * Only the giver decides, once: it writes down that it has handed over, and
 * then says so. Until then the taker does not serve, and from then on the
 * giver never does again, whatever crashes. */
#ifndef OPENFSD_HANDOFF_HANDOFF_H
#define OPENFSD_HANDOFF_HANDOFF_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "core/text.h"
#include "crypto/noise.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

/* ---- the server that runs now ---- */

typedef struct {
    int on;              /* --handoff on: else whoever asks is told that it is off */
    int can;             /* this kind of server can: all-in-one, on SQLite, alone */
    store *db;
    const char *db_path;
    uint8_t pub[32];     /* the v2 static key, which the other one has as well */
    unsigned edge_id;
    unsigned ready_ms;   /* writes to the store wait at most this long for it (0: 10 s) */
    unsigned quiet_s;    /* clients are told before they are sent on, and show nothing for this long at most
                          * (v2srv_away). 0: they are not */
} handoff_giver_config;

typedef struct handoff_giver handoff_giver;

/* Before other threads use the store. Everything on the loop thread; the
 * copies are made on a thread of its own. NULL: no memory. */
handoff_giver *handoff_giver_new(const handoff_giver_config *cfg);
void handoff_giver_hooks(handoff_giver *g, v2srv_handoff *h); /* for v2srv_start */
void handoff_giver_attach(handoff_giver *g, v2srv *v);
/* After each turn of the loop. */
void handoff_giver_step(handoff_giver *g, long long now_ms);
/* How long the loop may wait, at most `wait`: that, unless something is going
 * on (then a few ms). */
int handoff_giver_wait_ms(const handoff_giver *g, int wait);
/* 1: it is decided, and the other one has not heard it yet: this server says
 * from now on that it is not ready. */
int handoff_giver_committed(const handoff_giver *g);
/* 1: the other one is the server now, and the clients know. This one should
 * end soon, and then redirect (handoff_redirect_main). */
int handoff_giver_moved(const handoff_giver *g);
/* 1: the other one has heard everything. */
int handoff_giver_settled(const handoff_giver *g);
/* This server ends: no handoff begins any more, and one that is not decided
 * yet is called off. Whoever waits for the store can go on when it returns. */
void handoff_giver_stop(handoff_giver *g);
/* Before v2srv_stop: what is not decided yet is called off, and the
 * connections are closed. NULL: nothing. */
void handoff_giver_close(handoff_giver *g);
/* After v2srv_stop, which can still call the hooks. NULL: nothing. */
void handoff_giver_free(handoff_giver *g);

/* ---- the server that takes over ---- */

typedef struct {
    const char *db_path;
    const char *from;    /* HOST:PORT of the other one's v2 port */
    const char *as;      /* where clients reach this one: IP:PORT, or one of IPv4 and one of IPv6, "A:PORT,[B]:PORT" */
    /* Instead of `as`, if it is not NULL: finds that out. Called on the taker's own thread before it connects, and again after a
     * while when it was -1 (logged there). It may take its time, but ends soon after stop(stop_ud) has become 1. */
    int (*find_as)(void *ud, int (*stop)(void *stop_ud), void *stop_ud, char *out, size_t cap);
    void *find_ud;
    noise_keypair key;   /* the same as the other one's */
} handoff_taker_config;

typedef struct handoff_taker handoff_taker;

/* Whether `as` is an address that clients can be sent to: 1 or 0. */
int handoff_address_ok(const char *as);
/* A thread of its own does the talking. NULL (logged): not with this
 * database, or no memory. *done, then NULL too: nothing to take over. TAKEN:
 * this server did so earlier, and is the one. MOVED: it did, and has handed
 * over since (as handoff_check says 1). */
enum { HANDOFF_TAKEN = 1, HANDOFF_MOVED };
handoff_taker *handoff_taker_new(const handoff_taker_config *cfg, int *done);
/* Waits until the database is there, and nobody has opened it yet. 0; -1: it
 * will not come (logged), or *stop. */
int handoff_taker_fetch(handoff_taker *t, volatile sig_atomic_t *stop);
/* The server runs on it, with v2srv_config.hold. */
void handoff_taker_ready(handoff_taker *t);
/* Each turn of the loop. 1, once: this is the server now; *killed (until the
 * next call) is for v2srv_open, then call handoff_taker_opened. 2, after that:
 * the other one threw out somebody whom it had sent here; *killed is for
 * v2srv_open again. -1: the other one went on: stop, and begin anew with a new
 * taker. 0: nothing. */
int handoff_taker_poll(handoff_taker *t, slice *killed);
void handoff_taker_opened(handoff_taker *t);
/* With 1 from poll: who is online at the other server, for v2srv_sessions_take. Empty: it did not say. */
slice handoff_taker_online(const handoff_taker *t, long long *ago_ms);
int handoff_taker_wait_ms(const handoff_taker *t, int wait);
/* health_config.roles_ready: not before it is the server. */
int handoff_taker_ready_cb(void *taker, text_lang lang, char *why, size_t cap);
void handoff_taker_free(handoff_taker *t);

/* ---- afterwards ---- */

/* Whether a server may serve from this database, before it is opened and
 * whatever kind of server it is. 0: yes. 1: it was handed over, and its server
 * only redirects. -1 (logged): it is a copy of which nobody knows yet whether
 * it counts, or nobody can tell. */
int handoff_check(const char *db_path);
/* The sessions that were thrown out before this server took over, if it did:
 * for v2srv_open, at every start. It may have ended before its store had them. */
void handoff_killed(const char *db_path, buf *out);
/* 1 was the answer, and this kind of server cannot redirect: says so. */
void handoff_cannot_redirect(const char *db_path);
/* Until *stop. hidden: as in v2srv_config. 0, or 1 (logged). */
int handoff_redirect_main(const char *db_path, const char *listen, const noise_keypair *key, unsigned edge_id,
                          int hidden, volatile sig_atomic_t *stop);

#endif
