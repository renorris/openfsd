/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD abuse cases: each test drives a real server over loopback the way a
 * hostile client would, and checks the server's defence. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/control.h"
#include "fsd_client.h"
#include "harness.h"
#include "log_args.h"
#include "suites.h"
#include "text/server.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

/* ---- helpers ---- */

/* Exact bytes, no CRLF appended. */
static void raw(env *e, tclient *c, const char *p, size_t n)
{
    size_t off = 0;
    while (off < n) {
        long w = sock_send(c->s, p + off, n - off);
        if (w > 0)
            off += (size_t)w;
        else
            pump(e, 1);
    }
    pump(e, 3);
}

static int online(env *e, tclient *c, const char *cs)
{
    char want[64];
    snprintf(want, sizeof want, "#TMserver:%s:", cs);
    return tc_expect(e, c, want, NULL, 0) == 0;
}

/* Pump, then count (and consume) every buffered line starting with prefix. */
static int count_lines(env *e, tclient *c, const char *prefix, int rounds)
{
    size_t i, start = 0, plen = strlen(prefix);
    int n = 0;
    pump(e, rounds);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] == '\r' && c->in[i + 1] == '\n') {
            if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0)
                n++;
            start = i + 2;
        }
    }
    memmove(c->in, c->in + start, c->n - start);
    c->n -= start;
    return n;
}

/* A gate the worker-side callbacks block on, and call counters. */
static mutex_t gate, counter_mu;
static int auth_calls;

static int read_counter(int *v)
{
    int n;
    mutex_lock(&counter_mu);
    n = *v;
    mutex_unlock(&counter_mu);
    return n;
}

/* A weather source that answers when metar_release is called. */
static struct {
    fsd_metar_done done;
    void *ud;
    char station[8];
} metar_held[16];
static int metar_calls;

static void held_metar(void *ctx, const char *station, fsd_metar_done done, void *ud)
{
    (void)ctx;
    T_ASSERT(metar_calls < 16);
    metar_held[metar_calls].done = done;
    metar_held[metar_calls].ud = ud;
    memcpy(metar_held[metar_calls].station, station, strlen(station) + 1);
    metar_calls++;
}

static void metar_release(void)
{
    int i;
    for (i = 0; i < metar_calls; i++)
        metar_held[i].done(metar_held[i].ud, metar_held[i].station);
    metar_calls = 0;
}

static void gated_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    mutex_lock(&counter_mu);
    auth_calls++;
    mutex_unlock(&counter_mu);
    mutex_lock(&gate);
    mutex_unlock(&gate);
    memset(out, 0, sizeof *out);
    if (cid == 1000 && len == 2 && memcmp(secret, "pw", 2) == 0) {
        out->ok = 1;
        out->max_rating = 12;
    }
}

static void bad_login(env *e, tclient *c, const char *cs, const char *pw)
{
    char line[128];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DI", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:de1e:Test:1:0:1000:1", cs);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AP%s:SERVER:1000:%s:1:101:2:X", cs, pw);
    tc_send(e, c, line);
}

/* ---- relay, permission and framing cases (default limits) ---- */

/* Two pilots far apart (p1 near 10N 10E, p2 near 40S 100W) and, from the
 * relay stage on, a C1 controller near p2. */
typedef struct {
    env e;
    tclient p1, p2, a1;
} fixture;

static void case_cr_nul(fixture *f)
{
    static const char cr_line[] = "#TMCRA1:CRB1:hi\r$!!SERVER:CRB1:forged\r$XXSERVER:CRB1:evil.example\r\n";
    static const char nul_line[] = "#TMCRA1:CRB1:a\0$!!SERVER:CRB1:x\r\n";
    static const char trailing_nul[] = "#TMCRA1:CRB1:still fine\0\r\n";

    T_CASE("sec: bare CR inside a line is refused, not relayed");
    raw(&f->e, &f->p1, cr_line, sizeof cr_line - 1);
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:004:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "#TMCRA1"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$!!"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$XX"));

    T_CASE("sec: NUL inside a line is refused; one trailing NUL still tolerated");
    raw(&f->e, &f->p1, nul_line, sizeof nul_line - 1);
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:004:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "#TMCRA1"));
    raw(&f->e, &f->p1, trailing_nul, sizeof trailing_nul - 1);
    T_ASSERT(tc_expect(&f->e, &f->p2, "#TMCRA1:CRB1:still fine", NULL, 0) == 0);
}

static void case_relay(fixture *f)
{
    T_CASE("sec: a pilot's $CQ to * is refused; a controller's NEWINFO to * is relayed");
    tc_send(&f->e, &f->p1, "$CQCRA1:*:ACC:{\"config\":{\"lights\":1}}");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:014:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "$CQCRA1:*"));
    login_atc(&f->e, &f->a1, "SEC_CTR", 1000, 5);
    T_ASSERT(online(&f->e, &f->a1, "SEC_CTR"));
    tc_send(&f->e, &f->a1, "$CQSEC_CTR:*:NEWINFO");
    T_ASSERT(tc_expect(&f->e, &f->p2, "$CQSEC_CTR:*:NEWINFO", NULL, 0) == 0);

    T_CASE("sec: ATC and IP answers are not relayed between clients");
    tc_send(&f->e, &f->p1, "$CRCRA1:CRB1:ATC:Y:FAKE_CTR");
    tc_send(&f->e, &f->p1, "$CRCRA1:CRB1:IP:203.0.113.9");
    tc_send(&f->e, &f->p1, "$CQCRA1:CRB1:ATC:FAKE_CTR");
    T_ASSERT(tc_none(&f->e, &f->p2, "$CRCRA1"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$CQCRA1"));
    tc_send(&f->e, &f->p1, "$CQCRA1:CRB1:RN"); /* ordinary relays still work */
    T_ASSERT(tc_expect(&f->e, &f->p2, "$CQCRA1:CRB1:RN", NULL, 0) == 0);

    T_CASE("sec: controllers' fast positions are not relayed");
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:100:5:-40.00000:-100.00000:0");
    T_ASSERT(tc_expect(&f->e, &f->p2, "%SEC_CTR", NULL, 0) == 0);
    tc_send(&f->e, &f->a1, "^SEC_CTR:-40.0:-100.0:100.00:0.00:0:0:0:0:0:0:0:0.00");
    T_ASSERT(tc_none(&f->e, &f->p2, "^SEC_CTR"));
}

static void case_frequency(fixture *f)
{
    fsd_online v;
    T_CASE("sec: a five-character frequency must be digits");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_ASSERT(strcmp(v.frequency, "128.550") == 0);
    tc_send(&f->e, &f->a1, "%SEC_CTR:1<b>2:6:100:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_ASSERT(strcmp(v.frequency, "") == 0);
}

static void case_names(fixture *f)
{
    fsd_online v;
    tclient t;
    T_CASE("sec: control bytes are dropped from the client name and real name");
    tc_connect(&f->e, &t);
    T_ASSERT(tc_expect(&f->e, &t, "$DI", NULL, 0) == 0);
    tc_send(&f->e, &t, "$IDNAM1:SERVER:de1e:Bad\x1b[2JClient:1:0:1000:1");
    tc_send(&f->e, &t, "#APNAM1:SERVER:1000:pw:1:101:2:Real\x07 Name\x1b");
    T_ASSERT(online(&f->e, &t, "NAM1"));
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("NAM1"), &v) == 0);
    T_ASSERT(strcmp(v.client_name, "Bad[2JClient") == 0);
    T_ASSERT(strcmp(v.real_name, "Real Name") == 0);
    T_ASSERT(tc_expect(&f->e, &f->p1, "#APNAM1:SERVER:1000::1:101:2:Real Name", NULL, 0) == 0);
    tc_close(&t);
}

static void case_vis_range(fixture *f)
{
    fsd_online v;
    T_CASE("sec: ATC visibility range is clamped to max_vis_range_nm");
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:4000:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_EQ_INT(v.vis_range_nm, 1500);
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:600:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_EQ_INT(v.vis_range_nm, 600);
}

static void case_oversize(fixture *f)
{
    static char big[9001];
    T_CASE("sec: a server message too long to build is dropped whole");
    memset(big, 'A', sizeof big - 1);
    T_EQ_INT(fsd_message(f->e.srv, slice_cstr("CRA1"), big), 0);
    tc_send(&f->e, &f->p1, "$PICRA1:SERVER:after");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$POSERVER:CRA1:after", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p1, "#TMserver:CRA1:"));
}

static void case_metar_no_backend(fixture *f)
{
    T_CASE("sec: METAR without a backend answers $ER 009 at once");
    tc_send(&f->e, &f->p1, "$AXCRA1:SERVER:METAR:EIDW");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:009:EIDW:", NULL, 0) == 0);
}

static void case_pipelined(fixture *f)
{
    static char batch[8192 + 100 * 23];
    size_t n = 0;
    int i;
    T_CASE("sec: a large pipelined batch is parsed in one pass, every line answered");
    for (i = 0; i < 8192; i++) /* empty lines: skipped, but used to cost a memmove each */
        batch[n++] = '\n';
    for (i = 0; i < 100; i++) {
        memcpy(batch + n, "$PICRA1:SERVER:000000\r\n", 23);
        n += 23;
    }
    raw(&f->e, &f->p1, batch, n);
    T_EQ_INT(count_lines(&f->e, &f->p1, "$POSERVER:CRA1:000000", 30), 100);
}

static void case_lifetime(fixture *f)
{
    static const char dp_then_more[] = "#DPDPX1:1000\r\n#TMDPX1:CRA1:after delete\r\n";
    tclient t;

    T_CASE("sec: kill needs SUP; a supervisor may kill itself");
    login_pilot(&f->e, &t, "SUP1", 1000, 101); /* rating field 1: not a SUP */
    T_ASSERT(online(&f->e, &t, "SUP1"));
    tc_send(&f->e, &t, "$!!SUP1:CRA1:nope");
    T_ASSERT(tc_none(&f->e, &f->p1, "$!!SUP1"));
    tc_close(&t);
    tc_connect(&f->e, &t);
    T_ASSERT(tc_expect(&f->e, &t, "$DI", NULL, 0) == 0);
    tc_send(&f->e, &t, "$IDSUP2:SERVER:de1e:Test:1:0:1000:1");
    tc_send(&f->e, &t, "#APSUP2:SERVER:1000:pw:11:101:2:Sup");
    T_ASSERT(online(&f->e, &t, "SUP2"));
    tc_send(&f->e, &t, "$!!SUP2:SUP2:self");
    T_ASSERT(tc_expect(&f->e, &t, "$!!SUP2:SUP2:self", NULL, 0) == 0);
    T_ASSERT(tc_closed(&f->e, &t));
    tc_close(&t);

    T_CASE("sec: #DP followed by more input in the same read");
    login_pilot(&f->e, &t, "DPX1", 1000, 101);
    T_ASSERT(online(&f->e, &t, "DPX1"));
    raw(&f->e, &t, dp_then_more, sizeof dp_then_more - 1);
    T_ASSERT(tc_closed(&f->e, &t));
    T_ASSERT(tc_none(&f->e, &f->p1, "#TMDPX1"));
    tc_close(&t);
}

static void relay_cases(void)
{
    fixture f;
    T_CASE("sec: start");
    memset(&f, 0, sizeof f);
    if (env_start(&f.e) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&f.e, &f.p1, "CRA1", 1000, 101);
    login_pilot(&f.e, &f.p2, "CRB1", 1000, 101);
    T_ASSERT(online(&f.e, &f.p1, "CRA1"));
    T_ASSERT(online(&f.e, &f.p2, "CRB1"));
    tc_send(&f.e, &f.p1, "@N:CRA1:1200:1:10.00000:10.00000:100:0:0:0");
    tc_send(&f.e, &f.p2, "@N:CRB1:1200:1:-40.00000:-100.00000:100:0:0:0");

    case_cr_nul(&f);
    case_relay(&f);
    case_frequency(&f);
    case_names(&f);
    case_vis_range(&f);
    case_oversize(&f);
    case_metar_no_backend(&f);
    case_pipelined(&f);
    case_lifetime(&f);

    tc_close(&f.p1);
    tc_close(&f.p2);
    tc_close(&f.a1);
    env_stop(&f.e);
}

/* ---- METAR requests at once ---- */

static void metar_cases(void)
{
    env e;
    fsd_config c;
    tclient p;
    int i, er;
    char lines[12 * 32];
    size_t n = 0;

    T_CASE("sec: at most 8 METAR lookups per client; the rest answered at once");
    env_config(&c);
    c.metar = held_metar;
    metar_calls = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p, "MET1", 1000, 101);
    T_ASSERT(online(&e, &p, "MET1"));
    for (i = 0; i < 12; i++) {
        memcpy(lines + n, "$AXMET1:SERVER:METAR:EIDW\r\n", 27);
        n += 27;
    }
    raw(&e, &p, lines, n);
    er = count_lines(&e, &p, "$ERserver:MET1:009:EIDW:", 20);
    T_EQ_INT(er, 4);
    tc_close(&p); /* close with lookups in flight (checked by ASan) */
    pump(&e, 5);
    T_EQ_INT(metar_calls, 8);
    metar_release();
    pump(&e, 5);
    login_pilot(&e, &p, "MET2", 1000, 101);
    T_ASSERT(online(&e, &p, "MET2"));
    tc_send(&e, &p, "$AXMET2:SERVER:METAR:KJFK");
    T_EQ_INT(metar_calls, 1);
    metar_release();
    T_EQ_INT(count_lines(&e, &p, "$ARserver:MET2:METAR:KJFK", 5), 1);
    tc_close(&p);
    env_stop(&e);
}

/* ---- connection caps ---- */

static int refusal_lines;

static void refusal_sink(void *ud, log_level lvl, const char *line)
{
    log_args a;
    (void)ud;
    if (lvl == LOG_INFO && log_args_get(line, TE(server_fsd_log_refused_per_address), &a) &&
        strcmp(a.a[0], "127.0.0.1") == 0)
        refusal_lines++;
}

static void conn_cap_cases(void)
{
    env e;
    fsd_config c;
    tclient t[4];
    char line[256];
    int i;
    log_level was = log_get_level();

    T_CASE("sec: per-address connection cap");
    refusal_lines = 0;
    log_set_sink(refusal_sink, NULL);
    log_set_level(LOG_INFO);
    env_config(&c);
    c.max_clients_per_ip = 3;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < 3; i++) {
        tc_connect(&e, &t[i]);
        T_ASSERT(tc_expect(&e, &t[i], "$DISERVER:CLIENT:", NULL, 0) == 0);
    }
    tc_connect(&e, &t[3]);
    T_ASSERT(tc_expect(&e, &t[3], "$ERserver:unknown:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_too_many_from_address)) != NULL);
    T_ASSERT(tc_closed(&e, &t[3]));
    log_set_sink(NULL, NULL);
    log_set_level(was);
    T_EQ_INT(refusal_lines, 1); /* logged at info */
    tc_close(&t[3]);
    tc_close(&t[0]);
    pump(&e, 10); /* server notices the close */
    tc_connect(&e, &t[0]);
    T_ASSERT(tc_expect(&e, &t[0], "$DISERVER:CLIENT:", NULL, 0) == 0);
    for (i = 0; i < 3; i++)
        tc_close(&t[i]);
    env_stop(&e);

    T_CASE("sec: total connection cap");
    env_config(&c);
    c.max_clients = 2;
    c.max_clients_per_ip = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    tc_connect(&e, &t[0]);
    tc_connect(&e, &t[1]);
    T_ASSERT(tc_expect(&e, &t[0], "$DI", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &t[1], "$DI", NULL, 0) == 0);
    tc_connect(&e, &t[2]);
    T_ASSERT(tc_expect(&e, &t[2], "$ERserver:unknown:012::" TE(server_fsd_login_full), NULL, 0) == 0);
    for (i = 0; i < 3; i++)
        tc_close(&t[i]);
    env_stop(&e);
}

/* ---- login rate limit and the credential-check queue ---- */

static void login_cases(void)
{
    env e;
    fsd_config c;
    tclient t[4];
    char line[256];
    int i;

    mutex_init(&gate);
    mutex_init(&counter_mu);

    T_CASE("sec: login rate limit per address; successes give their attempt back");
    env_config(&c);
    c.auth = gated_auth;
    c.login_burst = 2;
    c.login_per_minute = 1;
    auth_calls = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < 3; i++) { /* three good logins in a row: all refunded */
        login_pilot(&e, &t[0], "RL1", 1000, 101);
        T_ASSERT(online(&e, &t[0], "RL1"));
        tc_close(&t[0]);
        pump(&e, 10);
    }
    bad_login(&e, &t[0], "RL2", "nope");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL2:006:", NULL, 0) == 0);
    tc_close(&t[0]);
    bad_login(&e, &t[0], "RL3", "nope");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL3:006:", NULL, 0) == 0);
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), 5);
    bad_login(&e, &t[0], "RL4", "nope");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL4:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_too_many_attempts)) != NULL);
    T_ASSERT(tc_closed(&e, &t[0]));
    tc_close(&t[0]);
    login_pilot(&e, &t[0], "RL5", 1000, 101); /* the right password waits too */
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL5:012:", NULL, 0) == 0);
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), 5); /* no bcrypt for refused attempts */
    env_stop(&e);

    T_CASE("sec: at most auth_concurrency credential checks on the workers");
    env_config(&c);
    c.auth = gated_auth;
    c.auth_concurrency = 1;
    auth_calls = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    mutex_lock(&gate);
    login_pilot(&e, &t[0], "AQ1", 1000, 101);
    login_pilot(&e, &t[1], "AQ2", 1000, 101);
    login_pilot(&e, &t[2], "AQ3", 1000, 101);
    login_pilot(&e, &t[3], "AQ4", 1000, 101);
    for (i = 0; i < 200 && read_counter(&auth_calls) == 0; i++)
        pump(&e, 1);
    pump(&e, 20);
    T_EQ_INT(read_counter(&auth_calls), 1);
    tc_close(&t[3]); /* gives up while queued */
    pump(&e, 10);
    fsd_server_tick(e.srv); /* purges the dead waiter */
    mutex_unlock(&gate);
    T_ASSERT(online(&e, &t[0], "AQ1"));
    T_ASSERT(online(&e, &t[1], "AQ2"));
    T_ASSERT(online(&e, &t[2], "AQ3"));
    T_EQ_INT(read_counter(&auth_calls), 3);
    for (i = 0; i < 3; i++)
        tc_close(&t[i]);

    T_CASE("sec: queued login still waiting at shutdown is freed");
    mutex_lock(&gate);
    login_pilot(&e, &t[0], "AQ5", 1000, 101);
    login_pilot(&e, &t[1], "AQ6", 1000, 101);
    for (i = 0; i < 200 && read_counter(&auth_calls) < 4; i++)
        pump(&e, 1);
    mutex_unlock(&gate);
    /* AQ6 is still queued: stop must release it (checked by ASan). main.c's
     * order: workers first, whose completions must not queue new work. */
    workers_stop(e.w);
    fsd_server_stop(e.srv);
    loop_free(e.l);
    tc_close(&t[0]);
    tc_close(&t[1]);

    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

/* ---- input throttle ---- */

static void throttle_cases(void)
{
    env e;
    fsd_config c;
    tclient p;
    static char flood[400 * 24];
    size_t n = 0;
    int i, got, total;
    long long deadline;

    T_CASE("sec: input is throttled to in_rate after in_burst, then resumes");
    env_config(&c);
    c.in_rate = 4000;
    c.in_burst = 4000;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p, "THR1", 1000, 101);
    T_ASSERT(online(&e, &p, "THR1"));
    for (i = 0; i < 400; i++) {
        memcpy(flood + n, "$PITHR1:SERVER:0000000\r\n", 24);
        n += 24;
    }
    raw(&e, &p, flood, n);
    got = count_lines(&e, &p, "$POSERVER:THR1:", 30);
    T_ASSERT(got > 0);
    T_ASSERT(got < 400); /* 9600 bytes against a 4000-byte burst */
    total = got;
    deadline = loop_now_ms() + 8000;
    while (total < 400 && loop_now_ms() < deadline) {
        fsd_server_tick(e.srv);
        total += count_lines(&e, &p, "$POSERVER:THR1:", 10);
    }
    T_EQ_INT(total, 400);
    tc_close(&p);
    env_stop(&e);
}

void suite_fsd_sec(void)
{
    relay_cases();
    metar_cases();
    conn_cap_cases();
    login_cases();
    throttle_cases();
}
