/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The FSD control API: the only FSD header the web layer includes.
 * Every call runs on the loop thread.
 */
#ifndef OPENFSD_FSD_CONTROL_H
#define OPENFSD_FSD_CONTROL_H

#include <stddef.h>

#include "core/metrics.h"
#include "core/slice.h"
#include "core/text.h"

typedef struct fsd_server fsd_server;

/* A read-only view of one online client. Pointers are valid only during the
 * callback that received the view. */
typedef struct {
    unsigned long long id;    /* session id (edge << 48 | 48 random bits) */
    int v2;                   /* a v2 session (all-in-one mode) */
    const char *callsign;     /* FSD callsign, or a v2 session's label: not unique */
    const char *alias;        /* what plaintext FSD clients call it (unique; = callsign for FSD) */
    int cid;
    text_lang lang;           /* what this person reads */
    const char *real_name;
    int rating, max_rating;
    int is_atc;
    int proto_rev;
    const char *client_name;  /* from $ID, e.g. "vPilot" */
    const char *ip;
    double lat, lon;
    long long logon_unix, last_update_unix;
    /* pilots */
    int altitude, groundspeed, heading;
    const char *transponder;
    const char *flight_plan;  /* $FP fields after the recipient, or NULL */
    /* controllers */
    int facility;
    int vis_range_nm;
    const char *frequency;    /* "128.550", or "" */
} fsd_online;

/* ---- reads -------------------------------------------------------------- */

typedef void (*fsd_online_fn)(void *ctx, const fsd_online *o);
void fsd_each_online(fsd_server *s, fsd_online_fn fn, void *ctx);
/* 0 and fills *out (valid until the next loop iteration) if online. */
int fsd_find(fsd_server *s, slice callsign, fsd_online *out);
/* The same by session id (unique, unlike a v2 session's callsign). */
int fsd_find_id(fsd_server *s, unsigned long long id, fsd_online *out);
size_t fsd_count(fsd_server *s);
/* Increments whenever anyone logs in, logs out or reports a position. */
unsigned long fsd_generation(fsd_server *s);

/* ---- commands ----------------------------------------------------------- */

/* Send $!! with `reason` to the client, then disconnect. 0 if found. */
int fsd_kick(fsd_server *s, slice callsign, const char *reason);
/* The same by session id. */
int fsd_kick_id(fsd_server *s, unsigned long long id, const char *reason);
/* Disconnect every session of a CID (suspension, demotion, deletion,
 * password change); each is told `reason` in its language. Returns how
 * many were disconnected. */
int fsd_disconnect_cid(fsd_server *s, int cid, text_ref reason);
/* The same on a server that hears of the change later than others: only
 * plaintext sessions, and not those that logged in with the account as it is
 * since (epoch: fsd_auth_result), or after a change that this server has not
 * heard of yet: an epoch less than FSD_EPOCHS_LATER higher. */
#define FSD_EPOCHS_LATER 1024u
int fsd_disconnect_older(fsd_server *s, int cid, unsigned epoch, text_ref reason);
/* #TM from "server" to everyone online. */
void fsd_broadcast(fsd_server *s, const char *text);
/* #TM from "server" to one callsign. 0 if found. */
int fsd_message(fsd_server *s, slice callsign, const char *text);
/* The same by session id. */
int fsd_message_id(fsd_server *s, unsigned long long id, const char *text);

/* ---- operations --------------------------------------------------------- */

typedef struct {
    size_t connections;            /* sockets open, any state */
    size_t max_clients;            /* the configured limit, 0 = none */
    size_t pilots, controllers;    /* online */
    size_t backlog_bytes;          /* output queued for every client, at the last tick */
    size_t backlog_max_bytes;      /* the largest single queue, at the last tick */
    unsigned long long accepts;
    unsigned long long refused_full, refused_per_ip;
    unsigned long long made_room;       /* closed before their login, for somebody new */
    unsigned long long dropped_text, dropped_other; /* lines for many people above a client's rate */
    unsigned long long floods;          /* disconnected for that */
    unsigned long long in_pauses;       /* times a client was not read from: its input budget was used up */
    unsigned long long logins;
    unsigned long long login_fail_credentials, login_fail_rating, login_fail_callsign;
    unsigned long long login_rate_limited, login_shed;
    unsigned long long kicks;      /* kicks and per-account disconnects */
    unsigned long long overflows;  /* clients dropped for a full output queue */
    unsigned long long lines_in, bytes_in, bytes_out;
    unsigned long long writes;     /* socket sends from flushes (one per client with output) */
    unsigned long long lead_writes;/* of those, sent at once: the first output after a quiet spell */
    unsigned long long thinned;    /* fast positions not relayed to a pilot in range (--fsd-tiers) */
    unsigned long long relayed;    /* copies of client lines queued to other clients */
    unsigned write_threads, write_threads_max; /* now, and at most */
    unsigned long long write_shared_batches, write_helper_items;
    metric_hist flush_lag;         /* seconds a coalesced flush ran after its deadline */
    metric_hist flush_time;        /* seconds spent writing per flush */
    int shedding;                  /* new logins refused (fsd_set_login_shed) */
    int draining;
} fsd_stats;

void fsd_get_stats(fsd_server *s, fsd_stats *out);
/* While on, new logins are refused with "server busy" ($ER 6) before any
 * credential check; clients already online are not affected. */
void fsd_set_login_shed(fsd_server *s, int on);
/* Graceful shutdown: stop listening, send `text` to everyone online (in
 * their language), and close every connection once its queued output is written (each within
 * 2 s). fsd_connections() reaches 0 when they are all gone. */
void fsd_drain(fsd_server *s, text_ref text);
size_t fsd_connections(fsd_server *s);

/* ---- events ------------------------------------------------------------- */

typedef enum {
    FSD_EVENT_LOGIN,
    FSD_EVENT_LOGOUT,
    FSD_EVENT_UPDATE /* position, frequency or flight plan changed */
} fsd_event;

typedef void (*fsd_event_fn)(void *ctx, fsd_event ev, const fsd_online *o);
/* At most 8 subscribers. Returns 0 on success. Callbacks must not call
 * fsd_kick/fsd_disconnect_cid synchronously. */
int fsd_subscribe(fsd_server *s, fsd_event_fn fn, void *ctx);
/* No event comes any more: before ctx goes, if the server may outlive it. */
void fsd_unsubscribe(fsd_server *s, fsd_event_fn fn, void *ctx);

#endif
