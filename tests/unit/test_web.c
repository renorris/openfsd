/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Whole-process tests: FSD + HTTP + web + SQLite in one loop, driven over
 * real sockets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/plans.h"
#include "fsd/control.h"
#include "app/settings.h"
#include "core/json.h"
#include "crypto/noise.h"
#include "store/store.h"
#include "fsd/server.h"
#include "harness.h"
#include "http/http.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"
#include "store_env.h"
#include "suites.h"
#include "text/server.h"
#include "text/web.h"
#include "v2srv/v2srv.h"
#include "web/internal.h"
#include "web/web.h"

typedef struct {
    loop *l;
    workers *w;
    store *d;
    tstore ts; /* SQLite, or PostgreSQL when OPENFSD_TEST_PG is set (PG=1 builds) */
    settings *s;
    auth a;
    app_plans ap;
    fsd_server *fsd;
    web *wb;
    http_server *http;
    int http_port, fsd_port;
    v2srv *v2;
    airports *apts;
} stack;

static int with_v2; /* the next stack_start has a v2 server too */
static const airports_config *with_airports; /* and X-Plane's airports, set like this */

/* Is this in a page: before, the text as HTML, after? */
static int page_says(const char *page, const char *before, const char *text, const char *after)
{
    buf b;
    int found;
    buf_init(&b, 4096);
    buf_puts(&b, before);
    html_put(&b, text);
    buf_puts(&b, after);
    buf_putc(&b, '\0');
    found = !b.err && strstr(page, b.p) != NULL;
    buf_free(&b);
    return found;
}

/* Is this the "err" of an API answer? */
static int api_says(const char *answer, const char *text)
{
    buf b;
    int found;
    buf_init(&b, 4096);
    buf_puts(&b, "\"err\":");
    json_put_string(&b, text);
    buf_puts(&b, ",");
    buf_putc(&b, '\0');
    found = !b.err && strstr(answer, b.p) != NULL;
    buf_free(&b);
    return found;
}

static void pump(stack *st, int rounds)
{
    int i;
    for (i = 0; i < rounds; i++) {
        loop_run_once(st->l, 5);
        airports_threads_tick(st->apts, loop_now_ms());
        fsd_server_flush(st->fsd);
        http_flush(st->http);
    }
}

static int stack_start(stack *st)
{
    fsd_config fc;
    http_config hc;
    web_deps deps;
    store_user u;
    memset(st, 0, sizeof *st);
    memset(&deps, 0, sizeof deps);
    st->d = tstore_open(&st->ts, tstore_backends() - 1);
    st->s = st->d ? settings_load(st->d) : NULL;
    if (!st->s)
        return -1;
    st->a.d = st->d;
    st->a.s = st->s;
    memset(&u, 0, sizeof u);
    u.cid = 1;
    u.network_rating = 12;
    if (auth_hash_password(slice_cstr("adminpass"), u.password_hash) != 0 || store_user_create(st->d, &u) != 0)
        return -1;
    memset(&u, 0, sizeof u);
    u.cid = 2;
    u.network_rating = 1;
    if (auth_hash_password(slice_cstr("pilotpass"), u.password_hash) != 0 || store_user_create(st->d, &u) != 0)
        return -1;
    st->l = loop_new();
    st->w = workers_start(st->l, 2);
    fsd_config_defaults(&fc);
    fc.listen_addrs[0] = "127.0.0.1:0";
    fc.n_listen = 1;
    fc.server_version = "test";
    fc.auth = auth_fsd_callback;
    fc.auth_ctx = &st->a;
    st->ap.d = st->d;
    st->ap.relink_s = 86400;
    app_fsd_plans(&st->ap, &fc.plans);
    st->fsd = fsd_server_start(&fc, st->l, st->w, &st->fsd_port);
    if (!st->fsd)
        return -1;
    memset(&deps, 0, sizeof deps); /* trusted_proxy and any later fields: NULL */
    deps.l = st->l;
    deps.w = st->w;
    deps.fsd = st->fsd;
    deps.d = st->d;
    deps.s = st->s;
    deps.a = &st->a;
    deps.version = "test";
    deps.trusted_proxy = "127.0.0.1"; /* lets tests pose as many clients via X-Forwarded-For */
    deps.fp_relink_s = 86400;
    if (with_v2) {
        v2srv_config vc;
        uint8_t priv[32];
        memset(priv, 7, sizeof priv);
        v2srv_config_defaults(&vc);
        vc.listen = "127.0.0.1:0";
        vc.join_host = "fly.example.net";
        noise_keypair_from_private(&vc.key, priv);
        vc.db = st->d;
        vc.build_threads = 1;
        vc.hs_threads = 0;
        deps.v2 = st->v2 = v2srv_start(&vc, st->l, NULL, NULL);
    }
    if (with_airports != NULL)
        deps.airports = st->apts = airports_new(st->l, st->w, st->d, with_airports);
    st->wb = web_new(&deps);
    http_config_defaults(&hc);
    hc.listen_addr = "127.0.0.1:0";
    hc.max_body = 64 * 1024;
    hc.handler = web_handle;
    hc.ctx = st->wb;
    st->http = http_start(&hc, st->l, &st->http_port);
    return st->http ? 0 : -1;
}

static void stack_stop(stack *st)
{
    http_stop(st->http);
    airports_stop(st->apts);
    workers_stop(st->w);
    web_free(st->wb);
    airports_free(st->apts);
    if (st->v2 != NULL)
        v2srv_stop(st->v2);
    fsd_server_stop(st->fsd);
    loop_free(st->l);
    settings_free(st->s);
    tstore_close(&st->ts);
}

/* Send raw bytes, read until the server closes or `want` bytes arrive or
 * a full response with Content-Length is in. Returns the response in out. */
static size_t raw_http(stack *st, const char *req, size_t req_len, char *out, size_t cap)
{
    sock_t c = sock_connect_loopback(st->http_port);
    size_t n = 0;
    int round;
    sock_set_nonblocking(c);
    sock_send(c, req, req_len);
    for (round = 0; round < 1500 && n < cap - 1; round++) {
        long r;
        pump(st, 1);
        r = sock_recv(c, out + n, cap - 1 - n);
        if (r == 0 || r == -2)
            break;
        if (r > 0) {
            char *hdr_end, *cl;
            n += (size_t)r;
            out[n] = '\0';
            hdr_end = strstr(out, "\r\n\r\n");
            cl = strstr(out, "Content-Length: ");
            if (hdr_end && cl && cl < hdr_end && strstr(out, "Connection: keep-alive")) {
                long len = strtol(cl + 16, NULL, 10);
                if ((size_t)(hdr_end + 4 - out) + (size_t)len <= n && !strstr(req, "PIPELINE"))
                    break;
            }
        }
    }
    out[n] = '\0';
    sock_close(c);
    return n;
}

static size_t req(stack *st, const char *method, const char *path, const char *headers, const char *body, char *out,
                  size_t cap)
{
    char rq[8192];
    int len = snprintf(rq, sizeof rq, "%s %s HTTP/1.1\r\nHost: test\r\nConnection: close\r\n%sContent-Length: %u\r\n\r\n%s",
                       method, path, headers ? headers : "", (unsigned)(body ? strlen(body) : 0), body ? body : "");
    return raw_http(st, rq, (size_t)len, out, cap);
}

static int status_of(const char *resp)
{
    return (int)strtol(resp + 9, NULL, 10);
}

/* Extract "key":"value" from a JSON response into out. */
static int json_field(const char *resp, const char *key, char *out, size_t cap)
{
    char pat[64];
    const char *p, *e;
    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    p = strstr(resp, pat);
    if (!p)
        return -1;
    p += strlen(pat);
    e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= cap)
        return -1;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = '\0';
    return 0;
}

/* Count occurrences of pat across a stream fed in chunks. */
typedef struct {
    char carry[32];
    size_t carry_n;
    long count;
} stream_counter;

static void count_feed(stream_counter *sc, const char *pat, const char *p, size_t n)
{
    static char win[65536 + 32];
    size_t pl = strlen(pat), i, w;
    memcpy(win, sc->carry, sc->carry_n);
    memcpy(win + sc->carry_n, p, n);
    w = sc->carry_n + n;
    for (i = 0; i + pl <= w; i++)
        if (memcmp(win + i, pat, pl) == 0)
            sc->count++;
    sc->carry_n = w < pl - 1 ? w : pl - 1;
    memcpy(sc->carry, win + w - sc->carry_n, sc->carry_n);
}

/* Log an FSD client in (lines: $ID + #AP/#AA) and wait until it is online. */
static sock_t fsd_login(stack *st, const char *lines)
{
    char tmp[4096];
    size_t before = fsd_count(st->fsd);
    int round;
    sock_t c = sock_connect_loopback(st->fsd_port);
    sock_set_nonblocking(c);
    pump(st, 3);
    while (sock_recv(c, tmp, sizeof tmp) > 0)
        ;
    sock_send(c, lines, strlen(lines));
    for (round = 0; round < 2000 && fsd_count(st->fsd) == before; round++) {
        pump(st, 1);
        while (sock_recv(c, tmp, sizeof tmp) > 0)
            ;
    }
    return c;
}

static void fsd_send(stack *st, sock_t c, const char *lines)
{
    char tmp[4096];
    int round;
    sock_send(c, lines, strlen(lines));
    for (round = 0; round < 20; round++) {
        pump(st, 1);
        while (sock_recv(c, tmp, sizeof tmp) > 0)
            ;
    }
}

/* The CSRF token from a rendered form. */
static int csrf_of(const char *resp, char out[65])
{
    const char *p = strstr(resp, "name=\"csrf\" value=\"");
    if (!p)
        return -1;
    p += strlen("name=\"csrf\" value=\"");
    if (strlen(p) < 64)
        return -1;
    memcpy(out, p, 64);
    out[64] = '\0';
    return 0;
}

/* Pump until /api/v1/online's cache (1 s) has expired. */
static void settle(stack *st)
{
    long long until = loop_now_ms() + 1100;
    while (loop_now_ms() < until)
        pump(st, 1);
}

/* Open /api/v1/live and read until the first snapshot is in. */
static sock_t live_open(stack *st, char *out, size_t cap)
{
    sock_t c = sock_connect_loopback(st->http_port);
    size_t n = 0;
    int round;
    const char *rq = "GET /api/v1/live HTTP/1.1\r\nHost: t\r\n\r\n";
    out[0] = '\0';
    sock_set_nonblocking(c);
    sock_send(c, rq, strlen(rq));
    for (round = 0; round < 400 && n < cap - 1; round++) {
        long r;
        pump(st, 1);
        r = sock_recv(c, out + n, cap - 1 - n);
        if (r > 0) {
            n += (size_t)r;
            out[n] = '\0';
            if (strstr(out, "event: snapshot\ndata: {") && strstr(strstr(out, "event: snapshot"), "\n\n"))
                break;
        }
    }
    return c;
}

/* Body of an HTTP response, and whether it parses as JSON. */
static int body_is_valid_json(const char *resp)
{
    static json_tok t[4096];
    const char *b = strstr(resp, "\r\n\r\n");
    return b && json_parse(slice_cstr(b + 4), t, 4096) > 0;
}

static int api_login(stack *st, int cid, const char *pw, char *access, char *refresh, size_t cap)
{
    static char resp[16384];
    static int n_logins;
    char body[160], h[128];
    /* Each login from its own forwarded address, so the per-address password
     * budget that other cases test is left alone. */
    snprintf(h, sizeof h, "Content-Type: application/json\r\nX-Forwarded-For: 198.18.%d.%d\r\n", n_logins / 250,
             n_logins % 250 + 1);
    n_logins++;
    snprintf(body, sizeof body, "{\"cid\":%d,\"password\":\"%s\"}", cid, pw);
    req(st, "POST", "/api/v1/auth/login", h, body, resp, sizeof resp);
    if (status_of(resp) != 200 || json_field(resp, "access_token", access, cap) != 0)
        return -1;
    return refresh ? json_field(resp, "refresh_token", refresh, cap) : 0;
}

/* Sign in with the form: "ofsd_session=..." for a Cookie header. */
static int page_login(stack *st, int cid, const char *pw, char *cookie, size_t cap)
{
    static char resp[65536];
    char body[160];
    const char *p;
    size_t n;
    snprintf(body, sizeof body, "cid=%d&password=%s", cid, pw);
    req(st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\nX-Forwarded-For: 198.19.0.1\r\n", body, resp, sizeof resp);
    p = strstr(resp, "Set-Cookie: " SESSION_COOKIE "=");
    if (p == NULL)
        return -1;
    p += 12;
    n = strcspn(p, ";\r\n");
    if (n >= cap)
        return -1;
    memcpy(cookie, p, n);
    cookie[n] = '\0';
    return 0;
}

/* The section "Airports for the sweatbox" of the settings, and /api/v1/airports (app/airports.h; test_airports.c has the rest). */
static void airports_pages(void)
{
    static const char path[] = "/settings/airports";
    static char resp[262144];
    airports_config c;
    stack st;
    char sid[160], hdr[2400], other[2800], body[400], csrf[65], admin[2048], v[96];
    store_audit log[4];
    int n = 0;

    memset(&c, 0, sizeof c);
    c.mode = AIRPORTS_ASK;
    c.dir = "build/test-web-airports";
    c.curl = ""; /* nothing is ever fetched here */
    with_airports = &c;
    if (stack_start(&st) != 0 || st.apts == NULL) {
        T_ASSERT(0);
        return;
    }
    T_CASE("airports: the settings ask, with the licence to read, and nothing is accepted before somebody does");
    T_ASSERT(page_login(&st, 1, "adminpass", sid, sizeof sid) == 0);
    snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
    req(&st, "GET", "/settings", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(page_says(resp, "<h2>", T(web_airports_title), "</h2>"));
    T_ASSERT(page_says(resp, "<button>", T(web_airports_accept), "</button>"));
    T_ASSERT(strstr(resp, "GNU GENERAL PUBLIC LICENSE") != NULL && strstr(resp, "END OF TERMS AND CONDITIONS") != NULL);
    T_ASSERT(strstr(resp, "checked") == NULL);
    T_ASSERT(csrf_of(resp, csrf) == 0);
    req(&st, "GET", "/licences/gpl-2.0.txt", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "Content-Type: text/plain") != NULL && strstr(resp, airports_licence().p) != NULL);

    T_CASE("airports: only an administrator, from our own form, for this licence");
    req(&st, "POST", path, "Content-Type: application/x-www-form-urlencoded\r\n", "action=accept&licence=GPL-2.0", resp, sizeof resp);
    T_ASSERT(status_of(resp) == 303 || status_of(resp) == 302);
    req(&st, "POST", path, hdr, "action=accept&licence=GPL-2.0", resp, sizeof resp); /* no csrf */
    snprintf(body, sizeof body, "csrf=%s&action=accept&licence=GPL-2.0", csrf);
    snprintf(other, sizeof other, "%sOrigin: https://evil.example\r\n", hdr);
    req(&st, "POST", path, other, body, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);
    snprintf(body, sizeof body, "csrf=%s&action=accept&licence=GPL-3.0", csrf);
    req(&st, "POST", path, hdr, body, resp, sizeof resp);
    snprintf(body, sizeof body, "csrf=%s&action=accept", csrf);
    req(&st, "POST", path, hdr, body, resp, sizeof resp);
    snprintf(body, sizeof body, "csrf=%s&action=delete", csrf);
    req(&st, "POST", path, hdr, body, resp, sizeof resp);
    T_ASSERT(strstr(resp, "msg=airports_confirm") != NULL);
    {
        char pilot[160], ph[400], pc[65];
        T_ASSERT(page_login(&st, 2, "pilotpass", pilot, sizeof pilot) == 0);
        snprintf(ph, sizeof ph, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", pilot);
        req(&st, "GET", path, ph, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        req(&st, "GET", "/account", ph, NULL, resp, sizeof resp);
        T_ASSERT(csrf_of(resp, pc) == 0);
        snprintf(body, sizeof body, "csrf=%s&action=accept&licence=GPL-2.0", pc);
        req(&st, "POST", path, ph, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
    }
    T_ASSERT(store_config_get(st.d, AIRPORTS_KEY, v, sizeof v) != 0);

    T_CASE("airports: accepted, with who and when; what is wrong is said, and there is a way back");
    snprintf(body, sizeof body, "csrf=%s&action=accept&licence=GPL-2.0", csrf);
    req(&st, "POST", path, hdr, body, resp, sizeof resp);
    T_ASSERT(strstr(resp, "Location: /settings/airports?msg=airports_accepted") != NULL);
    T_ASSERT(store_config_get(st.d, AIRPORTS_KEY, v, sizeof v) == 0 && strncmp(v, "gpl-2.0 accepted 1 ", 19) == 0);
    T_ASSERT(store_audit_list(st.d, 0, log, 4, &n) == 0 && n == 1 && log[0].actor_cid == 1);
    pump(&st, 40);
    req(&st, "GET", path, hdr, NULL, resp, sizeof resp);
    T_ASSERT(page_says(resp, "<strong class=\"stale\">", T(web_airports_failed), "</strong>"));
    T_ASSERT(page_says(resp, "", T(server_airports_why_no_curl), ""));
    T_ASSERT(page_says(resp, "<button>", T(web_airports_try_again), "</button>"));
    T_ASSERT(strstr(resp, "http-equiv=\"refresh\"") == NULL);
    T_ASSERT(csrf_of(resp, csrf) == 0);
    snprintf(body, sizeof body, "csrf=%s&action=delete&confirm=yes", csrf);
    req(&st, "POST", path, hdr, body, resp, sizeof resp);
    T_ASSERT(strstr(resp, "msg=airports_deleted") != NULL);
    T_ASSERT(store_config_get(st.d, AIRPORTS_KEY, v, sizeof v) == 0 && strncmp(v, "gpl-2.0 withdrawn 1 ", 20) == 0);
    req(&st, "GET", path, hdr, NULL, resp, sizeof resp);
    T_ASSERT(page_says(resp, "<button>", T(web_airports_accept), "</button>"));

    T_CASE("airports: the HTTP API");
    T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
    req(&st, "GET", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(body_is_valid_json(resp) && strstr(resp, "\"state\":\"off\"") != NULL && strstr(resp, "\"accepted\":false") != NULL);
    req(&st, "POST", "/api/v1/airports/accept", hdr, "{}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);
    T_ASSERT(api_says(resp, T(web_api_airports_licence)));
    req(&st, "POST", "/api/v1/airports/accept", hdr, "{\"licence\":\"GPL-2.0\"}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"state\":\"coming\"") != NULL && strstr(resp, "\"accepted\":true,\"by_setting\":false,\"cid\":1") != NULL);
    pump(&st, 40);
    req(&st, "GET", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "\"state\":\"failed\"") != NULL && strstr(resp, "\"problem\":\"") != NULL);
    req(&st, "DELETE", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_ASSERT(status_of(resp) == 200 && strstr(resp, "\"state\":\"off\"") != NULL);
    stack_stop(&st);

    T_CASE("airports: accepted by the server's settings, with a file of its own: nothing to click");
    c.mode = AIRPORTS_ACCEPTED;
    c.file = "tests/fixtures/sweatbox/made-up.airports.bin";
    if (stack_start(&st) != 0)
        T_ASSERT(0);
    T_ASSERT(page_login(&st, 1, "adminpass", sid, sizeof sid) == 0);
    snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
    pump(&st, 5);
    req(&st, "GET", path, hdr, NULL, resp, sizeof resp);
    T_ASSERT(page_says(resp, "", T(web_airports_by_setting), "") && page_says(resp, "", T(web_airports_own_file), ""));
    T_ASSERT(strstr(resp, "Airports that do not exist") != NULL && strstr(resp, "action=\"/settings/airports\"") == NULL);
    T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
    req(&st, "DELETE", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 409);
    req(&st, "POST", "/api/v1/airports/accept", hdr, "{\"licence\":\"GPL-2.0\"}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 409);
    req(&st, "GET", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "\"state\":\"ready\"") != NULL && strstr(resp, "\"airports\":4,") != NULL &&
             strstr(resp, "\"by_setting\":true,\"cid\":null") != NULL);
    stack_stop(&st);

    T_CASE("airports: a server without a sweatbox has no such section");
    with_airports = NULL;
    if (stack_start(&st) != 0)
        T_ASSERT(0);
    T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
    req(&st, "GET", "/api/v1/airports", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 404);
    stack_stop(&st);
}

static int ping_ok(void *ctx)
{
    (void)ctx;
    return 0;
}

/* /healthz, /readyz and /metrics: unauthenticated except /metrics, which is
 * loopback-only unless a token is configured. */
static void ops_endpoints(void)
{
    stack st;
    static char resp[262144];
    health_config hc;
    health *h;
    int i;
    if (stack_start(&st) != 0) {
        T_CASE("ops stack start");
        T_ASSERT(0);
        return;
    }
    T_CASE("ops: healthz and readyz without a health monitor");
    req(&st, "GET", "/healthz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "{\"status\":\"ok\"") != NULL);
    req(&st, "GET", "/readyz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"ready\":true") != NULL);
    T_ASSERT(strstr(resp, "Cache-Control: no-store") != NULL);
    req(&st, "POST", "/readyz", NULL, "", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 404);

    T_CASE("ops: readyz follows the health monitor");
    health_config_defaults(&hc);
    hc.store_ping = ping_ok;
    h = health_new(&hc, st.w);
    T_ASSERT(h != NULL);
    st.wb->dep.health = h;
    for (i = 0; i < 200; i++) {
        health_report r;
        health_check(h, loop_now_ms(), TEXT_ENGLISH, &r);
        if (r.ready)
            break;
        pump(&st, 1);
    }
    req(&st, "GET", "/readyz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"store_ms\":") != NULL && strstr(resp, "\"store_ms\":null") == NULL);
    health_set_draining(h, 1);
    req(&st, "GET", "/readyz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 503);
    T_ASSERT(strstr(resp, "\"status\":\"draining\"") != NULL);
    {
        char want[300];
        snprintf(want, sizeof want, "\"reasons\":[\"%s\"]", TL(TEXT_ENGLISH, server_health_draining));
        T_ASSERT(strstr(resp, want) != NULL);
    }
    req(&st, "HEAD", "/readyz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 503);
    T_ASSERT(strstr(resp, "\r\n\r\n")[4] == '\0');
    req(&st, "GET", "/healthz", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200); /* alive while draining */
    health_set_draining(h, 0);

    T_CASE("ops: metrics from loopback");
    req(&st, "GET", "/metrics", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "Content-Type: text/plain; version=0.0.4") != NULL);
    T_ASSERT(strstr(resp, "# TYPE openfsd_loop_lag_seconds histogram\n") != NULL);
    T_ASSERT(strstr(resp, "openfsd_fsd_connections 0\n") != NULL);
    T_ASSERT(strstr(resp, "openfsd_fsd_login_failures_total{reason=\"overloaded\"} 0\n") != NULL);
    T_ASSERT(strstr(resp, "openfsd_worker_threads 2\n") != NULL);
    T_ASSERT(strstr(resp, "openfsd_ready 1\n") != NULL);
    /* No http server registered with the web: no HTTP series. */
    T_ASSERT(strstr(resp, "openfsd_http_requests_total") == NULL);
    web_set_http(st.wb, st.http);
    req(&st, "GET", "/metrics", NULL, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "openfsd_http_requests_total{code=\"200\"} ") != NULL);
    T_ASSERT(strstr(resp, "openfsd_http_requests_total{code=\"503\"} 2\n") != NULL);

    T_CASE("ops: metrics refuse proxied and remote requests without a token");
    req(&st, "GET", "/metrics", "X-Forwarded-For: 203.0.113.9\r\n", NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);
    req(&st, "GET", "/metrics", "Forwarded: for=203.0.113.9\r\n", NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);

    T_CASE("ops: metrics with a token");
    st.wb->dep.metrics_token = "s3cret-metrics";
    req(&st, "GET", "/metrics", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 401);
    T_ASSERT(strstr(resp, "WWW-Authenticate: Bearer") != NULL);
    req(&st, "GET", "/metrics", "Authorization: Bearer s3cret-metric\r\n", NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 401);
    req(&st, "GET", "/metrics", "Authorization: Bearer s3cret-metrics\r\nX-Forwarded-For: 203.0.113.9\r\n", NULL,
        resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);

    stack_stop(&st); /* delivers a probe in flight, which points at h */
    health_free(h);
}

/* "The longest since the last scrape" is the scraper's: nobody else who looks
 * at the statistics may make it begin again. */
static void longest_times(void)
{
    static char r[262144];
    stack st;
    v2srv_stats vs;
    int i;
    T_CASE("ops: only a scrape begins the longest times again");
    with_v2 = 1;
    if (stack_start(&st) != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        with_v2 = 0;
        return;
    }
    with_v2 = 0;
    memset(&vs, 0, sizeof vs);
    for (i = 0; i < 400 && vs.tick_ms_max <= 0; i++) {
        pump(&st, 1);
        v2srv_service(st.v2);
        v2srv_get_stats(st.v2, &vs);
    }
    T_ASSERT(vs.tick_ms_max > 0);
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    v2srv_get_stats(st.v2, &vs);
    T_ASSERT(vs.tick_ms_max > 0);
    req(&st, "GET", "/metrics", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "\nopenfsd_v2_tick_max_seconds ") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_tick_max_seconds 0\n") == NULL);
    v2srv_get_stats(st.v2, &vs);
    T_ASSERT(vs.tick_ms_max == 0);
    stack_stop(&st);
}

/* /metrics/live: what /metrics says, without its comments, and every tick. */
static void live_metrics(void)
{
    static char r[262144];
    stack st;
    v2srv_stats vs;
    const char *p, *body;
    char path[64];
    uint64_t last, first, n;
    int i;
    T_CASE("ops: live metrics with every tick");
    with_v2 = 1;
    if (stack_start(&st) != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        with_v2 = 0;
        return;
    }
    with_v2 = 0;
    for (i = 0; i < 400 && v2srv_tick_last(st.v2) < 4; i++) {
        pump(&st, 1);
        v2srv_service(st.v2);
    }
    last = v2srv_tick_last(st.v2);
    T_ASSERT(last >= 4);
    req(&st, "GET", "/metrics/live", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(strstr(r, "Cache-Control: no-store") != NULL);
    body = strstr(r, "\r\n\r\n");
    T_ASSERT(body != NULL && strstr(body, "\n#") == NULL && body[4] != '#');
    T_ASSERT(strstr(r, "\nopenfsd_worker_threads 2\n") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_loop_seconds_total{part=\"wait\"} ") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_tick_period_seconds 0.03") != NULL);
    T_ASSERT(strstr(r, "\nnow_us ") != NULL);
    T_ASSERT(strstr(r, "\ntick_parts other wait receive interest snapshot send voice fsd web\n") != NULL);
    for (n = 1, p = r; (p = strstr(p, "\ntick ")) != NULL; n++) {
        p += 6;
        T_EQ_INT(strtoull(p, NULL, 10), n);
        for (i = 0; *p != '\n' && *p != '\0'; p++)
            i += *p == ' ';
        T_EQ_INT(i, 7 + LOOP_T_N);
    }
    T_ASSERT(n > last);

    T_CASE("ops: live metrics after a tick");
    snprintf(path, sizeof path, "/metrics/live?after=%llu", (unsigned long long)last - 1);
    req(&st, "GET", path, NULL, NULL, r, sizeof r);
    p = strstr(r, "\ntick ");
    T_ASSERT(p != NULL);
    first = p ? strtoull(p + 6, NULL, 10) : 0;
    T_EQ_INT(first, last);
    req(&st, "GET", "/metrics/live?after=999999999", NULL, NULL, r, sizeof r); /* of before a restart */
    T_ASSERT(strstr(r, "\ntick 1 ") != NULL);
    req(&st, "GET", "/metrics/live?after=x", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 400);

    v2srv_get_stats(st.v2, &vs); /* not a scrape: the longest times stay */
    T_ASSERT(vs.tick_ms_max > 0);
    req(&st, "GET", "/metrics", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "# TYPE openfsd_v2_tick_duration_seconds histogram\n") != NULL);

    T_CASE("ops: live metrics have the access rule of the metrics");
    req(&st, "GET", "/metrics/live", "X-Forwarded-For: 203.0.113.9\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 403);
    st.wb->dep.metrics_token = "s3cret-metrics";
    req(&st, "GET", "/metrics/live", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 401);
    T_ASSERT(strstr(r, "WWW-Authenticate: Bearer") != NULL);
    req(&st, "GET", "/metrics/live", "Authorization: Bearer s3cret-metrics\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    stack_stop(&st);
}

/* The overview offers the network's join link: as a link to click, and as
 * text (openfsdctl reads that from the page). */
static void join_button(void)
{
    static char r[262144];
    stack st;
    char want[400];
    T_CASE("web: the overview's join link");
    with_v2 = 1;
    if (stack_start(&st) != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        with_v2 = 0;
        return;
    }
    with_v2 = 0;
    T_ASSERT(req(&st, "GET", "/", NULL, NULL, r, sizeof r) > 0);
    T_ASSERT(strncmp(v2srv_join_link(st.v2), "openfsd://fly.example.net:", 26) == 0);
    snprintf(want, sizeof want, "<a class=\"button\" id=\"join\" href=\"%s\">", v2srv_join_link(st.v2));
    T_ASSERT(strstr(r, want) != NULL);
    snprintf(want, sizeof want, "id=\"join-link\">%s<", v2srv_join_link(st.v2));
    T_ASSERT(strstr(r, want) != NULL);
    stack_stop(&st);
    if (stack_start(&st) == 0) { /* no v2 server: nothing to join with */
        T_ASSERT(req(&st, "GET", "/", NULL, NULL, r, sizeof r) > 0);
        T_ASSERT(strstr(r, "id=\"join") == NULL);
        stack_stop(&st);
    }
}

void suite_web(void)
{
    stack st;
    static char resp[262144];
    char tok[2048], hdr[2300], big[20000], sid[128];
    const char *p;

    if (stack_start(&st) != 0) {
        T_CASE("web stack start");
        T_ASSERT(0);
        return;
    }

    T_CASE("public data feeds");
    req(&st, "GET", "/api/v1/data/openfsd-data.json", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"general\":{\"version\":3") != NULL);
    req(&st, "GET", "/api/v1/data/status.txt", NULL, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "json3=http://test/api/v1/data/openfsd-data.json\r\n") != NULL);
    req(&st, "HEAD", "/api/v1/data/openfsd-servers.json", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\r\n\r\n")[4] == '\0'); /* HEAD: no body */

    T_CASE("fsd-jwt checks the password (main did not)");
    req(&st, "POST", "/api/v1/fsd-jwt", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1&password=wrong",
        resp, sizeof resp);
    T_EQ_INT(status_of(resp), 401);
    req(&st, "POST", "/j", "Content-Type: application/json\r\n", "{\"cid\":\"1\",\"password\":\"adminpass\"}", resp,
        sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"success\":true") != NULL);

    T_CASE("bearer auth and rating gates");
    req(&st, "POST", "/api/v1/auth/login", "Content-Type: application/json\r\n",
        "{\"cid\":1,\"password\":\"adminpass\"}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(json_field(resp, "access_token", tok, sizeof tok) == 0);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\n", tok);
    req(&st, "GET", "/api/v1/users", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "\"total\":2") != NULL);
    req(&st, "GET", "/api/v1/users", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);
    req(&st, "GET", "/api/v1/users", "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.e30.AAAA\r\n", NULL, resp,
        sizeof resp);
    T_EQ_INT(status_of(resp), 401);
    req(&st, "POST", "/api/v1/auth/login", "Content-Type: application/json\r\n",
        "{\"cid\":2,\"password\":\"pilotpass\"}", resp, sizeof resp);
    T_ASSERT(json_field(resp, "access_token", tok, sizeof tok) == 0);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", tok);
    req(&st, "GET", "/api/v1/users", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);
    req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":2}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":1}", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);
    req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);

    T_CASE("cookie session + CSRF");
    req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1&password=adminpass", resp,
        sizeof resp);
    T_EQ_INT(status_of(resp), 303);
    p = strstr(resp, "Set-Cookie: ofsd_session=");
    T_ASSERT(p != NULL);
    if (p) {
        size_t k = 0;
        p += strlen("Set-Cookie: ");
        while (p[k] && p[k] != ';' && k < sizeof sid - 1)
            k++;
        memcpy(sid, p, k);
        sid[k] = '\0';
        T_ASSERT(strstr(resp, "HttpOnly; SameSite=Lax") != NULL);
        snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
        req(&st, "GET", "/users", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(page_says(resp, "<h1>", T(web_users_title), "</h1>"));
        req(&st, "POST", "/settings", hdr, "FSD_SERVER_IDENT=EVIL", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        T_ASSERT(strstr(resp, "Location: /login") != NULL);
        req(&st, "GET", "/api/v1/data/openfsd-servers.json", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "EVIL") == NULL);
    }

    T_CASE("XSS: user-controlled text is escaped");
    {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = 3;
        u.network_rating = 1;
        memcpy(u.password_hash, "x", 2);
        memcpy(u.first_name, "<script>alert(1)</script>", 26);
        store_user_create(st.d, &u);
        req(&st, "GET", "/users?q=script", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "<script>alert") == NULL);
        T_ASSERT(strstr(resp, "&lt;script&gt;alert(1)") != NULL);
        req(&st, "GET", "/?msg=%3Cimg%20src%3Dx%3E", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "<img src=x>") == NULL);
    }

    T_CASE("HTTP limits and malformed requests");
    req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 404);
    raw_http(&st, "GARBAGE\r\n\r\n", 11, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);
    raw_http(&st, "POST /api/v1/fsd-jwt HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 64, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 411);
    raw_http(&st, "POST /login HTTP/1.1\r\nContent-Length: 999999\r\n\r\n", 48, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 413);
    memset(big, 'a', sizeof big);
    memcpy(big, "GET / HTTP/1.1\r\nX: ", 19);
    raw_http(&st, big, sizeof big, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 431);
    raw_http(&st, "GET /api/v1/data/x HTTP/1.1\r\nContent-Length: -1\r\n\r\n", 51, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);

    T_CASE("keep-alive: two pipelined requests on one connection");
    {
        static const char two[] = "GET /api/v1/data/status.json HTTP/1.1\r\nHost: a\r\n\r\n"
                                  "GET /api/v1/data/status.json HTTP/1.1\r\nHost: b\r\nConnection: close\r\n"
                                  "X-PIPELINE: 1\r\n\r\n";
        raw_http(&st, two, sizeof two - 1, resp, sizeof resp);
    }
    p = strstr(resp, "http://a/");
    T_ASSERT(p != NULL && strstr(p, "http://b/") != NULL);

    T_CASE("live stream sends a snapshot");
    {
        sock_t c = sock_connect_loopback(st.http_port);
        size_t n = 0;
        int round;
        const char *rq = "GET /api/v1/live HTTP/1.1\r\nHost: t\r\n\r\n";
        sock_set_nonblocking(c);
        sock_send(c, rq, strlen(rq));
        for (round = 0; round < 400 && !strstr(resp, "\n\n{") && n < sizeof resp - 1; round++) {
            long r;
            pump(&st, 1);
            r = sock_recv(c, resp + n, sizeof resp - 1 - n);
            if (r > 0) {
                n += (size_t)r;
                resp[n] = '\0';
                if (strstr(resp, "event: snapshot\ndata: {"))
                    break;
            }
        }
        T_ASSERT(strstr(resp, "text/event-stream") != NULL);
        T_ASSERT(strstr(resp, "event: snapshot\ndata: {") != NULL);
        sock_close(c);
        pump(&st, 5);
        web_tick(st.wb); /* the closed subscriber must be gone, not written to */
    }

    T_CASE("security: deep pipelining neither recurses nor buffers without bound");
    {
        static const char one[] = "GET /nope HTTP/1.1\r\nHost: t\r\n\r\n";
        const size_t one_n = sizeof one - 1, n_req = 20000;
        char *all = malloc(n_req * one_n), chunk[65536];
        size_t sent = 0, i;
        stream_counter sc;
        int round;
        sock_t c = sock_connect_loopback(st.http_port);
        memset(&sc, 0, sizeof sc);
        T_ASSERT(all != NULL);
        for (i = 0; all && i < n_req; i++)
            memcpy(all + i * one_n, one, one_n);
        sock_set_nonblocking(c);
        for (round = 0; all && round < 20000 && sc.count < (long)n_req; round++) {
            long r;
            if (sent < n_req * one_n) {
                r = sock_send(c, all + sent, n_req * one_n - sent);
                if (r > 0)
                    sent += (size_t)r;
            }
            pump(&st, 1);
            while ((r = sock_recv(c, chunk, sizeof chunk)) > 0)
                count_feed(&sc, "HTTP/1.1 404", chunk, (size_t)r);
            if (r == 0 || r == -2)
                break;
        }
        T_EQ_INT((int)sc.count, (int)n_req);
        sock_close(c);
        free(all);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404); /* still alive */
    }

    T_CASE("security: live stream torn down by RST before the first write");
    {
        int k;
        for (k = 0; k < 20; k++) {
            sock_t c = sock_connect_loopback(st.http_port);
            const char *rq = "GET /api/v1/live HTTP/1.1\r\nHost: t\r\n\r\n";
            sock_send(c, rq, strlen(rq));
            sock_abort(c);
            pump(&st, 3);
        }
        web_tick(st.wb);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);
    }

    T_CASE("security: strict header parsing (smuggling)");
    raw_http(&st, "GET / HTTP/1.1\r\nHost : x\r\n\r\n", 28, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);
    raw_http(&st, "GET / HTTP/1.1\r\nTransfer-Encoding : chunked\r\n\r\n", 47, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 400);
    {
        static const char dup[] = "POST /j HTTP/1.1\r\nContent-Length: 2\r\nContent-Length: 40\r\n\r\n{}";
        raw_http(&st, dup, sizeof dup - 1, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
    }
    {
        static const char lf[] = "GET / HTTP/1.1\r\nX: a\nInjected: b\r\n\r\n";
        raw_http(&st, lf, sizeof lf - 1, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
    }

    T_CASE("security: per-IP connection cap");
    {
        sock_t cs[64];
        int k;
        for (k = 0; k < 64; k++)
            cs[k] = sock_connect_loopback(st.http_port);
        pump(&st, 5);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_ASSERT(resp[0] == '\0'); /* 65th connection refused */
        for (k = 0; k < 64; k++)
            sock_close(cs[k]);
        pump(&st, 5);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);
    }

    T_CASE("security: logout requires the CSRF token");
    snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
    req(&st, "POST", "/logout", hdr, "", resp, sizeof resp);
    T_ASSERT(strstr(resp, "Max-Age=0") == NULL); /* and the cookie is kept */
    req(&st, "GET", "/users", hdr, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200); /* session survived */

    T_CASE("security: supervisors cannot manage peers; password change revokes tokens");
    {
        store_user u;
        char admin[2048], sup[2048], sup_rf[2048], body[2300];
        int k;
        static const int sups[2] = {4, 5};
        for (k = 0; k < 2; k++) {
            memset(&u, 0, sizeof u);
            u.cid = sups[k];
            u.network_rating = 11;
            auth_hash_password(slice_cstr("suppass1"), u.password_hash);
            store_user_create(st.d, &u);
        }
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        T_ASSERT(api_login(&st, 4, "suppass1", sup, sup_rf, sizeof sup) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", sup);
        req(&st, "PATCH", "/api/v1/user/update", hdr, "{\"cid\":5,\"password\":\"takeover1\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        req(&st, "DELETE", "/api/v1/user/5", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":4}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        req(&st, "POST", "/api/v1/tokens", hdr, "{\"name\":\"ci\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 201);
        json_field(resp, "token", tok, sizeof tok);
        /* A store that takes no writes cannot say whether the token is good. */
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", tok);
        if (store_freeze_prepare(st.d) == 0) { /* SQLite */
            T_EQ_INT(store_hold(st.d), 0);
            req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":4}", resp, sizeof resp);
            T_EQ_INT(status_of(resp), 503);
            store_unhold(st.d);
        }
        req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":4}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);

        /* Admin resets 4's password: 4's JWTs and API tokens stop working. */
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        req(&st, "PATCH", "/api/v1/user/update", hdr, "{\"cid\":4,\"password\":\"newpass12\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", sup);
        req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":4}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 401);
        snprintf(body, sizeof body, "{\"refresh_token\":\"%s\"}", sup_rf);
        req(&st, "POST", "/api/v1/auth/refresh", "Content-Type: application/json\r\n", body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 401);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", tok);
        req(&st, "POST", "/api/v1/user/load", hdr, "{\"cid\":4}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 401);
    }

    T_CASE("security: supervisors cannot kick peers or administrators off FSD");
    {
        char sup[2048], admin[2048], csrf[65], body[300];
        sock_t ac = fsd_login(&st, "$IDADM2:SERVER:de1e:Test:1:0:1:1\r\n#APADM2:SERVER:1:adminpass:1:101:2:Admin\r\n");
        sock_t pc = fsd_login(&st, "$IDPIL2:SERVER:de1e:Test:1:0:1:1\r\n#APPIL2:SERVER:2:pilotpass:1:101:2:Pilot\r\n");
        T_EQ_INT((int)fsd_count(st.fsd), 2);
        T_ASSERT(api_login(&st, 5, "suppass1", sup, NULL, sizeof sup) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", sup);
        req(&st, "POST", "/api/v1/fsdconn/kickuser", hdr, "{\"callsign\":\"ADM2\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        pump(&st, 5);
        T_EQ_INT((int)fsd_count(st.fsd), 2);
        req(&st, "POST", "/api/v1/fsdconn/kickuser", hdr, "{\"callsign\":\"PIL2\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        pump(&st, 10);
        T_EQ_INT((int)fsd_count(st.fsd), 1);
        {
            /* Without a reason of the supervisor's, it hears whose doing it was. */
            char got[4096], want[400];
            long n = sock_recv(pc, got, sizeof got - 1);
            got[n > 0 ? n : 0] = '\0';
            snprintf(want, sizeof want, "$!!SERVER:PIL2:%s\r\n", T(web_disconnect_by_supervisor));
            T_ASSERT(strstr(got, want) != NULL);
        }
        /* The overview page offers no kick for ADM2, and refuses one. */
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\n", sup);
        req(&st, "GET", "/", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "name=\"callsign\" value=\"ADM2\"") == NULL);
        req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\nX-Forwarded-For: 198.18.99.1\r\n",
            "cid=5&password=suppass1", resp, sizeof resp);
        {
            const char *c = strstr(resp, "Set-Cookie: ");
            char ck[128];
            size_t k = 0;
            T_ASSERT(c != NULL);
            if (c) {
                c += 12;
                while (c[k] && c[k] != ';' && k < sizeof ck - 1)
                    k++;
                memcpy(ck, c, k);
                ck[k] = '\0';
                snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", ck);
                req(&st, "GET", "/", hdr, NULL, resp, sizeof resp);
                T_ASSERT(csrf_of(resp, csrf) == 0);
                snprintf(body, sizeof body, "csrf=%s&callsign=ADM2&reason=x", csrf);
                req(&st, "POST", "/online/kick", hdr, body, resp, sizeof resp);
                T_EQ_INT(status_of(resp), 303);
                T_ASSERT(strstr(resp, "Location: /?msg=kick_refused\r\n") != NULL);
                pump(&st, 5);
                T_EQ_INT((int)fsd_count(st.fsd), 1);
            }
        }
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        req(&st, "POST", "/api/v1/fsdconn/kickuser", hdr, "{\"callsign\":\"ADM2\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        pump(&st, 10);
        T_EQ_INT((int)fsd_count(st.fsd), 0);
        sock_close(ac);
        sock_close(pc);
    }

    T_CASE("web: assets carry a content hash and cache by it");
    {
        char url[128], path[160];
        const char *at, *end;
        req(&st, "GET", "/login", NULL, NULL, resp, sizeof resp);
        at = strstr(resp, "href=\"/static/app.css?v=");
        T_ASSERT(at != NULL);
        if (at) {
            at += 6;
            end = strchr(at, '"');
            T_ASSERT(end != NULL && (size_t)(end - at) == strlen("/static/app.css?v=") + 16);
            if (end && (size_t)(end - at) < sizeof url) {
                memcpy(url, at, (size_t)(end - at));
                url[end - at] = '\0';
                req(&st, "GET", url, NULL, NULL, resp, sizeof resp);
                T_EQ_INT(status_of(resp), 200);
                T_ASSERT(strstr(resp, "Cache-Control: public, max-age=31536000, immutable\r\n") != NULL);
                T_ASSERT(strstr(resp, "Content-Type: text/css") != NULL);
            }
        }
        /* An old or missing hash must revalidate, so a stale copy is never pinned. */
        req(&st, "GET", "/static/app.css", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "Cache-Control: no-cache\r\n") != NULL);
        snprintf(path, sizeof path, "/static/live.js?v=0000000000000000");
        req(&st, "GET", path, NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(strstr(resp, "Cache-Control: no-cache\r\n") != NULL);
        T_ASSERT(strstr(resp, "Content-Type: text/javascript") != NULL);
        req(&st, "GET", "/static/nope.js", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);
    }

    T_CASE("security: response headers (CSP, nosniff, HSTS under https)");
    {
        char admin[2048];
        req(&st, "GET", "/login", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "script-src 'self' https://unpkg.com/leaflet@1.9.4/dist/leaflet.js;") != NULL);
        /* OSM's tile servers refuse requests without a referer: send the origin. */
        T_ASSERT(strstr(resp, "Referrer-Policy: strict-origin-when-cross-origin\r\n") != NULL);
        T_ASSERT(strstr(resp, "img-src 'self' data: https://tile.openstreetmap.org ") != NULL);
        T_ASSERT(strstr(resp, "base-uri 'none'") != NULL);
        T_ASSERT(strstr(resp, "frame-ancestors 'none'") != NULL);
        T_ASSERT(strstr(resp, "Strict-Transport-Security") == NULL);
        req(&st, "GET", "/api/v1/users", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "X-Content-Type-Options: nosniff") != NULL);
        T_ASSERT(strstr(resp, "Content-Security-Policy: default-src 'none'") != NULL);
        T_ASSERT(strstr(resp, "Access-Control-Allow-Origin") == NULL);
        req(&st, "GET", "/api/v1/data/openfsd-data.json", "Origin: https://evil.example\r\n", NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "X-Content-Type-Options: nosniff") != NULL);
        T_ASSERT(strstr(resp, "Access-Control-Allow-Origin: *") != NULL);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "X-Content-Type-Options: nosniff") != NULL);
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"API_SERVER_BASE_URL\",\"value\":\"https://fsd.example\"}]}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        req(&st, "GET", "/login", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "Strict-Transport-Security: max-age=31536000") != NULL);
        req(&st, "GET", "/api/v1/data/status.json", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "\"v3\":[\"https://fsd.example/api/v1/data/openfsd-data.json\"]") != NULL);
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"API_SERVER_BASE_URL\",\"value\":\"\"}]}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
    }

    T_CASE("security: cross-site form posts (login CSRF) are refused");
    {
        static const char form[] = "Content-Type: application/x-www-form-urlencoded\r\nX-Forwarded-For: 198.18.98.1\r\n";
        char h2[400];
        snprintf(h2, sizeof h2, "%sOrigin: https://evil.example\r\n", form);
        req(&st, "POST", "/login", h2, "cid=2&password=pilotpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        T_ASSERT(strstr(resp, "Set-Cookie") == NULL);
        snprintf(h2, sizeof h2, "%sOrigin: null\r\n", form);
        req(&st, "POST", "/login", h2, "cid=2&password=pilotpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 403);
        snprintf(h2, sizeof h2, "%sOrigin: http://TEST\r\n", form); /* Host: test */
        req(&st, "POST", "/login", h2, "cid=2&password=pilotpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        snprintf(h2, sizeof h2, "%sOrigin: https://fsd.example\r\nX-Forwarded-Host: fsd.example\r\n", form);
        req(&st, "POST", "/login", h2, "cid=2&password=pilotpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        req(&st, "POST", "/login", form, "cid=2&password=pilotpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303); /* no Origin: non-browser client */
    }

    T_CASE("security: ?msg= shows only the server's own messages");
    req(&st, "GET", "/login?msg=Server%20moved%3A%20sign%20in%20at%20evil.example", NULL, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "evil.example") == NULL);
    T_ASSERT(strstr(resp, "class=\"flash") == NULL);
    req(&st, "GET", "/login?msg=signed_out", NULL, NULL, resp, sizeof resp);
    T_ASSERT(page_says(resp, "<p class=\"flash\">", T(web_flash_signed_out), "</p>"));
    req(&st, "GET", "/login?msg=form_expired", NULL, NULL, resp, sizeof resp);
    T_ASSERT(page_says(resp, "<p class=\"flash error\">", T(web_flash_form_expired), "</p>"));

    T_CASE("web: the overview has its script's texts, as data in the page's language");
    {
        static const char start[] = "<script type=\"application/json\" id=\"text\">";
        static json_tok toks[1024];
        const tx_web_live_text *t;
        const char *at, *end = NULL;
        char tag[80], text[1024];
        int n = -1;
        req(&st, "GET", "/", NULL, NULL, resp, sizeof resp);
        snprintf(tag, sizeof tag, "<!DOCTYPE html><html lang=\"%s\">", text_langs[TEXT_ENGLISH].tag);
        T_ASSERT(strstr(resp, tag) != NULL);
        at = strstr(resp, start);
        T_ASSERT(at != NULL);
        if (at != NULL) {
            at += sizeof start - 1;
            end = strchr(at, '<'); /* no text can end the element, or start a comment */
            T_ASSERT(end != NULL && strncmp(end, "</script><script src=", 21) == 0);
        }
        if (end != NULL)
            n = json_parse(slice_make(at, (size_t)(end - at)), toks, 1024);
        T_ASSERT(n > 0);
        for (t = tx_web_live; n > 0 && t->name != NULL; t++) {
            int v = json_get(toks, 0, t->name);
            T_ASSERT(v > 0 && json_string(&toks[v], text, sizeof text) == 0);
            T_EQ_STR(text, t->text[TEXT_ENGLISH]);
        }
        req(&st, "GET", "/login", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, start) == NULL);
    }

    T_CASE("web: the language: account, cookie, browser");
    {
        char own[300], form[700], csrf[65], token[2048], tag[64];
        const text_lang last = TEXT_LANGS - 1;
        const char *const other = text_langs[last].tag;
        char other_html[80], english_html[80], set[120];
        snprintf(other_html, sizeof other_html, "<html lang=\"%s\">", other);
        snprintf(english_html, sizeof english_html, "<html lang=\"%s\">", text_langs[TEXT_ENGLISH].tag);
        snprintf(set, sizeof set, "Set-Cookie: ofsd_language=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=31536000\r\n",
                 other);
        snprintf(own, sizeof own, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
        T_EQ_INT(strcmp(text_langs[TEXT_ENGLISH].tag, "en"), 0);

        /* the browser's, and nothing it says ends up on the page */
        snprintf(hdr, sizeof hdr, "Accept-Language: xx, %s;q=0.9, en;q=0.1\r\n", other);
        req(&st, "GET", "/login", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, other_html) != NULL);
        req(&st, "GET", "/login", "Accept-Language: <script>\r\n", NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, english_html) != NULL && strstr(resp, "<script>") == NULL);
        /* the menu is there when there is something to choose */
        T_EQ_INT(strstr(resp, "<details class=\"lang\">") != NULL, TEXT_LANGS > 1);

        /* the cookie's before the browser's; the form leads back to its page */
        snprintf(form, sizeof form, "language=%s&back=%%2Flogin", other);
        req(&st, "POST", "/language", "Content-Type: application/x-www-form-urlencoded\r\n", form, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        T_ASSERT(strstr(resp, "Location: /login\r\n") != NULL && strstr(resp, set) != NULL);
        snprintf(hdr, sizeof hdr, "Accept-Language: en\r\nCookie: ofsd_language=%s\r\n", other);
        req(&st, "GET", "/login", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, other_html) != NULL);
        req(&st, "GET", "/login", "Cookie: ofsd_language=\"><b>\r\n", NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, english_html) != NULL && strstr(resp, "<b>") == NULL);
        req(&st, "GET", "/api/v1/users", hdr, NULL, resp, sizeof resp); /* programs compare the API's texts */
        T_ASSERT(strstr(resp, TL(TEXT_ENGLISH, web_api_no_bearer)) != NULL);

        /* no choice again; an unknown one changes nothing; never another site */
        req(&st, "POST", "/language", "Content-Type: application/x-www-form-urlencoded\r\n",
            "language=&back=%2F%2Fevil.example", resp, sizeof resp);
        T_ASSERT(strstr(resp, "Location: /\r\n") != NULL && strstr(resp, "ofsd_language=; ") != NULL &&
                 strstr(resp, "Max-Age=0") != NULL);
        req(&st, "POST", "/language", "Content-Type: application/x-www-form-urlencoded\r\n",
            "language=xx&back=%2Flogin%0d%0aX: y", resp, sizeof resp);
        T_ASSERT(strstr(resp, "Location: /\r\n") != NULL && strstr(resp, "Set-Cookie") == NULL);

        /* the account's before both, and only with the form's token */
        snprintf(form, sizeof form, "language=%s&back=%%2Faccount", other);
        req(&st, "POST", "/language", own, form, resp, sizeof resp);
        T_ASSERT(strstr(resp, "Location: /account?msg=form_expired") != NULL && strstr(resp, "Set-Cookie") == NULL);
        T_ASSERT(store_language_get(st.d, 1, tag, sizeof tag) == 0 && tag[0] == '\0');
        req(&st, "GET", "/account", own, NULL, resp, sizeof resp);
        T_ASSERT(csrf_of(resp, csrf) == 0);
        snprintf(form, sizeof form, "csrf=%s&language=%s&back=%%2Faccount", csrf, other);
        req(&st, "POST", "/language", own, form, resp, sizeof resp);
        T_ASSERT(strstr(resp, "Location: /account?msg=language_saved") != NULL && strstr(resp, set) != NULL);
        T_ASSERT(store_language_get(st.d, 1, tag, sizeof tag) == 0);
        T_EQ_STR(tag, other);
        snprintf(hdr, sizeof hdr, "Accept-Language: en\r\nCookie: %s; ofsd_language=en\r\n", sid);
        req(&st, "GET", "/account", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, other_html) != NULL);
        T_ASSERT(page_says(resp, "<h2>", TL(last, web_account_change_heading), "</h2>"));

        /* the same through the API */
        T_ASSERT(api_login(&st, 1, "adminpass", token, NULL, sizeof token) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", token);
        req(&st, "GET", "/api/v1/account/language", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(json_field(resp, "language", tag, sizeof tag) == 0);
        T_EQ_STR(tag, other);
        T_ASSERT(strstr(resp, "{\"tag\":\"en\",\"name\":\"English\"}") != NULL);
        req(&st, "PUT", "/api/v1/account/language", hdr, "{\"language\":\"xx\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "PUT", "/api/v1/account/language", hdr, "{}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "PUT", "/api/v1/account/language", hdr, "{\"language\":\"EN-ie\"}", resp, sizeof resp);
        T_ASSERT(status_of(resp) == 200 && json_field(resp, "language", tag, sizeof tag) == 0);
        T_EQ_STR(tag, "en");
        req(&st, "PUT", "/api/v1/account/language", hdr, "{\"language\":\"\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(store_language_get(st.d, 1, tag, sizeof tag) == 0 && tag[0] == '\0');
        req(&st, "GET", "/api/v1/account/language", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
    }

    T_CASE("security: own password changes need the current password");
    {
        char admin[2048], csrf[65], body[400];
        snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
        req(&st, "GET", "/users/1", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(strstr(resp, "name=\"password\"") == NULL);
        T_ASSERT(csrf_of(resp, csrf) == 0);
        snprintf(body, sizeof body, "csrf=%s&network_rating=12&password=hijacked1", csrf);
        req(&st, "POST", "/users/1", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        req(&st, "POST", "/api/v1/user/create", hdr, "{\"network_rating\":1,\"password\":null}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
    }

    T_CASE("passwords over 72 bytes are a 400, not a server error");
    {
        char admin[2048], body[400], csrf[65];
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        snprintf(body, sizeof body, "{\"network_rating\":1,\"password\":\"%073d\"}", 0);
        req(&st, "POST", "/api/v1/user/create", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(api_says(resp, T(web_api_password_length)));
        snprintf(body, sizeof body, "{\"network_rating\":1,\"password\":\"%072d\"}", 0);
        req(&st, "POST", "/api/v1/user/create", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 201);
        snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
        req(&st, "GET", "/users/new", hdr, NULL, resp, sizeof resp);
        T_ASSERT(csrf_of(resp, csrf) == 0);
        snprintf(body, sizeof body, "csrf=%s&network_rating=1&password=%073d", csrf, 0);
        req(&st, "POST", "/users/new", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(page_says(resp, "<p class=\"flash error\">", T(web_flash_password_length), "</p>"));
    }

    T_CASE("expired web sessions are purged by the periodic job");
    {
        unsigned char h[32], c[32];
        int cid, k;
        long long exp;
        memset(h, 7, sizeof h);
        memset(c, 1, sizeof c);
        T_EQ_INT(store_session_create(st.d, h, 2, c, 1000), 0);
        T_EQ_INT(store_session_get(st.d, h, &cid, c, &exp), 0);
        st.wb->last_purge_ms = 0;
        web_tick(st.wb);
        pump(&st, 20);
        for (k = 0; k < 400 && st.wb->purge_inflight; k++) /* a networked database takes longer */
            pump(&st, 1);
        T_ASSERT(store_session_get(st.d, h, &cid, c, &exp) != 0);
        T_EQ_INT(st.wb->purge_inflight, 0);
    }

    T_CASE("security: API tokens are capped per user");
    {
        char t64[64];
        long long tid;
        int k;
        for (k = 0; k < 50; k++)
            auth_api_token_create(&st.a, 2, "bulk", 0, t64, &tid);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", t64);
        req(&st, "POST", "/api/v1/tokens", hdr, "{\"name\":\"one-more\"}", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 409);
    }

    T_CASE("flight plans: prefile through the API, relinked at an FSD login, deleted");
    {
        char tok7[2048], ck[256], csrf[65], body[512];
        store_user u7;
        store_flightplan fp;
        fsd_online o;
        sock_t pc;
        int round, linked = 0;
        memset(&u7, 0, sizeof u7);
        u7.cid = 7;
        u7.network_rating = 1;
        T_EQ_INT(auth_hash_password(slice_cstr("plan7pass"), u7.password_hash), 0);
        T_EQ_INT(store_user_create(st.d, &u7), 0);
        T_ASSERT(api_login(&st, 7, "plan7pass", tok7, NULL, sizeof tok7) == 0);
        req(&st, "GET", "/api/v1/flightplans", "Content-Type: application/json\r\n", NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", tok7);
        req(&st, "POST", "/api/v1/flightplans", hdr,
            "{\"callsign\":\"pln7\",\"flight_rules\":\"I\",\"aircraft\":\"B738/L\",\"cruise_tas\":\"450\","
            "\"departure\":\"KSEA\",\"altitude\":\"FL350\",\"arrival\":\"KJFK\",\"route\":\"DCT\"}",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 201);
        T_ASSERT(strstr(resp, "\"callsign\":\"PLN7\"") != NULL);
        T_ASSERT(strstr(resp, "\"route\":\"DCT\"") != NULL);
        T_ASSERT(strstr(resp, "\"relink_until\":\"") != NULL);
        T_ASSERT(body_is_valid_json(resp));
        req(&st, "POST", "/api/v1/flightplans", hdr,
            "{\"callsign\":\"PLN7\",\"flight_rules\":\"I\",\"departure\":\"KSEA\",\"arrival\":\"KJFK\","
            "\"route\":\"J1 SEA\",\"remarks\":\"/V/\"}",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(strstr(resp, "\"revision\":2") != NULL);
        T_ASSERT(store_fp_get(st.d, 7, "PLN7", &fp) == 0 && fp.session_id == 0);
        T_ASSERT(strstr(fp.plan, ":KSEA:") != NULL && strstr(fp.plan, ":KJFK:") != NULL);
        /* the same checks as a filed plan */
        req(&st, "POST", "/api/v1/flightplans", hdr, "{\"callsign\":\"X\",\"departure\":\"A\",\"arrival\":\"B\"}",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "POST", "/api/v1/flightplans", hdr,
            "{\"callsign\":\"PLN9\",\"departure\":\"KSEA\",\"arrival\":\"KJFK\",\"remarks\":\"A:B\"}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "POST", "/api/v1/flightplans", hdr, "{\"callsign\":\"PLN9\",\"departure\":\"KSEA\"}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "POST", "/api/v1/flightplans", hdr,
            "{\"callsign\":\"PLN9\",\"departure\":\"KSEA\",\"arrival\":\"KJFK\",\"route\":\"a\\u0001b\"}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(store_fp_get(st.d, 7, "PLN9", &fp) != 0);
        req(&st, "GET", "/api/v1/flightplans", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(strstr(resp, "\"flightplans\":[{\"callsign\":\"PLN7\"") != NULL);
        T_ASSERT(body_is_valid_json(resp));
        req(&st, "GET", "/api/v1/flightplans/pln7", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(strstr(resp, "\"route\":\"J1 SEA\"") != NULL);
        req(&st, "GET", "/api/v1/flightplans/NONE", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);
        req(&st, "GET", "/api/v1/flightplans/bad:cs", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);
        /* another account's plans are not visible to it */
        T_EQ_INT(store_fp_get(st.d, 2, "PLN7", &fp) != 0, 1);

        /* An FSD login with the callsign relinks it. */
        pc = fsd_login(&st, "$IDPLN7:SERVER:de1e:Test:1:0:7:1\r\n#APPLN7:SERVER:7:plan7pass:1:101:2:Planner\r\n");
        for (round = 0; round < 400 && !linked; round++) {
            pump(&st, 1);
            linked = fsd_find(st.fsd, slice_cstr("PLN7"), &o) == 0 && o.flight_plan != NULL &&
                     strstr(o.flight_plan, "J1 SEA") != NULL;
        }
        T_ASSERT(linked);
        sock_close(pc);
        pump(&st, 20);
        T_ASSERT(store_fp_get(st.d, 7, "PLN7", &fp) == 0 && fp.session_id != 0);

        req(&st, "DELETE", "/api/v1/flightplans/PLN7", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        req(&st, "DELETE", "/api/v1/flightplans/PLN7", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404);

        /* The web form. */
        req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=7&password=plan7pass",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        {
            const char *c = strstr(resp, "Set-Cookie: ");
            size_t k = 0;
            T_ASSERT(c != NULL);
            if (c) {
                c += strlen("Set-Cookie: ");
                while (c[k] && c[k] != ';' && k < sizeof ck - 1)
                    k++;
            }
            memcpy(ck, c ? c : "", k);
            ck[k] = '\0';
        }
        snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", ck);
        req(&st, "GET", "/flightplans", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(page_says(resp, "<h1>", T(web_plans_title), "</h1>"));
        T_EQ_INT(csrf_of(resp, csrf), 0);
        snprintf(body, sizeof body,
                 "csrf=%s&callsign=pln8&flight_rules=V&aircraft=C172&departure=KBFI&arrival=KPAE&route=DCT&remarks=%%3Cb%%3E",
                 csrf);
        req(&st, "POST", "/flightplans", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        T_ASSERT(strstr(resp, "Location: /flightplans?msg=plan_saved\r\n") != NULL);
        T_ASSERT(store_fp_get(st.d, 7, "PLN8", &fp) == 0 && strstr(fp.plan, ":KPAE:") != NULL);
        req(&st, "GET", "/flightplans", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "PLN8") != NULL && strstr(resp, "<b>") == NULL);
        snprintf(body, sizeof body, "csrf=%s&callsign=PLN8&departure=KBFI&arrival=KP:AE", csrf);
        req(&st, "POST", "/flightplans", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(strstr(resp, "KP:AE") != NULL); /* the form keeps what was typed */
        snprintf(body, sizeof body, "csrf=%s&callsign=PLN8", csrf);
        req(&st, "POST", "/flightplans/delete", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        T_ASSERT(store_fp_get(st.d, 7, "PLN8", &fp) != 0);
        req(&st, "POST", "/flightplans/delete", hdr, "callsign=PLN7", resp, sizeof resp);
        T_ASSERT(strstr(resp, "Location: /login") != NULL); /* no CSRF token */
    }

    T_CASE("security: FSD flight-plan fields cannot break the JSON feeds");
    {
        sock_t pc = fsd_login(&st, "$IDPIL1:SERVER:de1e:Test:1:0:1:1\r\n#APPIL1:SERVER:2:pilotpass:1:101:2:Pilot One\r\n");
        T_EQ_INT((int)fsd_count(st.fsd), 1);
        fsd_send(&st, pc, "@N:PIL1:2000:1:47.44900:-122.30900:400:0:0:0\r\n"
                          "$FPPIL1:*A:I:B738:450:KSEA:1800:0:FL350:KJFK:\"\\:5:1x:\\\":KBOS:rmk \"q\":DCT\r\n");
        settle(&st);
        req(&st, "GET", "/api/v1/online", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        T_ASSERT(body_is_valid_json(resp));
        T_ASSERT(strstr(resp, "\"enroute_time\":\"0005\",\"fuel_time\":\"0100\"") != NULL);
        T_ASSERT(strstr(resp, "\"remarks\":\"rmk \\\"q\\\"\"") != NULL);
        sock_close(pc);
        pump(&st, 10);
    }

    T_CASE("security: public feeds do not reveal account ratings (staff CIDs)");
    {
        sock_t ac = fsd_login(&st, "$IDADM1:SERVER:de1e:Test:1:0:1:1\r\n#APADM1:SERVER:1:adminpass:1:101:2:Admin\r\n");
        T_EQ_INT((int)fsd_count(st.fsd), 1);
        settle(&st);
        req(&st, "GET", "/api/v1/online", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "\"callsign\":\"ADM1\"") != NULL);
        T_ASSERT(strstr(resp, "max_network_rating") == NULL);
        T_ASSERT(strstr(resp, "\"network_rating\":1") != NULL);
        req(&st, "GET", "/api/v1/data/openfsd-data.json", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "max_network_rating") == NULL);
        sock_close(ac);
        pump(&st, 10);
    }

    T_CASE("live snapshot cache: a new subscriber never gets a snapshot older than the last delta");
    {
        sock_t a = live_open(&st, resp, sizeof resp), b;
        sock_t pc = fsd_login(&st, "$IDGHOST:SERVER:de1e:Test:1:0:1:1\r\n#APGHOST:SERVER:2:pilotpass:1:101:2:Ghost\r\n");
        web_tick(st.wb);
        settle(&st);
        req(&st, "GET", "/api/v1/online", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "\"callsign\":\"GHOST\"") != NULL); /* cached now */
        sock_close(pc);
        pump(&st, 10);
        web_tick(st.wb); /* the removal goes out to a */
        b = live_open(&st, resp, sizeof resp);
        T_ASSERT(strstr(resp, "event: snapshot\ndata: {") != NULL);
        T_ASSERT(strstr(resp, "GHOST") == NULL);
        sock_close(a);
        sock_close(b);
        pump(&st, 5);
        web_tick(st.wb);
    }

    T_CASE("security: HEAD /api/v1/live answers without streaming");
    req(&st, "HEAD", "/api/v1/live", NULL, NULL, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_ASSERT(strstr(resp, "text/event-stream") != NULL);
    T_ASSERT(strstr(resp, "\r\n\r\n") != NULL && strstr(resp, "\r\n\r\n")[4] == '\0');

    T_CASE("security: settings: no JWT secret via config/update; values validated");
    {
        char admin[2048], csrf[65], body[400];
        T_ASSERT(api_login(&st, 1, "adminpass", admin, NULL, sizeof admin) == 0);
        snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", admin);
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"JWT_SECRET_KEY\",\"value\":\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"}]}",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "GET", "/api/v1/config/load", hdr, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200); /* the secret did not change */
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"FSD_SERVER_LOCATION\",\"value\":\"Here\"},"
            "{\"key\":\"FSD_SERVER_IDENT\",\"value\":\"A\\r\\nB\"}]}",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "GET", "/api/v1/config/load", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "\"Here\"") == NULL); /* nothing applied */
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"API_SERVER_BASE_URL\",\"value\":\"https://x.example/\\\"]}\"}]}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"API_SERVER_BASE_URL\",\"value\":\"javascript:alert(1)\"}]}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        req(&st, "POST", "/api/v1/config/update", hdr,
            "{\"key_value_pairs\":[{\"key\":\"WELCOME_MESSAGE\",\"value\":\"line one\\nline: two\"}]}", resp,
            sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        /* The settings page applies the same rules. */
        snprintf(hdr, sizeof hdr, "Cookie: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n", sid);
        req(&st, "GET", "/settings", hdr, NULL, resp, sizeof resp);
        T_ASSERT(csrf_of(resp, csrf) == 0);
        snprintf(body, sizeof body, "csrf=%s&FSD_SERVER_IDENT=EV%%3AIL", csrf);
        req(&st, "POST", "/settings", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        /* It says which one, shows what was typed, and stores none of it. */
        snprintf(body, sizeof body, "csrf=%s&FSD_SERVER_LOCATION=Elsewhere&FSD_SERVER_HOSTNAME=https%%3A%%2F%%2Fx", csrf);
        req(&st, "POST", "/settings", hdr, body, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
        T_ASSERT(page_says(resp, "<p class=\"flash error\">", T(web_settings_hostname_wrong), "</p>"));
        T_ASSERT(strstr(resp, "value=\"Elsewhere\"") != NULL);
        req(&st, "GET", "/settings", hdr, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "Elsewhere") == NULL);
        req(&st, "GET", "/api/v1/data/openfsd-servers.txt", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "EV:IL") == NULL);
    }

    T_CASE("security: password endpoints are rate limited per IP");
    {
        int k, first_429 = 0, refilled;
        long long t0 = loop_now_ms();
        for (k = 1; k <= 20 && !first_429; k++) {
            req(&st, "POST", "/j", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1&password=nope", resp,
                sizeof resp);
            if (status_of(resp) == 429)
                first_429 = k;
            else
                T_EQ_INT(status_of(resp), 401);
        }
        /* RATE_BURST attempts, plus what the bucket refilled while they ran
         * (each one is a bcrypt check: slow under sanitizers) */
        refilled = (int)((double)(loop_now_ms() - t0) / 1000.0 * RATE_PER_SEC);
        T_ASSERT(first_429 >= 1 && first_429 <= (int)RATE_BURST + refilled + 1);
        T_ASSERT(strstr(resp, "Retry-After: 60") != NULL);
        req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1&password=adminpass",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 429);
    }

    T_CASE("security: rate limiter keys: IPv6 by /64, mapped IPv4 as IPv4");
    {
        char k1[64], k2[64];
        ip_key("2001:db8:1:2::a", k1);
        ip_key("2001:0DB8:0001:0002:ffff:1:2:3", k2);
        T_EQ_STR(k1, "2001:0db8:0001:0002::/64");
        T_EQ_STR(k2, k1);
        ip_key("::ffff:192.0.2.9", k1);
        T_EQ_STR(k1, "192.0.2.9");
        ip_key("192.0.2.9", k1);
        T_EQ_STR(k1, "192.0.2.9");
        ip_key("::1", k1);
        T_EQ_STR(k1, "0000:0000:0000:0000::/64");
        ip_key("fe80::1%en0", k1);
        T_EQ_STR(k1, "fe80:0000:0000:0000::/64");
        ip_key("1:2:3", k1); /* not an address: used as is */
        T_EQ_STR(k1, "1:2:3");
        ip_key("1::2::3", k1);
        T_EQ_STR(k1, "1::2::3");
    }

    T_CASE("security: X-Forwarded-For from the trusted proxy keys the limit (IPv6 per /64)");
    {
        int k, n429 = 0;
        for (k = 0; k < 11; k++) {
            req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.50, 2001:db8:77:1::a\r\nContent-Type: application/x-www-form-urlencoded\r\n",
                "x=1", resp, sizeof resp);
            n429 += status_of(resp) == 429;
        }
        T_EQ_INT(n429, 1);
        req(&st, "POST", "/j", "X-Forwarded-For: 2001:db8:77:1::b\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "x=1", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 429);
        req(&st, "POST", "/j", "X-Forwarded-For: 2001:db8:77:2::b\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "x=1", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 400);
    }

    T_CASE("security: cycling more addresses than slots does not refill the budget");
    {
        long long now = loop_now_ms();
        char key[64];
        int i, k, again = 0;
        /* Start from an empty table: slots left by earlier cases may turn idle
         * (and so rightly reusable) while this case runs. */
        memset(st.wb->rate, 0, sizeof st.wb->rate);
        memset(&st.wb->rate_overflow, 0, sizeof st.wb->rate_overflow);
        for (i = 0; i <= RATE_SLOTS; i++) {
            snprintf(key, sizeof key, "10.%d.%d.%d", i >> 16, (i >> 8) & 255, i & 255);
            for (k = 0; k < 10; k++)
                rate_allow_key(st.wb, key, now);
        }
        for (k = 0; k < 2; k++) {
            for (i = 0; i <= RATE_SLOTS; i++) {
                snprintf(key, sizeof key, "10.%d.%d.%d", i >> 16, (i >> 8) & 255, i & 255);
                again += rate_allow_key(st.wb, key, now + 100);
            }
        }
        T_EQ_INT(again, 0);
        /* Slots come back once their bucket would be full again (60 s). */
        T_EQ_INT(rate_allow_key(st.wb, "192.0.2.200", now + 61000), 1);
        T_EQ_INT(rate_allow_key(st.wb, "10.0.0.1", now + 61000), 1);
    }

    T_CASE("security: rate limit keys on the proxy's own X-Forwarded-For line");
    /* Fresh stack: earlier cases have used up the limiter's shared buckets. */
    stack_stop(&st);
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    {
        int k, limited = 0;
        char h[256];
        for (k = 0; k < 15 && !limited; k++) {
            /* The client varies its own line; the proxy appends the real one last. */
            snprintf(h, sizeof h,
                     "Content-Type: application/x-www-form-urlencoded\r\nX-Forwarded-For: 10.9.%d.1\r\n"
                     "X-Forwarded-For: 203.0.113.77\r\n",
                     k);
            req(&st, "POST", "/j", h, "cid=1&password=nope", resp, sizeof resp);
            limited = status_of(resp) == 429;
        }
        T_ASSERT(limited);
    }

    stack_stop(&st);
    ops_endpoints();
    longest_times();
    live_metrics();
    join_button();
    airports_pages();
}
