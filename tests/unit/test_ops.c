/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Operations: metrics text, worker stats, the health monitor, FSD login
 * shedding and drain, online backups and their schedule, sd_notify. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/metrics.h"
#include "core/text.h"
#include "db/backup.h"
#include "store/store.h"
#include "fsd/control.h"
#include "fsd_client.h"
#include "harness.h"
#include "net/fs.h"
#include "net/gate.h"
#include "net/loop.h"
#include "net/svc.h"
#include "net/workers.h"
#include "ops/backup.h"
#include "ops/health.h"
#include "suites.h"
#include "text/server.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#ifndef _WIN32
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* A fresh directory under /tmp (short: unix socket paths are limited).
 * mkdtemp is not declared in strict POSIX mode on every system. */
static int make_tmpdir(char *out, size_t cap, const char *tag)
{
    static int seq;
    int tries;
    for (tries = 0; tries < 100; tries++) {
        snprintf(out, cap, "/tmp/ofsd-%s-%ld-%d", tag, (long)getpid(), seq++);
        if (mkdir(out, 0700) == 0)
            return 0;
    }
    return -1;
}

static void nap_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = ms % 1000 * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

static int has(const buf *b, const char *s)
{
    size_t n = strlen(s), i;
    for (i = 0; i + n <= b->len; i++)
        if (memcmp(b->p + i, s, n) == 0)
            return 1;
    return 0;
}

static void test_metrics_text(void)
{
    static const double bounds[] = {0.001, 0.5, 5};
    metric_hist h;
    buf b;
    T_CASE("metrics: histogram and samples");
    metric_hist_init(&h, bounds, 3);
    metric_hist_observe(&h, 0.0005);
    metric_hist_observe(&h, 0.001); /* le is inclusive */
    metric_hist_observe(&h, 3);
    metric_hist_observe(&h, 100);
    buf_init(&b, 65536);
    prom_hist(&b, "x_seconds", "Help text.", &h);
    T_ASSERT(has(&b, "# HELP x_seconds Help text.\n# TYPE x_seconds histogram\n"));
    T_ASSERT(has(&b, "x_seconds_bucket{le=\"0.001\"} 2\n"));
    T_ASSERT(has(&b, "x_seconds_bucket{le=\"0.5\"} 2\n"));
    T_ASSERT(has(&b, "x_seconds_bucket{le=\"5\"} 3\n"));
    T_ASSERT(has(&b, "x_seconds_bucket{le=\"+Inf\"} 4\n"));
    T_ASSERT(has(&b, "x_seconds_sum 103.0015\n"));
    T_ASSERT(has(&b, "x_seconds_count 4\n"));
    buf_reset(&b);
    prom_gauge1(&b, "g", "G.", 0.25);
    prom_gauge1(&b, "n", "N.", -1);
    prom_counter1(&b, "c_total", "C.", 18446744073709551615ULL);
    T_ASSERT(has(&b, "# TYPE g gauge\ng 0.25\n"));
    T_ASSERT(has(&b, "\nn -1\n"));
    T_ASSERT(has(&b, "# TYPE c_total counter\nc_total 18446744073709551615\n"));
    buf_reset(&b);
    prom_label_value(&b, "a\"b\\c\nd");
    T_EQ_MEM(b.p, b.len, "\"a\\\"b\\\\c\\nd\"");
    T_ASSERT(!b.err);
    buf_free(&b);
}

/* ---- workers ---- */

typedef struct {
    job base;
    int ran;
} nop_job;

static void nop_run(job *j) { ((nop_job *)j)->ran = 1; }
static void nop_done(job *j) { (void)j; }

static void test_worker_stats(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 2);
    workers_stats s;
    nop_job j[3];
    int i, round;
    T_CASE("workers: queue and completion counters");
    workers_get_stats(w, &s);
    T_EQ_INT(s.threads, 0); /* they come with the jobs */
    T_EQ_INT(s.max, 2);
    T_EQ_INT(s.queued, 0);
    T_EQ_INT(s.submitted, 0);
    for (i = 0; i < 3; i++) {
        memset(&j[i], 0, sizeof j[i]);
        j[i].base.run = nop_run;
        j[i].base.done = nop_done;
        workers_submit(w, &j[i].base);
    }
    for (round = 0; round < 400; round++) {
        workers_get_stats(w, &s);
        if (s.completed == 3)
            break;
        loop_run_once(l, 5);
    }
    T_EQ_INT(s.submitted, 3);
    T_EQ_INT(s.completed, 3);
    T_EQ_INT(s.queued, 0);
    T_EQ_INT(s.running, 0);
    T_EQ_INT(s.threads, 1);
    workers_stop(w);
    loop_free(l);
}

/* ---- health ---- */

static int overload_calls, overload_on;
static void on_overload(void *ctx, int on)
{
    (void)ctx;
    overload_calls++;
    overload_on = on;
}

static int ping_ok(void *ctx)
{
    (void)ctx;
    return 0;
}

static int ping_fail(void *ctx)
{
    (void)ctx;
    return -1;
}

static int ping_slow(void *ctx)
{
    long long until = loop_now_us() + 20000;
    (void)ctx;
    while (loop_now_us() < until)
        ;
    return 0;
}

/* One of the reasons is this text. */
static int has_reason(const health_report *r, const char *fmt, ...) TEXT_PRINTF(2, 3);
static int has_reason(const health_report *r, const char *fmt, ...)
{
    char want[HEALTH_REASON_MAX];
    va_list ap;
    int i;
    va_start(ap, fmt);
    (void)text_vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    for (i = 0; i < r->n_reasons; i++)
        if (strcmp(r->reasons[i], want) == 0)
            return 1;
    return 0;
}

/* A second of health: tick, then let the probe it may start answer. */
static void tick(loop *l, health *h, long long now, const health_load *load)
{
    int i;
    health_tick(h, now, load);
    for (i = 0; i < 20; i++)
        loop_run_once(l, 1);
}

/* Run the loop until the first probe answers. */
static void until_probed(loop *l, health *h, health_report *r)
{
    int i;
    for (i = 0; i < 400; i++) {
        health_check(h, loop_now_ms(), text_lang_now, r);
        if (r->store_ms >= 0)
            return;
        loop_run_once(l, 5);
    }
}

static void test_health(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 1);
    health_config c;
    health *h, *h2, *h3;
    health_report r;
    health_load load;
    health_stats hs;
    long long now;
    int i;

    T_CASE("health: ready once the store answers");
    health_config_defaults(&c);
    c.store_ping = ping_ok;
    c.on_overload = on_overload;
    h = health_new(&c, w);
    T_ASSERT(h != NULL);
    until_probed(l, h, &r);
    T_EQ_INT(r.ready, 1);
    T_EQ_INT(r.n_reasons, 0);
    T_ASSERT(r.store_ms >= 0);

    T_CASE("health: draining is not ready");
    health_set_draining(h, 1);
    health_check(h, loop_now_ms(), text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    T_EQ_INT(r.draining, 1);
    T_ASSERT(has_reason(&r, "%s", T(server_health_draining)));
    health_set_draining(h, 0);

    T_CASE("health: overload after 3 bad seconds, recovery after 5 good ones");
    memset(&load, 0, sizeof load);
    load.worker_queue = 1000;
    overload_calls = 0;
    now = loop_now_ms();
    tick(l, h, now += 1000, &load);
    tick(l, h, now += 1000, &load);
    T_EQ_INT(overload_calls, 0);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0); /* not ready at once; shedding waits */
    T_ASSERT(has_reason(&r, T(server_health_worker_queue), 1000u, 256u));
    tick(l, h, now += 1000, &load);
    T_EQ_INT(overload_calls, 1);
    T_EQ_INT(overload_on, 1);
    load.worker_queue = 0;
    for (i = 0; i < 4; i++)
        tick(l, h, now += 1000, &load);
    T_EQ_INT(overload_on, 1);
    tick(l, h, now += 1000, &load);
    T_EQ_INT(overload_calls, 2);
    T_EQ_INT(overload_on, 0);
    health_get_stats(h, &hs);
    T_EQ_INT(hs.overload_episodes, 1);

    T_CASE("health: output backlog and the connection limit");
    load.backlog_bytes = 300u * 1024u * 1024u;
    load.connections = 5;
    load.max_connections = 5;
    tick(l, h, now += 1000, &load);
    health_check(h, now, text_lang_now, &r);
    T_ASSERT(has_reason(&r, T(server_health_backlog), 300ull << 20, 256ull << 20));
    T_ASSERT(has_reason(&r, T(server_health_connection_limit), 5ul));
    memset(&load, 0, sizeof load);
    tick(l, h, now += 1000, &load);

    T_CASE("health: event-loop lag");
    now = loop_now_ms();
    health_poll(h, now + 10000); /* the timer fires ~10 s late */
    health_check(h, now + 10000, text_lang_now, &r);
    T_ASSERT(has_reason(&r, T(server_health_loop_lag), r.loop_lag_ms, 500));
    T_ASSERT(r.loop_lag_ms >= 9000);
    T_ASSERT(health_wait_ms(h, now + 10000, 1000) <= HEALTH_TIMER_MS);
    health_get_stats(h, &hs);
    T_ASSERT(hs.loop_lag.count >= 1);
    T_ASSERT(hs.loop_lag.counts[hs.loop_lag.n] >= 1); /* over 5 s: the +Inf bucket */
    for (i = 0; i < 6; i++) /* rolls out of the 5 s window */
        tick(l, h, now += 1000, &load);
    health_check(h, now, text_lang_now, &r);
    T_ASSERT(!has_reason(&r, T(server_health_loop_lag), r.loop_lag_ms, 500));

    T_CASE("health: a failing store");
    c.store_ping = ping_fail;
    c.on_overload = NULL;
    h2 = health_new(&c, w);
    until_probed(l, h2, &r);
    T_EQ_INT(r.ready, 0);
    T_ASSERT(has_reason(&r, "%s", T(server_health_store_failed)));
    health_get_stats(h2, &hs);
    T_EQ_INT(hs.probe_failures, 1);

    T_CASE("health: a slow store");
    c.store_ping = ping_slow;
    c.store_ms = 1;
    h3 = health_new(&c, w);
    until_probed(l, h3, &r);
    T_EQ_INT(r.ready, 0);
    T_ASSERT(has_reason(&r, T(server_health_store_slow), r.store_ms, 1));

    workers_stop(w); /* delivers probes still in flight */
    health_free(h);
    health_free(h2);
    health_free(h3);
    loop_free(l);
}

static int store_broken, store_pings;
static int ping_as_told(void *ctx)
{
    (void)ctx;
    store_pings++;
    return store_broken ? -1 : 0;
}

/* Let a probe that is out answer. */
static void answers(loop *l)
{
    int i;
    for (i = 0; i < 20; i++)
        loop_run_once(l, 1);
}

static void test_health_sleep(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 1);
    health_config c;
    health *h;
    health_report r;
    health_load load;
    health_stats hs;
    long long now, hour = 3600000;
    int i, pings;

    T_CASE("health: at rest there is no timer, no probe and no lag");
    health_config_defaults(&c);
    c.store_ping = ping_as_told;
    c.on_overload = on_overload;
    store_broken = store_pings = 0;
    h = health_new(&c, w);
    until_probed(l, h, &r);
    T_EQ_INT(r.ready, 1);
    memset(&load, 0, sizeof load);
    now = loop_now_ms();
    health_poll(h, now + 300);
    tick(l, h, now += 1000, &load);
    T_ASSERT(health_wait_ms(h, now, 1000000) <= HEALTH_TIMER_MS);
    health_rest(h);
    health_rest(h);
    T_EQ_INT(health_wait_ms(h, now, 3600000), 3600000);
    pings = store_pings;
    health_poll(h, now += hour);
    tick(l, h, now, &load); /* the hourly work of a server that sleeps */
    T_EQ_INT(store_pings, pings);
    health_get_stats(h, &hs);
    i = (int)hs.loop_lag.count;

    T_CASE("health: whoever asks after the sleep hears at once that it is ready, and a probe goes");
    health_ask(h, now += hour);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    T_EQ_INT(r.loop_lag_ms, 0);
    answers(l);
    T_EQ_INT(store_pings, pings + 1);
    health_ask(h, now += 500); /* asked a moment ago */
    answers(l);
    T_EQ_INT(store_pings, pings + 1);

    T_CASE("health: a store that broke in the sleep is known the next time");
    store_broken = 1;
    health_ask(h, now += hour);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    answers(l);
    health_check(h, now += 10, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    T_ASSERT(has_reason(&r, "%s", T(server_health_store_failed)));
    store_broken = 0;
    health_ask(h, now += hour);
    answers(l);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);

    T_CASE("health: awake again, the time of the sleep is not lag, and the store is asked at once");
    pings = store_pings;
    health_wake(h, now += hour);
    health_poll(h, now);
    T_ASSERT(health_wait_ms(h, now, 1000000) > 0 && health_wait_ms(h, now, 1000000) <= HEALTH_TIMER_MS);
    tick(l, h, now, &load);
    T_EQ_INT(store_pings, pings + 1);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    T_EQ_INT(r.loop_lag_ms, 0);
    health_get_stats(h, &hs);
    T_EQ_INT((int)hs.loop_lag.count, i);
    health_poll(h, now + 5000); /* and what is late from here on is */
    health_check(h, now + 5000, text_lang_now, &r);
    T_ASSERT(r.loop_lag_ms >= 4000);

    T_CASE("health: a full server that the last one has left is not full until the next look");
    load.connections = load.max_connections = 1;
    tick(l, h, now += 1000, &load);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    health_rest(h);
    health_check(h, now + 1000000, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    health_wake(h, now += 1000);
    memset(&load, 0, sizeof load);

    T_CASE("health: an overload ends when the last one has gone");
    load.worker_queue = 1000;
    overload_calls = 0;
    now += 6000;
    for (i = 0; i < 3; i++)
        tick(l, h, now += 1000, &load);
    T_EQ_INT(overload_on, 1);
    health_rest(h);
    T_EQ_INT(overload_calls, 2);
    T_EQ_INT(overload_on, 0);
    memset(&load, 0, sizeof load);
    tick(l, h, now += 1000, &load);
    health_check(h, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    T_EQ_INT(r.loop_lag_ms, 0);

    workers_stop(w);
    health_free(h);
    loop_free(l);
}

static int its_turn;
static int role_ready(void *ctx, text_lang lang, char *why, size_t cap)
{
    (void)ctx;
    (void)lang;
    (void)why;
    (void)cap;
    return its_turn;
}

/* A server moves to another machine: the old one drains, and in that moment the
 * new one's turn comes. Whoever asks both must never hear "ready" twice. */
static void test_health_at_once(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 1);
    health_config c;
    health *from, *to;
    health_report r;
    long long now;
    T_CASE("health: ready, draining, and asked again in the same millisecond: not ready");
    health_config_defaults(&c);
    c.store_ping = ping_ok;
    from = health_new(&c, w);
    c.roles_ready = role_ready;
    its_turn = 0;
    to = health_new(&c, w);
    until_probed(l, from, &r);
    until_probed(l, to, &r);
    now = loop_now_ms();
    health_check(from, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    health_check(to, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    health_set_draining(from, 1);
    health_check(from, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    T_EQ_INT(r.draining, 1);

    T_CASE("health: a server that is held back is ready in the millisecond that it is released, and not before");
    health_check(to, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    its_turn = 1;
    health_check(to, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    its_turn = 0; /* the move is called off */
    health_set_draining(from, 0);
    health_check(to, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 0);
    health_check(from, now, text_lang_now, &r);
    T_EQ_INT(r.ready, 1);
    workers_stop(w);
    health_free(from);
    health_free(to);
    loop_free(l);
}

/* ---- FSD: the password-check gate shared with v2 logins ---- */

typedef struct {
    gate_job g;
    mutex_t mu;
    cond_t cv;
    int open, done;
} blocker_job;

static void blocker_run(job *j)
{
    blocker_job *b = (blocker_job *)j;
    mutex_lock(&b->mu);
    while (!b->open)
        cond_wait(&b->cv, &b->mu);
    mutex_unlock(&b->mu);
}

static void blocker_done(job *j) { ((blocker_job *)j)->done = 1; }

/* As with a password that is not remembered: it takes a check. */
static fsd_auth_fn decides;
static void checked_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    out->then = out->state.step++ == 0 ? JOBGATE_CHECK : 0;
    if (out->then == 0)
        decides(ctx, cid, secret, len, out);
}

static void test_fsd_auth_gate(void)
{
    env e;
    fsd_config c;
    tclient x, y;
    char line[512];
    fsd_stats st;
    blocker_job b;
    jobgate *g;
    int i;
    T_CASE("fsd ops: logins refused busy while the shared password-check gate is full");
    memset(&e, 0, sizeof e);
    memset(&b, 0, sizeof b);
    env_config(&c);
    e.l = loop_new();
    e.w = workers_start(e.l, 2);
    g = jobgate_new(e.w, 1, 0); /* one check at once, none waiting */
    T_ASSERT(g != NULL);
    c.auth_gate = g;
    decides = c.auth;
    c.auth = checked_auth;
    e.srv = fsd_server_start(&c, e.l, e.w, &e.port);
    T_ASSERT(e.srv != NULL);
    mutex_init(&b.mu);
    cond_init(&b.cv);
    b.g.base.run = blocker_run;
    b.g.base.done = blocker_done;
    T_EQ_INT(jobgate_submit(g, &b.g), JOBGATE_OK); /* e.g. a v2 login's check, still running */
    login_pilot(&e, &x, "GATE1", 1000, 101);
    T_ASSERT(tc_expect(&e, &x, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":012::" TE(server_fsd_login_busy)) != NULL);
    T_ASSERT(tc_closed(&e, &x));
    tc_close(&x);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.login_shed, 1);
    T_EQ_INT(st.login_rate_limited, 0);
    mutex_lock(&b.mu);
    b.open = 1;
    cond_broadcast(&b.cv);
    mutex_unlock(&b.mu);
    for (i = 0; i < 400 && !b.done; i++)
        pump(&e, 1);
    T_EQ_INT(b.done, 1);
    login_pilot(&e, &y, "GATE2", 1000, 101);
    T_ASSERT(tc_expect(&e, &y, "#TMserver:GATE2:Welcome", NULL, 0) == 0);
    tc_close(&y);

    T_CASE("fsd ops: the shared gate's shedding refuses FSD logins too");
    jobgate_set_shed(g, 1);
    login_pilot(&e, &x, "GATE3", 1000, 101);
    T_ASSERT(tc_expect(&e, &x, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":012::" TE(server_fsd_login_busy)) != NULL);
    tc_close(&x);
    jobgate_set_shed(g, 0);
    fsd_server_stop(e.srv);
    workers_stop(e.w);
    jobgate_free(g);
    loop_free(e.l);
    mutex_destroy(&b.mu);
    cond_destroy(&b.cv);
}

/* ---- FSD: login shedding and drain ---- */

static void test_fsd_shed_drain(void)
{
    env e;
    tclient a, b, x;
    char line[512];
    fsd_stats st;
    if (env_start(&e) != 0) {
        T_CASE("fsd ops: start");
        T_ASSERT(0);
        return;
    }

    T_CASE("fsd ops: logins refused while shedding");
    fsd_set_login_shed(e.srv, 1);
    login_pilot(&e, &x, "SHED1", 1000, 101);
    T_ASSERT(tc_expect(&e, &x, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":012::" TE(server_fsd_login_busy)) != NULL);
    T_ASSERT(tc_closed(&e, &x));
    tc_close(&x);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.login_shed, 1);
    T_EQ_INT(st.shedding, 1);
    T_EQ_INT(st.logins, 0);
    fsd_set_login_shed(e.srv, 0);

    T_CASE("fsd ops: counters");
    login_pilot(&e, &a, "OPS1", 1000, 101);
    T_ASSERT(tc_expect(&e, &a, "#TMserver:OPS1:Welcome", NULL, 0) == 0);
    login_atc(&e, &b, "OPS_TWR", 1000, 5);
    T_ASSERT(tc_expect(&e, &b, "#TMserver:OPS_TWR:Welcome", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &a, "#AAOPS_TWR:", NULL, 0) == 0);
    pump(&e, 5);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.logins, 2);
    T_EQ_INT(st.pilots, 1);
    T_EQ_INT(st.controllers, 1);
    T_EQ_INT(st.connections, 2);
    T_ASSERT(st.lines_in >= 4);
    T_ASSERT(st.relayed >= 1);
    T_ASSERT(st.bytes_in > 0 && st.bytes_out > 0);
    T_EQ_INT(st.accepts, 3);
    T_ASSERT(st.flush_time.count >= 1);
    T_EQ_INT(fsd_kick(e.srv, slice_cstr("NOPE"), "x"), -1);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.kicks, 0);

    T_CASE("fsd ops: drain tells everyone, closes, stops listening");
    fsd_drain(e.srv, TR(server_notice_shutting_down));
    {
        char want[600];
        snprintf(want, sizeof want, "#TMserver:OPS1:%s", TL(TEXT_ENGLISH, server_notice_shutting_down));
        T_ASSERT(tc_expect(&e, &a, want, NULL, 0) == 0);
        snprintf(want, sizeof want, "#TMserver:OPS_TWR:%s", TL(TEXT_ENGLISH, server_notice_shutting_down));
        T_ASSERT(tc_expect(&e, &b, want, NULL, 0) == 0);
    }
    T_ASSERT(tc_closed(&e, &a));
    T_ASSERT(tc_closed(&e, &b));
    /* Nobody heard a delete for the other: everyone is leaving. */
    T_ASSERT(strstr(a.in, "#DA") == NULL);
    pump(&e, 5);
    T_EQ_INT(fsd_connections(e.srv), 0);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.draining, 1);
    {
        sock_t c = sock_connect_loopback(e.port);
        T_ASSERT(c == SOCK_INVALID);
        if (c != SOCK_INVALID)
            sock_close(c);
    }
    tc_close(&a);
    tc_close(&b);
    env_stop(&e);
}

/* ---- backups ---- */

#ifndef _WIN32

typedef struct {
    store *d;
    mutex_t mu;
    int stop;
    int written;
} writer;

static void writer_main(void *arg)
{
    writer *wr = arg;
    for (;;) {
        store_user u;
        int stop;
        mutex_lock(&wr->mu);
        stop = wr->stop;
        mutex_unlock(&wr->mu);
        if (stop)
            return;
        memset(&u, 0, sizeof u);
        u.network_rating = 1;
        memcpy(u.password_hash, "$2a$10$x", 9);
        memcpy(u.first_name, "Writer", 7);
        if (store_user_create(wr->d, &u) == 0) {
            mutex_lock(&wr->mu);
            wr->written++;
            mutex_unlock(&wr->mu);
        }
    }
}

static int cancel_now(void *ctx)
{
    (void)ctx;
    return 1;
}

static void path_join(char *out, size_t cap, const char *dir, const char *name)
{
    buf b;
    buf_init(&b, cap - 1);
    buf_puts(&b, dir);
    buf_putc(&b, '/');
    buf_puts(&b, name);
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    buf_free(&b);
}

static int file_exists(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static void touch(const char *dir, const char *name)
{
    char p[512];
    FILE *f;
    path_join(p, sizeof p, dir, name);
    f = fopen(p, "wb");
    if (f) {
        fputs("not a database", f);
        fclose(f);
    }
}

typedef struct {
    int backups, tmps;
    char newest[64];
} dir_count;

static void count_entry(void *ctx, const char *name)
{
    dir_count *c = ctx;
    if (backup_name_ok(name)) {
        c->backups++;
        if (strcmp(name, c->newest) > 0)
            memcpy(c->newest, name, strlen(name) + 1);
    } else if (strstr(name, ".tmp") != NULL) {
        c->tmps++;
    }
}

static void rm_entry(void *ctx, const char *name)
{
    char p[512];
    path_join(p, sizeof p, ctx, name);
    remove(p);
}

static void rm_tree(const char *dir)
{
    char sub[512], top[512];
    path_join(sub, sizeof sub, dir, "sched");
    fs_list_dir(sub, rm_entry, sub);
    rmdir(sub);
    memcpy(top, dir, strlen(dir) + 1);
    fs_list_dir(top, rm_entry, top);
    rmdir(top);
}

static void test_backup(void)
{
    char dir[128];
    char live[512], b1[512], b2[512], b3[512], tmp3[512], mem[512], sched[512], err[256];
    store *d, *copy, *md;
    writer wr;
    thread_t t;
    long long bytes = 0;
    int i, n = 0, written;

    T_CASE("backup: setup");
    if (make_tmpdir(dir, sizeof dir, "backup") != 0) {
        T_ASSERT(0);
        return;
    }
    path_join(live, sizeof live, dir, "live.db");
    path_join(b1, sizeof b1, dir, "b1.db");
    path_join(b2, sizeof b2, dir, "b2.db");
    path_join(b3, sizeof b3, dir, "b3.db");
    path_join(tmp3, sizeof tmp3, dir, "b3.db.tmp");
    path_join(mem, sizeof mem, dir, "mem.db");
    path_join(sched, sizeof sched, dir, "sched");
    d = store_open(live);
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    for (i = 0; i < 50; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.network_rating = 1;
        memcpy(u.password_hash, "$2a$10$x", 9);
        T_EQ_INT(store_user_create(d, &u), 0);
    }

    T_CASE("backup: an online backup taken during writes opens and passes integrity_check");
    memset(&wr, 0, sizeof wr);
    wr.d = d;
    mutex_init(&wr.mu);
    T_EQ_INT(thread_start(&t, writer_main, &wr), 0);
    for (i = 0; i < 200; i++) { /* let the writer get going */
        mutex_lock(&wr.mu);
        written = wr.written;
        mutex_unlock(&wr.mu);
        if (written >= 20)
            break;
        nap_ms(1);
    }
    T_EQ_INT(db_backup(d, b1, NULL, NULL, &bytes, err, sizeof err), 0);
    T_EQ_INT(db_backup_file(live, b2, NULL, TEXT_ENGLISH, err, sizeof err), 0);
    mutex_lock(&wr.mu);
    wr.stop = 1;
    written = wr.written;
    mutex_unlock(&wr.mu);
    thread_join(t);
    mutex_destroy(&wr.mu);
    T_ASSERT(written > 0);
    T_ASSERT(bytes > 0);
    T_EQ_INT(db_check_file(b1, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_INT(db_check_file(b2, TEXT_ENGLISH, err, sizeof err), 0);
    copy = store_open(b1);
    T_ASSERT(copy != NULL);
    if (copy) {
        T_EQ_INT(store_user_count(copy, &n), 0);
        T_ASSERT(n >= 50);
        store_close(copy);
    }
    T_ASSERT(!file_exists(tmp3));

    T_CASE("backup: cancelled backups leave nothing behind");
    T_EQ_INT(db_backup(d, b3, cancel_now, NULL, NULL, err, sizeof err), DB_BACKUP_CANCELLED);
    T_ASSERT(!file_exists(b3));
    T_ASSERT(!file_exists(tmp3));

    T_CASE("backup: integrity_check reports garbage");
    touch(dir, "junk.db");
    {
        char junk[512];
        path_join(junk, sizeof junk, dir, "junk.db");
        T_ASSERT(db_check_file(junk, TEXT_ENGLISH, err, sizeof err) != 0);
        T_ASSERT(db_backup_file(junk, b3, NULL, TEXT_ENGLISH, err, sizeof err) != 0);
        T_ASSERT(!file_exists(b3));
    }

    T_CASE("backup: an in-memory store");
    md = store_open(":memory:");
    T_ASSERT(md != NULL);
    if (md) {
        T_EQ_INT(store_ping(md), 0);
        T_EQ_INT(db_backup(md, mem, NULL, NULL, NULL, err, sizeof err), 0);
        T_EQ_INT(db_check_file(mem, TEXT_ENGLISH, err, sizeof err), 0);
        store_close(md);
    }

    T_CASE("backup: schedule, retention and stale temp files");
    {
        loop *l = loop_new();
        workers *w = workers_start(l, 1);
        backup_config bc;
        backup_sched *bs;
        backup_stats st;
        dir_count dc;
        long long now = loop_now_ms();
        T_EQ_INT(fs_mkdir(sched), 0);
        touch(sched, "openfsd-20200101T000000Z.db");
        touch(sched, "openfsd-20200102T000000Z.db");
        touch(sched, "openfsd-20200103T000000Z.db");
        touch(sched, "openfsd-20200104T000000Z.db");
        touch(sched, "openfsd-20200101T000000Z.db.tmp");
        touch(sched, "unrelated.db");
        bc.dir = sched;
        bc.interval_s = 3600;
        bc.keep = 3;
        bs = backup_new(&bc, d, w);
        T_ASSERT(bs != NULL);
        T_EQ_INT(backup_wait_ms(NULL, now, 77), 77);
        backup_tick(bs, now); /* not yet: the first check waits 10 s */
        T_EQ_INT(backup_busy(bs), 0);
        T_ASSERT(backup_wait_ms(bs, now, 3600000) > 9000 && backup_wait_ms(bs, now, 3600000) <= 11000);
        T_EQ_INT(backup_wait_ms(bs, now + 20000, 3600000), 0);
        backup_tick(bs, now + 20000);
        T_EQ_INT(backup_busy(bs), 1);
        T_EQ_INT(backup_wait_ms(bs, now + 20000, 3600000), 3600000); /* a worker has it, and wakes the loop */
        for (i = 0; i < 1000 && backup_busy(bs); i++)
            loop_run_once(l, 5);
        backup_get_stats(bs, &st);
        {   /* the next one is due an hour after this one, not at the next look in a minute */
            int left = backup_wait_ms(bs, loop_now_ms(), 100000000);
            T_ASSERT(left > 3590000 && left <= 3601000);
            T_EQ_INT(backup_wait_ms(bs, loop_now_ms(), 5000), 5000);
        }
        T_EQ_INT(st.ok, 1);
        T_EQ_INT(st.failed, 0);
        T_ASSERT(st.last_bytes > 0);
        memset(&dc, 0, sizeof dc);
        fs_list_dir(sched, count_entry, &dc);
        T_EQ_INT(dc.backups, 3);
        T_EQ_INT(dc.tmps, 0);
        T_ASSERT(strncmp(dc.newest, "openfsd-202", 11) == 0 && strcmp(dc.newest, "openfsd-20200104T000000Z.db") > 0);
        {
            char p[512];
            path_join(p, sizeof p, sched, dc.newest);
            T_EQ_INT(db_check_file(p, TEXT_ENGLISH, err, sizeof err), 0);
            path_join(p, sizeof p, sched, "openfsd-20200102T000000Z.db");
            T_ASSERT(!file_exists(p)); /* the oldest went */
            path_join(p, sizeof p, sched, "unrelated.db");
            T_ASSERT(file_exists(p));
        }
        /* The newest backup is recent: the next check takes none. */
        backup_tick(bs, now + 10000000);
        for (i = 0; i < 1000 && backup_busy(bs); i++)
            loop_run_once(l, 5);
        backup_get_stats(bs, &st);
        T_EQ_INT(st.ok, 1);
        {   /* told by the name of the one that is there */
            int left = backup_wait_ms(bs, loop_now_ms(), 100000000);
            T_ASSERT(left > 3580000 && left <= 3601000);
        }
        memset(&dc, 0, sizeof dc);
        fs_list_dir(sched, count_entry, &dc);
        T_EQ_INT(dc.backups, 3);
        backup_cancel(bs);
        T_EQ_INT(backup_wait_ms(bs, now + 100000000, 1234), 1234);
        backup_tick(bs, now + 100000000);
        T_EQ_INT(backup_busy(bs), 0);
        workers_stop(w);
        backup_free(bs);
        loop_free(l);
    }

    T_CASE("backup: names");
    T_EQ_INT(backup_name_ok("openfsd-20261212T053554Z.db"), 1);
    T_EQ_INT(backup_name_ok("openfsd-20261212T053554Z.db.tmp"), 0);
    T_EQ_INT(backup_name_ok("openfsd-2026121xT053554Z.db"), 0);
    T_EQ_INT(backup_name_ok("openfsd-20261212X053554Z.db"), 0);
    T_EQ_INT(backup_name_ok("openfsd.db"), 0);
    {
        char out[64];
        fs_dirname("a/b/c.db", out, sizeof out);
        T_EQ_STR(out, "a/b");
        fs_dirname("c.db", out, sizeof out);
        T_EQ_STR(out, ".");
        fs_dirname("/c.db", out, sizeof out);
        T_EQ_STR(out, "/");
    }

    store_close(d);
    rm_tree(dir);
}

/* ---- sd_notify ---- */

static long recv_msg(int fd, char *out, size_t cap)
{
    long r;
    int i;
    for (i = 0; i < 200; i++) {
        r = (long)recv(fd, out, cap - 1, 0);
        if (r >= 0) {
            out[r] = '\0';
            return r;
        }
        nap_ms(1);
    }
    out[0] = '\0';
    return -1;
}

static void test_svc_notify(void)
{
    char dir[128];
    char path[128], msg[512];
    struct sockaddr_un sa;
    int fd, i;
    long long now;
    T_CASE("svc: sd_notify messages");
    if (make_tmpdir(dir, sizeof dir, "svc") != 0) {
        T_ASSERT(0);
        return;
    }
    path_join(path, sizeof path, dir, "n");
    fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path, strlen(path) + 1);
    T_EQ_INT(bind(fd, (struct sockaddr *)&sa, sizeof sa), 0);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    T_EQ_INT(svc_active(), 0);
    T_EQ_INT(svc_watchdog(loop_now_ms()), -1);
    setenv("NOTIFY_SOCKET", path, 1);
    setenv("WATCHDOG_USEC", "200000", 1);
    unsetenv("WATCHDOG_PID");
    svc_init();
    T_EQ_INT(svc_active(), 1);
    T_EQ_INT(svc_watchdog_interval_ms(), 200);
    svc_ready("listening\nnow");
    T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
    T_EQ_STR(msg, "READY=1\nSTATUS=listening now");
    now = loop_now_ms() + 1000;
    T_ASSERT(svc_watchdog(now) <= 100);
    T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
    T_EQ_STR(msg, "WATCHDOG=1");
    {
        int left = svc_watchdog(now + 10); /* too soon: nothing sent */
        T_ASSERT(left > 80 && left <= 90);
    }
    svc_status("3 pilots");
    T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
    T_EQ_STR(msg, "STATUS=3 pilots");
    svc_stopping("draining");
    T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
    T_EQ_STR(msg, "STOPPING=1\nSTATUS=draining");
    svc_shutdown(0);
    T_EQ_INT(svc_active(), 0);

    T_CASE("svc: a server that sleeps tells systemd first, and wakes with the usual period");
    {
        char pid[32], want[64];
        int hour = 3600000;
        snprintf(pid, sizeof pid, "%ld", (long)getpid());
        setenv("SYSTEMD_EXEC_PID", pid, 1);
        svc_init();
        now = loop_now_ms() + 100000;
        T_ASSERT(svc_watchdog_rest(now, hour) <= 100); /* not at the first moment: it may be a short one */
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        T_EQ_STR(msg, "WATCHDOG=1");
        T_ASSERT(svc_watchdog_rest(now + 50, hour) <= 50);
        T_ASSERT(recv(fd, msg, sizeof msg, 0) < 0);
        T_EQ_INT(svc_watchdog_rest(now + 100, hour), -1);
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        T_EQ_STR(msg, "WATCHDOG=1");
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        T_EQ_STR(msg, "WATCHDOG=1"); /* a new period counts from the last ping */
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        snprintf(want, sizeof want, "WATCHDOG_USEC=%lld", (2LL * hour + 200) * 1000);
        T_EQ_STR(msg, want);
        T_EQ_INT(svc_watchdog_rest(now + 200, hour), -1); /* said once */
        T_ASSERT(recv(fd, msg, sizeof msg, 0) < 0);
        svc_watchdog_woke(now + hour);
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        T_EQ_STR(msg, "WATCHDOG=1");
        T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
        T_EQ_STR(msg, "WATCHDOG_USEC=200000");
        svc_watchdog_woke(now + hour);
        T_ASSERT(recv(fd, msg, sizeof msg, 0) < 0);
        {
            int left = svc_watchdog(now + hour + 10);
            T_ASSERT(left > 80 && left <= 90); /* the pings go on */
        }
        /* Somebody is here for a moment, again and again: it goes on pinging. */
        now += hour + 1000;
        T_ASSERT(svc_watchdog_rest(now, hour) <= 100);
        T_ASSERT(svc_watchdog(now + 90) <= 100);
        T_ASSERT(svc_watchdog_rest(now + 110, hour) >= 0);
        while (recv(fd, msg, sizeof msg, 0) >= 0)
            T_ASSERT(strncmp(msg, "WATCHDOG=1", 10) == 0);
        svc_shutdown(0);

        T_CASE("svc: a systemd that may not know the message gets its pings");
        unsetenv("SYSTEMD_EXEC_PID");
        svc_init();
        now += 1000;
        T_ASSERT(svc_watchdog_rest(now, hour) <= 100);
        T_ASSERT(svc_watchdog_rest(now + 100, hour) >= 0);
        T_ASSERT(svc_watchdog_rest(now + 200, hour) >= 0);
        for (i = 0; i < 3; i++) {
            T_ASSERT(recv_msg(fd, msg, sizeof msg) > 0);
            msg[10] = '\0';
            T_EQ_STR(msg, "WATCHDOG=1");
        }
        T_ASSERT(recv(fd, msg, sizeof msg, 0) < 0);
        svc_shutdown(0);
    }

    T_CASE("svc: a watchdog meant for another process is ignored");
    setenv("WATCHDOG_PID", "1", 1);
    svc_init();
    T_EQ_INT(svc_active(), 1);
    T_EQ_INT(svc_watchdog_interval_ms(), 0);
    svc_shutdown(0);
    unsetenv("NOTIFY_SOCKET");
    unsetenv("WATCHDOG_USEC");
    unsetenv("WATCHDOG_PID");
    close(fd);
    remove(path);
    rmdir(dir);
}

#endif

void suite_ops(void)
{
    test_metrics_text();
    test_worker_stats();
    test_health();
    test_health_sleep();
    test_health_at_once();
    test_fsd_shed_drain();
    test_fsd_auth_gate();
#ifndef _WIN32
    test_backup();
    test_svc_notify();
#endif
}
