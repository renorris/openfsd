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
#include "store/backend.h"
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
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "tries_left.h"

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
        workers_tick(st->w, loop_now_ms());
        airports_threads_tick(st->apts, loop_now_ms());
        fsd_server_flush(st->fsd);
        http_flush(st->http);
    }
}

static int many_conns; /* one address may have hundreds */
static size_t max_conns; /* 0: the default */
static pwguard *shared_guard; /* NULL: the website has its own */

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
    st->a.mem = pwmem_new(0);
    st->a.pace = pwpace_new(NULL);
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
    if (many_conns)
        fc.max_clients_per_ip = 0;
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
    deps.guard = shared_guard;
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
    hc.max_conns_per_ip = many_conns ? 600 : 64;
    if (max_conns != 0)
        hc.max_conns = max_conns;
    hc.handler = web_handle;
    hc.body_max = web_body_max;
    hc.ctx = st->wb;
    st->http = http_start(&hc, st->l, &st->http_port);
    return st->http ? 0 : -1;
}

static void stack_stop_web(stack *st)
{
    http_stop(st->http); /* main.c's order */
    web_stop(st->wb);
}

static void stack_free(stack *st)
{
    airports_stop(st->apts);
    pwpace_stop(st->a.pace);
    workers_stop(st->w);
    web_free(st->wb);
    airports_free(st->apts);
    if (st->v2 != NULL)
        v2srv_stop(st->v2);
    fsd_server_stop(st->fsd);
    loop_free(st->l);
    pwmem_free(st->a.mem);
    pwpace_free(st->a.pace);
    settings_free(st->s);
    tstore_close(&st->ts);
}

static void stack_stop(stack *st)
{
    stack_stop_web(st);
    stack_free(st);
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
    char rq[16384];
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
    T_ASSERT(strstr(resp, "\nopenfsd_worker_threads 1\n") != NULL); /* nobody asked for a second one */
    T_ASSERT(strstr(resp, "\nopenfsd_worker_threads_max 2\n") != NULL);
    T_ASSERT(strstr(resp, "\nopenfsd_write_pool_threads 0\n") != NULL);
    T_ASSERT(strstr(resp, "\nopenfsd_write_pool_threads_max ") != NULL);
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

static int held_back; /* a server that waits for its turn */
static int turn_has_come(void *ctx, text_lang lang, char *why, size_t cap)
{
    (void)ctx;
    (void)lang;
    (void)why;
    (void)cap;
    return !held_back;
}

/* The numbers in /readyz may be a quarter of a second old; whether the server
 * is ready never is: when it moves to another machine, the old and the new one
 * must not both say so, not for a moment. */
static void readyz_at_once(void)
{
    static const char mark[] = ",\"v2\":{\"port\":1}";
    static char r[8192];
    stack st;
    health_config hc;
    health_report rep;
    health *h;
    long long t0;
    int i;
    T_CASE("ops: readyz: the statistics are remembered, whether it is ready is not");
    with_v2 = 1;
    i = stack_start(&st);
    with_v2 = 0;
    if (i != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        return;
    }
    health_config_defaults(&hc);
    hc.store_ping = ping_ok;
    hc.roles_ready = turn_has_come;
    h = health_new(&hc, st.w);
    T_ASSERT(h != NULL);
    held_back = 1;
    st.wb->dep.health = h;
    for (i = 0; i < 200; i++) {
        health_check(h, loop_now_ms(), TEXT_ENGLISH, &rep);
        if (rep.store_ms >= 0)
            break;
        pump(&st, 1);
    }
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 503);
    T_ASSERT(strstr(r, ",\"v2\":{\"port\":") != NULL && strstr(r, mark) == NULL);
    t0 = loop_now_ms();
    buf_reset(&st.wb->ops_stats);
    buf_puts(&st.wb->ops_stats, mark); /* whoever is told this is told what is remembered */
    st.wb->ops_stats_ms = t0 + 3600000; /* and it stays young, however slow this machine is */
    held_back = 0;
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(strstr(r, "{\"ready\":true") != NULL && strstr(r, mark) != NULL);
    health_set_draining(h, 1);
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 503);
    T_ASSERT(strstr(r, "\"draining\":true") != NULL && strstr(r, mark) != NULL);
    health_set_draining(h, 0);
    held_back = 1;
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 503);
    T_ASSERT(strstr(r, mark) != NULL);
    held_back = 0;
    st.wb->ops_stats_ms = loop_now_ms() - 250;
    req(&st, "GET", "/readyz", NULL, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(strstr(r, mark) == NULL && strstr(r, ",\"v2\":{\"port\":") != NULL);
    stack_stop(&st);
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
    T_ASSERT(strstr(r, "\nopenfsd_worker_threads_max 2\n") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_snapshot_threads 1\n") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_snapshot_threads_max 2\n") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_handshake_threads_max 0\n") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_loop_seconds_total{part=\"wait\"} ") != NULL);
    T_ASSERT(strstr(r, "\nopenfsd_v2_tick_period_seconds 0.03") != NULL);
    T_ASSERT(strstr(r, "\nnow_us ") != NULL);
    T_ASSERT(strstr(r, "\ntick_parts other wait receive interest snapshot send voice fsd web sweatbox\n") != NULL);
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

/* The overview offers the network's join link, as a link to click and as text,
 * to people who are signed in. Nobody else gets it, or the public key in it,
 * from any page or answer. */
static void join_button(void)
{
    static const char *const open_to_all[] = {
        "/", "/login", "/healthz", "/readyz", "/metrics", "/metrics/live", "/api/v1/online", "/api/v1/users", "/api/v1/config/load",
        "/api/v1/data/openfsd-data.json", "/api/v1/data/status.txt", "/api/v1/data/status.json",
        "/api/v1/data/openfsd-servers.txt", "/api/v1/data/openfsd-servers.json", "/api/v1/data/all-servers.json",
        "/api/v1/data/sweatbox-servers.json", "/settings", "/account", "/users", "/tokens", "/flightplans", "/nothing-here"};
    static char r[262144];
    stack st;
    store_user u;
    char want[400], cookie[200], h[240];
    const char *key;
    size_t i;
    T_CASE("web: the overview's join link");
    with_v2 = 1;
    if (stack_start(&st) != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        with_v2 = 0;
        return;
    }
    with_v2 = 0;
    T_ASSERT(strncmp(v2srv_join_link(st.v2), "openfsd://fly.example.net:", 26) == 0);
    key = strchr(v2srv_join_link(st.v2), '#');
    T_ASSERT(key != NULL && strlen(key) == 44);
    for (i = 0; key != NULL && i < sizeof open_to_all / sizeof open_to_all[0]; i++) {
        T_ASSERT(req(&st, "GET", open_to_all[i], NULL, NULL, r, sizeof r) > 0);
        T_ASSERT(strstr(r, key + 1) == NULL && strstr(r, "openfsd://") == NULL && strstr(r, "id=\"join") == NULL);
    }
    T_ASSERT(req(&st, "GET", "/", NULL, NULL, r, sizeof r) > 0);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(strstr(r, "<div class=\"join\"><p class=\"muted\">") != NULL && strstr(r, "<a href=\"/login\">") != NULL);
    /* a session that never was */
    req(&st, "GET", "/", "Cookie: " SESSION_COOKIE "=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(strstr(r, "openfsd://") == NULL);

    T_CASE("web: the overview's join link, signed in");
    T_EQ_INT(page_login(&st, 2, "pilotpass", cookie, sizeof cookie), 0);
    snprintf(h, sizeof h, "Cookie: %s\r\n", cookie);
    T_ASSERT(req(&st, "GET", "/", h, NULL, r, sizeof r) > 0);
    T_ASSERT(strstr(r, "Cache-Control: no-store") != NULL); /* no proxy keeps it for others */
    snprintf(want, sizeof want, "<a class=\"button\" id=\"join\" href=\"%s\">", v2srv_join_link(st.v2));
    T_ASSERT(strstr(r, want) != NULL);
    snprintf(want, sizeof want, "id=\"join-link\">%s<", v2srv_join_link(st.v2));
    T_ASSERT(strstr(r, want) != NULL);

    T_CASE("web: no join link for an account that is suspended while it is signed in");
    T_EQ_INT(store_user_get(st.d, 2, &u), 0);
    u.network_rating = 0;
    T_EQ_INT(store_user_update(st.d, &u), 0);
    T_ASSERT(req(&st, "GET", "/", h, NULL, r, sizeof r) > 0);
    T_ASSERT(strstr(r, "openfsd://") == NULL);
    stack_stop(&st);
    if (stack_start(&st) == 0) { /* no v2 server: nothing to join with */
        T_ASSERT(req(&st, "GET", "/", NULL, NULL, r, sizeof r) > 0);
        T_ASSERT(strstr(r, "id=\"join") == NULL);
        stack_stop(&st);
    }
}

/* ---- what needs a password check and what does not (net/gate.h) ---- */

/* A request whose answer is awaited together with others. */
typedef struct {
    sock_t s;
    char in[2048]; /* the beginning of it */
    size_t n;
    long long when; /* after t0; -1: none yet */
} areq;

/* ---- refused passwords are held (net/gate.h) ---- */

static void ask(stack *st, areq *a, const char *path, const char *type, const char *addr, const char *headers,
                const char *body)
{
    char rq[4096];
    int len = snprintf(rq, sizeof rq,
                       "POST %s HTTP/1.1\r\nHost: test\r\nConnection: close\r\nX-Forwarded-For: %s\r\n"
                       "Content-Type: application/%s\r\n%sContent-Length: %u\r\n\r\n%s",
                       path, addr, type, headers, (unsigned)strlen(body), body);
    a->n = 0;
    a->when = -1;
    a->s = sock_connect_loopback(st->http_port);
    sock_set_nonblocking(a->s);
    sock_send(a->s, rq, (size_t)len);
}

/* A page that needs a worker: somebody has a cookie, though it is not a good one. */
static void ask_page(stack *st, areq *a, const char *addr)
{
    char rq[512];
    int len = snprintf(rq, sizeof rq,
                       "GET /account HTTP/1.1\r\nHost: test\r\nConnection: close\r\nX-Forwarded-For: %s\r\n"
                       "Cookie: ofsd_session=x\r\n\r\n", addr);
    a->n = 0;
    a->when = -1;
    a->s = sock_connect_loopback(st->http_port);
    sock_set_nonblocking(a->s);
    sock_send(a->s, rq, (size_t)len);
    pump(st, 1);
}

/* Pump until all n are answered, or until `until`; how many are. */
static int answered(stack *st, areq *a, int n, long long t0, long long until)
{
    int i, got = 0;
    while (got < n && loop_now_ms() < until) {
        pump(st, 1);
        for (got = 0, i = 0; i < n; i++) {
            long k = a[i].n < sizeof a[i].in - 1u ? sock_recv(a[i].s, a[i].in + a[i].n, sizeof a[i].in - 1u - a[i].n) : 0;
            if (k > 0) {
                if (a[i].when < 0)
                    a[i].when = loop_now_ms() - t0;
                a[i].n += (size_t)k;
            }
            a[i].in[a[i].n] = '\0';
            got += a[i].when >= 0;
        }
    }
    return got;
}

static void close_all(areq *a, int n)
{
    int i;
    for (i = 0; i < n; i++)
        sock_close(a[i].s);
}

/* The one thread that checks may have (of two), for as long as a test wants. */
typedef struct {
    job j;
    mutex_t mu;
    cond_t cv;
    int may_end, ended;
} stopper;

static void stopper_run(job *j)
{
    stopper *p = (stopper *)j;
    mutex_lock(&p->mu);
    while (!p->may_end)
        cond_wait(&p->cv, &p->mu);
    mutex_unlock(&p->mu);
}

static void stopper_done(job *j) { ((stopper *)j)->ended = 1; }

/* check: only the thread that checks may have. Otherwise any thread. */
static void stopper_put_as(stack *st, stopper *p, int check)
{
    memset(p, 0, sizeof *p);
    mutex_init(&p->mu);
    cond_init(&p->cv);
    p->j.run = stopper_run;
    p->j.done = stopper_done;
    p->j.no_grow = check;
    workers_submit(st->w, &p->j);
}

static void stopper_put(stack *st, stopper *p) { stopper_put_as(st, p, 1); }

/* Both threads, until both are at it. */
static void stop_both(stack *st, stopper p[2])
{
    workers_stats ws;
    int i;
    stopper_put_as(st, &p[0], 0);
    stopper_put_as(st, &p[1], 0);
    for (i = 0; i < 5000; i++) {
        workers_get_stats(st->w, &ws);
        if (ws.running == 2)
            break;
        pump(st, 1);
    }
    T_EQ_INT(ws.running, 2);
}

static void stopper_open(stopper *p)
{
    mutex_lock(&p->mu);
    p->may_end = 1;
    cond_broadcast(&p->cv);
    mutex_unlock(&p->mu);
}

static void stopper_close(stack *st, stopper *p)
{
    int i;
    stopper_open(p);
    for (i = 0; i < 5000 && !p->ended; i++)
        pump(st, 1);
    T_EQ_INT(p->ended, 1);
    cond_destroy(&p->cv);
    mutex_destroy(&p->mu);
}

/* Until so many checks are at the workers, and so many wait. */
static void wait_checks(stack *st, unsigned running, unsigned waiting)
{
    jobgate_stats gs;
    int i;
    for (i = 0; i < 5000; i++) {
        jobgate_get_stats(st->wb->pw_gate, &gs);
        if (gs.running == running && gs.waiting == waiting)
            return;
        pump(st, 1);
    }
    T_EQ_INT(gs.running, running);
    T_EQ_INT(gs.waiting, waiting);
}

#define FORM "x-www-form-urlencoded"

/* ---- how much one address may ask for (web/limits.c) ---- */

/* A worker that has something else to do for a while. */
typedef struct {
    job j;
    unsigned ms;
} nap_job;

static void nap_run(job *j) { thread_sleep_ms(((nap_job *)j)->ms); }
static void nap_done(job *j) { free(j); }

static void nap(stack *st, unsigned ms)
{
    nap_job *n = calloc(1, sizeof *n);
    T_ASSERT(n != NULL);
    n->j.run = nap_run;
    n->j.done = nap_done;
    n->ms = ms;
    workers_submit(st->w, &n->j);
}

/* Send n requests for path at once on one connection, from addr as the proxy
 * tells it, and count the answers with status a and b. */
static void flood(stack *st, const char *path, const char *addr, int n, const char *a, const char *b, long *n_a,
                  long *n_b)
{
    static char chunk[65536];
    char one[256];
    size_t one_n = (size_t)snprintf(one, sizeof one, "GET %s HTTP/1.1\r\nX-Forwarded-For: %s\r\n\r\n", path, addr);
    char *all = malloc(one_n * (size_t)n);
    size_t sent = 0;
    int i;
    stream_counter ca, cb;
    sock_t c = sock_connect_loopback(st->http_port);
    long long end = loop_now_ms() + 20000;
    memset(&ca, 0, sizeof ca);
    memset(&cb, 0, sizeof cb);
    T_ASSERT(all != NULL);
    for (i = 0; all != NULL && i < n; i++)
        memcpy(all + (size_t)i * one_n, one, one_n);
    sock_set_nonblocking(c);
    while (all != NULL && ca.count + cb.count < n && loop_now_ms() < end) {
        long r = sent < one_n * (size_t)n ? sock_send(c, all + sent, one_n * (size_t)n - sent) : 0;
        if (r > 0)
            sent += (size_t)r;
        pump(st, 1);
        while ((r = sock_recv(c, chunk, sizeof chunk)) > 0) {
            count_feed(&ca, a, chunk, (size_t)r);
            count_feed(&cb, b, chunk, (size_t)r);
        }
        if (r == 0 || r == -2)
            break;
    }
    *n_a = ca.count;
    *n_b = cb.count;
    sock_close(c);
    free(all);
}

/* One request of an address that has just used what came back to it. */
static void ask_spent(stack *st, const char *path, const char *addr, char *r, size_t cap)
{
    long ok, slow;
    char h[128];
    int i;
    snprintf(h, sizeof h, "X-Forwarded-For: %s\r\n", addr);
    for (i = 0; i < 50; i++) {
        flood(st, "/nope", addr, 200, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
        req(st, "GET", path, h, NULL, r, cap);
        if (status_of(r) == 429)
            return;
    }
}

static void rate_cases(void)
{
    static char r[65536];
    stack st;
    long ok, slow;
    long long t0, took;
    int i;
    char addr[64];
    T_CASE("web limits: 2000 pages at once from one address are answered, then 200 a second");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    t0 = loop_now_ms();
    flood(&st, "/nope", "192.0.2.77", 2600, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
    took = loop_now_ms() - t0 + 1;
    T_EQ_INT(ok + slow, 2600);
    T_ASSERT(ok >= 2000 && ok <= 2000 + 1 + took / 5);

    T_CASE("web limits: whoever asked for too much is told when to try again, in the form they read");
    ask_spent(&st, "/", "192.0.2.77", r, sizeof r);
    T_EQ_INT(status_of(r), 429);
    T_ASSERT(strstr(r, "Retry-After: 1\r\n") != NULL && strstr(r, "Content-Type: text/plain; charset=utf-8") != NULL);
    T_ASSERT(strstr(r, TE(web_plain_too_many_requests)) != NULL);
    ask_spent(&st, "/api/v1/user/load", "192.0.2.77", r, sizeof r);
    T_EQ_INT(status_of(r), 429);
    T_ASSERT(strstr(r, "Retry-After: 1\r\n") != NULL && strstr(r, "Content-Type: application/json") != NULL);
    T_ASSERT(api_says(r, TE(web_api_too_many_requests)));
    for (i = 0; i < 2; i++) {
        ask_spent(&st, i ? "/j" : "/api/v1/fsd-jwt", "192.0.2.77", r, sizeof r);
        T_EQ_INT(status_of(r), 429);
        T_ASSERT(strstr(r, "\r\n\r\n{\"success\":false,\"error_msg\":\"") != NULL);
        T_ASSERT(strstr(r, TE(web_api_too_many_requests)) != NULL);
    }

    T_CASE("web limits: nobody else is limited, nor the probes, nor the machine itself");
    req(&st, "GET", "/healthz", "X-Forwarded-For: 192.0.2.77\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    req(&st, "GET", "/readyz", "X-Forwarded-For: 192.0.2.77\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    req(&st, "GET", "/", "X-Forwarded-For: 192.0.2.78\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    flood(&st, "/nope", "127.0.0.1", 3000, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
    T_EQ_INT(ok, 3000);

    T_CASE("web limits: refused requests for the metrics count too");
    flood(&st, "/metrics", "192.0.2.77", 20, "HTTP/1.1 403", "HTTP/1.1 429", &ok, &slow);
    T_ASSERT(ok + slow == 20);

    T_CASE("web limits: IPv6: one /64 has as much as an IPv4 address, a /48 eight times as much");
    /* The same allowances, but hardly refilled, however slow this machine is. */
    ipbudget_free(&st.wb->asks[WEB_ASK_PAGE].net);
    ipbudget_free(&st.wb->asks[WEB_ASK_PAGE].site);
    ipbudget_init(&st.wb->asks[WEB_ASK_PAGE].net, 1, 10000, 100, 1);
    ipbudget_init(&st.wb->asks[WEB_ASK_PAGE].site, 1, 80000, 100, 1);
    for (i = 0; i < 8; i++) {
        snprintf(addr, sizeof addr, "2001:db8:5:%d::1", i);
        flood(&st, "/nope", addr, 2000, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
        T_EQ_INT(ok, 2000);
    }
    flood(&st, "/nope", "2001:db8:5:0:ffff::2", 2100, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
    T_ASSERT(slow > 0); /* the /64 of the first */
    flood(&st, "/nope", "2001:db8:5:8::1", 200, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
    T_ASSERT(slow >= 190); /* a /64 that has asked for nothing yet: what the /48 had is gone */
    req(&st, "GET", "/", "X-Forwarded-For: 2001:db8:6::1\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    stack_stop(&st);
}

/* What a program or a neighbour does for one kind of thing is not taken from
 * the others' pages, nor from a monitor. */
static void rate_kinds(void)
{
    static const char *const OTHERS[] = {"/login", "/", "/static/app.css", "/healthz", "/readyz"};
    static char r[65536];
    stack st;
    long ok, slow, all = 0;
    size_t k;
    int i, bad = 0;
    T_CASE("web limits: a program that asks for the feed without a pause disturbs no page at its address");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    /* The same allowances, but hardly refilled, however slow this machine is. */
    for (i = 0; i < WEB_ASKS; i++) {
        ipbudget_free(&st.wb->asks[i].net);
        ipbudget_init(&st.wb->asks[i].net, 1, 10000, 100, 1);
    }
    flood(&st, "/api/v1/data/status.txt", "192.0.2.80", 12000, "HTTP/1.1 200", "HTTP/1.1 429", &ok, &slow);
    T_ASSERT(slow > 0);
    for (i = 0; i < 20; i++) {
        flood(&st, "/api/v1/data/status.txt", "192.0.2.80", 200, "HTTP/1.1 200", "HTTP/1.1 429", &ok, &slow);
        all += slow;
        for (k = 0; k < sizeof OTHERS / sizeof OTHERS[0]; k++) {
            req(&st, "GET", OTHERS[k], "X-Forwarded-For: 192.0.2.80\r\n", NULL, r, sizeof r);
            bad += status_of(r) != 200;
        }
    }
    T_ASSERT(all > 0);
    T_EQ_INT(bad, 0);

    T_CASE("web limits: nor do pages without a pause take the feed or the styles");
    flood(&st, "/nope", "192.0.2.81", 2600, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
    T_ASSERT(slow > 0);
    for (i = bad = 0; i < 20; i++) {
        flood(&st, "/nope", "192.0.2.81", 50, "HTTP/1.1 404", "HTTP/1.1 429", &ok, &slow);
        for (k = 2; k < sizeof OTHERS / sizeof OTHERS[0]; k++) {
            req(&st, "GET", OTHERS[k], "X-Forwarded-For: 192.0.2.81\r\n", NULL, r, sizeof r);
            bad += status_of(r) != 200;
        }
        req(&st, "GET", "/api/v1/data/status.txt", "X-Forwarded-For: 192.0.2.81\r\n", NULL, r, sizeof r);
        bad += status_of(r) != 200;
    }
    T_EQ_INT(bad, 0);

    T_CASE("web limits: the probes have an allowance too, of their own, and of each address");
    flood(&st, "/readyz", "192.0.2.82", 14000, "HTTP/1.1 200", "HTTP/1.1 429", &ok, &slow);
    T_EQ_INT(ok + slow, 14000);
    T_ASSERT(ok >= 10000 && slow > 0);
    req(&st, "GET", "/healthz", "X-Forwarded-For: 192.0.2.83\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    req(&st, "GET", "/login", "X-Forwarded-For: 192.0.2.82\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    flood(&st, "/readyz", "127.0.0.1", 14000, "HTTP/1.1 200", "HTTP/1.1 429", &ok, &slow);
    T_EQ_INT(ok, 14000);
    stack_stop(&st);
}

/* Has this address asked for a page lately? */
static int has_asked(stack *st, const char *ip)
{
    uint64_t net;
    (void)sock_ip_net(ip, &net);
    return ipbudget_wait_ms(&st->wb->asks[WEB_ASK_PAGE].net, net, 10000, loop_now_ms()) > 0;
}

/* Some proxies write the port as well (nginx's $remote_addr:$remote_port, AWS, Azure). */
static void proxy_forms(void)
{
    static const struct { const char *sent, *is; } FORM_OF[] = {
        {"192.0.2.90", "192.0.2.90"},
        {"192.0.2.91:5678", "192.0.2.91"},
        {"203.0.113.5, 192.0.2.92:1", "192.0.2.92"},
        {"::ffff:192.0.2.93", "192.0.2.93"},
        {"[::ffff:192.0.2.94]:65535", "192.0.2.94"},
        {"2001:db8:1::1", "2001:db8:1::1"},
        {"[2001:db8:2::1]", "2001:db8:2::1"},
        {"[2001:db8:3::1]:443", "2001:db8:3::1"},
        {"[2001:db8:4::1]:", "2001:db8:4::1"},
        /* What is no address is the proxy itself. */
        {"unknown", ""},
        {"192.0.2", ""},
        {"192.0.2.400", ""},
        {"192.0.2.95:x", ""},
        {"192.0.2.95:5:6", ""},
        {"[2001:db8:5::1", ""},
        {"[2001:db8:5::1]443", ""},
        {"[192.0.2.95]x:1", ""},
        {"[]:1", ""},
        {":80", ""},
        {"", ""},
    };
    static char r[65536];
    char h[128];
    stack st;
    size_t i;
    T_CASE("web: the client's address as proxies write it, with a port too");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    ipbudget_free(&st.wb->asks[WEB_ASK_PAGE].net); /* what somebody asked for is not forgotten here */
    ipbudget_init(&st.wb->asks[WEB_ASK_PAGE].net, 1, 10000, 100, 1);
    for (i = 0; i < sizeof FORM_OF / sizeof FORM_OF[0]; i++) {
        const char *is = FORM_OF[i].is;
        if (*is)
            T_EQ_INT(has_asked(&st, is), 0);
        snprintf(h, sizeof h, "X-Forwarded-For: %s\r\n", FORM_OF[i].sent);
        req(&st, "GET", "/login", h, NULL, r, sizeof r);
        T_EQ_INT(status_of(r), 200);
        if (*is && !has_asked(&st, is))
            t_fail(__FILE__, __LINE__, "%s", FORM_OF[i].sent);
        if (has_asked(&st, "")) /* all of them together */
            t_fail(__FILE__, __LINE__, "%s", FORM_OF[i].sent);
    }
    T_EQ_INT(has_asked(&st, "2001:db8:5::1"), 0);
    T_EQ_INT(has_asked(&st, "192.0.2.95"), 0);
    stack_stop(&st);
}

static void queue_cases(void)
{
    enum { A = 150, PLACES = 128 };
    static areq a[A + 1];
    static char r[4096];
    stopper both[2];
    stack st;
    int i, busy = 0, before = 0;
    long long t0, end;
    T_CASE("web limits: a flood of pages waits in front of the workers, and only as many as there are places");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    st.wb->work.max_waiting = PLACES;
    stop_both(&st, both); /* both workers have something to do */
    t0 = loop_now_ms();
    for (i = 0; i < A; i++)
        ask_page(&st, &a[i], "192.0.2.5");
    for (end = t0 + 20000; answered(&st, a, A, t0, loop_now_ms() + 2) < A - 1 - PLACES && loop_now_ms() < end;)
        ;
    (void)answered(&st, a, A, t0, loop_now_ms() + 50); /* no others */
    for (i = 0; i < A; i++)
        busy += strstr(a[i].in, "HTTP/1.1 503") != NULL && strstr(a[i].in, "Retry-After: 2\r\n") != NULL;
    T_EQ_INT(busy, A - 1 - PLACES); /* one is with the workers */

    T_CASE("web limits: somebody else has their turn after one or two of the flood's");
    ask_page(&st, &a[A], "192.0.2.6");
    end = loop_now_ms() + 20000; /* until it has a place, and the flood one less */
    while (answered(&st, a, A, t0, loop_now_ms() + 2) < A - PLACES && loop_now_ms() < end)
        ;
    T_EQ_INT(a[A].when, -1);
    stopper_open(&both[0]);
    stopper_open(&both[1]);
    end = loop_now_ms() + 20000;
    while (a[A].when < 0 && loop_now_ms() < end)
        (void)answered(&st, a, A + 1, t0, loop_now_ms() + 2);
    T_ASSERT(a[A].when >= 0 && strstr(a[A].in, "HTTP/1.1 303") != NULL);
    for (i = 0; i < A; i++)
        before += a[i].when >= 0 && strstr(a[i].in, "HTTP/1.1 303") != NULL;
    T_ASSERT(before < 40); /* in their order it would be all 129 */
    for (i = 0; i < 2; i++)
        stopper_close(&st, &both[i]);

    T_CASE("web limits: the API says so in JSON; what waits when the server stops is freed");
    stop_both(&st, both);
    close_all(a, A + 1);
    for (i = 0; i < 130; i++)
        ask_page(&st, &a[i], "192.0.2.7");
    for (end = loop_now_ms() + 5000; st.wb->work.waiting < PLACES && loop_now_ms() < end;)
        pump(&st, 1);
    T_EQ_INT(st.wb->work.waiting, PLACES);
    req(&st, "GET", "/api/v1/flightplans", "X-Forwarded-For: 192.0.2.7\r\nAuthorization: Bearer x\r\n", NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 503);
    T_ASSERT(api_says(r, TE(web_api_busy)));
    close_all(a, 130);
    stack_stop_web(&st);
    for (i = 0; i < 2; i++)
        stopper_open(&both[i]);
    stack_free(&st);
    for (i = 0; i < 2; i++) {
        cond_destroy(&both[i].cv);
        mutex_destroy(&both[i].mu);
    }
}

/* 300 people behind one address open a page in the same moment. */
static void queue_shared(void)
{
    enum { PEOPLE = 300 };
    static areq a[PEOPLE];
    stack st;
    int i, ok = 0;
    long long t0;
    T_CASE("web limits: 300 people behind one address ask at the same moment, and all have their page");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    nap(&st, 300);
    nap(&st, 300);
    t0 = loop_now_ms();
    for (i = 0; i < PEOPLE; i++)
        ask_page(&st, &a[i], "192.0.2.5");
    T_EQ_INT(answered(&st, a, PEOPLE, t0, t0 + 10000), PEOPLE);
    for (i = 0; i < PEOPLE; i++)
        ok += strstr(a[i].in, "HTTP/1.1 303") != NULL;
    T_EQ_INT(ok, PEOPLE);
    close_all(a, PEOPLE);
    stack_stop(&st);
}

/* A provider's customer has a whole IPv6 /48: 65,536 /64s. */
static void queue_site(void)
{
    enum { PLACES = 40, HONEST = 10 };
    static areq a[PLACES], b[HONEST], c;
    char ip[64];
    stack st;
    int i, before = 0;
    long long t0, end;
    T_CASE("web limits: a /48 that asks from all its /64s has one turn after the other, and gives way when it is full");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    st.wb->work.max_waiting = PLACES;
    nap(&st, 300);
    nap(&st, 300);
    t0 = loop_now_ms();
    for (i = 0; i < PLACES; i++) {
        snprintf(ip, sizeof ip, "2001:db8:5:%d::1", i < 5 ? 1 : i);
        ask_page(&st, &a[i], ip);
    }
    ask_page(&st, &c, "2001:db8:5:7777::1"); /* full, but one /64 of them has five */
    for (i = 0; i < HONEST; i++) {
        snprintf(ip, sizeof ip, "192.0.2.%d", i + 1);
        ask_page(&st, &b[i], ip);
    }
    end = loop_now_ms() + 5000;
    while (answered(&st, b, HONEST, t0, loop_now_ms() + 2) < HONEST && loop_now_ms() < end)
        ;
    for (i = 0; i < HONEST; i++)
        T_ASSERT(strstr(b[i].in, "HTTP/1.1 303") != NULL);
    T_EQ_INT(answered(&st, &c, 1, t0, loop_now_ms() + 5000), 1);
    T_ASSERT(strstr(c.in, "HTTP/1.1 303") != NULL);
    T_EQ_INT(answered(&st, a, PLACES, t0, loop_now_ms() + 5000), PLACES);
    for (i = 0; i < PLACES; i++)
        before += strstr(a[i].in, "HTTP/1.1 303") != NULL;
    T_ASSERT(before >= PLACES - HONEST - 1 && before <= PLACES - HONEST + 1);
    close_all(a, PLACES);
    close_all(b, HONEST);
    sock_close(c.s);
    stack_stop(&st);
}

static sock_t watch(stack *st, const char *ip)
{
    char rq[256];
    sock_t c = sock_connect_loopback(st->http_port);
    snprintf(rq, sizeof rq, "GET /api/v1/live HTTP/1.1\r\nX-Forwarded-For: %s\r\n\r\n", ip);
    sock_set_nonblocking(c);
    sock_send(c, rq, strlen(rq));
    pump(st, 2);
    return c;
}

/* Is it still a stream? */
static int watches(sock_t c)
{
    static char r[8192];
    char first[16] = "";
    long n;
    while ((n = sock_recv(c, r, sizeof r)) > 0)
        if (!first[0])
            memcpy(first, r, n < 15 ? (size_t)n : 15u);
    return n == -1 && strncmp(first, "HTTP/1.1 503", 12) != 0;
}

/* Everybody at an event has the overview open. */
static void live_shared(void)
{
    enum { PEOPLE = 300 };
    static sock_t c[PEOPLE];
    stack st;
    int i, open = 0;
    T_CASE("live stream: 300 people behind one address all have it");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < PEOPLE; i++)
        c[i] = watch(&st, "192.0.2.1");
    pump(&st, 5);
    T_EQ_INT((int)web_watchers(st.wb), PEOPLE);
    for (i = 0; i < PEOPLE; i++) {
        open += watches(c[i]);
        sock_close(c[i]);
    }
    T_EQ_INT(open, PEOPLE);
    stack_stop(&st);
}

/* Somebody has a /48 and opens a stream from each of its /64s. */
static void live_site(void)
{
    enum { PLACES = 40, HONEST = 20 };
    static sock_t a[PLACES], b[HONEST], c, d;
    char ip[64];
    stack st;
    int i, left = 0;
    T_CASE("live stream: a /48 with all places gives them up like one address, first where it has the most");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    st.wb->max_subs = PLACES;
    for (i = 0; i < PLACES; i++) {
        snprintf(ip, sizeof ip, "2001:db8:5:%d::1", i < 5 ? 1 : i);
        a[i] = watch(&st, ip);
    }
    c = watch(&st, "2001:db8:5:7777::1"); /* one of them, for the /64 with five */
    pump(&st, 10);
    T_ASSERT(watches(c));
    T_ASSERT(!watches(a[0]) && watches(a[1]));
    for (i = 0; i < HONEST; i++) {
        snprintf(ip, sizeof ip, "192.0.2.%d", i + 1);
        b[i] = watch(&st, ip);
    }
    d = watch(&st, "192.0.2.1"); /* one more would be more than its share of what is left */
    pump(&st, 10);
    T_EQ_INT((int)web_watchers(st.wb), PLACES);
    for (i = 0; i < HONEST; i++) {
        T_ASSERT(watches(b[i]));
        sock_close(b[i]);
    }
    T_ASSERT(watches(d)); /* two, and the /48 has twenty */
    for (i = 0; i < PLACES; i++) {
        left += watches(a[i]);
        sock_close(a[i]);
    }
    T_EQ_INT(left + watches(c), PLACES - HONEST - 1);
    T_ASSERT(!watches(a[2]));
    sock_close(c);
    sock_close(d);
    stack_stop(&st);
}

static void live_share(void)
{
    enum { PLACES = 64 };
    static sock_t c[PLACES + 1];
    stack st;
    int i, open = 0;
    T_CASE("live stream: when all places are taken who has most gives one up, and it is no use to ask for more");
    many_conns = 1;
    max_conns = 4 * PLACES;
    i = stack_start(&st);
    many_conns = 0;
    max_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    T_EQ_INT((int)st.wb->max_subs, 1024);
    web_set_http(st.wb, st.http); /* where descriptors are few, half of the connections stay for pages */
    T_EQ_INT((int)st.wb->max_subs, 2 * PLACES);
    st.wb->max_subs = PLACES;
    for (i = 0; i <= PLACES; i++)
        c[i] = watch(&st, "192.0.2.1");
    pump(&st, 5);
    T_EQ_INT((int)web_watchers(st.wb), PLACES);
    T_ASSERT(!watches(c[PLACES])); /* its 65th: refused, and none of the others is gone */
    sock_close(c[PLACES]);
    c[PLACES] = watch(&st, "192.0.2.2");
    pump(&st, 10);
    T_EQ_INT((int)web_watchers(st.wb), PLACES);
    T_ASSERT(watches(c[PLACES]));
    T_ASSERT(!watches(c[0]));
    for (i = 0; i <= PLACES; i++) {
        open += watches(c[i]);
        sock_close(c[i]);
    }
    T_EQ_INT(open, PLACES);
    stack_stop(&st);
}

/* A supervisor's page is made anew each time; the others' tables are shared. */
static void shared_tables(void)
{
    enum { N = 101 };
    static char r[262144];
    static sock_t c[N];
    stack st;
    int i;
    char lines[256];
    T_CASE("overview: with many people online its tables are made once a second");
    many_conns = 1;
    i = stack_start(&st);
    many_conns = 0;
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < N; i++) {
        int cid = 1 + i % 2; /* one account may not log in 101 times in a second */
        snprintf(lines, sizeof lines, "$IDTAB%03d:SERVER:de1e:Test:1:0:%d:1\r\n#APTAB%03d:SERVER:%d:%s:1:101:2:N\r\n",
                 i, cid, i, cid, cid == 1 ? "adminpass" : "pilotpass");
        c[i] = fsd_login(&st, lines);
    }
    T_EQ_INT((int)fsd_count(st.fsd), N);
    settle(&st);
    req(&st, "GET", "/", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "TAB000") != NULL && strstr(r, "TAB100") != NULL && strstr(r, "live.js") != NULL);
    sock_close(c[0]);
    pump(&st, 10);
    T_EQ_INT((int)fsd_count(st.fsd), N - 1);
    req(&st, "GET", "/", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "TAB000") != NULL && strstr(r, "live.js") != NULL); /* the live stream takes it away */
    settle(&st);
    req(&st, "GET", "/", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "TAB000") == NULL && strstr(r, "TAB100") != NULL);
    sock_close(c[1]);
    pump(&st, 10);
    T_EQ_INT((int)fsd_count(st.fsd), N - 2); /* now few enough to be exact */
    req(&st, "GET", "/", NULL, NULL, r, sizeof r);
    T_ASSERT(strstr(r, "TAB001") == NULL && strstr(r, "TAB100") != NULL);
    for (i = 2; i < N; i++)
        sock_close(c[i]);
    stack_stop(&st);
}

/* Sign in at the website from an address of its own; the session's cookie. */
static int sign_in(stack *st, int i, char *cookie, size_t cap)
{
    static char r[65536];
    char h[128];
    const char *p, *e;
    snprintf(h, sizeof h, "X-Forwarded-For: 198.51.100.%d\r\nContent-Type: application/x-www-form-urlencoded\r\n", i);
    req(st, "POST", "/login", h, "cid=2&password=pilotpass", r, sizeof r);
    p = strstr(r, "ofsd_session=");
    e = p != NULL ? strchr(p, ';') : NULL;
    if (e == NULL || (size_t)(e - p) + 16 > cap)
        return -1;
    snprintf(cookie, cap, "Cookie: %.*s\r\n", (int)(e - p), p);
    return 0;
}

static void session_cap(void)
{
    static char r[65536];
    char first[160], second[160], more[160];
    stack st;
    int i;
    T_CASE("web sessions: the 101st sign-in of an account signs out its oldest");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    T_EQ_INT(sign_in(&st, 1, first, sizeof first), 0);
    settle(&st); /* times are kept in seconds */
    T_EQ_INT(sign_in(&st, 2, second, sizeof second), 0);
    settle(&st);
    for (i = 3; i <= 100; i++)
        T_EQ_INT(sign_in(&st, i, more, sizeof more), 0);
    req(&st, "GET", "/account", first, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_EQ_INT(sign_in(&st, 101, more, sizeof more), 0);
    req(&st, "GET", "/account", first, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    req(&st, "GET", "/account", second, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    req(&st, "GET", "/account", more, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    stack_stop(&st);
}

static void bodies(void)
{
    static const struct { const char *head; int status; } CASES[] = {
        {"GET / HTTP/1.1\r\nContent-Length: 1025\r\n\r\n", 413},
        {"DELETE /x HTTP/1.1\r\nContent-Length: 1025\r\n\r\n", 413},
        {"POST /login HTTP/1.1\r\nContent-Length: 8193\r\n\r\n", 413},
        {"POST /api/v1/user/create HTTP/1.1\r\nContent-Length: 16385\r\n\r\n", 413},
        {"PATCH /api/v1/user/update HTTP/1.1\r\nContent-Length: 16385\r\n\r\n", 413},
        {"POST /flightplans HTTP/1.1\r\nContent-Length: 65537\r\n\r\n", 413},
    };
    static char r[4096], rq[70000];
    stack st;
    size_t i;
    T_CASE("bodies: refused by the first lines of the request, before they are sent");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        raw_http(&st, CASES[i].head, strlen(CASES[i].head), r, sizeof r);
        T_EQ_INT(status_of(r), CASES[i].status);
    }
    i = (size_t)snprintf(rq, sizeof rq, "POST /flightplans HTTP/1.1\r\nContent-Length: 65000\r\n\r\n");
    memset(rq + i, 'x', 65000);
    raw_http(&st, rq, i + 65000, r, sizeof r);
    T_EQ_INT(status_of(r), 303); /* a long route is read (and whoever sent it is to sign in) */
    stack_stop(&st);
}

static void check_cases(void)
{
    /* checks: how many times somebody has to be on the thread of the checks */
    static const struct { const char *path, *type, *body; int status, checks; } KIND[] = {
        {"/j", FORM, "cid=2&password=pilotpass", 200, 0},
        {"/j", FORM, "cid=3&password=thirdpass", 403, 0}, /* suspended, and says so to the right password */
        {"/api/v1/auth/login", "json", "{\"cid\":2,\"password\":\"pilotpass\"}", 200, 0},
        {"/login", FORM, "cid=2&password=pilotpass", 303, 0},
        {"/j", FORM, "cid=2&password=nope", 401, 1},
        {"/j", FORM, "cid=999&password=nope", 401, 1}, /* no such account */
        {"/j", FORM, "cid=4&password=nope", 401, 1},   /* an account without a password */
        {"/api/v1/fsd-jwt", FORM, "cid=3&password=nope", 401, 1},
        {"/api/v1/auth/login", "json", "{\"cid\":2,\"password\":\"nope\"}", 401, 1},
        {"/api/v1/auth/login", "json", "{\"cid\":999,\"password\":\"nope\"}", 401, 1},
        {"/api/v1/auth/login", "json", "{\"cid\":3,\"password\":\"thirdpass\"}", 401, 1}, /* suspended: the same answer */
        {"/login", FORM, "cid=2&password=nope", 401, 1},
        {"/login", FORM, "cid=999&password=nope", 401, 1},
        {"/login", FORM, "cid=3&password=thirdpass", 401, 1},
        {"/j", FORM, "cid=5&password=nope", 401, 1}, /* nobody has logged in as 5: this takes a bcrypt */
    };
    enum { KINDS = sizeof KIND / sizeof KIND[0] };
    static areq a[KINDS];
    static char resp[262144], longer[8300]; /* a form with a password has at most 8 KiB */
    stack st;
    store_user u;
    pwmem_stats m0, m1;
    pwpace_stats p0, p1;
    stopper sp;
    char cookie[200], csrf[65], body[256], addr[32];
    const char *p;
    long long t0;
    int i, n;

    T_CASE("web checks: start");
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    for (i = 3; i <= 5; i++) {
        memset(&u, 0, sizeof u);
        u.cid = i;
        u.network_rating = i == 3 ? 0 : 1;
        if (i == 4)
            memcpy(u.password_hash, "x", 2);
        else
            T_EQ_INT(auth_hash_password(slice_cstr("thirdpass"), u.password_hash), 0);
        T_EQ_INT(store_user_create(st.d, &u), 0);
    }
    req(&st, "POST", "/j", "Content-Type: application/" FORM "\r\n", "cid=2&password=pilotpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    req(&st, "POST", "/j", "Content-Type: application/" FORM "\r\n", "cid=3&password=thirdpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 403);

    T_CASE("web checks: whoever needs none is answered while the others wait for theirs");
    pwmem_get_stats(st.a.mem, &m0);
    pwpace_get_stats(st.a.pace, &p0);
    stopper_put(&st, &sp);
    t0 = loop_now_ms();
    for (i = 0; i < KINDS; i++) {
        snprintf(addr, sizeof addr, "198.51.100.%d", i + 1);
        ask(&st, &a[i], KIND[i].path, KIND[i].type, addr, "", KIND[i].body);
    }
    T_EQ_INT(answered(&st, a, 4, t0, t0 + 10000), 4);
    wait_checks(&st, MAX_PASSWORD_JOBS, 11 - MAX_PASSWORD_JOBS);
    T_EQ_INT(answered(&st, a, KINDS, t0, t0), 0); /* `until` has passed: it looks at nothing */
    for (i = 4; i < KINDS; i++)
        T_EQ_INT(a[i].when, -1);

    T_CASE("web checks: each refused password is one check, whatever the reason");
    stopper_close(&st, &sp);
    T_EQ_INT(answered(&st, a, KINDS, t0, t0 + 20000), KINDS);
    for (n = 0, i = 0; i < KINDS; i++) {
        T_EQ_INT(status_of(a[i].in), KIND[i].status);
        n += KIND[i].checks;
    }
    close_all(a, KINDS);
    pwmem_get_stats(st.a.mem, &m1);
    pwpace_get_stats(st.a.pace, &p1);
    T_EQ_INT((long long)(m1.bcrypts - m0.bcrypts), 1); /* for the account that nobody had logged in to */
    T_EQ_INT((long long)(m1.bcrypts - m0.bcrypts + p1.bcrypts - p0.bcrypts + p1.sleeps - p0.sleeps), n);
    T_ASSERT(p1.sleeps - p0.sleeps >= 5); /* some bcrypts for nothing, until it is known how long they take */
    T_EQ_INT((long long)(m1.wrong - m0.wrong), 4);
    req(&st, "GET", "/metrics", NULL, NULL, resp, sizeof resp);
    T_ASSERT(strstr(resp, "openfsd_password_checks_total{by=\"bcrypt\"} 3\n") != NULL);
    T_ASSERT(strstr(resp, "openfsd_passwords_remembered 2\n") != NULL);

    T_CASE("web checks: a wrong current password when it is to be changed");
    req(&st, "POST", "/login", "Content-Type: application/" FORM "\r\n", "cid=2&password=pilotpass", resp, sizeof resp);
    p = strstr(resp, "Set-Cookie: " SESSION_COOKIE "=");
    T_ASSERT(p != NULL);
    snprintf(cookie, sizeof cookie, "Cookie: %.*s\r\n", p ? (int)strcspn(p + 12, ";") : 0, p ? p + 12 : "");
    req(&st, "GET", "/account", cookie, NULL, resp, sizeof resp);
    T_ASSERT(csrf_of(resp, csrf) == 0);
    snprintf(body, sizeof body, "csrf=%s&current=nope&password=anotherpass", csrf);
    t0 = loop_now_ms();
    ask(&st, &a[0], "/account/password", FORM, "198.51.100.100", cookie, body);
    T_EQ_INT(answered(&st, a, 1, t0, t0 + 10000), 1);
    T_EQ_INT(status_of(a[0].in), 303);
    close_all(a, 1);
    pwpace_get_stats(st.a.pace, &p0);
    T_EQ_INT((long long)(p0.bcrypts + p0.sleeps - p1.bcrypts - p1.sleeps), 1);

    T_CASE("web checks: after the change the old password is refused and the new one is right");
    snprintf(body, sizeof body, "csrf=%s&current=pilotpass&password=anotherpass", csrf);
    ask(&st, &a[0], "/account/password", FORM, "198.51.100.100", cookie, body);
    T_EQ_INT(answered(&st, a, 1, t0, t0 + 10000), 1);
    close_all(a, 1);
    ask(&st, &a[0], "/j", FORM, "198.51.100.102", "", "cid=2&password=pilotpass");
    ask(&st, &a[1], "/j", FORM, "198.51.100.103", "", "cid=2&password=anotherpass");
    T_EQ_INT(answered(&st, a, 2, t0, t0 + 20000), 2);
    T_EQ_INT(status_of(a[0].in), 401);
    T_EQ_INT(status_of(a[1].in), 200);
    close_all(a, 2);

    T_CASE("web checks: a form that is changed after its session ended changes nothing");
    /* The password is right and not remembered: the account is looked at again after the check. */
    pwmem_free(st.a.mem);
    st.a.mem = pwmem_new(0);
    req(&st, "POST", "/login", "Content-Type: application/" FORM "\r\n", "cid=2&password=anotherpass", resp, sizeof resp);
    p = strstr(resp, "Set-Cookie: " SESSION_COOKIE "=");
    T_ASSERT(p != NULL);
    snprintf(cookie, sizeof cookie, "Cookie: %.*s\r\n", p ? (int)strcspn(p + 12, ";") : 0, p ? p + 12 : "");
    req(&st, "GET", "/account", cookie, NULL, resp, sizeof resp);
    T_ASSERT(csrf_of(resp, csrf) == 0);
    pwmem_free(st.a.mem);
    st.a.mem = pwmem_new(0);
    stopper_put(&st, &sp);
    snprintf(body, sizeof body, "csrf=%s&current=anotherpass&password=thirdpassword", csrf);
    ask(&st, &a[0], "/account/password", FORM, "198.51.100.107", cookie, body);
    wait_checks(&st, 1, 0);
    store_session_delete_cid_except(st.d, 2, NULL);
    stopper_close(&st, &sp);
    t0 = loop_now_ms();
    T_EQ_INT(answered(&st, a, 1, t0, t0 + 10000), 1);
    close_all(a, 1);
    req(&st, "POST", "/j", "Content-Type: application/" FORM "\r\n", "cid=2&password=anotherpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);

    T_CASE("web checks: a wrong password is a wrong one, also if the session of the form ended meanwhile");
    req(&st, "POST", "/login", "Content-Type: application/" FORM "\r\n", "cid=2&password=anotherpass", resp, sizeof resp);
    p = strstr(resp, "Set-Cookie: " SESSION_COOKIE "=");
    T_ASSERT(p != NULL);
    snprintf(cookie, sizeof cookie, "Cookie: %.*s\r\n", p ? (int)strcspn(p + 12, ";") : 0, p ? p + 12 : "");
    req(&st, "GET", "/account", cookie, NULL, resp, sizeof resp);
    T_ASSERT(csrf_of(resp, csrf) == 0);
    for (i = 0; i < 2; i++) { /* the right one: nothing to count */
        const char *from = i ? "198.51.100.121" : "198.51.100.120";
        long long now;
        int left, fresh;
        pwmem_free(st.a.mem);
        st.a.mem = pwmem_new(0);
        stopper_put(&st, &sp);
        snprintf(body, sizeof body, "csrf=%s&current=%s&password=thirdpassword", csrf, i ? "nope" : "anotherpass");
        ask(&st, &a[0], "/account/password", FORM, from, cookie, body);
        wait_checks(&st, 1, 0);
        store_session_delete_cid_except(st.d, 2, NULL);
        stopper_close(&st, &sp);
        t0 = loop_now_ms();
        T_EQ_INT(answered(&st, a, 1, t0, t0 + 10000), 1);
        close_all(a, 1);
        now = loop_now_ms();
        left = tries_left(st.wb->guard, PWG_LANE_NONE, 2, from, now);
        fresh = tries_left(st.wb->guard, PWG_LANE_NONE, 2, "198.51.100.122", now); /* nobody was there */
        T_ASSERT(fresh > 0 && (i ? left == fresh - 1 : left >= fresh));
        if (i == 0) {
            req(&st, "POST", "/login", "Content-Type: application/" FORM "\r\n", "cid=2&password=anotherpass", resp,
                sizeof resp);
            p = strstr(resp, "Set-Cookie: " SESSION_COOKIE "=");
            T_ASSERT(p != NULL);
            snprintf(cookie, sizeof cookie, "Cookie: %.*s\r\n", p ? (int)strcspn(p + 12, ";") : 0, p ? p + 12 : "");
            req(&st, "GET", "/account", cookie, NULL, resp, sizeof resp);
            T_ASSERT(csrf_of(resp, csrf) == 0);
        }
    }

    req(&st, "POST", "/j", "Content-Type: application/" FORM "\r\n", "cid=2&password=anotherpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200); /* and it is remembered, for what follows */

    T_CASE("web checks: more than its limit is refused to an address, and far too long a form to everybody");
    pwg_set_lane(st.wb->guard, PWG_LANE_WEB, PASSWORD_BURST, 1); /* hardly refilled, however slow this machine is */
    for (n = 0, i = 0; i < 13; i++)
        ask(&st, &a[i], "/j", FORM, "198.51.100.106", "", "cid=2&password=nope");
    t0 = loop_now_ms();
    T_EQ_INT(answered(&st, a, 13, t0, t0 + 20000), 13);
    for (i = 0; i < 13; i++)
        n += status_of(a[i].in) == 429;
    T_ASSERT(n >= 2);
    close_all(a, 13);
    memset(longer, 'x', sizeof longer - 1u);
    memcpy(longer, "cid=2&password=", 15);
    req(&st, "POST", "/j", "Content-Type: application/" FORM "\r\n", longer, resp, sizeof resp);
    T_EQ_INT(status_of(resp), 413);

    T_CASE("web checks: when as many wait as may, others are told that it is busy, and who needs no check is not");
    jobgate_free(st.wb->pw_gate);
    st.wb->pw_gate = jobgate_new(st.w, 1, 1);
    stopper_put(&st, &sp);
    ask(&st, &a[0], "/j", FORM, "198.51.100.110", "", "cid=999&password=nope");
    wait_checks(&st, 1, 0);
    ask(&st, &a[1], "/login", FORM, "198.51.100.111", "", "cid=2&password=nope");
    wait_checks(&st, 1, 1);
    ask(&st, &a[2], "/j", FORM, "198.51.100.112", "", "cid=2&password=nope");
    ask(&st, &a[3], "/login", FORM, "198.51.100.113", "", "cid=999&password=nope");
    ask(&st, &a[4], "/j", FORM, "198.51.100.114", "", "cid=2&password=anotherpass");
    t0 = loop_now_ms();
    T_EQ_INT(answered(&st, a + 2, 3, t0, t0 + 10000), 3);
    T_EQ_INT(status_of(a[2].in), 503);
    T_ASSERT(strstr(a[2].in, "text/plain") != NULL);
    T_EQ_INT(status_of(a[3].in), 503);
    T_ASSERT(strstr(a[3].in, "text/html") != NULL); /* a page, for people */
    T_EQ_INT(status_of(a[4].in), 200);
    T_ASSERT(a[0].when < 0 && a[1].when < 0);
    close_all(a + 2, 3);

    T_CASE("web checks: a client that leaves, and a server that stops, while checks wait");
    close_all(a, 1);
    pump(&st, 5);
    ask(&st, &a[0], "/j", FORM, "198.51.100.115", "", "cid=999&password=nope");
    pump(&st, 5);
    stopper_open(&sp);
    stack_stop(&st); /* ASan: nothing is lost, and nothing used after */
    cond_destroy(&sp.cv);
    mutex_destroy(&sp.mu);
    close_all(a, 2);
}

/* ---- an account that is changed ---- */

/* The store as it is, and something of the test's own right before one call. */
static struct {
    const store_ops *real;
    store_ops mine;
    int at_session, at_token; /* the account is changed right before its web session, or token, is made */
    int cid, reads, at_read;  /* it is suspended, and has another password, right before its at_read-th read */
} between;

static void change_now(store *s, int cid)
{
    store_user u;
    T_EQ_INT(between.real->user_get(s, cid, &u), 0);
    u.token_epoch++;
    T_EQ_INT(between.real->user_update(s, &u), 0);
    T_EQ_INT(between.real->session_delete_cid(s, cid), 0);
    T_EQ_INT(between.real->token_delete_cid(s, cid), 0);
}

static int session_create_late(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                               long long expires_at)
{
    if (between.at_session) {
        between.at_session = 0;
        change_now(s, cid);
    }
    return between.real->session_create(s, id_hash, cid, csrf, expires_at);
}

static int token_create_late(store *s, int cid, const char *name, const unsigned char hash[32], long long created_at,
                             long long expires_at, long long *id)
{
    if (between.at_token) {
        between.at_token = 0;
        change_now(s, cid);
    }
    return between.real->token_create(s, cid, name, hash, created_at, expires_at, id);
}

#define SUSPENDED_HASH "$2a$12$their own"

static int user_get_late(store *s, int cid, store_user *out)
{
    if (cid == between.cid && ++between.reads == between.at_read) {
        store_user u;
        T_EQ_INT(between.real->user_get(s, cid, &u), 0);
        u.network_rating = 0;
        u.token_epoch++;
        snprintf(u.password_hash, sizeof u.password_hash, "%s", SUSPENDED_HASH);
        snprintf(u.last_name, sizeof u.last_name, "%s", "Theirs");
        T_EQ_INT(between.real->user_update(s, &u), 0);
    }
    return between.real->user_get(s, cid, out);
}

static void between_begin(stack *st)
{
    memset(&between, 0, sizeof between);
    between.real = st->d->ops;
    between.mine = *st->d->ops;
    between.mine.session_create = session_create_late;
    between.mine.token_create = token_create_late;
    between.mine.user_get = user_get_late;
    st->d->ops = &between.mine;
}

/* The account as it was, and who suspends it at its at-th read from now. */
static void suspend_at(stack *st, const store_user *was, int at)
{
    store_user now;
    between.cid = 0;
    T_EQ_INT(store_user_get(st->d, was->cid, &now), 0);
    now.network_rating = was->network_rating;
    memcpy(now.password_hash, was->password_hash, sizeof now.password_hash);
    T_EQ_INT(store_user_update(st->d, &now), 0);
    between.cid = was->cid;
    between.reads = 0;
    between.at_read = at;
}

/* Sign in: the Cookie header, and the token of its forms. */
static void sign_in_as(stack *st, const char *form, char cookie[200], char csrf[65]);

/* An account is suspended and gets another password while a request that
 * changes it hashes one: nothing of that is undone. */
static void edited_meanwhile(stack *st, const char *adm, const char *adm_csrf, const char *bearer)
{
    static char r[262144];
    store_user was, now;
    char cookie[200], csrf[65], hdr[300], body[400];
    int k;
    T_CASE("web accounts: a suspension that comes while an account is edited holds");
    memset(&was, 0, sizeof was);
    was.cid = 20;
    was.network_rating = 5;
    T_EQ_INT(auth_hash_password(slice_cstr("thirdpass"), was.password_hash), 0);
    T_EQ_INT(store_user_create(st->d, &was), 0);
    between_begin(st);

    suspend_at(st, &was, 2);
    req(st, "PATCH", "/api/v1/user/update", bearer, "{\"cid\":20,\"password\":\"anotherpass\",\"first_name\":\"Ada\"}",
        r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_EQ_INT(store_user_get(st->d, 20, &now), 0);
    T_ASSERT(between.reads >= 2);
    T_EQ_INT(now.network_rating, 0);
    T_EQ_STR(now.first_name, "Ada");
    T_EQ_STR(now.last_name, "Theirs");
    T_ASSERT(strcmp(now.password_hash, SUSPENDED_HASH) != 0); /* what was asked for is done */

    snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", adm);
    snprintf(body, sizeof body, "csrf=%s&network_rating=5&first_name=Eve&last_name=Theirs", adm_csrf);
    suspend_at(st, &was, 2);
    req(st, "POST", "/users/20", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    T_EQ_INT(store_user_get(st->d, 20, &now), 0);
    T_EQ_INT(now.network_rating, 0);
    T_EQ_STR(now.first_name, "Eve");
    T_EQ_STR(now.password_hash, SUSPENDED_HASH);

    T_CASE("web accounts: nor does the account's own new password undo it, whenever it comes");
    snprintf(body, sizeof body, "%s", "cid=20&password=thirdpass");
    for (k = 1; k < 9; k++) {
        suspend_at(st, &was, 0);
        sign_in_as(st, body, cookie, csrf);
        snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", cookie);
        {
            char form[200];
            snprintf(form, sizeof form, "csrf=%s&current=thirdpass&password=anotherpass", csrf);
            suspend_at(st, &was, k);
            req(st, "POST", "/account/password", hdr, form, r, sizeof r);
        }
        if (between.reads < k)
            break; /* it reads the account fewer times */
        T_EQ_INT(store_user_get(st->d, 20, &now), 0);
        T_EQ_INT(now.network_rating, 0);
        T_EQ_STR(now.password_hash, SUSPENDED_HASH);
    }
    T_EQ_INT(k, 5); /* four looks, the last of them after the password is hashed */
    st->d->ops = between.real;
}

static void sign_in_as(stack *st, const char *form, char cookie[200], char csrf[65])
{
    static char r[262144];
    const char *p;
    req(st, "POST", "/login", "Content-Type: application/" FORM "\r\n", form, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    p = strstr(r, "Set-Cookie: " SESSION_COOKIE "=");
    T_ASSERT(p != NULL);
    snprintf(cookie, 200, "Cookie: %.*s\r\n", p ? (int)strcspn(p + 12, ";") : 0, p ? p + 12 : "");
    req(st, "GET", "/account", cookie, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    T_ASSERT(csrf_of(r, csrf) == 0);
}

/* Was the v2 server told that this account was changed, and why? With the
 * epoch that it has now (0: with one that it never had). */
static int v2_told(stack *st, int cid, unsigned was)
{
    v2srv_account a;
    store_user u;
    size_t i;
    for (i = 0; v2srv_account_at(st->v2, i, &a); i++) {
        if (a.cid != cid)
            continue;
        if (store_user_get(st->d, cid, &u) == 0)
            T_EQ_INT((long long)a.epoch, u.token_epoch);
        else
            T_ASSERT(a.epoch - was > 1u && a.epoch - was < FSD_EPOCHS_LATER); /* another change came right before, unseen */
        return a.why;
    }
    return 0;
}

static void login_nobody(void *ud, const v2srv_login_req *rq, v2srv_login_done done, void *ctx)
{
    (void)ud;
    (void)rq;
    (void)done;
    (void)ctx;
}

static void account_cases(void)
{
    enum { FIRST = 3, LAST = 10 };
    static char r[262144];
    stack st;
    store_user u;
    char adm[200], adm_csrf[65], cookie[200], csrf[65], hdr[300], body[400], line[200], tok[64];
    unsigned was[LAST + 1];
    size_t n;
    sock_t pc;
    int i;

    T_CASE("web accounts: start");
    with_v2 = 1;
    i = stack_start(&st);
    with_v2 = 0;
    if (i != 0 || st.v2 == NULL) {
        t_fail(__FILE__, __LINE__, "stack");
        return;
    }
    for (i = FIRST; i <= LAST; i++) {
        memset(&u, 0, sizeof u);
        u.cid = i;
        u.network_rating = 5;
        T_EQ_INT(auth_hash_password(slice_cstr("thirdpass"), u.password_hash), 0);
        T_EQ_INT(store_user_create(st.d, &u), 0);
        was[i] = (unsigned)u.token_epoch;
    }
    sign_in_as(&st, "cid=1&password=adminpass", adm, adm_csrf);
    {
        char access[2048];
        static char bearer[2300];
        req(&st, "POST", "/api/v1/auth/login", "Content-Type: application/json\r\n",
            "{\"cid\":1,\"password\":\"adminpass\"}", r, sizeof r);
        T_ASSERT(json_field(r, "access_token", access, sizeof access) == 0);
        snprintf(bearer, sizeof bearer, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", access);

        T_CASE("web accounts: a changed account is one everywhere: by the API");
        req(&st, "PATCH", "/api/v1/user/update", bearer, "{\"cid\":3,\"password\":\"anotherpass\"}", r, sizeof r);
        T_EQ_INT(status_of(r), 200);
        T_EQ_INT(v2_told(&st, 3, was[3]), V2SRV_ACCOUNT_CHANGED);
        req(&st, "PATCH", "/api/v1/user/update", bearer, "{\"cid\":4,\"network_rating\":0}", r, sizeof r);
        T_EQ_INT(status_of(r), 200);
        T_EQ_INT(v2_told(&st, 4, was[4]), V2SRV_ACCOUNT_CHANGED);
        req(&st, "PATCH", "/api/v1/user/update", bearer, "{\"cid\":5,\"network_rating\":7,\"first_name\":\"Ada\"}", r,
            sizeof r);
        T_EQ_INT(status_of(r), 200);
        T_EQ_INT(v2_told(&st, 5, was[5]), 0); /* nothing that anybody has to go for */
        req(&st, "DELETE", "/api/v1/user/6", bearer, NULL, r, sizeof r);
        T_EQ_INT(status_of(r), 200);
        T_EQ_INT(v2_told(&st, 6, was[6]), V2SRV_ACCOUNT_DELETED);
        edited_meanwhile(&st, adm, adm_csrf, bearer);
    }

    T_CASE("web accounts: and by the pages");
    snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", adm);
    snprintf(body, sizeof body, "csrf=%s&network_rating=5&first_name=Ada", adm_csrf);
    req(&st, "POST", "/users/7", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    T_EQ_INT(v2_told(&st, 7, was[7]), 0);
    snprintf(body, sizeof body, "csrf=%s&network_rating=2", adm_csrf);
    req(&st, "POST", "/users/7", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    T_EQ_INT(v2_told(&st, 7, was[7]), V2SRV_ACCOUNT_CHANGED);
    snprintf(body, sizeof body, "csrf=%s&confirm=yes", adm_csrf);
    req(&st, "POST", "/users/8/delete", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    T_EQ_INT(v2_told(&st, 8, was[8]), V2SRV_ACCOUNT_DELETED);

    T_CASE("web accounts: somebody who changes their own password is disconnected, whoever else is them");
    snprintf(line, sizeof line, "$IDOWN%d:SERVER:de1e:Test:1:0:9:1\r\n#APOWN%d:SERVER:9:thirdpass:1:101:2:Own\r\n", 9, 9);
    pc = fsd_login(&st, line);
    n = fsd_count(st.fsd);
    T_EQ_INT((long long)n, 1);
    sign_in_as(&st, "cid=9&password=thirdpass", cookie, csrf);
    snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", cookie);
    snprintf(body, sizeof body, "csrf=%s&current=nope&password=anotherpass", csrf);
    req(&st, "POST", "/account/password", hdr, body, r, sizeof r);
    T_EQ_INT((long long)fsd_count(st.fsd), 1);
    T_EQ_INT(v2_told(&st, 9, was[9]), 0);
    snprintf(body, sizeof body, "csrf=%s&current=thirdpass&password=anotherpass", csrf);
    req(&st, "POST", "/account/password", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    pump(&st, 20);
    T_EQ_INT((long long)fsd_count(st.fsd), 0);
    T_EQ_INT(v2_told(&st, 9, was[9]), V2SRV_ACCOUNT_PASSWORD);
    sock_close(pc);
    req(&st, "GET", "/account", cookie, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200); /* the browser it was changed in stays signed in */

    T_CASE("web accounts: nobody signs in with the password from before a change that came meanwhile");
    between_begin(&st);
    between.at_session = 1;
    req(&st, "POST", "/login", "Content-Type: application/" FORM "\r\n", "cid=10&password=thirdpass", r, sizeof r);
    T_EQ_INT(between.at_session, 0);
    T_EQ_INT(status_of(r), 401);
    T_ASSERT(strstr(r, "Set-Cookie: " SESSION_COOKIE "=") == NULL);
    sign_in_as(&st, "cid=10&password=thirdpass", cookie, csrf); /* here it is still the right one */

    T_CASE("web accounts: nor gets an API token for good");
    snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", cookie);
    snprintf(body, sizeof body, "csrf=%s&name=ci", csrf);
    between.at_token = 1;
    req(&st, "POST", "/tokens", hdr, body, r, sizeof r);
    T_EQ_INT(between.at_token, 0);
    T_ASSERT(strstr(r, "ofsd_") == NULL || strstr(r, "ofsd_session") != NULL);
    {
        store_token toks[2];
        int k = -1;
        T_EQ_INT(store_token_list(st.d, 10, toks, 2, &k), 0);
        T_EQ_INT(k, 0);
        T_EQ_INT(store_user_get(st.d, 10, &u), 0);
        T_EQ_INT(auth_api_token_create_for(&st.a, &u, "ci", 0, tok, &toks[0].id), 0);
    }
    st.d->ops = between.real;

    T_CASE("web accounts: a suspended account can do nothing here with what it has, not even with a token");
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\n", tok);
    req(&st, "GET", "/api/v1/tokens", hdr, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 200);
    sign_in_as(&st, "cid=10&password=thirdpass", cookie, csrf);
    u.network_rating = 0;
    T_EQ_INT(store_user_update(st.d, &u), 0);
    req(&st, "GET", "/api/v1/tokens", hdr, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 401);
    req(&st, "GET", "/account", cookie, NULL, r, sizeof r);
    T_EQ_INT(status_of(r), 303);

    T_CASE("web accounts: on an edge they are its website's alone, and nobody who flies there goes for them");
    u.network_rating = 5;
    T_EQ_INT(store_user_update(st.d, &u), 0);
    pc = fsd_login(&st, "$IDEDG1:SERVER:de1e:Test:1:0:10:1\r\n#APEDG1:SERVER:10:thirdpass:1:101:2:Own\r\n");
    T_EQ_INT((long long)fsd_count(st.fsd), 1);
    {
        v2srv_config vc;
        uint8_t priv[32];
        memset(priv, 7, sizeof priv);
        v2srv_stop(st.v2);
        v2srv_config_defaults(&vc);
        vc.listen = "127.0.0.1:0";
        noise_keypair_from_private(&vc.key, priv);
        vc.build_threads = 1;
        vc.hs_threads = 0;
        vc.hooks.login = login_nobody;
        st.wb->dep.v2 = st.v2 = v2srv_start(&vc, st.l, NULL, NULL);
        T_ASSERT(st.v2 != NULL);
    }
    snprintf(hdr, sizeof hdr, "%sContent-Type: application/" FORM "\r\n", adm);
    snprintf(body, sizeof body, "csrf=%s&network_rating=2", adm_csrf);
    req(&st, "POST", "/users/10", hdr, body, r, sizeof r);
    T_EQ_INT(status_of(r), 303);
    pump(&st, 20);
    T_EQ_INT((long long)fsd_count(st.fsd), 1);
    T_EQ_INT(v2_told(&st, 10, was[10]), 0);
    sock_close(pc);
    stack_stop(&st);
}

/* ---- whose turn it is ---- */

/* store_ops.user_get */
static int no_answer(store *s, int cid, store_user *out)
{
    (void)s;
    (void)cid;
    (void)out;
    return -1;
}

/* Who is first, who gives way, and what counts as an attempt. */
static void turn_cases(void)
{
    enum { PLACES = 4 };
    static areq a[16];
    static char resp[65536];
    static const char JSON_NOPE[] = "{\"cid\":2,\"password\":\"nope\"}";
    stack st;
    stopper sp;
    pwguard *g = pwg_new_random();
    pwg_stats gs;
    pwg_try other[3];
    long long t0, now;
    int i;
    T_ASSERT(g != NULL);
    shared_guard = g;
    i = stack_start(&st);
    shared_guard = NULL;
    T_CASE("web checks: whoever comes from where they signed in before goes first");
    if (i != 0) {
        T_ASSERT(0);
        return;
    }
    pwg_set_lane(g, PWG_LANE_WEB, 10, 1); /* hardly refilled, however slow this machine is */
    jobgate_free(st.wb->pw_gate);
    st.wb->pw_gate = jobgate_new(st.w, 1, PLACES);
    req(&st, "POST", "/j", "X-Forwarded-For: 198.51.100.3\r\nContent-Type: application/" FORM "\r\n",
        "cid=2&password=pilotpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    stopper_put(&st, &sp);
    t0 = loop_now_ms();
    ask(&st, &a[0], "/j", FORM, "198.51.100.1", "", "cid=999&password=nope");
    wait_checks(&st, 1, 0);
    ask(&st, &a[1], "/j", FORM, "198.51.100.2", "", "cid=2&password=nope");
    wait_checks(&st, 1, 1);
    ask(&st, &a[2], "/j", FORM, "198.51.100.3", "", "cid=2&password=nope");
    wait_checks(&st, 1, 2);
    ask(&st, &a[3], "/login", FORM, "198.51.100.3", "", "cid=2&password=nope");
    wait_checks(&st, 1, 3);
    stopper_close(&st, &sp);
    T_EQ_INT(answered(&st, a, 4, t0, t0 + 20000), 4);
    for (i = 0; i < 4; i++)
        T_EQ_INT(status_of(a[i].in), 401);
    T_ASSERT(a[2].when < a[1].when && a[3].when < a[1].when);
    close_all(a, 4);

    T_CASE("web checks: a wrong password is an attempt, a right one is none, nor is one that found no place");
    now = loop_now_ms();
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.2", now), 10); /* the first of the day has its own */
    req(&st, "POST", "/j", "X-Forwarded-For: 198.51.100.2\r\nContent-Type: application/" FORM "\r\n",
        "cid=2&password=nope", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 401);
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.2", now), 9);
    req(&st, "POST", "/j", "X-Forwarded-For: 198.51.100.2\r\nContent-Type: application/" FORM "\r\n",
        "cid=2&password=pilotpass", resp, sizeof resp);
    T_EQ_INT(status_of(resp), 200);
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.2", now), 9 + 1); /* and one more for whoever mistypes */

    T_CASE("web checks: nor is one that nobody could look at, because the store does not answer any more");
    {
        const store_ops *had = st.d->ops;
        store_ops broken = *had;
        broken.user_get = no_answer;
        i = tries_left(g, PWG_LANE_WEB, 2, "198.51.100.2", now); /* where the account is known now */
        pwmem_free(st.a.mem);
        st.a.mem = pwmem_new(0);
        stopper_put(&st, &sp);
        ask(&st, &a[0], "/j", FORM, "198.51.100.2", "", "cid=2&password=pilotpass");
        wait_checks(&st, 1, 0);
        st.d->ops = &broken;
        stopper_close(&st, &sp);
        t0 = loop_now_ms();
        T_EQ_INT(answered(&st, a, 1, t0, t0 + 20000), 1);
        st.d->ops = had;
        T_ASSERT(status_of(a[0].in) >= 500);
        close_all(a, 1);
        T_EQ_INT(tries_left(g, PWG_LANE_WEB, 2, "198.51.100.2", now), i);
    }

    T_CASE("web checks: when all places are taken, whoever waits last of the address that has the most gives way");
    stopper_put(&st, &sp);
    t0 = loop_now_ms();
    for (i = 0; i <= PLACES; i++) { /* the first of them has the place where checks are made */
        ask(&st, &a[i], "/api/v1/auth/login", "json", "198.51.100.10", "", JSON_NOPE);
        wait_checks(&st, 1, (unsigned)i);
    }
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.10", now), 10 - PLACES);
    ask(&st, &a[5], "/login", FORM, "198.51.100.11", "", "cid=2&password=nope");
    T_EQ_INT(answered(&st, a + PLACES, 1, t0, t0 + 10000), 1);
    T_EQ_INT(status_of(a[PLACES].in), 503);
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.10", now), 10 - PLACES + 1);
    T_EQ_INT(answered(&st, a + 5, 1, t0, t0), 0);
    stopper_close(&st, &sp);
    T_EQ_INT(answered(&st, a, 6, t0, t0 + 20000), 6);
    for (i = 0; i < 6; i++)
        T_EQ_INT(status_of(a[i].in), i == PLACES ? 503 : 401);
    close_all(a, 6);

    T_CASE("web checks: an account that logs in too often is told that, not that somebody guesses");
    for (i = 0; i < 100; i++) { /* PWG_LOGINS */
        pwg_try t;
        memset(&t, 0, sizeof t);
        t.cid = 1;
        t.lane = PWG_LANE_NONE;
        t.password = 1;
        (void)pwg_ask(g, &t, "198.51.100.20", loop_now_ms() + 600000);
        pwg_done(g, &t, PWG_RIGHT, loop_now_ms() + 600000);
    }
    for (i = 0; i < 3; i++) {
        static const struct { const char *path, *type, *body; } ASK[] = {
            {"/j", FORM, "cid=1&password=adminpass"},
            {"/api/v1/auth/login", "json", "{\"cid\":1,\"password\":\"adminpass\"}"},
            {"/login", FORM, "cid=1&password=adminpass"}};
        t0 = loop_now_ms();
        ask(&st, &a[0], ASK[i].path, ASK[i].type, "198.51.100.20", "", ASK[i].body);
        while (loop_now_ms() < t0 + 10000 && strstr(a[0].in, i == 0 ? T(web_api_fsd_jwt_too_often)
                                                             : i == 1 ? TE(web_api_too_often)
                                                                      : T(web_note_too_often)) == NULL) {
            long k;
            pump(&st, 1);
            k = sock_recv(a[0].s, a[0].in + a[0].n, sizeof a[0].in - 1u - a[0].n);
            a[0].n += k > 0 ? (size_t)k : 0;
            a[0].in[a[0].n] = '\0';
            if (a[0].n == sizeof a[0].in - 1u)
                a[0].n = sizeof a[0].in / 2; /* a page is longer: its end counts */
        }
        T_EQ_INT(status_of(a[0].in), 429);
        T_ASSERT(loop_now_ms() < t0 + 10000);
        close_all(a, 1);
    }

    T_CASE("web checks: a website that stops takes along what waits at its gate, and at a guard that others use too");
    jobgate_free(st.wb->pw_gate);
    st.wb->pw_gate = jobgate_new(st.w, 1, 16); /* nobody has to give way */
    stopper_put(&st, &sp);
    for (i = 0; i < 3; i++) {
        ask(&st, &a[i], "/j", FORM, "198.51.100.30", "", "cid=2&password=nope");
        wait_checks(&st, 1, (unsigned)i);
    }
    pwg_set_lane(g, PWG_LANE_WEB, 2, 1);
    ask(&st, &a[3], "/j", FORM, "198.51.100.31", "", "cid=2&password=nope");
    wait_checks(&st, 1, 3);
    ask(&st, &a[4], "/j", FORM, "198.51.100.31", "", "cid=2&password=nope");
    wait_checks(&st, 1, 4);
    ask(&st, &a[5], "/j", FORM, "198.51.100.31", "", "cid=2&password=nope");
    ask(&st, &a[6], "/j", FORM, "198.51.100.31", "", "cid=2&password=nope");
    for (i = 0; i < 3; i++) /* the account's first one there, and the two of the address */
        T_EQ_INT(others_try(g, &other[i], PWG_LANE_WEB, 2, "198.51.100.32", loop_now_ms()), PWG_CHECK);
    ask(&st, &a[7], "/j", FORM, "198.51.100.32", "", "cid=2&password=nope"); /* waits for somebody else's */
    for (i = 0; i < 2000 && (pwg_get_stats(g, &gs), gs.waiting < 2); i++)
        pump(&st, 1);
    wait_checks(&st, 1, 5);
    pump(&st, 20);
    pwg_get_stats(g, &gs);
    T_EQ_INT(gs.waiting, 2); /* the address's last one, and the one behind somebody else's */
    stack_stop_web(&st);
    {
        jobgate_stats js;
        jobgate_get_stats(st.wb->pw_gate, &js);
        T_EQ_INT(js.waiting, 0);
    }
    stopper_open(&sp);
    stack_free(&st);
    pwg_get_stats(g, &gs);
    T_EQ_INT(gs.waiting, 0);
    T_EQ_INT(tries_left(g, PWG_LANE_WEB, 0, "198.51.100.31", loop_now_ms()), 2);
    for (i = 0; i < 3 && gs.waiting == 0; i++)
        pwg_done(g, &other[i], PWG_UNCHECKED, loop_now_ms());
    cond_destroy(&sp.cv);
    mutex_destroy(&sp.mu);
    close_all(a, 8);
    pwg_free(g);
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
        http_stats hst;
        int k;
        for (k = 0; k < 64; k++)
            cs[k] = sock_connect_loopback(st.http_port);
        pump(&st, 5);
        req(&st, "GET", "/nope", NULL, NULL, resp, sizeof resp);
        T_EQ_INT(status_of(resp), 404); /* the 65th has the place of one that asked for nothing */
        http_get_stats(st.http, &hst);
        T_ASSERT(hst.connections <= 64);
        T_ASSERT(hst.dropped[HTTP_DROP_ROOM] >= 1);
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

    T_CASE("sleep: the website wants the loop for its purge, and for the live stream while somebody watches");
    {
        long long now;
        int left;
        sock_t a, pc;
        web_tick(st.wb); /* purges the first time, on a worker */
        settle(&st);
        now = loop_now_ms();
        T_EQ_INT((int)web_watchers(st.wb), 0);
        left = web_wait_ms(st.wb, now, 100000000);
        T_ASSERT(left > 3500000 && left <= 3600000);
        T_EQ_INT(web_wait_ms(st.wb, now, 1000), 1000);
        T_EQ_INT(web_wait_ms(st.wb, now + 3600000, 1000), 0);
        a = live_open(&st, resp, sizeof resp);
        T_EQ_INT((int)web_watchers(st.wb), 1);
        web_tick(st.wb);
        now = loop_now_ms();
        left = web_wait_ms(st.wb, now, 3600000);
        T_ASSERT(left > 1000 && left <= 15000); /* the next sign of life */
        pc = fsd_login(&st, "$IDWAITS:SERVER:de1e:Test:1:0:1:1\r\n#APWAITS:SERVER:2:pilotpass:1:101:2:Waits\r\n");
        left = web_wait_ms(st.wb, loop_now_ms(), 3600000);
        T_ASSERT(left <= 1000); /* news go out within a second */
        web_tick(st.wb);
        T_ASSERT(web_wait_ms(st.wb, loop_now_ms(), 3600000) > 1000);
        sock_close(pc);
        sock_close(a);
        pump(&st, 10);
        web_tick(st.wb);
        T_EQ_INT((int)web_watchers(st.wb), 0);
        T_ASSERT(web_wait_ms(st.wb, loop_now_ms(), 100000000) > 3500000);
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
    /* Fresh stack: earlier cases logged in from here (net/pwguard.h). */
    stack_stop(&st);
    if (stack_start(&st) != 0) {
        T_ASSERT(0);
        return;
    }
    {
        int k, first_429 = 0, refilled;
        long long t0 = loop_now_ms();
        for (k = 0; k <= 30 && !first_429; k++) { /* the first of the day does not count, see net/pwguard.h */
            req(&st, "POST", "/j", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1000&password=nope", resp,
                sizeof resp);
            if (status_of(resp) == 429)
                first_429 = k;
            else
                T_EQ_INT(status_of(resp), 401);
        }
        /* The burst, plus what the address got back while they ran (each one
         * is a bcrypt check: slow under sanitizers) */
        refilled = (int)((loop_now_ms() - t0) * PASSWORD_PER_MINUTE / 60000);
        T_ASSERT(first_429 > PASSWORD_BURST && first_429 <= PASSWORD_BURST + refilled + 1);
        T_ASSERT(strstr(resp, "Retry-After: 60") != NULL);
        T_ASSERT(strstr(resp, T(web_api_fsd_jwt_too_many)) != NULL);
        req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1000&password=nope",
            resp, sizeof resp);
        T_EQ_INT(status_of(resp), 429);
        T_ASSERT(strstr(resp, T(web_note_too_many)) != NULL);
        req(&st, "POST", "/login", "Content-Type: application/x-www-form-urlencoded\r\n", "cid=1&password=adminpass",
            resp, sizeof resp); /* somebody else there still gets in */
        T_EQ_INT(status_of(resp), 303);
        /* What names no account costs nothing: nothing is checked. */
        for (k = 0; k < 15; k++) {
            req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.9\r\nContent-Type: application/x-www-form-urlencoded\r\n",
                "x=1", resp, sizeof resp);
            T_EQ_INT(status_of(resp), 400);
        }
    }

    T_CASE("security: right passwords are free, also many from one address");
    {
        int k;
        for (k = 0; k < 25; k++) {
            req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.10\r\nContent-Type: application/x-www-form-urlencoded\r\n",
                "cid=1&password=adminpass", resp, sizeof resp);
            T_EQ_INT(status_of(resp), 200);
        }
    }

    T_CASE("security: a password guessed from many addresses is refused unchecked, the same for a number without an account");
    {
        static const int who[] = {1, 987654};
        size_t a;
        for (a = 0; a < sizeof who / sizeof *who; a++) {
            char h[160], body[64];
            int k, refused = 0;
            for (k = 0; k < 60 && !refused; k++) {
                /* four from each address: the first three of a new one are always looked at */
                snprintf(h, sizeof h, "X-Forwarded-For: 198.51.%d.%d\r\nContent-Type: application/x-www-form-urlencoded\r\n",
                         100 + (int)a, k / 8);
                snprintf(body, sizeof body, "cid=%d&password=nope", who[a]);
                req(&st, "POST", "/j", h, body, resp, sizeof resp);
                refused = status_of(resp) == 429;
            }
            T_ASSERT(refused);
            T_ASSERT(strstr(resp, T(web_api_fsd_jwt_guessed)) != NULL);
            /* The right one too, from an address that had its three; and on the page in its own words. */
            snprintf(body, sizeof body, "cid=%d&password=adminpass", who[a]);
            req(&st, "POST", "/login", h, body, resp, sizeof resp);
            T_EQ_INT(status_of(resp), 429);
            T_ASSERT(strstr(resp, T(web_note_guessed)) != NULL);
        }
        /* Its owner, from where they were before and from somewhere new. */
        req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.10\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "cid=1&password=adminpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
        req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.11\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "cid=1&password=adminpass", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 200);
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
        for (k = 0; k < 30 && n429 == 0; k++) {
            req(&st, "POST", "/j", "X-Forwarded-For: 203.0.113.50, 2001:db8:77:1::a\r\nContent-Type: application/x-www-form-urlencoded\r\n",
                "cid=2000&password=nope", resp, sizeof resp);
            n429 += status_of(resp) == 429;
        }
        T_EQ_INT(n429, 1);
        req(&st, "POST", "/j", "X-Forwarded-For: 2001:db8:77:1::b\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "cid=2000&password=nope", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 429);
        req(&st, "POST", "/j", "X-Forwarded-For: 2001:db8:77:2::b\r\nContent-Type: application/x-www-form-urlencoded\r\n",
            "cid=2101&password=nope", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 401);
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
    check_cases();
    account_cases();
    turn_cases();
    rate_cases();
    rate_kinds();
    proxy_forms();
    queue_cases();
    queue_shared();
    queue_site();
    live_shared();
    live_site();
    live_share();
    shared_tables();
    session_cap();
    bodies();
    ops_endpoints();
    readyz_at_once();
    longest_times();
    live_metrics();
    join_button();
    airports_pages();
}
