/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD server: public interface used by main.c, the web layer and tests. */
#ifndef OPENFSD_FSD_SERVER_H
#define OPENFSD_FSD_SERVER_H

#include <stddef.h>

#include "core/slice.h"
#include "core/text.h"
#include "net/gate.h"
#include "net/loop.h"
#include "net/workers.h"

/* ---- authentication backend (runs on worker threads) -------------------- */

typedef struct {
    int ok;               /* 1 if credentials are valid */
    int unavailable;      /* not ok because the account store cannot answer now (a cluster without
                             a majority is read-only): the client is told to retry later */
    int max_rating;       /* highest network rating the account holds */
    char language[36];    /* the language the account holder chose, as a tag; "" = none. Sessions on
                             plaintext FSD do not use it: they are in English */
    char first_name[64];
    char last_name[64];
} fsd_auth_result;

/* Verify `secret` (a plaintext password or a login token) for `cid`.
 * Called on a worker thread: must be thread-safe and may block. */
typedef void (*fsd_auth_fn)(void *ctx, int cid, const char *secret, size_t secret_len,
                            fsd_auth_result *out);

/* Weather reports (app/metar.h). fsd_metar_fn runs on the loop thread and
 * does not block: it calls done(ud, text) exactly once, before it returns or
 * later, on the loop thread too. text is the station's METAR, one line of
 * printable ASCII, valid during the call; NULL: there is none. */
typedef void (*fsd_metar_done)(void *ud, const char *text);
typedef void (*fsd_metar_fn)(void *ctx, const char *station, fsd_metar_done done, void *ud);

/* One distance tier for fast positions (`^`): receivers up to max_nm away
 * (3D) get at most one line per interval_ms (0 = every line). The last tier
 * takes every receiver beyond the one before it; its max_nm is ignored. */
#define FSD_MAX_TIERS 8
/* Password checks waiting for a worker at most (FSD and v2 logins share
 * them): a few seconds of bcrypt on the default workers. */
#define FSD_AUTH_QUEUE_DEFAULT 256u
typedef struct {
    double max_nm;
    int interval_ms;
} fsd_tier;

/* Flight plans of plaintext pilots kept by account and callsign (the
 * store's flight plans; docs/v2-server.md "Flight plans"). Every call runs
 * on a worker thread and may block; now is unix seconds, plan the $FP
 * fields after the recipient. put: file or amend (session: the filing
 * session; changed_ms: when it was filed or amended, unix ms, which orders
 * the writes of one plan, store_fp_put). find: the plan of (cid, callsign) if it is within its relink
 * window, into out; 0, or nonzero if there is none. touch: its activity is
 * now (session: attached to it; 0: its session ended). NULL put: plans live
 * as long as their session. */
typedef struct {
    void *ctx;
    int (*put)(void *ctx, int cid, const char *callsign, const char *plan, unsigned long long session,
               long long now, long long changed_ms);
    int (*find)(void *ctx, int cid, const char *callsign, long long now, char *out, size_t cap);
    int (*touch)(void *ctx, int cid, const char *callsign, unsigned long long session, long long now);
    long long refresh_ms; /* an attached plan's activity is written again this often (0: not) */
} fsd_plans;

#define FSD_TIERS_DEFAULT "2:0,5:400,15:1200,*:2400"
/* "off" (every line to every receiver in range), "default"
 * (FSD_TIERS_DEFAULT), or a list of NM:MS ending in "*:MS" with distances
 * rising and intervals not falling. 0, or -1 with out and *n unchanged. */
int fsd_tiers_parse(const char *spec, fsd_tier *out, size_t *n);

typedef struct {
    const char *listen_addrs[8]; /* e.g. ":6809" */
    size_t n_listen;
    const char *server_version;  /* sent in $DI, e.g. "openfsd" */
    size_t out_limit;            /* bytes queued per client before it is dropped */
    int flush_ms;                /* broadcasts wait up to this long to share a write; 0 = none */
    /* With flush_ms: a client that has not been written to for flush_ms gets
     * its next broadcast at the end of the loop pass; only what follows
     * within flush_ms waits. 0 = every broadcast waits. */
    int flush_leading;
    /* Fast positions to pilots, thinned by distance (fsd_tiers_parse).
     * n_tiers 0 = off. Controllers always get every line. */
    fsd_tier tiers[FSD_MAX_TIERS];
    size_t n_tiers;
    /* Threads that share the loop thread's socket writes at each flush.
     * -1 = one per processor beyond the first, at most 7; 0 = none. */
    int write_threads;
    size_t write_batch_min;      /* fewest writes in a flush worth sharing (tests use 1) */
    int login_timeout_ms;        /* time to send $ID + #AA/#AP and finish auth */
    int idle_timeout_ms;         /* disconnect after this long with no input */
    double pilot_range_nm;       /* visibility range assumed for pilots */
    double max_vis_range_nm;     /* ATC visibility ranges above this are clamped */
    unsigned edge_id;            /* top 16 bits of every session id (default 1) */

    /* Abuse limits. 0 disables a limit. "Address" groups IPv6 by /64. */
    size_t max_clients;          /* connections in total */
    size_t max_clients_per_ip;   /* connections per address */
    unsigned login_burst;        /* login attempts per address without waiting */
    unsigned login_per_minute;   /* refill; a successful login gives its attempt back */
    unsigned auth_concurrency;   /* credential checks on the worker pool at once */
    unsigned auth_queue;         /* checks waiting beyond those; more logins are refused "busy" */
    /* The gate password checks go through (net/gate.h), shared with the v2
     * server so both kinds of login share one limit; NULL: the server makes
     * its own from auth_concurrency and auth_queue. */
    jobgate *auth_gate;
    size_t in_rate;              /* input bytes per second per client */
    size_t in_burst;             /* input bytes a client may send at once */

    fsd_auth_fn auth;
    void *auth_ctx;
    fsd_metar_fn metar;          /* may be NULL: METAR requests get $ER 9 */
    void *metar_ctx;
    fsd_plans plans;
    /* Welcome text (lines separated by \n; blank ones are not sent), read on the
     * loop thread at login. NULL or empty sends "Connected to openfsd". */
    const char *(*motd)(void *ctx);
    void *motd_ctx;
    /* One more line for administrators (rating ADM) after the welcome text,
     * such as "a newer openfsd is available"; NULL or "" sends nothing.
     * Shares motd_ctx's thread rule: called on the loop thread at login. */
    const char *(*admin_notice)(void *ctx, text_lang lang);
    void *admin_notice_ctx;
} fsd_config;

void fsd_config_defaults(fsd_config *c);

#include "fsd/control.h" /* fsd_server typedef */

/* Bind listeners and register with the loop. Returns NULL on failure.
 * If bound_ports is non-NULL it receives the actual port per listener. */
fsd_server *fsd_server_start(const fsd_config *cfg, loop *l, workers *w, int *bound_ports);
/* Periodic housekeeping (timeouts, deferred closes). Call about once a second. */
void fsd_server_tick(fsd_server *s);
/* Flush queued output. Call after every loop iteration. */
void fsd_server_flush(fsd_server *s);
/* How long the loop may sleep before the next flush is due: max_ms, or less
 * while broadcasts are waiting (see flush_ms). Pass it to loop_run_once. */
int fsd_server_wait_ms(const fsd_server *s, int max_ms);
/* Disconnect everyone and free. */
void fsd_server_stop(fsd_server *s);

/* The web layer uses fsd/control.h for reads, commands and events. */

#endif
