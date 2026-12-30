/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "ops/health.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "text/server.h"

#define LAG_WINDOW 5          /* seconds of lag history readiness looks at */
#define PROBE_EVERY_MS 1000
#define OVERLOAD_AFTER 3      /* bad seconds in a row before shedding */
#define RECOVER_AFTER 5       /* good seconds in a row before it stops */
#define WARN_EVERY_MS 60000   /* repeat the overload warning this often */

typedef struct probe_job probe_job;
struct probe_job {
    job base; /* must stay first */
    health *h;  /* loop thread only (done) */
    int (*ping)(void *ctx);
    void *ctx;
    long long start_us, end_us; /* worker */
    int rc;                     /* worker */
};

struct health {
    health_config cfg;
    workers *w;
    /* loop-lag timer */
    long long due_ms;
    int lag_cur_ms;
    int lag_win[LAG_WINDOW];
    int lag_pos;
    metric_hist loop_lag;
    /* store probe */
    int probing;
    long long probe_sent_ms, probe_sent_us, last_probe_ms;
    int probed;                 /* at least one probe answered */
    int store_rc;
    long long store_ms;         /* submit to answer */
    metric_hist store_latency;
    unsigned long long probes, probe_failures;
    /* load and state */
    health_load load;
    int draining;
    int resting;
    int overloaded, bad_streak, good_streak;
    long long last_warn_ms;
    unsigned long long episodes;
};

static void probe_start(health *h, long long now);

void health_config_defaults(health_config *c)
{
    memset(c, 0, sizeof *c);
    c->loop_lag_ms = 500;
    c->store_ms = 2000;
    c->worker_queue = 256;
    c->backlog_bytes = 256u * 1024u * 1024u;
    c->shed = 1;
}

health *health_new(const health_config *cfg, workers *w)
{
    health *h = calloc(1, sizeof *h);
    if (h == NULL)
        return NULL;
    h->cfg = *cfg;
    h->w = w;
    h->store_ms = -1;
    h->due_ms = loop_now_ms() + HEALTH_TIMER_MS;
    metric_hist_init(&h->loop_lag, METRIC_BUCKETS_LAG, METRIC_BUCKETS_LAG_N);
    metric_hist_init(&h->store_latency, METRIC_BUCKETS_FAST, METRIC_BUCKETS_FAST_N);
    probe_start(h, loop_now_ms()); /* ready as soon as the store answers */
    return h;
}

void health_free(health *h) { free(h); }

void health_poll(health *h, long long now)
{
    int lag;
    if (h->resting || now < h->due_ms)
        return;
    lag = now - h->due_ms > 3600000 ? 3600000 : (int)(now - h->due_ms);
    metric_hist_observe(&h->loop_lag, (double)lag / 1000.0);
    if (lag > h->lag_cur_ms)
        h->lag_cur_ms = lag;
    h->due_ms = now + HEALTH_TIMER_MS;
}

int health_wait_ms(const health *h, long long now, int max_ms)
{
    long long left = h->due_ms - now;
    if (h->resting)
        return max_ms;
    if (left <= 0)
        return 0;
    return left < max_ms ? (int)left : max_ms;
}

static int lag_window_max(const health *h)
{
    int i, m = h->lag_cur_ms;
    for (i = 0; i < LAG_WINDOW; i++)
        if (h->lag_win[i] > m)
            m = h->lag_win[i];
    return m;
}

/* ---- store probe ---- */

static void probe_run(job *j)
{
    probe_job *p = (probe_job *)j;
    p->start_us = loop_now_us();
    p->rc = p->ping ? p->ping(p->ctx) : 0;
    p->end_us = loop_now_us();
}

static void probe_done(job *j)
{
    probe_job *p = (probe_job *)j;
    health *h = p->h;
    long long total_us = p->end_us - h->probe_sent_us;
    h->probing = 0;
    h->probed = 1;
    h->store_rc = p->rc;
    h->store_ms = total_us / 1000;
    h->probes++;
    if (p->rc != 0)
        h->probe_failures++;
    else
        metric_hist_observe(&h->store_latency, (double)(p->end_us - p->start_us) / 1e6);
    free(p);
}

static void probe_start(health *h, long long now)
{
    probe_job *p = calloc(1, sizeof *p);
    if (p == NULL)
        return;
    p->base.run = probe_run;
    p->base.done = probe_done;
    p->h = h;
    p->ping = h->cfg.store_ping;
    p->ctx = h->cfg.store_ctx;
    h->probing = 1;
    h->probe_sent_ms = h->last_probe_ms = now;
    h->probe_sent_us = loop_now_us();
    workers_submit(h->w, &p->base);
}

/* ---- reasons ---- */

/* One more, while there is room. */
static void add_reason(health_report *r, const char *fmt, ...) TEXT_PRINTF(2, 3);
static void add_reason(health_report *r, const char *fmt, ...)
{
    va_list ap;
    if (r->n_reasons >= HEALTH_MAX_REASONS)
        return;
    va_start(ap, fmt);
    (void)text_vsnprintf(r->reasons[r->n_reasons++], HEALTH_REASON_MAX, fmt, ap);
    va_end(ap);
}

/* The overload checks; returns how many failed. */
static int load_reasons(const health *h, long long now, text_lang lang, health_report *r)
{
    const health_config *c = &h->cfg;
    int n = 0, lag = lag_window_max(h);
    if (c->loop_lag_ms > 0 && lag > c->loop_lag_ms) {
        add_reason(r, TL(lang, server_health_loop_lag), lag, c->loop_lag_ms);
        n++;
    }
    if (c->store_ms > 0) {
        if (h->probing && now - h->probe_sent_ms > c->store_ms) {
            add_reason(r, TL(lang, server_health_store_no_answer), now - h->probe_sent_ms, c->store_ms);
            n++;
        } else if (h->probed && h->store_rc == 0 && h->store_ms > c->store_ms) {
            add_reason(r, TL(lang, server_health_store_slow), h->store_ms, c->store_ms);
            n++;
        }
    }
    if (c->worker_queue > 0 && h->load.worker_queue > c->worker_queue) {
        add_reason(r, TL(lang, server_health_worker_queue), h->load.worker_queue, c->worker_queue);
        n++;
    }
    if (c->backlog_bytes > 0 && h->load.backlog_bytes > c->backlog_bytes) {
        add_reason(r, TL(lang, server_health_backlog), (unsigned long long)h->load.backlog_bytes,
                   (unsigned long long)c->backlog_bytes);
        n++;
    }
    return n;
}

void health_check(const health *h, long long now, text_lang lang, health_report *out)
{
    char why[HEALTH_REASON_MAX];
    memset(out, 0, sizeof *out);
    out->draining = h->draining;
    out->overloaded = h->overloaded;
    out->loop_lag_ms = lag_window_max(h);
    out->store_ms = h->store_ms;
    if (h->draining)
        add_reason(out, "%s", TL(lang, server_health_draining));
    if (!h->probed)
        add_reason(out, "%s", TL(lang, server_health_starting));
    else if (h->store_rc != 0)
        add_reason(out, "%s", TL(lang, server_health_store_failed));
    load_reasons(h, now, lang, out);
    if (h->load.max_connections > 0 && h->load.connections >= h->load.max_connections)
        add_reason(out, TL(lang, server_health_connection_limit), (unsigned long)h->load.max_connections);
    if (h->cfg.cluster_ready) {
        why[0] = '\0';
        if (!h->cfg.cluster_ready(h->cfg.cluster_ctx, lang, why, sizeof why))
            add_reason(out, "%s", why[0] ? why : TL(lang, server_health_cluster_not_ready));
    }
    if (h->cfg.roles_ready) {
        why[0] = '\0';
        if (!h->cfg.roles_ready(h->cfg.roles_ctx, lang, why, sizeof why))
            add_reason(out, "%s", why[0] ? why : TL(lang, server_health_roles_not_ready));
    }
    out->ready = out->n_reasons == 0;
}

void health_tick(health *h, long long now, const health_load *load)
{
    health_report r;
    const char *why;
    int bad, sheds = h->cfg.shed && h->cfg.on_overload;
    if (h->resting)
        return;
    h->load = *load;
    /* Close this second's lag sample. */
    h->lag_win[h->lag_pos] = h->lag_cur_ms;
    h->lag_pos = (h->lag_pos + 1) % LAG_WINDOW;
    h->lag_cur_ms = 0;
    if (!h->probing && !h->draining && now - h->last_probe_ms >= PROBE_EVERY_MS)
        probe_start(h, now);

    memset(&r, 0, sizeof r);
    bad = load_reasons(h, now, TEXT_ENGLISH, &r) > 0 || (h->probed && h->store_rc != 0);
    why = r.n_reasons ? r.reasons[0] : TE(server_health_log_why_probe_failing);
    if (bad) {
        h->bad_streak++;
        h->good_streak = 0;
    } else {
        h->good_streak++;
        h->bad_streak = 0;
    }
    if (!h->overloaded && h->bad_streak >= OVERLOAD_AFTER) {
        h->overloaded = 1;
        h->episodes++;
        h->last_warn_ms = now;
        if (sheds)
            log_warn(TE(server_health_log_overloaded_refusing), why);
        else
            log_warn(TE(server_health_log_overloaded), why);
        if (sheds)
            h->cfg.on_overload(h->cfg.overload_ctx, 1);
    } else if (h->overloaded && h->good_streak >= RECOVER_AFTER) {
        h->overloaded = 0;
        if (sheds)
            log_info(TE(server_health_log_recovered_accepting));
        else
            log_info(TE(server_health_log_recovered));
        if (sheds)
            h->cfg.on_overload(h->cfg.overload_ctx, 0);
    } else if (h->overloaded && bad && now - h->last_warn_ms >= WARN_EVERY_MS) {
        h->last_warn_ms = now;
        log_warn(TE(server_health_log_still_overloaded), why);
    }
}

void health_set_draining(health *h, int on) { h->draining = on != 0; }

void health_rest(health *h)
{
    if (h->resting)
        return;
    h->resting = 1;
    memset(&h->load, 0, sizeof h->load); /* the next look at it may be an hour away */
    h->lag_cur_ms = 0;
    memset(h->lag_win, 0, sizeof h->lag_win);
    h->bad_streak = h->good_streak = 0;
    if (h->overloaded) { /* there is no load any more, and nothing would notice that it is over */
        int sheds = h->cfg.shed && h->cfg.on_overload;
        h->overloaded = 0;
        if (sheds)
            log_info(TE(server_health_log_recovered_accepting));
        else
            log_info(TE(server_health_log_recovered));
        if (sheds)
            h->cfg.on_overload(h->cfg.overload_ctx, 0);
    }
}

void health_wake(health *h, long long now)
{
    if (!h->resting)
        return;
    h->resting = 0;
    h->due_ms = now + HEALTH_TIMER_MS;
}

void health_ask(health *h, long long now)
{
    if (h->resting && !h->probing && !h->draining && now - h->last_probe_ms >= PROBE_EVERY_MS)
        probe_start(h, now);
}

void health_get_stats(const health *h, health_stats *out)
{
    out->loop_lag = h->loop_lag;
    out->store_latency = h->store_latency;
    out->probes = h->probes;
    out->probe_failures = h->probe_failures;
    out->overload_episodes = h->episodes;
    out->overloaded = h->overloaded;
}
