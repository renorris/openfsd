/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* End-to-end FSD tests: a real server on loopback, driven by test clients
 * that speak the wire protocol. */
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "fsd/control.h"
#include "fsd/internal.h"
#include "net/fjpool.h"
#include "fsd_client.h"
#include "harness.h"
#include "suites.h"
#include "text/server.h"

/* A text as the program has them, a reason to disconnect. */
static const char *const suspended[TEXT_LANGS] = {"account suspended"};

static void test_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    if (cid == 1000) {
        out->ok = 1;
        out->max_rating = 12;
    } else if (cid == 1001) {
        out->ok = 1;
        out->max_rating = 1;
    } else if (cid == 1002) {
        out->ok = 1;
        out->max_rating = 0; /* suspended */
    }
}

static const char *test_motd(void *ctx)
{
    (void)ctx;
    return "Welcome\nSecond line";
}

void pump(env *e, int rounds)
{
    int i;
    for (i = 0; i < rounds; i++) {
        loop_run_once(e->l, 5);
        fsd_server_flush(e->srv);
        workers_tick(e->w, loop_now_ms()); /* NULL: nothing */
    }
}

void env_config(fsd_config *c)
{
    fsd_config_defaults(c);
    c->listen_addrs[0] = "127.0.0.1:0";
    c->n_listen = 1;
    c->server_version = "openfsd-test";
    /* The suites assert on what has and has not arrived yet, so relayed
     * packets are written at once; test_flush_coalescing covers the delay. */
    c->flush_ms = 0;
    c->auth = test_auth;
    c->motd = test_motd;
    c->out_limit = 64 * 1024;
}

int env_start_cfg(env *e, const fsd_config *c)
{
    memset(e, 0, sizeof *e);
    e->l = loop_new();
    e->w = workers_start(e->l, 2);
    if (!e->l || !e->w)
        return -1;
    e->srv = fsd_server_start(c, e->l, e->w, &e->port);
    return e->srv ? 0 : -1;
}

int env_start(env *e)
{
    fsd_config c;
    env_config(&c);
    return env_start_cfg(e, &c);
}

void env_stop(env *e)
{
    fsd_server_stop(e->srv);
    workers_stop(e->w);
    loop_free(e->l);
}

void tc_connect(env *e, tclient *c)
{
    memset(c, 0, sizeof *c);
    c->s = sock_connect_loopback(e->port);
    sock_set_nonblocking(c->s);
}

void tc_send(env *e, tclient *c, const char *line)
{
    size_t n = strlen(line);
    sock_send(c->s, line, n);
    sock_send(c->s, "\r\n", 2);
    pump(e, 3);
}

void tc_drain(tclient *c)
{
    for (;;) {
        long r;
        if (c->n >= sizeof c->in - 1)
            return;
        r = sock_recv(c->s, c->in + c->n, sizeof c->in - 1 - c->n);
        if (r <= 0)
            return;
        c->n += (size_t)r;
    }
}

/* Wait for a line starting with `prefix`; copy it (without CRLF) into out and
 * consume everything up to and including it. Returns 0 if found. */
int tc_expect(env *e, tclient *c, const char *prefix, char *out, size_t cap)
{
    int round;
    size_t plen = strlen(prefix);
    for (round = 0; round < 400; round++) {
        size_t start = 0, i;
        tc_drain(c);
        for (i = 0; i + 1 < c->n; i++) {
            if (c->in[i] == '\r' && c->in[i + 1] == '\n') {
                size_t len = i - start;
                if (len >= plen && memcmp(c->in + start, prefix, plen) == 0) {
                    if (out) {
                        size_t k = len < cap - 1 ? len : cap - 1;
                        memcpy(out, c->in + start, k);
                        out[k] = '\0';
                    }
                    memmove(c->in, c->in + i + 2, c->n - (i + 2));
                    c->n -= i + 2;
                    return 0;
                }
                start = i + 2;
            }
        }
        pump(e, 1);
    }
    return -1;
}

/* True if nothing starting with prefix arrives within a few rounds. */
int tc_none(env *e, tclient *c, const char *prefix)
{
    size_t i, start = 0, plen = strlen(prefix);
    pump(e, 10);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] == '\r' && c->in[i + 1] == '\n') {
            if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0)
                return 0;
            start = i + 2;
        }
    }
    return 1;
}

int tc_closed(env *e, tclient *c)
{
    int round;
    for (round = 0; round < 400; round++) {
        long r;
        char tmp[4096];
        pump(e, 1);
        r = sock_recv(c->s, tmp, sizeof tmp);
        if (r == 0 || r == -2)
            return 1;
    }
    return 0;
}

void login_pilot(env *e, tclient *c, const char *cs, int cid, int rev)
{
    char line[256];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DISERVER:CLIENT:openfsd-test:", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:de1e:Test:1:0:%d:12345", cs, cid);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AP%s:SERVER:%d:pw:1:%d:2:Test Pilot", cs, cid, rev);
    tc_send(e, c, line);
}

void login_atc(env *e, tclient *c, const char *cs, int cid, int rating)
{
    char line[256];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DISERVER:CLIENT:openfsd-test:", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:5fc3:VATSYS:0:1:%d:12345", cs, cid);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AA%s:SERVER:Test ATC:%d:pw:%d:100", cs, cid, rating);
    tc_send(e, c, line);
}

void tc_close(tclient *c) { sock_close(c->s); }

static void count_cb(void *ctx, const fsd_online *o)
{
    (void)o;
    (*(int *)ctx)++;
}

typedef struct {
    int logins, logouts, updates;
} ev_counts;

static void ev_cb(void *ctx, fsd_event ev, const fsd_online *o)
{
    ev_counts *c = ctx;
    (void)o;
    if (ev == FSD_EVENT_LOGIN) c->logins++;
    else if (ev == FSD_EVENT_LOGOUT) c->logouts++;
    else c->updates++;
}

static const char *test_admin_notice(void *ctx, text_lang lang)
{
    (void)lang;
    (void)ctx;
    return "Administrators: openfsd v9.9.9 is available";
}

/* The update notice reaches accounts that hold ADM, whatever rating they
 * log in with, after the welcome text; nobody else sees it. */
static void admin_notice_case(void)
{
    env e;
    fsd_config c;
    tclient adm, pil;
    env_config(&c);
    c.admin_notice = test_admin_notice;
    T_CASE("update notice: administrators only, after the MOTD");
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &adm, "ADM1", 1000, 101); /* holds ADM, logs in as a pilot */
    T_ASSERT(tc_expect(&e, &adm, "#TMserver:ADM1:Second line", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &adm, "#TMserver:ADM1:Administrators: openfsd v9.9.9 is available", NULL, 0) == 0);
    login_pilot(&e, &pil, "PIL1", 1001, 101);
    T_ASSERT(tc_expect(&e, &pil, "#TMserver:PIL1:Second line", NULL, 0) == 0);
    T_ASSERT(tc_none(&e, &pil, "#TMserver:PIL1:Administrators"));
    tc_close(&adm);
    tc_close(&pil);
    env_stop(&e);
}

static const char *motd_text(void *ctx) { return *(const char **)ctx; }

/* What `text` as the welcome text makes the server send, each line after
 * its "#TMserver:EIN1:" and ended with '|'. */
static void motd_case(const char *text, const char *want)
{
    static const char pre[] = "#TMserver:EIN1:";
    char got[256];
    size_t i, start = 0, n = 0, plen = sizeof pre - 1u;
    env e;
    fsd_config c;
    tclient p;
    env_config(&c);
    c.motd = motd_text;
    c.motd_ctx = &text;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p, "EIN1", 1001, 101);
    for (i = 0; i < 400 && fsd_count(e.srv) == 0; i++)
        pump(&e, 1);
    T_ASSERT(tc_none(&e, &p, "$ER")); /* reads what has come, and leaves it there */
    for (i = 0; i + 1 < p.n; i++) {
        if (p.in[i] != '\r' || p.in[i + 1] != '\n')
            continue;
        if (i - start >= plen && memcmp(p.in + start, pre, plen) == 0 && n + (i - start - plen) + 2u < sizeof got) {
            memcpy(got + n, p.in + start + plen, i - start - plen);
            n += i - start - plen;
            got[n++] = '|';
        }
        start = i + 2;
    }
    got[n] = '\0';
    T_EQ_STR(got, want);
    tc_close(&p);
    env_stop(&e);
}

static void motd_blank_lines(void)
{
    T_CASE("MOTD: blank lines are not sent");
    motd_case("\nWelcome\n\n \t\n  Second line\n\n\n", "Welcome|  Second line|");
    motd_case("Welcome\r\n\r\nSecond line\r\n", "Welcome|Second line|");
    motd_case("\n \r\n\n", TE(server_fsd_greeting) "|"); /* nothing but blank lines: as if none is set */
    motd_case("", TE(server_fsd_greeting) "|");
}

void suite_fsd(void)
{
    env e;
    tclient p1, p2, a1, a2, bad;
    char line[1024];
    ev_counts evc = {0, 0, 0};
    fsd_online view;
    int n;

    if (env_start(&e) != 0) {
        T_CASE("fsd start");
        T_ASSERT(0);
        return;
    }
    fsd_subscribe(e.srv, ev_cb, &evc);

    T_CASE("pilot login + MOTD");
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Second line", NULL, 0) == 0);
    T_EQ_INT(fsd_count(e.srv), 1);
    T_EQ_INT(evc.logins, 1);

    T_CASE("bad password -> $ER 006 and close");
    tc_connect(&e, &bad);
    T_ASSERT(tc_expect(&e, &bad, "$DI", NULL, 0) == 0);
    tc_send(&e, &bad, "$IDBAD1:SERVER:de1e:Test:1:0:1000:1");
    tc_send(&e, &bad, "#APBAD1:SERVER:1000:nope:1:101:2:X");
    T_ASSERT(tc_expect(&e, &bad, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":006:") != NULL);
    T_ASSERT(tc_closed(&e, &bad));
    tc_close(&bad);

    T_CASE("suspended -> $ER 013");
    tc_connect(&e, &bad);
    T_ASSERT(tc_expect(&e, &bad, "$DI", NULL, 0) == 0);
    tc_send(&e, &bad, "$IDBAD2:SERVER:de1e:Test:1:0:1002:1");
    tc_send(&e, &bad, "#APBAD2:SERVER:1002:pw:1:101:2:X");
    T_ASSERT(tc_expect(&e, &bad, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":013:") != NULL);
    tc_close(&bad);

    T_CASE("observer requesting S1 -> $ER 011");
    tc_connect(&e, &bad);
    T_ASSERT(tc_expect(&e, &bad, "$DI", NULL, 0) == 0);
    tc_send(&e, &bad, "$IDBAD3:SERVER:de1e:Test:1:0:1001:1");
    tc_send(&e, &bad, "#AABAD3:SERVER:X:1001:pw:2:100");
    T_ASSERT(tc_expect(&e, &bad, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":011:") != NULL);
    tc_close(&bad);

    T_CASE("rev 9 accepted (vatSys LocalHost)");
    login_pilot(&e, &bad, "REV9", 1000, 9);
    T_ASSERT(tc_expect(&e, &bad, "#TMserver:REV9:Welcome", NULL, 0) == 0);
    tc_close(&bad);
    T_ASSERT(tc_expect(&e, &p1, "#DPREV9:1000", NULL, 0) == 0);

    T_CASE("callsign in use -> $ER 001");
    login_pilot(&e, &bad, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &bad, "$ERserver:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":001:") != NULL);
    tc_close(&bad);

    T_CASE("ATC login; valid-ATC query before first position answers Y");
    login_atc(&e, &a1, "EIDW_TWR", 1000, 5);
    T_ASSERT(tc_expect(&e, &a1, "#TMserver:EIDW_TWR:Welcome", NULL, 0) == 0);
    tc_send(&e, &a1, "$CQEIDW_TWR:SERVER:ATC:EIDW_TWR");
    T_ASSERT(tc_expect(&e, &a1, "$CRSERVER:EIDW_TWR:ATC:Y:EIDW_TWR", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p1, "#AAEIDW_TWR:SERVER:Test ATC:1000::5:100", NULL, 0) == 0);

    T_CASE("SERVER CAPS and IP");
    tc_send(&e, &a1, "$CQEIDW_TWR:SERVER:CAPS");
    T_ASSERT(tc_expect(&e, &a1, "$CRSERVER:EIDW_TWR:CAPS:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, "SECPOS=1") != NULL);
    tc_send(&e, &a1, "$CQEIDW_TWR:SERVER:IP");
    T_ASSERT(tc_expect(&e, &a1, "$CRSERVER:EIDW_TWR:IP:127.0.0.1", NULL, 0) == 0);

    T_CASE("positions route in range");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.42140:-6.27000:400:120:0:0");
    tc_send(&e, &a1, "%EIDW_TWR:18700:4:50:5:53.42833:-6.26250:0");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0");
    T_ASSERT(tc_expect(&e, &a1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p1, "%EIDW_TWR:18700:4:50:5:53.42833:-6.26250:0", NULL, 0) == 0);
    T_ASSERT(fsd_find(e.srv, slice_cstr("EIDW_TWR"), &view) == 0);
    T_ASSERT(strcmp(view.frequency, "118.700") == 0);
    T_EQ_INT(view.facility, 4);
    T_ASSERT(fsd_find(e.srv, slice_cstr("AAL1"), &view) == 0);
    T_EQ_INT(view.altitude, 500);
    T_ASSERT(evc.updates >= 2);

    T_CASE("a parked aircraft's #ST reaches pilots near it, not controllers");
    login_pilot(&e, &p2, "EIN3", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:EIN3:Welcome", NULL, 0) == 0);
    tc_send(&e, &p2, "@N:EIN3:1200:1:53.42500:-6.27000:300:0:0:0");
    T_ASSERT(tc_expect(&e, &p1, "@N:EIN3:1200:1:53.42500:-6.27000:300:0:0:0", NULL, 0) == 0);
    tc_send(&e, &p2, "#STEIN3:53.4250000:-6.2700000:300.00:-0.03:29360076:0.00");
    T_ASSERT(tc_expect(&e, &p1, "#STEIN3:53.4250000:-6.2700000:300.00:-0.03:29360076:0.00", NULL, 0) == 0);
    T_ASSERT(tc_none(&e, &a1, "#ST"));
    tc_send(&e, &p2, "#STEIN3:53.4250000:-6.2700000:300.00:-0.03:29360076"); /* a field short */
    T_ASSERT(tc_expect(&e, &p2, "$ERserver:EIN3:004:", NULL, 0) == 0);
    tc_close(&p2);
    T_ASSERT(tc_expect(&e, &a1, "#DPEIN3:1000", NULL, 0) == 0);

    T_CASE("far pilot does not see local traffic");
    login_pilot(&e, &p2, "DAL2", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:Welcome", NULL, 0) == 0);
    tc_send(&e, &p2, "@N:DAL2:1200:1:51.47000:-0.45000:500:120:0:0");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.44100:-6.27000:600:120:0:0");
    T_ASSERT(tc_none(&e, &p2, "@N:AAL1"));

    T_CASE("radio text on frequency reaches tuned ATC only in range");
    tc_send(&e, &p1, "#TMAAL1:@18700:hello tower");
    T_ASSERT(tc_expect(&e, &a1, "#TMAAL1:@18700:hello tower", NULL, 0) == 0);
    T_ASSERT(tc_none(&e, &p2, "#TMAAL1:@18700"));

    T_CASE("private message, unknown callsign -> $ER 007");
    tc_send(&e, &p1, "#TMAAL1:DAL2:hi there: colons kept");
    T_ASSERT(tc_expect(&e, &p2, "#TMAAL1:DAL2:hi there: colons kept", NULL, 0) == 0);
    tc_send(&e, &p1, "#TMAAL1:NOBODY:hi");
    T_ASSERT(tc_expect(&e, &p1, "$ERserver:AAL1:007:", NULL, 0) == 0);

    T_CASE("source spoofing -> $ER 005");
    tc_send(&e, &p1, "#TMDAL2:AAL1:spoof");
    T_ASSERT(tc_expect(&e, &p1, "$ERserver:AAL1:005:", NULL, 0) == 0);

    T_CASE("flight plan: no plan -> $ER 008 with param, then plan relayed");
    tc_send(&e, &a1, "$CQEIDW_TWR:SERVER:FP:AAL1");
    T_ASSERT(tc_expect(&e, &a1, "$ERserver:EIDW_TWR:008:AAL1:", NULL, 0) == 0);
    tc_send(&e, &p1, "$FPAAL1:*A:I:B738/L:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:remarks:ROUTE");
    T_ASSERT(tc_expect(&e, &a1, "$FPAAL1:*A:I:B738/L:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:remarks:ROUTE", NULL,
                       0) == 0);
    tc_send(&e, &a1, "$CQEIDW_TWR:SERVER:FP:AAL1");
    T_ASSERT(tc_expect(&e, &a1, "$FPAAL1:*A:I:B738/L", NULL, 0) == 0);

    T_CASE("handoffs between controllers; a pilot's is dropped");
    login_atc(&e, &a2, "EIDW_APP", 1000, 5);
    T_ASSERT(tc_expect(&e, &a2, "#TMserver:EIDW_APP:Welcome", NULL, 0) == 0);
    tc_send(&e, &a2, "#PCEIDW_APP:EIDW_TWR:CCP:VER"); /* open to a controller without a position */
    T_ASSERT(tc_expect(&e, &a1, "#PCEIDW_APP:EIDW_TWR:CCP:VER", NULL, 0) == 0);
    tc_send(&e, &a2, "#PCEIDW_APP:EIDW_TWR:CCP:IH:AAL1"); /* tracking an aircraft is not */
    T_ASSERT(tc_expect(&e, &a2, "$ERserver:EIDW_APP:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_error_not_allowed)) != NULL);
    tc_send(&e, &a2, "$HOEIDW_APP:EIDW_TWR:AAL1");
    T_ASSERT(tc_none(&e, &a1, "$HO"));
    T_ASSERT(tc_none(&e, &a1, "#PCEIDW_APP:EIDW_TWR:CCP:IH"));
    tc_send(&e, &a2, "%EIDW_APP:21100:5:100:5:53.42833:-6.26250:0");
    tc_send(&e, &a1, "$HOEIDW_TWR:EIDW_APP:AAL1");
    T_ASSERT(tc_expect(&e, &a2, "$HOEIDW_TWR:EIDW_APP:AAL1", NULL, 0) == 0);
    tc_send(&e, &a2, "$HAEIDW_APP:EIDW_TWR:AAL1");
    T_ASSERT(tc_expect(&e, &a1, "$HAEIDW_APP:EIDW_TWR:AAL1", NULL, 0) == 0);
    tc_send(&e, &p1, "$HOAAL1:EIDW_APP:DAL2");
    T_ASSERT(tc_none(&e, &a2, "$HOAAL1"));

    T_CASE("coordination between controllers: direct, to those in range, and never to pilots");
    tc_send(&e, &a1, "#PCEIDW_TWR:EIDW_APP:CCP:SC:AAL1:DCT");
    T_ASSERT(tc_expect(&e, &a2, "#PCEIDW_TWR:EIDW_APP:CCP:SC:AAL1:DCT", NULL, 0) == 0);
    tc_send(&e, &a1, "#PCEIDW_TWR:@94835:CCP:BC:AAL1:4321");
    T_ASSERT(tc_expect(&e, &a2, "#PCEIDW_TWR:@94835:CCP:BC:AAL1:4321", NULL, 0) == 0);
    T_ASSERT(tc_none(&e, &p1, "#PC"));
    tc_send(&e, &a2, "$CQEIDW_APP:SERVER:FP:AAL1"); /* the server remembers the code */
    T_ASSERT(tc_expect(&e, &a2, "$FPAAL1:*A:I:B738/L", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &a2, "#PCserver:EIDW_APP:CCP:BC:AAL1:4321", NULL, 0) == 0);
    tc_send(&e, &p1, "#PCAAL1:EIDW_APP:CCP:IH:DAL2");
    T_ASSERT(tc_none(&e, &a2, "#PCAAL1"));
    tc_send(&e, &a1, "#PCEIDW_TWR::CCP:IH:AAL1");
    T_ASSERT(tc_expect(&e, &a1, "$ERserver:EIDW_TWR:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, TE(server_fsd_error_bad_recipient)) != NULL);
    tc_close(&a2);
    T_ASSERT(tc_expect(&e, &a1, "#DAEIDW_APP:1000", NULL, 0) == 0);

    T_CASE("ping SERVER -> pong");
    tc_send(&e, &p1, "$PIAAL1:SERVER:12345");
    T_ASSERT(tc_expect(&e, &p1, "$POSERVER:AAL1:12345", NULL, 0) == 0);

    T_CASE("unknown packet type -> $ER 004 but stays connected");
    tc_send(&e, &p1, "!!garbage");
    T_ASSERT(tc_expect(&e, &p1, "$ERserver:AAL1:004:", NULL, 0) == 0);

    T_CASE("control API: count, message, broadcast");
    n = 0;
    fsd_each_online(e.srv, count_cb, &n);
    T_EQ_INT(n, 3);
    T_EQ_INT(fsd_message(e.srv, slice_cstr("AAL1"), "direct note"), 0);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:direct note", NULL, 0) == 0);
    fsd_broadcast(e.srv, "maintenance soon");
    pump(&e, 3);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:maintenance soon", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &a1, "#TMserver:EIDW_TWR:maintenance soon", NULL, 0) == 0);

    T_CASE("control API: kick sends $!! with reason, delete broadcast");
    T_EQ_INT(fsd_kick(e.srv, slice_cstr("DAL2"), "behave"), 0);
    pump(&e, 3);
    T_ASSERT(tc_expect(&e, &p2, "$!!SERVER:DAL2:behave", NULL, 0) == 0);
    T_ASSERT(tc_closed(&e, &p2));
    T_EQ_INT(fsd_count(e.srv), 2);
    T_ASSERT(fsd_kick(e.srv, slice_cstr("NOBODY"), "x") != 0);

    T_CASE("control API: disconnect by CID");
    T_EQ_INT(fsd_disconnect_cid(e.srv, 1000, suspended), 2);
    pump(&e, 3);
    T_ASSERT(tc_expect(&e, &p1, "$!!SERVER:AAL1:account suspended", NULL, 0) == 0);
    T_ASSERT(tc_closed(&e, &p1));
    T_ASSERT(tc_closed(&e, &a1));
    T_EQ_INT(fsd_count(e.srv), 0);
    T_ASSERT(evc.logouts >= 3);

    tc_close(&p1);
    tc_close(&p2);
    tc_close(&a1);
    env_stop(&e);
    admin_notice_case();
    motd_blank_lines();
}

/* Broadcasts wait for the coalesced flush; anything addressed to one client
 * does not, and takes the waiting broadcasts with it, in order. */
static void raw_send(tclient *c, const char *line)
{
    sock_send(c->s, line, strlen(line));
    sock_send(c->s, "\r\n", 2);
}

/* Queue far more than the socket buffers hold for a client that is not
 * reading, then let it read: every line must arrive, once and in order.
 * Covers partial writes, the wait for the socket to drain, and the queue's
 * sent-prefix bookkeeping. */
static void backpressure(int flush_ms)
{
    enum { LINES = 30000 };
    static char rx[256 * 1024];
    env e;
    fsd_config c;
    tclient p1;
    char text[400], want[32];
    size_t have = 0;
    int i, next = 0, rounds, bad = 0;

    env_config(&c);
    c.flush_ms = flush_ms;
    c.out_limit = 64u * 1024u * 1024u;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    pump(&e, 5);
    tc_drain(&p1);
    p1.n = 0;

    memset(text, 'x', sizeof text);
    for (i = 0; i < LINES; i++) {
        int n = snprintf(text, sizeof text, "seq %06d ", i);
        text[n] = 'x';
        text[sizeof text - 1] = '\0';
        if (fsd_message(e.srv, slice_cstr("AAL1"), text) != 0)
            bad++;
        if (i % 50 == 49)
            pump(&e, 1); /* writes until the socket is full, then queues */
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(fsd_count(e.srv), 1); /* still connected: nothing overflowed */

    for (rounds = 0; rounds < 20000 && next < LINES && !bad; rounds++) {
        long r = sock_recv(p1.s, rx + have, sizeof rx - have);
        size_t start = 0, k;
        if (r > 0)
            have += (size_t)r;
        else
            pump(&e, 1);
        for (k = 0; k + 1 < have; k++) {
            if (rx[k] != '\r' || rx[k + 1] != '\n')
                continue;
            snprintf(want, sizeof want, "#TMserver:AAL1:seq %06d x", next);
            if (k - start != 15 + sizeof text - 1 || memcmp(rx + start, want, strlen(want)) != 0)
                bad++;
            next++;
            start = k + 2;
            k++;
        }
        memmove(rx, rx + start, have - start);
        have -= start;
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(next, LINES);
    T_EQ_INT((int)have, 0);
    /* And the connection is healthy afterwards. */
    tc_send(&e, &p1, "$PIAAL1:SERVER:after");
    T_ASSERT(tc_expect(&e, &p1, "$POSERVER:AAL1:after", NULL, 0) == 0);
    tc_close(&p1);
    env_stop(&e);
}

/* Read lines until `count` positions from AAL0 (altitudes 1000, 1001, ...)
 * have arrived. 0 if they came in order and, when `dp` is set, a line
 * starting with it came too (anywhere among them). */
static int read_positions(env *e, tclient *c, int count, const char *dp)
{
    int next = 0, saw_dp = dp == NULL, rounds;
    char want[96];
    for (rounds = 0; rounds < 4000 && (next < count || !saw_dp); rounds++) {
        size_t start = 0, i;
        tc_drain(c);
        for (i = 0; i + 1 < c->n; i++) {
            if (c->in[i] != '\r' || c->in[i + 1] != '\n')
                continue;
            if (dp && i - start >= strlen(dp) && memcmp(c->in + start, dp, strlen(dp)) == 0) {
                saw_dp = 1;
            } else if (i - start > 8 && memcmp(c->in + start, "@N:AAL0:", 8) == 0) {
                snprintf(want, sizeof want, "@N:AAL0:1200:1:53.42140:-6.27000:%d:", 1000 + next);
                if (next >= count || memcmp(c->in + start, want, strlen(want)) != 0)
                    return -1;
                next++;
            }
            start = i + 2;
        }
        memmove(c->in, c->in + start, c->n - start);
        c->n -= start;
        pump(e, 1);
    }
    return next == count && saw_dp ? 0 : -1;
}

/* The flush shared with write threads (every batch, not only large ones):
 * many clients get the same stream in order while one stops reading and
 * resumes, and one vanishes mid-stream and is closed, its delete reaching
 * the rest. */
static void threaded_flush(int flush_ms)
{
    enum { NP = 10, LINES = 300, SLOW = 3, DEAD = 7 };
    env e;
    fsd_config c;
    tclient p[NP];
    char cs[16], line[128];
    int i, k, order_ok = 1;

    env_config(&c);
    c.flush_ms = flush_ms;
    c.write_threads = 3;
    c.write_batch_min = 1;
    c.out_limit = 8u * 1024u * 1024u;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    sendpool_fill(e.srv->sp);
    for (i = 0; i < NP; i++) {
        snprintf(cs, sizeof cs, "AAL%d", i);
        login_pilot(&e, &p[i], cs, 1000, 101);
        T_ASSERT(tc_expect(&e, &p[i], "#TMserver:", NULL, 0) == 0);
        snprintf(line, sizeof line, "@N:%s:1200:1:53.42140:-6.27000:400:120:0:0", cs);
        tc_send(&e, &p[i], line);
    }
    pump(&e, 20);
    for (i = 0; i < NP; i++) {
        tc_drain(&p[i]);
        p[i].n = 0;
    }
    /* The dead client's socket resets; the server learns at its next write. */
    sock_abort(p[DEAD].s);
    for (k = 0; k < LINES; k++) {
        snprintf(line, sizeof line, "@N:AAL0:1200:1:53.42140:-6.27000:%d:120:0:0\r\n", 1000 + k);
        sock_send(p[0].s, line, strlen(line));
        if (k % 20 == 19)
            pump(&e, 2);
        if (k % 60 == 29) /* write threads come and go */
            fsd_server_threads_rest(e.srv);
        else if (k % 60 == 59)
            sendpool_fill(e.srv->sp);
    }
    pump(&e, 10);
    T_EQ_INT(fsd_count(e.srv), NP - 1);
    snprintf(line, sizeof line, "#DPAAL%d", DEAD);
    for (i = 1; i < NP; i++) {
        if (i != DEAD && i != SLOW && read_positions(&e, &p[i], LINES, line) != 0)
            order_ok = 0;
    }
    T_ASSERT(order_ok);
    /* The client that was not reading gets everything, in order, now. */
    T_EQ_INT(read_positions(&e, &p[SLOW], LINES, line), 0);
    for (i = 0; i < NP; i++)
        if (i != DEAD)
            tc_close(&p[i]);
    sock_close(p[DEAD].s);
    env_stop(&e);
}

/* The server starts without write threads, and they come and go by the rule
 * of net/fjpool.h (test_threads.c). */
static void write_threads_come(void)
{
    enum { N = 64 };
    static send_item it[N];
    env e;
    fsd_config c;
    fsd_stats st;
    sock_t pair[2];
    long long sent_us = 0;
    int i;
    env_config(&c);
    c.write_threads = 2;
    c.write_batch_min = 1;
    T_EQ_INT(env_start_cfg(&e, &c), 0);
    T_EQ_INT(sock_pair(pair), 0);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.write_threads, 0);
    T_EQ_INT(st.write_threads_max, 2);
    fsd_server_threads_tick(e.srv, 1000, 100);
    while (sent_us < 2 * FJ_LOOK_MS * 1000 / 10) { /* a flush that takes long */
        char sink[4096];
        long long t0;
        for (i = 0; i < N; i++) {
            memset(&it[i], 0, sizeof it[i]);
            it[i].sock = pair[0];
            it[i].p = "x";
            it[i].len = 1;
        }
        t0 = loop_now_us();
        sendpool_run(e.srv->sp, it, N);
        sent_us += loop_now_us() - t0;
        while (sock_recv(pair[1], sink, sizeof sink) > 0)
            ;
    }
    fsd_server_threads_tick(e.srv, 1000 + FJ_LOOK_MS, 100);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.write_threads, 1);
    fsd_server_threads_rest(e.srv);
    fsd_get_stats(e.srv, &st);
    T_EQ_INT(st.write_threads, 0);
    sock_close(pair[0]);
    sock_close(pair[1]);
    env_stop(&e);
}

/* A client whose queue overflows while others share its batch is dropped;
 * the others keep their streams. */
static void threaded_overflow(void)
{
    enum { NP = 6, LINES = 200000 };
    env e;
    fsd_config c;
    tclient p[NP];
    char cs[16], line[160];
    int i, k, ok = 1;

    env_config(&c);
    c.write_threads = 2;
    c.write_batch_min = 1;
    c.out_limit = 16u * 1024u;
    c.in_rate = 0; /* the sender is not the one under test */
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    sendpool_fill(e.srv->sp);
    for (i = 0; i < NP; i++) {
        snprintf(cs, sizeof cs, "DAL%d", i);
        login_pilot(&e, &p[i], cs, 1000, 101);
        T_ASSERT(tc_expect(&e, &p[i], "#TMserver:", NULL, 0) == 0);
        snprintf(line, sizeof line, "@N:%s:1200:1:40.00000:-74.00000:400:120:0:0", cs);
        tc_send(&e, &p[i], line);
    }
    pump(&e, 20);
    for (i = 0; i < NP; i++) {
        tc_drain(&p[i]);
        p[i].n = 0;
    }
    /* p[1] never reads again; the rest read as they go. */
    /* Until the socket buffers and then the queue are full. */
    for (k = 0; k < LINES && fsd_count(e.srv) == NP; k++) {
        snprintf(line, sizeof line, "@N:DAL0:1200:1:40.00000:-74.00000:%d:120:0:0\r\n", 10000 + k);
        sock_send(p[0].s, line, strlen(line));
        if (k % 10 == 9) {
            pump(&e, 1);
            for (i = 2; i < NP; i++) {
                tc_drain(&p[i]);
                p[i].n = 0; /* order is threaded_flush's job; keep up */
            }
        }
    }
    T_EQ_INT(fsd_count(e.srv), NP - 1);
    /* Its socket buffers may hold megabytes (Linux autotunes them): read
     * through to the end of the stream. */
    {
        static char sink[64 * 1024];
        long r = 1;
        for (k = 0; k < 20000 && r != 0 && r != -2; k++) {
            r = sock_recv(p[1].s, sink, sizeof sink);
            if (r == -1)
                pump(&e, 1);
        }
        T_ASSERT(r == 0 || r == -2);
    }
    for (i = 2; i < NP; i++) {
        if (tc_expect(&e, &p[i], "#DPDAL1", NULL, 0) != 0)
            ok = 0;
    }
    T_ASSERT(ok);
    for (i = 0; i < NP; i++)
        tc_close(&p[i]);
    env_stop(&e);
}

/* Pump until `prefix` arrives at c; the milliseconds that took, or -1. */
static long long arrival_ms(env *e, tclient *c, const char *prefix, long long since)
{
    if (tc_expect(e, c, prefix, NULL, 0) != 0)
        return -1;
    return loop_now_ms() - since;
}

/* Leading-edge flush: a client that has had nothing written for a whole
 * interval gets the next broadcast at the end of the pass; what follows
 * within the interval waits for it. Bounds are loose (sanitizer builds are
 * slow): "at once" is well under the interval, "waits" well over a pass. */
static void leading_edge(void)
{
    enum { FLUSH = 400 };
    env e;
    fsd_config c;
    tclient p1, p2;
    long long t, took;
    unsigned long long lead0;
    fsd_stats st;
    int i;

    T_CASE("flush: after a quiet spell the first broadcast goes at once");
    env_config(&c);
    c.flush_ms = FLUSH;
    c.flush_leading = 1;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    login_pilot(&e, &p2, "DAL2", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:Welcome", NULL, 0) == 0);
    tc_send(&e, &p2, "@N:DAL2:1200:1:53.42140:-6.27000:400:120:0:0");
    t = loop_now_ms();
    while (loop_now_ms() - t < FLUSH + 100) /* a whole interval with nothing for DAL2 */
        pump(&e, 1);
    fsd_get_stats(e.srv, &st);
    lead0 = st.lead_writes;
    t = loop_now_ms();
    raw_send(&p1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0");
    took = arrival_ms(&e, &p2, "@N:AAL1:1200:1:53.44000", t);
    T_ASSERT(took >= 0 && took < FLUSH / 2);
    T_EQ_INT(fsd_server_wait_ms(e.srv, 250), 250); /* nothing held */
    fsd_get_stats(e.srv, &st);
    T_ASSERT(st.lead_writes > lead0); /* counted for /metrics */

    T_CASE("flush: what follows within the interval waits for it, in order");
    t = loop_now_ms();
    raw_send(&p1, "@N:AAL1:1200:1:53.45000:-6.27000:500:120:0:0");
    raw_send(&p1, "@N:AAL1:1200:1:53.46000:-6.27000:500:120:0:0");
    for (i = 0; i < 100 && fsd_server_wait_ms(e.srv, 250) == 250; i++)
        pump(&e, 1);
    T_ASSERT(fsd_server_wait_ms(e.srv, 250) <= FLUSH);
    T_ASSERT(tc_none(&e, &p2, "@N:AAL1"));
    took = arrival_ms(&e, &p2, "@N:AAL1:1200:1:53.45000", t);
    T_ASSERT(took >= FLUSH / 2);
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.46000", NULL, 0) == 0);

    T_CASE("flush: a direct line still goes at once while broadcasts wait");
    raw_send(&p1, "@N:AAL1:1200:1:53.47000:-6.27000:500:120:0:0");
    pump(&e, 2);
    tc_send(&e, &p1, "#TMAAL1:DAL2:hello");
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.47000", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p2, "#TMAAL1:DAL2:hello", NULL, 0) == 0);

    T_CASE("flush: the next quiet spell makes the next broadcast lead again");
    t = loop_now_ms();
    while (loop_now_ms() - t < FLUSH + 100)
        pump(&e, 1);
    t = loop_now_ms();
    raw_send(&p1, "@N:AAL1:1200:1:53.48000:-6.27000:500:120:0:0");
    took = arrival_ms(&e, &p2, "@N:AAL1:1200:1:53.48000", t);
    T_ASSERT(took >= 0 && took < FLUSH / 2);
    tc_close(&p1);
    tc_close(&p2);
    env_stop(&e);

    T_CASE("flush: without leading, the first broadcast waits too");
    env_config(&c);
    c.flush_ms = FLUSH;
    c.flush_leading = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    login_pilot(&e, &p2, "DAL2", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:Welcome", NULL, 0) == 0);
    tc_send(&e, &p2, "@N:DAL2:1200:1:53.42140:-6.27000:400:120:0:0");
    t = loop_now_ms();
    while (loop_now_ms() - t < FLUSH + 100)
        pump(&e, 1);
    t = loop_now_ms();
    raw_send(&p1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0");
    took = arrival_ms(&e, &p2, "@N:AAL1:1200:1:53.44000", t);
    T_ASSERT(took >= FLUSH / 2);
    tc_close(&p1);
    tc_close(&p2);
    env_stop(&e);
}

void suite_fsd_flush(void)
{
    env e;
    fsd_config c;
    tclient p1, p2;
    int i;

    T_CASE("flush: a client that stops reading, then resumes, misses nothing");
    backpressure(0);
    T_CASE("flush: the same with coalesced writes");
    backpressure(10);
    T_CASE("flush: write threads keep order, survive a stalled and a dead client");
    threaded_flush(0);
    T_CASE("flush: the same with coalesced writes");
    threaded_flush(10);
    T_CASE("flush: write threads drop a client that overflows, others carry on");
    threaded_overflow();
    T_CASE("flush: write threads come when the loop is busy with sending");
    write_threads_come();

    T_CASE("flush: a relayed position is held until the interval ends");
    env_config(&c);
    c.flush_ms = 60000; /* never, within this test */
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    login_pilot(&e, &p2, "DAL2", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:Welcome", NULL, 0) == 0);
    T_EQ_INT(fsd_server_wait_ms(e.srv, 250) <= 250, 1);
    tc_send(&e, &p2, "@N:DAL2:1200:1:53.42140:-6.27000:400:120:0:0");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.42140:-6.27000:400:120:0:0");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0");
    T_ASSERT(tc_none(&e, &p2, "@N:AAL1"));

    T_CASE("flush: a direct reply is written at once");
    tc_send(&e, &p1, "$PIAAL1:SERVER:abc");
    T_ASSERT(tc_expect(&e, &p1, "$POSERVER:AAL1:abc", NULL, 0) == 0);
    T_ASSERT(tc_none(&e, &p2, "@N:AAL1"));

    T_CASE("flush: a direct line carries the held broadcasts, in order");
    tc_send(&e, &p1, "#TMAAL1:DAL2:hello");
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.42140", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.44000", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &p2, "#TMAAL1:DAL2:hello", NULL, 0) == 0);

    T_CASE("flush: a client that leaves with broadcasts held is freed cleanly");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.45000:-6.27000:500:120:0:0");
    tc_send(&e, &p2, "#DPDAL2:1000");
    T_ASSERT(tc_closed(&e, &p2));
    T_EQ_INT(fsd_count(e.srv), 1);
    tc_close(&p1);
    tc_close(&p2);
    env_stop(&e);

    T_CASE("flush: held broadcasts go out when the interval ends");
    env_config(&c);
    c.flush_ms = 20;
    c.flush_leading = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p1, "AAL1", 1000, 101);
    T_ASSERT(tc_expect(&e, &p1, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    login_pilot(&e, &p2, "DAL2", 1000, 101);
    T_ASSERT(tc_expect(&e, &p2, "#TMserver:DAL2:Welcome", NULL, 0) == 0);
    tc_send(&e, &p2, "@N:DAL2:1200:1:53.42140:-6.27000:400:120:0:0");
    tc_send(&e, &p1, "@N:AAL1:1200:1:53.42140:-6.27000:400:120:0:0");
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.42140", NULL, 0) == 0);
    for (i = 0; i < 20; i++) /* 100 ms: nothing is left waiting */
        pump(&e, 1);
    T_EQ_INT(fsd_server_wait_ms(e.srv, 250), 250);
    /* One pass reads the position and starts the clock: the loop must not
     * sleep past it. */
    raw_send(&p1, "@N:AAL1:1200:1:53.44000:-6.27000:500:120:0:0");
    for (i = 0; i < 100 && fsd_server_wait_ms(e.srv, 250) == 250; i++)
        pump(&e, 1);
    T_ASSERT(fsd_server_wait_ms(e.srv, 250) <= 20);
    T_ASSERT(tc_expect(&e, &p2, "@N:AAL1:1200:1:53.44000", NULL, 0) == 0);
    tc_close(&p1);
    tc_close(&p2);
    env_stop(&e);

    leading_edge();
}
