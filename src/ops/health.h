/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Health monitor: is the process alive, is it ready for traffic, is it
 * overloaded? Loop thread only, except the store probe's ping, which runs
 * on a worker.
 *
 * Measurements:
 *   - event-loop lag: a 250 ms timer that records how late it fires;
 *   - store latency: a probe (a trivial query) queued on the worker pool
 *     every second, timed from submit to completion, so a full worker queue
 *     shows up as a slow store;
 *   - worker queue depth, output backlog and connection counts, handed in
 *     once a second by the caller (health_tick).
 *
 * Ready means: started (one probe answered), not draining, the store
 * answered its last probe within the deadline, and no load threshold is
 * crossed. Overload (lag, store, queue or backlog over a threshold for
 * 3 s in a row) calls on_overload(1); 5 good seconds call on_overload(0).
 *
 * While nobody is on the server its loop sleeps, for an hour if nothing comes
 * (health_rest). Then there is no timer and no probe, and no load: how long it
 * slept is not lag. The store is asked when somebody asks (health_ask).
 */
#ifndef OPENFSD_OPS_HEALTH_H
#define OPENFSD_OPS_HEALTH_H

#include <stddef.h>

#include "core/metrics.h"
#include "core/text.h"
#include "net/workers.h"

#define HEALTH_TIMER_MS 250
#define HEALTH_MAX_REASONS 8
#define HEALTH_REASON_MAX 256

typedef struct {
    int loop_lag_ms;        /* not ready above this event-loop lag; 0 = no limit */
    int store_ms;           /* store probe deadline, submit to answer; 0 = no limit */
    unsigned worker_queue;  /* jobs waiting for a worker; 0 = no limit */
    size_t backlog_bytes;   /* FSD output queued in total; 0 = no limit */
    int shed;               /* call on_overload (refuse logins) while overloaded */
    /* Worker thread: a cheap store round trip. 0 = reachable. NULL = none. */
    int (*store_ping)(void *ctx);
    void *store_ctx;
    /* Loop thread, on entering (1) and leaving (0) overload when shed is on. */
    void (*on_overload)(void *ctx, int overloaded);
    void *overload_ctx;
    /* Loop thread, cheap: a clustered node's group state. 1 ready; 0 not,
     * with the reason in why, in `lang`. NULL = not clustered. */
    int (*cluster_ready)(void *ctx, text_lang lang, char *why, size_t cap);
    void *cluster_ctx;
    /* The same for the node's role in a multi-server network (an edge that
     * cannot reach its core, a relay without a core). NULL = none. */
    int (*roles_ready)(void *ctx, text_lang lang, char *why, size_t cap);
    void *roles_ctx;
} health_config;

void health_config_defaults(health_config *c);

/* What the caller measures, once a second. */
typedef struct {
    unsigned worker_queue;
    size_t backlog_bytes;
    size_t connections, max_connections; /* FSD; max 0 = no limit */
} health_load;

typedef struct health health;

health *health_new(const health_config *cfg, workers *w);
/* After workers_stop: a probe in flight still points here. */
void health_free(health *h);

/* The loop-lag timer. Every loop pass: */
void health_poll(health *h, long long now_ms);
/* How long the loop may sleep before the timer is due (at most max_ms). */
int health_wait_ms(const health *h, long long now_ms, int max_ms);
/* Once a second: probes, the lag window and the overload state. */
void health_tick(health *h, long long now_ms, const health_load *load);
void health_set_draining(health *h, int on);
/* Nobody is here: health_poll, health_wait_ms and health_tick have nothing to
 * do until health_wake. An overload ends with it. */
void health_rest(health *h);
/* Before the first health_poll after that. */
void health_wake(health *h, long long now_ms);
/* Somebody wants to know (/readyz, /metrics), before health_check. At rest a
 * probe goes to the store, unless the last one is no older than a second: the
 * answer now is that of the last probe, the next one knows. */
void health_ask(health *h, long long now_ms);

typedef struct {
    int ready;
    int draining;
    int overloaded;            /* in the overload state (logins refused when shed is on) */
    int loop_lag_ms;           /* worst lag over the last 5 s */
    long long store_ms;        /* last probe, submit to answer; -1 before the first */
    int n_reasons;
    char reasons[HEALTH_MAX_REASONS][HEALTH_REASON_MAX];
} health_report;

/* The reasons are in `lang`. */
void health_check(const health *h, long long now_ms, text_lang lang, health_report *out);

typedef struct {
    metric_hist loop_lag;      /* seconds */
    metric_hist store_latency; /* seconds the probe's query took on its worker */
    unsigned long long probes, probe_failures;
    unsigned long long overload_episodes;
    int overloaded;
} health_stats;

void health_get_stats(const health *h, health_stats *out);

#endif
