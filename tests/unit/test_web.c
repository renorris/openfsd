/* Whole-process tests: FSD + HTTP + web + SQLite in one loop, driven over
 * real sockets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/settings.h"
#include "db/db.h"
#include "fsd/server.h"
#include "harness.h"
#include "http/http.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"
#include "suites.h"
#include "web/web.h"

typedef struct {
    loop *l;
    workers *w;
    db *d;
    settings *s;
    auth a;
    fsd_server *fsd;
    web *wb;
    http_server *http;
    int http_port, fsd_port;
} stack;

static void pump(stack *st, int rounds)
{
    int i;
    for (i = 0; i < rounds; i++) {
        loop_run_once(st->l, 5);
        fsd_server_flush(st->fsd);
        http_flush(st->http);
    }
}

static int stack_start(stack *st)
{
    fsd_config fc;
    http_config hc;
    web_deps deps;
    db_user u;
    memset(st, 0, sizeof *st);
    st->d = db_open(":memory:");
    st->s = st->d ? settings_load(st->d) : NULL;
    if (!st->s)
        return -1;
    st->a.d = st->d;
    st->a.s = st->s;
    memset(&u, 0, sizeof u);
    u.cid = 1;
    u.network_rating = 12;
    if (auth_hash_password(slice_cstr("adminpass"), u.password_hash) != 0 || db_user_create(st->d, &u) != 0)
        return -1;
    memset(&u, 0, sizeof u);
    u.cid = 2;
    u.network_rating = 1;
    if (auth_hash_password(slice_cstr("pilotpass"), u.password_hash) != 0 || db_user_create(st->d, &u) != 0)
        return -1;
    st->l = loop_new();
    st->w = workers_start(st->l, 2);
    fsd_config_defaults(&fc);
    fc.listen_addrs[0] = "127.0.0.1:0";
    fc.n_listen = 1;
    fc.server_version = "test";
    fc.auth = auth_fsd_callback;
    fc.auth_ctx = &st->a;
    st->fsd = fsd_server_start(&fc, st->l, st->w, &st->fsd_port);
    if (!st->fsd)
        return -1;
    deps.l = st->l;
    deps.w = st->w;
    deps.fsd = st->fsd;
    deps.d = st->d;
    deps.s = st->s;
    deps.a = &st->a;
    deps.version = "test";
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
    workers_stop(st->w);
    web_free(st->wb);
    fsd_server_stop(st->fsd);
    loop_free(st->l);
    settings_free(st->s);
    db_close(st->d);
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
    char buf[8192];
    int len = snprintf(buf, sizeof buf, "%s %s HTTP/1.1\r\nHost: test\r\nConnection: close\r\n%sContent-Length: %u\r\n\r\n%s",
                       method, path, headers ? headers : "", (unsigned)(body ? strlen(body) : 0), body ? body : "");
    return raw_http(st, buf, (size_t)len, out, cap);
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
        T_ASSERT(strstr(resp, "<h1>Users</h1>") != NULL);
        req(&st, "POST", "/settings", hdr, "FSD_SERVER_IDENT=EVIL", resp, sizeof resp);
        T_EQ_INT(status_of(resp), 303);
        T_ASSERT(strstr(resp, "Location: /login") != NULL);
        req(&st, "GET", "/api/v1/data/openfsd-servers.json", NULL, NULL, resp, sizeof resp);
        T_ASSERT(strstr(resp, "EVIL") == NULL);
    }

    T_CASE("XSS: user-controlled text is escaped");
    {
        db_user u;
        memset(&u, 0, sizeof u);
        u.cid = 3;
        u.network_rating = 1;
        memcpy(u.password_hash, "x", 2);
        memcpy(u.first_name, "<script>alert(1)</script>", 26);
        db_user_create(st.d, &u);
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

    stack_stop(&st);
}
