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
/* 1: the other one is the server now, and the clients know. This one should
 * end soon, and then redirect (handoff_redirect_main). */
int handoff_giver_moved(const handoff_giver *g);
/* This server ends: no handoff begins any more, and one that is not decided
 * yet is called off. Whoever waits for the store can go on when it returns. */
void handoff_giver_stop(handoff_giver *g);
/* Before v2srv_stop: what is not decided yet is called off. NULL: nothing. */
void handoff_giver_free(handoff_giver *g);

/* ---- the server that takes over ---- */

typedef struct {
    const char *db_path;
    const char *from;    /* HOST:PORT of the other one's v2 port */
    const char *as;      /* where clients reach this one: IP:PORT, or one of IPv4 and one of IPv6, "A:PORT,[B]:PORT" */
    noise_keypair key;   /* the same as the other one's */
} handoff_taker_config;

typedef struct handoff_taker handoff_taker;

/* Whether `as` is an address that clients can be sent to: 1 or 0. */
int handoff_address_ok(const char *as);
/* A thread of its own does the talking. NULL (logged): not with this
 * database, or no memory. *done: nothing to do, this server took over
 * earlier (then NULL too). */
handoff_taker *handoff_taker_new(const handoff_taker_config *cfg, int *done);
/* Waits until the database is there, and nobody has opened it yet. 0; -1: it
 * will not come (logged), or *stop. */
int handoff_taker_fetch(handoff_taker *t, volatile sig_atomic_t *stop);
/* The server runs on it, with v2srv_config.hold. */
void handoff_taker_ready(handoff_taker *t);
/* Each turn of the loop. 1, once: this is the server now; *killed (until
 * _free) is for v2srv_open, then call handoff_taker_opened. -1: the other one
 * went on: stop, and begin anew with a new taker. 0: neither, yet. */
int handoff_taker_poll(handoff_taker *t, slice *killed);
void handoff_taker_opened(handoff_taker *t);
int handoff_taker_wait_ms(const handoff_taker *t, int wait);
/* health_config.roles_ready: not before it is the server. */
int handoff_taker_ready_cb(void *taker, text_lang lang, char *why, size_t cap);
void handoff_taker_free(handoff_taker *t);

/* ---- afterwards ---- */

/* 1: this database was handed over, and its server only redirects; 0: no;
 * -1: nobody can tell (logged). */
int handoff_was_moved(const char *db_path);
/* Until *stop. 0, or 1 (logged). */
int handoff_redirect_main(const char *db_path, const char *listen, const noise_keypair *key, unsigned edge_id,
                          volatile sig_atomic_t *stop);

#endif
