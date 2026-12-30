/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD abuse cases: each test drives a real server over loopback the way a
 * hostile client would, and checks the server's defence. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/control.h"
#include "fsd/internal.h"
#include "fsd_client.h"
#include "harness.h"
#include "log_args.h"
#include "net/gate.h"
#include "suites.h"
#include "text/server.h"
#include "text/web.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "busy_gate.h"
#include "tries_left.h"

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
    char want[320];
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

/* Has the server read a position of cs? */
static int placed(env *e, const char *cs)
{
    const session *s = registry_find(e->srv->reg, slice_cstr(cs));
    return s != NULL && s->has_position;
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

/* Every password takes a check. auth_calls counts those. */
static void gated_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    out->then = out->state.step++ == 0 ? JOBGATE_CHECK : 0;
    if (out->then != 0)
        return;
    mutex_lock(&counter_mu);
    auth_calls++;
    mutex_unlock(&counter_mu);
    mutex_lock(&gate);
    mutex_unlock(&gate);
    if (cid == 1000 && len == 2 && memcmp(secret, "pw", 2) == 0) {
        out->ok = 1;
        out->max_rating = 12;
    }
}

static void login_as(env *e, tclient *c, const char *cs, int cid, const char *pw)
{
    char line[128];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DI", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:de1e:Test:1:0:%d:1", cs, cid);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AP%s:SERVER:%d:%s:1:101:2:X", cs, cid, pw);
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

/* As if everybody who has not logged in had connected `ms` ago. */
static void waited(env *e, long long ms)
{
    session *s;
    long long at = loop_now_ms() - ms;
    for (s = e->srv->waiting; s; s = s->wait_next)
        s->login_at_ms = at;
}

static void conn_cap_cases(void)
{
    static const char *const who[3] = {"CAP0", "CAP1", "CAP2"};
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
        login_pilot(&e, &t[i], who[i], 1000, 101);
        T_ASSERT(online(&e, &t[i], who[i]));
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

    T_CASE("sec: an address at its cap gives up a connection that did not log in");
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
    for (i = 0; i < 3; i++)
        raw(&e, &t[i], "$ID", 3);
    pump(&e, 10);
    waited(&e, 0);
    tc_connect(&e, &t[3]); /* they are all about to log in */
    T_ASSERT(tc_expect(&e, &t[3], "$ERserver:unknown:012:", NULL, 0) == 0);
    tc_close(&t[3]);
    waited(&e, 5000);
    tc_connect(&e, &t[3]);
    T_ASSERT(tc_expect(&e, &t[3], "$DISERVER:CLIENT:", NULL, 0) == 0);
    T_ASSERT(tc_closed(&e, &t[0])); /* the first of them */
    T_EQ_INT(fsd_count(e.srv), 0);
    T_EQ_INT(e.srv->n_clients, 3);
    T_EQ_INT(e.srv->st.made_room, 1);
    for (i = 0; i < 4; i++)
        tc_close(&t[i]);
    env_stop(&e);

    T_CASE("sec: an address at its cap gives up the oldest that says nothing, however new they all are");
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
    raw(&e, &t[0], "$ID", 3); /* this one says something */
    pump(&e, 10);
    waited(&e, 0);
    login_pilot(&e, &t[3], "CAP3", 1000, 101);
    T_ASSERT(online(&e, &t[3], "CAP3"));
    T_ASSERT(tc_closed(&e, &t[1]));
    T_ASSERT(!tc_closed(&e, &t[0]) && !tc_closed(&e, &t[2]));
    T_EQ_INT(e.srv->n_clients, 3);
    for (i = 0; i < 4; i++)
        tc_close(&t[i]);
    env_stop(&e);

    T_CASE("sec: total connection cap: who has not logged in gives way, nobody else does");
    env_config(&c);
    c.max_clients = 2;
    c.max_clients_per_ip = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &t[0], "CAP0", 1000, 101);
    T_ASSERT(online(&e, &t[0], "CAP0"));
    tc_connect(&e, &t[1]);
    T_ASSERT(tc_expect(&e, &t[1], "$DI", NULL, 0) == 0);
    login_pilot(&e, &t[2], "CAP2", 1000, 101);
    T_ASSERT(online(&e, &t[2], "CAP2"));
    T_ASSERT(tc_closed(&e, &t[1]));
    T_EQ_INT(e.srv->st.made_room, 1);
    T_EQ_INT(e.srv->st.refused_full, 0);
    tc_connect(&e, &t[3]); /* both are logged in */
    T_ASSERT(tc_expect(&e, &t[3], "$ERserver:unknown:012::" TE(server_fsd_login_full), NULL, 0) == 0);
    T_EQ_INT(e.srv->st.refused_full, 1);
    T_EQ_INT(fsd_count(e.srv), 2);
    T_ASSERT(e.srv->waiting == NULL);
    for (i = 0; i < 4; i++)
        tc_close(&t[i]);
    env_stop(&e);
}

static char comes_from[64]; /* the next client; "": this computer */

static void as_from(char *ip, size_t cap)
{
    if (comes_from[0] && strlen(comes_from) < cap)
        memcpy(ip, comes_from, strlen(comes_from) + 1);
}

static void connect_from(env *e, tclient *t, const char *ip)
{
    snprintf(comes_from, sizeof comes_from, "%s", ip);
    sock_test_peers(as_from);
    tc_connect(e, t);
    pump(e, 5);
    sock_test_peers(NULL);
}

static void login_from(env *e, tclient *t, const char *ip, const char *cs)
{
    snprintf(comes_from, sizeof comes_from, "%s", ip);
    sock_test_peers(as_from);
    login_pilot(e, t, cs, 1000, 101);
    sock_test_peers(NULL);
}

static void site_cases(void)
{
    env e;
    fsd_config c;
    static tclient t[8];
    char ip[64], cs[16];
    int i;

    T_CASE("sec: an IPv6 /48 has four times as many connections as an address");
    env_config(&c);
    c.max_clients_per_ip = 1;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < 5; i++) {
        snprintf(ip, sizeof ip, "2001:db8:5:%d::1", i);
        snprintf(cs, sizeof cs, "SIT%d", i);
        if (i == 4) {
            connect_from(&e, &t[i], ip);
            T_ASSERT(tc_expect(&e, &t[i], "$ERserver:unknown:012:", NULL, 0) == 0);
            break;
        }
        login_from(&e, &t[i], ip, cs);
        T_ASSERT(online(&e, &t[i], cs));
    }
    login_from(&e, &t[5], "2001:db8:6::1", "SIT5"); /* another /48 */
    T_ASSERT(online(&e, &t[5], "SIT5"));
    login_from(&e, &t[6], "192.0.2.1", "SIT6");
    T_ASSERT(online(&e, &t[6], "SIT6"));
    tc_close(&t[3]);
    pump(&e, 10);
    connect_from(&e, &t[7], "2001:db8:5:9::1"); /* there is a place in it again */
    T_ASSERT(tc_expect(&e, &t[7], "$DISERVER:CLIENT:", NULL, 0) == 0);
    for (i = 0; i < 8; i++)
        tc_close(&t[i]);
    env_stop(&e);

    T_CASE("sec: but never more than half of all places, unless one address may have more");
    for (i = 0; i < 2; i++) {
        int k, places = i ? 5 : 4;
        env_config(&c);
        c.max_clients = 8;
        c.max_clients_per_ip = i ? 5 : 2;
        if (env_start_cfg(&e, &c) != 0) {
            T_ASSERT(0);
            return;
        }
        for (k = 0; k < places; k++) {
            snprintf(ip, sizeof ip, "2001:db8:5:%d::1", k);
            snprintf(cs, sizeof cs, "SIT%d", k);
            login_from(&e, &t[k], ip, cs);
            T_ASSERT(online(&e, &t[k], cs));
        }
        connect_from(&e, &t[k], "2001:db8:5:9::1");
        T_ASSERT(tc_expect(&e, &t[k], "$ERserver:unknown:012:", NULL, 0) == 0);
        for (; k >= 0; k--)
            tc_close(&t[k]);
        env_stop(&e);
    }

    T_CASE("sec: total connection cap: a /48 with one connection from each /64 gives way before anybody else");
    env_config(&c);
    c.max_clients = 6;
    c.max_clients_per_ip = 0; /* no limit for an address: the ranking is the same */
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    connect_from(&e, &t[0], "192.0.2.1"); /* the first of all, and slow */
    T_ASSERT(tc_expect(&e, &t[0], "$DISERVER:CLIENT:", NULL, 0) == 0);
    for (i = 1; i < 6; i++) {
        snprintf(ip, sizeof ip, "2001:db8:5:%d::1", i);
        connect_from(&e, &t[i], ip);
        T_ASSERT(tc_expect(&e, &t[i], "$DISERVER:CLIENT:", NULL, 0) == 0);
    }
    login_from(&e, &t[6], "192.0.2.2", "SIT6");
    T_ASSERT(online(&e, &t[6], "SIT6"));
    T_ASSERT(!tc_closed(&e, &t[0]));
    T_ASSERT(tc_closed(&e, &t[1]));
    T_EQ_INT(e.srv->n_clients, 6);
    for (i = 0; i < 7; i++)
        tc_close(&t[i]);
    env_stop(&e);
}

/* Everybody at an event signs in to the same server. */
static void shared_address(void)
{
    enum { PEOPLE = 300 };
    static sock_t s[PEOPLE];
    env e;
    fsd_config c;
    int i;
    T_CASE("sec: 300 people behind one address are all connected");
    env_config(&c);
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < PEOPLE; i++) {
        s[i] = sock_connect_loopback(e.port);
        T_ASSERT(s[i] != SOCK_INVALID);
        if (i % 50 == 49)
            pump(&e, 5);
    }
    pump(&e, 20);
    T_EQ_INT(e.srv->n_clients, PEOPLE);
    T_EQ_INT(e.srv->st.refused_per_ip, 0);
    T_EQ_INT(e.srv->st.made_room, 0);
    for (i = 0; i < PEOPLE; i++)
        sock_close(s[i]);
    env_stop(&e);
}

/* Somebody whose password is being checked has done all there is to do: they
 * never give way, however long it takes. */
static void checked_stay(void)
{
    env e;
    fsd_config c;
    tclient t[2];
    int total;
    mutex_init(&gate);
    mutex_init(&counter_mu);
    for (total = 0; total < 2; total++) {
        T_CASE(total ? "sec: a full server does not close who waits for the check of a password"
                     : "sec: an address at its cap does not either");
        env_config(&c);
        c.auth = gated_auth;
        c.max_clients = total ? 1 : 100;
        c.max_clients_per_ip = total ? 0 : 1;
        if (env_start_cfg(&e, &c) != 0) {
            T_ASSERT(0);
            return;
        }
        mutex_lock(&gate);
        login_as(&e, &t[0], "SLOW", 1000, "pw");
        pump(&e, 20);
        T_ASSERT(e.srv->waiting != NULL && e.srv->waiting->state == SESS_AUTH);
        waited(&e, 5000);
        tc_connect(&e, &t[1]);
        T_ASSERT(tc_expect(&e, &t[1], "$ERserver:unknown:012:", NULL, 0) == 0);
        T_EQ_INT(e.srv->st.made_room, 0);
        mutex_unlock(&gate);
        T_ASSERT(online(&e, &t[0], "SLOW"));
        tc_close(&t[0]);
        tc_close(&t[1]);
        env_stop(&e);
    }
    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

static int login_lines[2], more_lines;
static char more_is[64];

static void login_sink(void *ud, log_level lvl, const char *line)
{
    log_args a;
    (void)ud;
    (void)lvl;
    if (log_args_get(line, TE(server_fsd_log_logged_in), &a))
        login_lines[strcmp(a.a[1], "1000") != 0]++;
    if (log_args_get(line, TE(server_fsd_log_logged_in_more), &a)) {
        more_lines++;
        snprintf(more_is, sizeof more_is, "%.20s %.20s", a.a[0], a.a[1]);
    }
}

/* One password that is right, over and over. */
static void login_log_cases(void)
{
    env e;
    fsd_config c;
    tclient t;
    int i;
    log_level was = log_get_level();
    T_CASE("sec: logins of one account that never end do not fill the log, nor cost others their line");
    login_lines[0] = login_lines[1] = more_lines = 0;
    env_config(&c);
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    log_set_sink(login_sink, NULL);
    log_set_level(LOG_INFO);
    for (i = 0; i < 45; i++) {
        login_pilot(&e, &t, "OVER", 1000, 101);
        T_ASSERT(online(&e, &t, "OVER"));
        tc_close(&t);
        pump(&e, 5);
    }
    T_EQ_INT(login_lines[0], 20);
    login_atc(&e, &t, "OTHER", 1001, 1);
    T_ASSERT(online(&e, &t, "OTHER"));
    T_EQ_INT(login_lines[1], 1);
    fsd_server_tick(e.srv);
    T_EQ_INT(more_lines, 0); /* the minute is not over */
    T_EQ_INT((int)e.srv->login_log.n, 2);
    for (i = 0; i < 2; i++)
        e.srv->login_log.e[i].since_ms -= LOG_EACH_WINDOW_MS;
    fsd_server_tick(e.srv);
    T_EQ_INT(more_lines, 1);
    T_ASSERT(strcmp(more_is, "1000 25") == 0);
    T_ASSERT(e.srv->login_log.e == NULL);
    tc_close(&t);
    env_stop(&e);
    log_set_sink(NULL, NULL);
    log_set_level(was);
}

/* ---- too many lines ---- */

static void fan_line(fan_bucket *b, const char *line, int n, long long now, int got[3])
{
    fsd_packet p;
    int kind;
    got[0] = got[1] = got[2] = 0;
    if (fsd_parse(slice_cstr(line), &p) != 0) {
        T_ASSERT(0);
        return;
    }
    while (n-- > 0)
        got[fan_take(b, &p, now, &kind)]++;
}

static void fan_cases(void)
{
    static const char text[] = "#TMFAN0:@22800:hello";
    static const char pos[] = "@N:FAN0:1200:1:40.00000:-74.00000:400:120:0:0";
    env e;
    fsd_config c;
    tclient t[2];
    fan_bucket b[FAN_KINDS];
    char key[ADDR_KEY_MAX], key2[ADDR_KEY_MAX];
    int got[3], i, n;

    T_CASE("sec: lines a client may send to many people");
    fan_init(b, 1000);
    fan_line(b, text, 101, 1000, got);
    T_EQ_INT(got[FAN_OK], 100);
    T_EQ_INT(got[FAN_DROP], 1);
    fan_line(b, "#TMFAN0:DAL1:hello", 1, 1000, got); /* to one person: the same */
    T_EQ_INT(got[FAN_DROP], 1);
    fan_line(b, "$CQFAN0:DAL1:RN", 5000, 1000, got); /* a question to one: the input budget is enough */
    T_EQ_INT(got[FAN_OK], 5000);
    fan_line(b, pos, 1001, 1000, got); /* positions have their own */
    T_EQ_INT(got[FAN_OK], 1000);
    fan_line(b, "$CQFAN0:@94835:C?", 1, 1000, got);
    T_EQ_INT(got[FAN_DROP], 1);
    fan_line(b, text, 100, 2000, got);
    T_EQ_INT(got[FAN_OK], 20);
    fan_line(b, pos, 200, 2000, got);
    T_EQ_INT(got[FAN_OK], 100);
    /* Twice as many as it may send, for an hour: never cut off by the second. */
    fan_init(b, 0);
    for (i = n = 0; i < 3600; i++) {
        fan_line(b, text, 40, (long long)i * 1000, got);
        T_EQ_INT(got[FAN_CUT], 0);
        n += got[FAN_OK];
    }
    T_ASSERT(n >= 3599 * 20 && n <= 3601 * 20 + 100);
    fan_line(b, text, 5000, 3600000, got);
    T_ASSERT(got[FAN_CUT] > 0);
    fan_line(b, text, 1, 3700000, got); /* forgiven */
    T_EQ_INT(got[FAN_OK], 1);

    T_CASE("sec: an IPv6 /48 has one name, IPv4 none");
    T_EQ_INT(addr_site("192.0.2.1", key), -1);
    T_EQ_INT(addr_site("::ffff:192.0.2.1", key), -1);
    T_EQ_INT(addr_site("2001:db8:5:1::1", key), 0);
    T_EQ_INT(addr_site("2001:db8:5:ffff::9", key2), 0);
    T_ASSERT(strcmp(key, key2) == 0);
    T_ASSERT(strcmp(key, "2001:db8:5::/48") == 0);
    addr_key(key, key2);
    T_ASSERT(strcmp(key, key2) == 0);
    T_EQ_INT(addr_site("2001:db8:6:1::1", key2), 0);
    T_ASSERT(strcmp(key, key2) != 0);

    T_CASE("sec: a flood of messages is dropped, then cut off");
    env_config(&c);
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &t[0], "FAN0", 1000, 101);
    T_ASSERT(online(&e, &t[0], "FAN0"));
    login_pilot(&e, &t[1], "FAN1", 1000, 101);
    T_ASSERT(online(&e, &t[1], "FAN1"));
    for (i = 0; i < 2; i++) {
        char line[128];
        snprintf(line, sizeof line, "@N:FAN%d:1200:1:40.00000:-74.00000:400:120:0:0", i);
        tc_send(&e, &t[i], line);
    }
    for (i = 0; i < 5000 && !(placed(&e, "FAN0") && placed(&e, "FAN1")); i++)
        pump(&e, 1); /* or the first lines are not for the other one */
    (void)count_lines(&e, &t[0], "", 5);
    (void)count_lines(&e, &t[1], "", 5);
    for (i = 0; i < 150; i++)
        sock_send(t[0].s, "#TMFAN0:@22800:hello\r\n", 22);
    n = count_lines(&e, &t[1], "#TMFAN0:@22800:", 30);
    for (i = 0; i < 5000 && n + (int)e.srv->st.dropped_text < 150; i++) /* a slow machine */
        n += count_lines(&e, &t[1], "#TMFAN0:@22800:", 1);
    T_ASSERT(n >= 100);
    T_EQ_INT(n + (int)e.srv->st.dropped_text, 150);
    T_EQ_INT(count_lines(&e, &t[0], "#TMserver:FAN0:" TE(server_fsd_too_many_lines), 5), e.srv->st.dropped_text ? 1 : 0);
    T_EQ_INT(fsd_count(e.srv), 2);
    T_EQ_INT(e.srv->st.floods, 0);
    for (i = 0; i < 20000 && fsd_count(e.srv) == 2; i++) {
        if (sock_send(t[0].s, "#TMFAN0:@22800:hello\r\n", 22) != 22 || i % 100 == 99)
            pump(&e, 1);
    }
    for (i = 0; i < 5000 && fsd_count(e.srv) == 2; i++)
        pump(&e, 1);
    T_EQ_INT(fsd_count(e.srv), 1);
    T_EQ_INT(e.srv->st.floods, 1);
    T_ASSERT(tc_closed(&e, &t[0]));
    T_EQ_INT(tc_expect(&e, &t[1], "#DPFAN0", NULL, 0), 0);
    T_EQ_INT(count_lines(&e, &t[1], "#DPFAN0", 5), 0);
    tc_close(&t[0]);
    tc_close(&t[1]);
    env_stop(&e);
}

/* ---- login rate limit and the credential-check queue ---- */

/* Every account from 3000 to 3999 has the password "pw". */
static void many_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    gated_auth(ctx, cid, secret, len, out);
    if (cid / 1000 == 3 && len == 2 && memcmp(secret, "pw", 2) == 0) {
        out->ok = 1;
        out->max_rating = 12;
    }
}

static int short_token(slice secret) { return slice_has_prefix(secret, "T."); }

static void login_cases(void)
{
    env e;
    fsd_config c;
    tclient t[4], m[12];
    char line[256];
    pwguard *guard;
    int i, got;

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
    login_as(&e, &t[0], "RL2", 2000, "nope");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL2:006:", NULL, 0) == 0);
    tc_close(&t[0]);
    login_as(&e, &t[0], "RL3", 2000, "nope"); /* the first of the day was not of the two */
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL3:006:", NULL, 0) == 0);
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), 5);
    for (i = 0; i < 2; i++) { /* the second one, and one more for the first login of 1000 there */
        login_as(&e, &t[0], "RLX", 2000, "nope");
        T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RLX:006:", NULL, 0) == 0);
        tc_close(&t[0]);
    }
    login_as(&e, &t[0], "RL4", 2000, "nope");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RL4:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_too_many_attempts)) != NULL);
    T_ASSERT(tc_closed(&e, &t[0]));
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), 7); /* no bcrypt for refused attempts */
    login_pilot(&e, &t[0], "RL5", 1000, 101); /* who logged in from there before still can */
    T_ASSERT(online(&e, &t[0], "RL5"));
    tc_close(&t[0]);
    env_stop(&e);

    T_CASE("sec: more logins at once than an address may get wrong wait for each other");
    env_config(&c);
    c.auth = many_auth;
    c.login_burst = 2;
    c.login_per_minute = 1;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    mutex_lock(&gate);
    for (i = 0; i < 12; i++) {
        snprintf(line, sizeof line, "RM%d", i);
        login_as(&e, &m[i], line, 3000 + i, "pw");
    }
    pump(&e, 10);
    tc_close(&m[5]); /* it does not wait to the end */
    pump(&e, 10);
    mutex_unlock(&gate);
    for (i = 0; i < 12; i++) {
        snprintf(line, sizeof line, "RM%d", i);
        T_ASSERT(i == 5 || online(&e, &m[i], line));
    }
    mutex_lock(&gate);
    login_as(&e, &t[0], "RN0", 1, "nope");
    login_as(&e, &t[1], "RN1", 2, "nope");
    for (i = 0; i < 12; i++)
        tc_close(&m[i]);
    for (i = 0; i < 12; i++) /* and stopping while some wait: ASan */
        login_as(&e, &m[i], "RN2", 4000 + i, "nope");
    pump(&e, 10);
    mutex_unlock(&gate);
    workers_stop(e.w); /* main.c's order: some checks still run */
    fsd_server_stop(e.srv);
    loop_free(e.l);
    for (i = 0; i < 12; i++)
        tc_close(&m[i]);
    tc_close(&t[0]);
    tc_close(&t[1]);

    T_CASE("sec: a password guessed from many addresses is refused unchecked, tokens and other accounts are not");
    env_config(&c);
    c.auth = gated_auth;
    c.login_burst = 1000;
    c.login_per_minute = 1000;
    auth_calls = 0;
    c.guard = guard = pwg_new_random();
    pwg_set_token_form(guard, short_token);
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < 60; i++) { /* as many addresses, before anybody comes from this one */
        pwg_try o;
        memset(&o, 0, sizeof o);
        o.cid = i < 40 ? 1000 : 2000;
        o.lane = PWG_LANE_NONE;
        o.password = 1;
        snprintf(line, sizeof line, "192.0.2.%d", i / 4);
        if (pwg_ask(guard, &o, line, loop_now_ms()) == PWG_CHECK)
            pwg_done(guard, &o, PWG_WRONG, loop_now_ms());
    }
    for (i = 0; i < 34; i++) {
        login_as(&e, &t[0], "RG1", 1000, "nope");
        got = tc_expect(&e, &t[0], "$ERserver:RG1:006:", line, sizeof line) == 0;
        if (!got)
            break;
        tc_close(&t[0]);
    }
    T_ASSERT(i >= 3 && i < 15); /* three, and what was left of the account's allowance */
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RG1:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_guessed)) != NULL);
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), i);
    login_pilot(&e, &t[0], "RG2", 1000, 101); /* the right password is not looked at */
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RG2:012:", NULL, 0) == 0);
    tc_close(&t[0]);
    login_as(&e, &t[0], "RG3", 1000, "T.x"); /* a token (a bad one) is */
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:RG3:006:", NULL, 0) == 0);
    tc_close(&t[0]);
    T_EQ_INT(read_counter(&auth_calls), i + 1);
    env_stop(&e);
    pwg_free(guard);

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

    T_CASE("sec: whose account is changed while the password is checked does not come in");
    env_config(&c);
    c.auth = gated_auth;
    auth_calls = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    mutex_lock(&gate);
    login_pilot(&e, &t[0], "AC1", 1000, 101);
    for (i = 0; i < 200 && read_counter(&auth_calls) == 0; i++)
        pump(&e, 1);
    T_EQ_INT(fsd_disconnect_older(e.srv, 1001, 5, TR(web_disconnect_account_changed)), 0);
    T_EQ_INT(fsd_disconnect_cid(e.srv, 1001, TR(web_disconnect_account_changed)), 0);
    T_EQ_INT(fsd_disconnect_cid(e.srv, 1000, TR(web_disconnect_account_changed)), 1);
    mutex_unlock(&gate);
    T_ASSERT(tc_closed(&e, &t[0]));
    T_EQ_INT((long long)fsd_count(e.srv), 0);
    tc_close(&t[0]);
    mutex_lock(&gate);
    login_pilot(&e, &t[0], "AC2", 1000, 101);
    for (i = 0; i < 200 && read_counter(&auth_calls) == 1; i++)
        pump(&e, 1);
    T_EQ_INT(fsd_disconnect_older(e.srv, 1000, 5, TR(web_disconnect_account_changed)), 1);
    mutex_unlock(&gate);
    T_ASSERT(tc_closed(&e, &t[0]));
    tc_close(&t[0]);

    T_CASE("sec: who logged in after a change to their account stays when it is heard of, who did before goes");
    login_pilot(&e, &t[0], "AC3", 1000, 101); /* with epoch 0 */
    T_ASSERT(online(&e, &t[0], "AC3"));
    T_EQ_INT(fsd_disconnect_older(e.srv, 1000, 0, TR(web_disconnect_account_changed)), 0);
    T_EQ_INT(fsd_disconnect_older(e.srv, 1000, (unsigned)-1, TR(web_disconnect_account_changed)), 0); /* the change before */
    T_EQ_INT((long long)fsd_count(e.srv), 1);
    T_EQ_INT(fsd_disconnect_older(e.srv, 1000, 1, TR(web_disconnect_account_changed)), 1);
    T_ASSERT(tc_closed(&e, &t[0]));
    tc_close(&t[0]);
    env_stop(&e);

    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

/* ---- what needs a check and what does not (net/gate.h) ---- */

static int looks, checked[16], n_checked; /* under counter_mu; checked: whose checks began, in that order */

/* As app/auth.h: what the first look can tell it tells, everything else is a check. */
static void kinds_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    int right = len == 2 && memcmp(secret, "pw", 2) == 0, first = len == 5 && memcmp(secret, "first", 5) == 0;
    (void)ctx;
    switch (out->state.step++) {
    case 0:
        mutex_lock(&counter_mu);
        looks++;
        mutex_unlock(&counter_mu);
        out->unavailable = cid == 1003;
        out->ok = right && (cid == 1000 || cid == 1002); /* remembered */
        out->max_rating = cid == 1000 ? 12 : 0;
        if (!out->ok && !out->unavailable && cid != 1004) /* a bad token */
            out->then = JOBGATE_CHECK;
        return;
    case 1:
        mutex_lock(&counter_mu);
        if (n_checked < 16)
            checked[n_checked] = cid;
        n_checked++;
        mutex_unlock(&counter_mu);
        mutex_lock(&gate);
        mutex_unlock(&gate);
        out->then = first ? JOBGATE_PLAIN : 0;
        return;
    default:
        out->then = 0;
        out->ok = 1;
        out->max_rating = 12;
        return;
    }
}

static void attempt(env *e, tclient *c, const char *cs, int cid, const char *pw)
{
    char line[128];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DI", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:de1e:Test:1:0:%d:1", cs, cid);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AP%s:SERVER:%d:%s:1:101:2:X", cs, cid, pw);
    tc_send(e, c, line);
}

/* Until so many checks are at the workers, and so many wait. */
static void wait_checks(env *e, jobgate *g, unsigned running, unsigned waiting)
{
    jobgate_stats st;
    int i;
    for (i = 0; i < 2000; i++) {
        jobgate_get_stats(g, &st);
        if (st.running == running && st.waiting == waiting)
            return;
        pump(e, 1);
    }
    T_EQ_INT(st.running, running);
    T_EQ_INT(st.waiting, waiting);
}

static void check_cases(void)
{
    /* Whoever is refused for the password, in the order they come. */
    static const int WHO[] = {1000, 2000, 1000, 1001, 2001, 1000};
    env e;
    fsd_config c;
    tclient t[6], x;
    char line[256];
    fsd_stats st;
    jobgate *g;
    int i;
    mutex_init(&gate);
    mutex_init(&counter_mu);
    looks = n_checked = 0;
    env_config(&c);
    memset(&e, 0, sizeof e);
    e.l = loop_new();
    e.w = workers_start(e.l, 2);
    g = jobgate_new(e.w, 1, 5);
    T_ASSERT(g != NULL);
    c.auth = kinds_auth;
    c.auth_gate = g;
    c.login_burst = 12;
    c.login_per_minute = 1;
    e.srv = fsd_server_start(&c, e.l, e.w, &e.port);
    T_ASSERT(e.srv != NULL);

    T_CASE("sec: every refused password takes one place among the checks, whatever the reason");
    attempt(&e, &x, "KA0", 1000, "pw"); /* from here on people come from this address: all are alike at the gate */
    T_ASSERT(online(&e, &x, "KA0"));
    tc_close(&x);
    pump(&e, 5);
    mutex_lock(&gate);
    for (i = 0; i < 6; i++) {
        attempt(&e, &t[i], "KA1", WHO[i], "wrong");
        wait_checks(&e, g, 1, (unsigned)i);
    }

    T_CASE("sec: what the first look tells does not wait for them, nor need a place");
    attempt(&e, &x, "KB1", 1003, "wrong"); /* the store does not answer */
    T_ASSERT(tc_expect(&e, &x, "$ERserver:KB1:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_paused)) != NULL);
    tc_close(&x);
    attempt(&e, &x, "KB2", 1002, "pw"); /* suspended, with the right password */
    T_ASSERT(tc_expect(&e, &x, "$ERserver:KB2:", NULL, 0) == 0);
    tc_close(&x);
    attempt(&e, &x, "KB3", 1004, "pw"); /* a bad token */
    T_ASSERT(tc_expect(&e, &x, "$ERserver:KB3:006:", NULL, 0) == 0);
    tc_close(&x);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.login_shed, 0);

    T_CASE("sec: without a place for the check it is refused busy, and that is not counted against the address");
    for (i = 0; i < 20; i++) { /* more than the limit per address */
        attempt(&e, &x, "KC1", i % 2 ? 1000 : 2000, "wrong");
        T_ASSERT(tc_expect(&e, &x, "$ERserver:KC1:012:", line, sizeof line) == 0);
        T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
        tc_close(&x);
    }
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.login_shed, 20);
    attempt(&e, &x, "KC2", 1000, "pw"); /* remembered: online while all the others wait */
    T_ASSERT(online(&e, &x, "KC2"));
    tc_close(&x);

    T_CASE("sec: a client that leaves gives its place back");
    tc_close(&t[2]);
    pump(&e, 5);
    fsd_server_tick(e.srv);
    wait_checks(&e, g, 1, 4);
    attempt(&e, &t[2], "KA1", 1000, "first"); /* never checked before, and right */
    wait_checks(&e, g, 1, 5);

    T_CASE("sec: they are checked in the order they came");
    mutex_unlock(&gate);
    for (i = 0; i < 6; i++) {
        if (i != 2)
            T_ASSERT(tc_expect(&e, &t[i], "$ERserver:KA1:006:", NULL, 0) == 0);
    }
    T_ASSERT(online(&e, &t[2], "KA1"));
    T_EQ_INT(n_checked, 6);
    T_ASSERT(checked[0] == 1000 && checked[1] == 2000 && checked[2] == 1001 && checked[3] == 2001 &&
             checked[4] == 1000 && checked[5] == 1000);
    for (i = 0; i < 6; i++)
        tc_close(&t[i]);
    pump(&e, 5);

    T_CASE("sec: waiting for a check does not let an address try more than its limit");
    looks = 0; /* 12, and one more for each of the 4 who got in here just now (PWG_EXTRA_S) */
    for (i = 0; i < 20; i++) {
        attempt(&e, &x, "KD1", 2000, "wrong");
        T_ASSERT(tc_expect(&e, &x, "$ERserver:KD1:0", line, sizeof line) == 0);
        tc_close(&x);
    }
    T_ASSERT(strstr(line, TE(server_fsd_login_too_many_attempts)) != NULL);
    T_ASSERT(read_counter(&looks) <= 12 + 4); /* what they tried first above did not count */

    fsd_server_stop(e.srv);
    jobgate_stop(g);
    workers_stop(e.w);
    jobgate_free(g);
    loop_free(e.l);

    T_CASE("sec: stopping while checks run and wait");
    env_config(&c);
    c.auth = kinds_auth;
    c.auth_concurrency = 1;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    n_checked = 0;
    mutex_lock(&gate);
    attempt(&e, &t[0], "KE1", 2000, "wrong");
    attempt(&e, &t[1], "KE2", 1000, "wrong");
    for (i = 0; i < 2000 && read_counter(&n_checked) == 0; i++)
        pump(&e, 1);
    pump(&e, 5);
    mutex_unlock(&gate);
    workers_stop(e.w); /* main.c's order. ASan: nothing is lost, and nothing used after */
    fsd_server_stop(e.srv);
    loop_free(e.l);
    tc_close(&t[0]);
    tc_close(&t[1]);
    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

/* ---- who waits, for how long, and what counts as an attempt ---- */

#define HERE "127.0.0.1"
#define UNTIL(e, b, cond)                           \
    do {                                            \
        int i_;                                     \
        for (i_ = 0; i_ < 5000 && !(cond); i_++) {  \
            pump(e, 1);                             \
            busy_pump(b);                           \
        }                                           \
        T_ASSERT(cond);                             \
    } while (0)

static int left_here(pwguard *g) { return tries_left(g, PWG_LANE_FSD, 0, HERE, loop_now_ms()); }

/* The first attempt of an account at an address in a day has an allowance of its own: not any more. */
static void not_the_first(pwguard *g, int cid)
{
    pwg_try t;
    memset(&t, 0, sizeof t);
    t.cid = cid;
    t.lane = PWG_LANE_FSD;
    t.password = 1;
    T_EQ_INT(pwg_ask(g, &t, HERE, loop_now_ms()), PWG_CHECK);
    pwg_done(g, &t, PWG_WRONG, loop_now_ms());
}

/* A server whose gate somebody else keeps busy, and that shares its guard, as in main.c. */
static void held_start(env *e, busy_gate *b, fsd_config *c, unsigned burst)
{
    busy_open(b, 8);
    env_config(c);
    c->auth = kinds_auth;
    c->auth_gate = b->g;
    c->guard = pwg_new_random();
    c->login_burst = burst;
    c->login_per_minute = 1;
    T_ASSERT(c->guard != NULL);
    pwg_set_token_form(c->guard, short_token);
    T_EQ_INT(env_start_cfg(e, c), 0);
    looks = n_checked = 0;
}

static void held_stop(env *e, busy_gate *b, fsd_config *c)
{
    env_stop(e);
    busy_close(b);
    pwg_free(c->guard);
}

static void wait_cases(void)
{
    env e;
    fsd_config c;
    busy_gate b;
    tclient t[4];
    busy_other other[8];
    char line[256];
    fsd_stats st;
    pwg_stats gs;
    pwg_try theirs;
    int i;
    mutex_init(&gate);
    mutex_init(&counter_mu);

    T_CASE("sec: the time to log in does not run while the password waits for its check");
    held_start(&e, &b, &c, 4);
    attempt(&e, &t[0], "WA1", 1000, "first");
    UNTIL(&e, &b, busy_waiting(&b) == 1);
    e.srv->cfg.login_timeout_ms = 0;
    thread_sleep_ms(20);
    fsd_server_tick(e.srv);
    T_EQ_INT(busy_waiting(&b), 1);

    T_CASE("sec: among those who wait, whoever comes from a known place goes first");
    attempt(&e, &t[1], "WA2", 2000, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 2);
    pwg_known(c.guard, 2001, HERE, loop_now_ms());
    attempt(&e, &t[2], "WA3", 2001, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 3);
    busy_end(&b);
    UNTIL(&e, &b, read_counter(&n_checked) == 3 && fsd_count(e.srv) == 1);
    T_ASSERT(checked[0] == 2001 && checked[1] == 1000 && checked[2] == 2000);
    T_ASSERT(online(&e, &t[0], "WA1"));
    for (i = 0; i < 3; i++)
        tc_close(&t[i]);
    held_stop(&e, &b, &c);

    T_CASE("sec: whoever waited too long hears that the server is busy, and has tried nothing");
    held_start(&e, &b, &c, 4);
    not_the_first(c.guard, 2000);
    attempt(&e, &t[0], "WB1", 2000, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 1);
    T_EQ_INT(left_here(c.guard), 3);
    e.srv->cfg.auth_timeout_ms = 0;
    thread_sleep_ms(20);
    fsd_server_tick(e.srv);
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:WB1:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
    T_ASSERT(tc_closed(&e, &t[0]));
    tc_close(&t[0]);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT((int)st.login_shed, 1);
    T_EQ_INT(busy_waiting(&b), 0);
    T_EQ_INT(left_here(c.guard), 4);
    held_stop(&e, &b, &c);

    T_CASE("sec: when there is no place left, the last one of the address that has the most waiting gives way");
    held_start(&e, &b, &c, 4);
    T_EQ_INT(busy_put(&b, &other[0], HERE), JOBGATE_OK);
    attempt(&e, &t[0], "WG1", 2000, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 2);
    busy_crowd(&b, other);
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:WG1:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
    tc_close(&t[0]);
    held_stop(&e, &b, &c);

    T_CASE("sec: a password that nobody could look at was no attempt");
    held_start(&e, &b, &c, 2);
    not_the_first(c.guard, 1003);
    for (i = 0; i < 6; i++) { /* the store does not answer */
        attempt(&e, &t[0], "WC1", 1003, "wrong");
        UNTIL(&e, &b, (int)e.srv->st.login_fail_credentials == i + 1);
        T_ASSERT(tc_expect(&e, &t[0], "$ERserver:WC1:012:", line, sizeof line) == 0);
        T_ASSERT(strstr(line, TE(server_fsd_login_paused)) != NULL);
        tc_close(&t[0]);
    }
    T_EQ_INT(left_here(c.guard), 2);
    held_stop(&e, &b, &c);

    T_CASE("sec: whoever waited for others of the address, and then finds the server busy, has tried nothing either");
    held_start(&e, &b, &c, 1);
    not_the_first(c.guard, 2000);
    attempt(&e, &t[0], "WD1", 2000, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 1);
    attempt(&e, &t[1], "WD2", 2000, "wrong");
    attempt(&e, &t[2], "WD3", 2000, "wrong");
    pwg_get_stats(c.guard, &gs);
    T_EQ_INT((int)gs.waiting, 2);
    jobgate_set_shed(b.g, 1);
    tc_close(&t[0]);
    pump(&e, 5);
    fsd_server_tick(e.srv); /* 1 has left: it is the turn of 2 */
    T_ASSERT(tc_expect(&e, &t[1], "$ERserver:WD2:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
    T_ASSERT(tc_expect(&e, &t[2], "$ERserver:WD3:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
    tc_close(&t[1]);
    tc_close(&t[2]);
    T_EQ_INT(left_here(c.guard), 1);

    T_CASE("sec: a server under too much load refuses a login before it looks at anything");
    i = read_counter(&looks);
    attempt(&e, &t[0], "WE1", 1000, "pw");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:WE1:012:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_login_busy)) != NULL);
    tc_close(&t[0]);
    jobgate_set_shed(b.g, 0);
    fsd_set_login_shed(e.srv, 1);
    attempt(&e, &t[0], "WE2", 1000, "pw");
    T_ASSERT(tc_expect(&e, &t[0], "$ERserver:WE2:012:", line, sizeof line) == 0);
    tc_close(&t[0]);
    fsd_set_login_shed(e.srv, 0);
    T_EQ_INT(read_counter(&looks), i);

    T_CASE("sec: a server that stops takes along what waits at a gate and a guard that others use too");
    attempt(&e, &t[0], "WF1", 2000, "wrong");
    UNTIL(&e, &b, busy_waiting(&b) == 1);
    attempt(&e, &t[1], "WF2", 2000, "wrong");
    pwg_get_stats(c.guard, &gs);
    T_EQ_INT((int)gs.waiting, 1);
    env_stop(&e);
    T_EQ_INT(busy_waiting(&b), 0);
    pwg_get_stats(c.guard, &gs);
    T_EQ_INT((int)gs.waiting, 0);
    T_EQ_INT(left_here(c.guard), 1);
    tc_close(&t[0]);
    tc_close(&t[1]);

    T_CASE("sec: a server that stops takes along what waits for somebody else's attempt");
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    T_EQ_INT(others_try(c.guard, &theirs, PWG_LANE_FSD, 0, HERE, loop_now_ms()), PWG_CHECK);
    attempt(&e, &t[0], "WG1", 2000, "wrong");
    UNTIL(&e, &b, (pwg_get_stats(c.guard, &gs), gs.waiting == 1));
    env_stop(&e);
    pwg_get_stats(c.guard, &gs);
    T_EQ_INT((int)gs.waiting, 0);
    if (gs.waiting == 0)
        pwg_done(c.guard, &theirs, PWG_UNCHECKED, loop_now_ms());
    tc_close(&t[0]);
    busy_close(&b);
    pwg_free(c.guard);

    T_CASE("sec: a client that leaves during its check is not online after it, and its attempt counts");
    env_config(&c);
    c.auth = kinds_auth;
    c.guard = pwg_new_random();
    c.login_burst = 4;
    c.login_per_minute = 1;
    n_checked = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    not_the_first(c.guard, 2000);
    mutex_lock(&gate);
    attempt(&e, &t[0], "WG1", 1000, "first"); /* right */
    attempt(&e, &t[1], "WG2", 2000, "wrong");
    for (i = 0; i < 5000 && read_counter(&n_checked) == 0; i++)
        pump(&e, 1);
    T_EQ_INT(read_counter(&n_checked), 1); /* the other waits: one of two workers may check */
    tc_close(&t[0]);
    pump(&e, 5);
    mutex_unlock(&gate);
    T_ASSERT(tc_expect(&e, &t[1], "$ERserver:WG2:006:", NULL, 0) == 0);
    for (i = 0; i < 5000; i++) {
        pwg_get_stats(c.guard, &gs);
        if (gs.accounts == 1)
            break;
        pump(&e, 1);
    }
    T_EQ_INT((int)gs.accounts, 1); /* it was right: this is a known place of 1000 now */
    T_EQ_INT(fsd_count(e.srv), 0);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT((int)st.logins, 0);
    T_EQ_INT(left_here(c.guard), 3 + 1); /* and one more for whoever mistypes (PWG_EXTRA_S) */
    mutex_lock(&gate);
    n_checked = 0;
    attempt(&e, &t[2], "WG3", 2000, "wrong");
    for (i = 0; i < 5000 && read_counter(&n_checked) == 0; i++)
        pump(&e, 1);
    tc_close(&t[2]);
    pump(&e, 5);
    mutex_unlock(&gate);
    for (i = 0; i < 5000; i++) {
        jobgate_stats js;
        jobgate_get_stats(e.srv->gate, &js);
        if (js.running == 0)
            break;
        pump(&e, 1);
    }
    T_EQ_INT(left_here(c.guard), 2 + 1); /* whoever leaves early cannot try more */
    tc_close(&t[1]);
    env_stop(&e);
    pwg_free(c.guard);
    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

/* What the server says for a v2 session or a training aircraft is no flood. */
static void peer_fan_case(void)
{
    env e;
    fsd_config c;
    fsd_peer_info in;
    fsd_peer *p;
    char line[128];
    int i;
    T_CASE("sec: the server's own sessions have no limit on their lines");
    env_config(&c);
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    T_ASSERT(c.in_rate > 0);
    memset(&in, 0, sizeof in);
    in.id = fsd_new_session_id(e.srv);
    in.label = "EIN1";
    in.real_name = in.client_name = in.ip = "";
    in.rating = in.max_rating = 1;
    p = fsd_peer_add(e.srv, &in);
    T_ASSERT(p != NULL);
    for (i = 0; p != NULL && i < 3000; i++) {
        snprintf(line, sizeof line, i % 2 ? "@N:%s:1200:1:40.00000:-74.00000:400:120:0:0" : "#TM%s:@22800:hello",
                 fsd_peer_alias(p));
        fsd_peer_input(p, slice_cstr(line));
        pump(&e, 0);
        if (fsd_peer_count(e.srv) != 1)
            break;
    }
    T_EQ_INT(i, 3000);
    T_EQ_INT((int)(e.srv->st.dropped_text + e.srv->st.dropped_other + e.srv->st.floods), 0);
    if (fsd_peer_count(e.srv) == 1)
        fsd_peer_remove(p, "");
    env_stop(&e);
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
    site_cases();
    shared_address();
    checked_stay();
    login_log_cases();
    fan_cases();
    peer_fan_case();
    login_cases();
    check_cases();
    wait_cases();
    throttle_cases();
}
