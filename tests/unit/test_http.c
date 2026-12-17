/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HTTP server tests against a real loopback socket, driven by the loop. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "http/http.h"
#include "http/ws.h"
#include "net/loop.h"
#include "net/sock.h"

typedef struct {
    loop *l;
    http_server *srv;
    int port;
    int calls;
    http_req *held;     /* a request the handler did not answer yet */
    http_req *stream;   /* an open event stream */
    int stream_closed;  /* on_close ran */
    http_req *up;       /* an upgraded connection (echoes its input) */
    int up_closed;
} hs;

static size_t strnlen_(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n])
        n++;
    return n;
}

static void on_stream_close(void *ud)
{
    hs *h = ud;
    h->stream_closed++;
    h->stream = NULL;
}

static void on_up_data(void *ud, const char *p, size_t n)
{
    hs *h = ud;
    if (n == 4 && memcmp(p, "QUIT", 4) == 0) {
        http_req *r = h->up;
        h->up = NULL;
        http_stream_end(r);
        return;
    }
    (void)http_stream_write(h->up, p, n);
}

static void on_up_close(void *ud)
{
    hs *h = ud;
    h->up_closed++;
    h->up = NULL;
}

/* Routes: /hold (answer later), /stream (event stream), anything else echoes
 * the method, path and body. */
static void handler(void *ctx, http_req *r)
{
    hs *h = ctx;
    slice p = http_path(r);
    buf b;
    h->calls++;
    if (slice_eq_cstr(p, "/hold")) {
        h->held = r;
        return;
    }
    if (slice_eq_cstr(p, "/xff")) {
        buf_init(&b, 1024);
        buf_put_slice(&b, http_header(r, "X-Forwarded-For"));
        buf_putc(&b, '|');
        buf_put_slice(&b, http_header_last(r, "X-Forwarded-For"));
        http_respond_buf(r, 200, "text/plain", NULL, &b);
        buf_free(&b);
        return;
    }
    if (slice_eq_cstr(p, "/cookie")) {
        char v[8];
        int rc;
        memset(v, 'Q', sizeof v);
        rc = http_cookie_get(r, "sid", v, sizeof v);
        buf_init(&b, 64);
        buf_puts(&b, rc == 0 ? "ok:" : "absent:");
        buf_put(&b, v, strnlen_(v, sizeof v));
        http_respond_buf(r, 200, "text/plain", NULL, &b);
        buf_free(&b);
        return;
    }
    if (slice_eq_cstr(p, "/inject")) {
        /* A handler that let user input into a header. */
        http_respond(r, 302, "text/html", "Location: /x\r\nSet-Cookie: evil=1\nX: y\r\n", "", 0);
        return;
    }
    if (slice_eq_cstr(p, "/inject-ct")) {
        http_respond(r, 200, "text/html\r\nSet-Cookie: evil=1", NULL, "", 0);
        return;
    }
    if (slice_eq_cstr(p, "/stream-bad")) {
        if (http_stream_begin(r, "text/event-stream", "X: a\r\n\r\nInjected", on_stream_close, h) == 0)
            h->stream = r;
        else
            http_respond(r, 503, "text/plain", NULL, "", 0);
        return;
    }
    if (slice_eq_cstr(p, "/ws")) {
        char hdr[256];
        if (ws_handshake(r, hdr, sizeof hdr) == 0) {
            h->up = r; /* before: bytes after the request arrive inside the call */
            if (http_upgrade_begin(r, hdr, on_up_data, on_up_close, h) != 0)
                h->up = NULL;
        } else {
            http_respond(r, 400, "text/plain", NULL, "", 0);
        }
        return;
    }
    if (slice_eq_cstr(p, "/stream")) {
        if (http_stream_begin(r, "text/event-stream", NULL, on_stream_close, h) == 0)
            h->stream = r;
        else
            http_respond(r, 503, "text/plain", NULL, "", 0);
        return;
    }
    buf_init(&b, 1u << 20);
    buf_put_slice(&b, http_method(r));
    buf_putc(&b, ' ');
    buf_put_slice(&b, p);
    buf_putc(&b, ' ');
    buf_put_slice(&b, http_body(r));
    http_respond_buf(r, 200, "text/plain", NULL, &b);
    buf_free(&b);
}

static int hs_start(hs *h, http_config *cfg)
{
    memset(h, 0, sizeof *h);
    h->l = loop_new();
    cfg->listen_addr = "127.0.0.1:0";
    cfg->handler = handler;
    cfg->ctx = h;
    h->srv = http_start(cfg, h->l, &h->port);
    return h->srv ? 0 : -1;
}

static void hs_stop(hs *h)
{
    if (h->held)
        http_respond(h->held, 500, NULL, NULL, NULL, 0);
    http_stop(h->srv);
    loop_free(h->l);
}

static void pass(hs *h, int ms)
{
    loop_run_once(h->l, ms);
    http_flush(h->srv);
}

static sock_t client(hs *h)
{
    sock_t c = sock_connect_loopback(h->port);
    if (c != SOCK_INVALID)
        sock_set_nonblocking(c);
    pass(h, 50); /* accept */
    return c;
}

static void send_all(hs *h, sock_t c, const char *p, size_t n)
{
    int spins = 0;
    while (n > 0 && spins < 2000) {
        long w = sock_send(c, p, n);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else {
            pass(h, 5);
            spins++;
        }
    }
}

static size_t count(const char *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle), i, c = 0;
    for (i = 0; i + k <= n; i++)
        if (memcmp(hay + i, needle, k) == 0)
            c++;
    return c;
}

/* Run the loop and read until `want` copies of `needle` arrived, the peer
 * closed (*closed = 1), or ms passed. Returns bytes read into out. */
static size_t read_until(hs *h, sock_t c, char *out, size_t cap, const char *needle, size_t want, int ms,
                         int *closed)
{
    size_t n = 0;
    long long end = loop_now_ms() + ms;
    if (closed)
        *closed = 0;
    while (loop_now_ms() < end) {
        long r = sock_recv(c, out + n, cap - n - 1);
        if (r > 0) {
            n += (size_t)r;
            out[n] = '\0';
            if (needle && count(out, n, needle) >= want)
                break;
            if (n + 1 >= cap)
                break;
            continue;
        }
        if (r == 0 || r == -2) {
            if (closed)
                *closed = 1;
            break;
        }
        pass(h, 5);
    }
    out[n] = '\0';
    return n;
}

/* ---- dispatch ---- */

static void test_dispatch_budget(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    static char req[100 * 32], got[64 * 1024];
    size_t n = 0, i;
    http_config_defaults(&cfg);
    T_CASE("pipelined requests: a bounded number per pass, all answered in order");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    for (i = 0; i < 100; i++) {
        memcpy(req + n, "GET /x HTTP/1.1\r\n\r\n", 19);
        n += 19;
    }
    send_all(&h, c, req, n);
    pass(&h, 200);
    T_ASSERT(h.calls > 0 && h.calls <= 16); /* one client cannot hog the loop */
    n = read_until(&h, c, got, sizeof got, "GET /x", 100, 3000, NULL);
    T_EQ_INT(h.calls, 100);
    T_EQ_INT(count(got, n, "HTTP/1.1 200 OK"), 100);
    sock_close(c);
    hs_stop(&h);
}

static void test_pipelined_bodies(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[4096];
    const char *req = "POST /a HTTP/1.1\r\nContent-Length: 1\r\n\r\na"
                      "POST /b HTTP/1.1\r\nContent-Length: 2\r\n\r\nbb"
                      "GET /c HTTP/1.1\r\n\r\n"
                      "POST /d HTTP/1.1\r\nContent-Length: 3\r\n\r\nccc";
    const char *a, *b, *cc, *d;
    http_config_defaults(&cfg);
    T_CASE("pipelined bodies are split at the right offsets");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    send_all(&h, c, req, strlen(req));
    read_until(&h, c, got, sizeof got, "HTTP/1.1 200", 4, 3000, NULL);
    a = strstr(got, "POST /a a");
    b = strstr(got, "POST /b bb");
    cc = strstr(got, "GET /c ");
    d = strstr(got, "POST /d ccc");
    T_ASSERT(a && b && cc && d && a < b && b < cc && cc < d);
    sock_close(c);
    hs_stop(&h);
}

static void test_trickled_body(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[4096];
    const char *head = "POST /t HTTP/1.1\r\nContent-Length: 5\r\n\r\n", *body = "hello";
    size_t i;
    http_config_defaults(&cfg);
    T_CASE("a head and body arriving a byte at a time");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    for (i = 0; head[i]; i++) {
        send_all(&h, c, head + i, 1);
        pass(&h, 5);
    }
    for (i = 0; body[i]; i++) {
        T_EQ_INT(h.calls, 0);
        send_all(&h, c, body + i, 1);
        pass(&h, 5);
    }
    read_until(&h, c, got, sizeof got, "POST /t hello", 1, 3000, NULL);
    T_ASSERT(strstr(got, "POST /t hello") != NULL);
    T_EQ_INT(h.calls, 1);
    sock_close(c);
    hs_stop(&h);
}

/* ---- accept ---- */

static void on_ready(loop *l, sock_t s, unsigned ev, void *ud)
{
    (void)l;
    (void)s;
    (void)ev;
    *(int *)ud = 1;
}

/* Wait up to ms for s alone to become readable. */
static void wait_sock(sock_t s, int ms)
{
    loop *l = loop_new();
    int ready = 0;
    loop_add(l, s, LOOP_READ, on_ready, &ready);
    loop_run_once(l, ms);
    loop_free(l);
}

static void test_accept_batch(void)
{
    hs h;
    http_config cfg;
    sock_t cs[100];
    int i, closed = 0, done[100];
    char b;
    http_config_defaults(&cfg);
    cfg.max_conns_per_ip = 0; /* refuse everyone: each accept closes */
    T_CASE("a connect flood is accepted in bounded batches");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < 100; i++) {
        cs[i] = sock_connect_loopback(h.port);
        sock_set_nonblocking(cs[i]);
        done[i] = 0;
    }
    pass(&h, 500);
    for (i = 0; i < 100; i++) {
        long r;
        int k;
        for (k = 0; k < 20; k++) { /* the FIN may take a moment */
            r = sock_recv(cs[i], &b, 1);
            if (r != -1)
                break;
            wait_sock(cs[i], 5); /* without running the server's loop */
        }
        if (r == 0 || r == -2) {
            done[i] = 1;
            closed++;
        }
    }
    T_ASSERT(closed >= 1 && closed <= 64);
    for (i = 0; i < 20; i++)
        pass(&h, 50);
    for (i = 0; i < 100; i++) {
        int k;
        for (k = 0; k < 50 && !done[i]; k++) {
            long r = sock_recv(cs[i], &b, 1);
            if (r == 0 || r == -2) {
                done[i] = 1;
                closed++;
            } else {
                pass(&h, 5);
            }
        }
        sock_close(cs[i]);
    }
    T_EQ_INT(closed, 100);
    hs_stop(&h);
}

static void test_trusted_proxy_cap(void)
{
    hs h;
    http_config cfg;
    sock_t a, b;
    char got[1024];
    int closed;
    http_config_defaults(&cfg);
    cfg.max_conns_per_ip = 0;
    cfg.max_conns = 1;
    cfg.trusted_proxy = "127.0.0.1";
    T_CASE("a trusted proxy is exempt from the per-address cap, not the global one");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    a = client(&h);
    send_all(&h, a, "GET /p HTTP/1.1\r\n\r\n", strlen("GET /p HTTP/1.1\r\n\r\n"));
    read_until(&h, a, got, sizeof got, "GET /p", 1, 2000, &closed);
    T_ASSERT(strstr(got, "200 OK") != NULL);
    b = client(&h);
    read_until(&h, b, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1); /* max_conns = 1 */
    sock_close(a);
    sock_close(b);
    hs_stop(&h);
}

/* ---- slow and stuck clients ---- */

static sock_t open_stream(hs *h)
{
    sock_t c = client(h);
    char got[1024];
    send_all(h, c, "GET /stream HTTP/1.1\r\n\r\n", 24);
    read_until(h, c, got, sizeof got, "\r\n\r\n", 1, 2000, NULL);
    return c;
}

static void test_stream_discards_input(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    static char junk[64 * 1024];
    char got[256];
    size_t sent = 0;
    long long end;
    http_config_defaults(&cfg);
    T_CASE("input after an event stream starts is drained, not buffered");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = open_stream(&h);
    T_ASSERT(h.stream != NULL);
    memset(junk, 'j', sizeof junk);
    end = loop_now_ms() + 5000;
    while (sent < 8u * 1024 * 1024 && loop_now_ms() < end) {
        long w = sock_send(c, junk, sizeof junk);
        if (w > 0)
            sent += (size_t)w;
        else
            pass(&h, 1);
    }
    /* Before: reads paused once ~1 MiB was buffered, so this stalled. */
    T_ASSERT(sent >= 8u * 1024 * 1024);
    T_EQ_INT(h.stream_closed, 0);
    if (h.stream)
        T_EQ_INT(http_stream_write(h.stream, "data: x\n\n", 9), 0);
    read_until(&h, c, got, sizeof got, "data: x", 1, 2000, NULL);
    T_ASSERT(strstr(got, "data: x") != NULL);
    sock_close(c);
    end = loop_now_ms() + 3000;
    while (h.stream_closed == 0 && loop_now_ms() < end)
        pass(&h, 10); /* drains what is left, then sees the FIN */
    T_EQ_INT(h.stream_closed, 1);
    hs_stop(&h);
}

/* Write to the stream until the client (which never reads) is behind. */
static void fill_stream(hs *h, size_t total)
{
    static char chunk[64 * 1024];
    size_t w = 0;
    memset(chunk, 'd', sizeof chunk);
    while (w < total && h->stream != NULL) {
        if (http_stream_write(h->stream, chunk, sizeof chunk) != 0)
            break;
        w += sizeof chunk;
    }
}

static void test_stream_slow_reader(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    http_config_defaults(&cfg);
    cfg.idle_timeout_ms = 200;
    cfg.stream_out_limit = 64u * 1024 * 1024;
    T_CASE("a stream subscriber that stops reading is closed by the timer");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = open_stream(&h);
    fill_stream(&h, 16u * 1024 * 1024);
    T_EQ_INT(h.stream_closed, 0);
    pass(&h, 300);
    http_tick(h.srv);
    T_EQ_INT(h.stream_closed, 1); /* before: held until 32 MiB queued */
    sock_close(c);
    hs_stop(&h);

    T_CASE("a stream subscriber may fall behind by at most stream_out_limit");
    http_config_defaults(&cfg);
    cfg.stream_out_limit = 256u * 1024;
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = open_stream(&h);
    fill_stream(&h, 31u * 1024 * 1024);
    T_EQ_INT(h.stream_closed, 1);
    sock_close(c);
    hs_stop(&h);
}

static void test_handler_timeout(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[256];
    int closed;
    http_config_defaults(&cfg);
    cfg.handler_timeout_ms = 100;
    T_CASE("a request its handler never answers is closed, and a late answer is safe");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    send_all(&h, c, "GET /hold HTTP/1.1\r\n\r\n", strlen("GET /hold HTTP/1.1\r\n\r\n"));
    pass(&h, 50);
    T_ASSERT(h.held != NULL);
    pass(&h, 200);
    http_tick(h.srv);
    read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1);
    if (h.held) {
        http_respond(h.held, 200, "text/plain", NULL, "late", 4); /* frees the request */
        h.held = NULL;
    }
    sock_close(c);
    hs_stop(&h);
}

static void test_pipelined_behind_held(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[4096];
    http_config_defaults(&cfg);
    T_CASE("a request pipelined behind a slow one is answered after it");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    send_all(&h, c, "GET /hold HTTP/1.1\r\n\r\nGET /next HTTP/1.1\r\n\r\n", strlen("GET /hold HTTP/1.1\r\n\r\nGET /next HTTP/1.1\r\n\r\n"));
    pass(&h, 50);
    T_EQ_INT(h.calls, 1);
    if (h.held) {
        http_respond(h.held, 200, "text/plain", NULL, "held", 4);
        h.held = NULL;
    }
    read_until(&h, c, got, sizeof got, "GET /next", 1, 2000, NULL);
    T_ASSERT(strstr(got, "held") != NULL && strstr(got, "GET /next") > strstr(got, "held"));
    sock_close(c);
    hs_stop(&h);
}

/* ---- parsing ---- */

typedef struct {
    const char *req;
    size_t n; /* 0 = strlen */
    const char *status;
} bad_case;

static void test_bad_requests(void)
{
    static const bad_case cases[] = {
        {"GET /a\rX HTTP/1.1\r\n\r\n", 0, " 400 "},           /* bare CR in request line */
        {"GET /a\nb HTTP/1.1\r\n\r\n", 0, " 400 "},           /* bare LF in target */
        {"GET /a\0b HTTP/1.1\r\n\r\n", 21, " 400 "},          /* NUL in target */
        {"GET /\x7f HTTP/1.1\r\n\r\n", 0, " 400 "},           /* DEL */
        {"GET /\xc3\xa9 HTTP/1.1\r\n\r\n", 0, " 400 "},       /* raw 8-bit */
        {"G\x01T / HTTP/1.1\r\n\r\n", 0, " 400 "},            /* control in method */
        {"G(T / HTTP/1.1\r\n\r\n", 0, " 400 "},               /* separator in method */
        {" / HTTP/1.1\r\n\r\n", 0, " 400 "},                  /* empty method */
        {"GET / HTTP/1.x\r\n\r\n", 0, " 400 "},
        {"GET / HTTP/2.0\r\n\r\n", 0, " 400 "},
        {"GET http://h/ HTTP/1.1\r\n\r\n", 0, " 400 "},       /* absolute form */
        {"GET * HTTP/1.1\r\n\r\n", 0, " 400 "},
        {"POST / HTTP/1.1\r\nContent-Length:\r\n\r\n", 0, " 400 "},
        {"POST / HTTP/1.1\r\nContent-Length: +1\r\n\r\nx", 0, " 400 "},
        {"POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 0, " 400 "},
        {"GET / HTTP/1.1\r\nX: a\r\n b\r\n\r\n", 0, " 400 "}, /* obs-fold */
        {"GET / HTTP/1.1\r\nX : a\r\n\r\n", 0, " 400 "},
        {"GET / HTTP/1.1\r\nX: a\nY: b\r\n\r\n", 0, " 400 "}, /* bare LF in a value */
        {"GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", 0, " 400 "},
        {"POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 0, " 411 "},
    };
    hs h;
    http_config cfg;
    size_t i;
    http_config_defaults(&cfg);
    T_CASE("malformed requests are refused and never reach the handler");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        sock_t c = client(&h);
        char got[1024];
        int closed;
        size_t n = cases[i].n ? cases[i].n : strlen(cases[i].req);
        send_all(&h, c, cases[i].req, n);
        read_until(&h, c, got, sizeof got, NULL, 0, 2000, &closed);
        if (strstr(got, cases[i].status) == NULL || !closed)
            t_fail(__FILE__, __LINE__, "case %lu: got \"%.40s\" closed=%d", (unsigned long)i, got, closed);
        t_checks++;
        sock_close(c);
    }
    T_EQ_INT(h.calls, 0);
    hs_stop(&h);
}

static void test_connection_tokens(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[2048];
    int closed;
    http_config_defaults(&cfg);
    T_EQ_INT(hs_start(&h, &cfg), 0);

    T_CASE("HTTP/1.1 'Connection: foo, close' closes");
    c = client(&h);
    send_all(&h, c, "GET /a HTTP/1.1\r\nConnection: foo, close\r\n\r\n", strlen("GET /a HTTP/1.1\r\nConnection: foo, close\r\n\r\n"));
    read_until(&h, c, got, sizeof got, NULL, 0, 2000, &closed);
    T_ASSERT(strstr(got, "Connection: close") != NULL);
    T_EQ_INT(closed, 1);
    sock_close(c);

    T_CASE("HTTP/1.0 keep-alive is honored; HTTP/1.0 without it closes");
    c = client(&h);
    send_all(&h, c, "GET /b HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\nGET /c HTTP/1.0\r\n\r\n", strlen("GET /b HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\nGET /c HTTP/1.0\r\n\r\n"));
    read_until(&h, c, got, sizeof got, NULL, 0, 2000, &closed);
    T_ASSERT(strstr(got, "GET /b") != NULL && strstr(got, "GET /c") != NULL);
    T_EQ_INT(closed, 1);
    sock_close(c);

    T_CASE("HTTP/1.2 is served as 1.1");
    c = client(&h);
    send_all(&h, c, "GET /d HTTP/1.2\r\n\r\n", strlen("GET /d HTTP/1.2\r\n\r\n"));
    read_until(&h, c, got, sizeof got, "GET /d", 1, 2000, NULL);
    T_ASSERT(strstr(got, "200 OK") != NULL && strstr(got, "keep-alive") != NULL);
    sock_close(c);

    T_CASE("http_header_last returns the proxy's own (last) line");
    c = client(&h);
    send_all(&h, c, "GET /xff HTTP/1.1\r\nX-Forwarded-For: 6.6.6.6\r\nX-Forwarded-For: 192.0.2.1\r\n\r\n", strlen("GET /xff HTTP/1.1\r\nX-Forwarded-For: 6.6.6.6\r\nX-Forwarded-For: 192.0.2.1\r\n\r\n"));
    read_until(&h, c, got, sizeof got, "192.0.2.1", 1, 2000, NULL);
    T_ASSERT(strstr(got, "6.6.6.6|192.0.2.1") != NULL);
    sock_close(c);
    hs_stop(&h);
}

static void test_header_injection(void)
{
    static const char *paths[] = {"/inject", "/inject-ct", "/stream-bad"};
    static const char *want[] = {" 500 ", " 500 ", " 503 "};
    hs h;
    http_config cfg;
    size_t i;
    http_config_defaults(&cfg);
    T_CASE("CR/LF in response headers is refused, not sent");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < 3; i++) {
        sock_t c = client(&h);
        char req[64], got[2048];
        size_t n;
        memcpy(req, "GET ", 4);
        n = 4 + strlen(paths[i]);
        memcpy(req + 4, paths[i], n - 4);
        memcpy(req + n, " HTTP/1.1\r\n\r\n", 14);
        send_all(&h, c, req, strlen(req));
        read_until(&h, c, got, sizeof got, "\r\n\r\n", 1, 2000, NULL);
        T_ASSERT(strstr(got, want[i]) != NULL);
        T_ASSERT(strstr(got, "evil") == NULL && strstr(got, "Injected") == NULL);
        sock_close(c);
    }
    T_ASSERT(h.stream == NULL);
    hs_stop(&h);
}

/* ---- helpers ---- */

static void test_form_get(void)
{
    char out[8];
    slice f = slice_cstr("a=1&b=x+y%21&c=%zz&d=%4&e=%00&long=0123456789&a=2&flag");
    T_CASE("http_form_get decodes, takes the first key, and clears out on failure");
    T_EQ_INT(http_form_get(f, "a", out, sizeof out), 0);
    T_EQ_STR(out, "1");
    T_EQ_INT(http_form_get(f, "b", out, sizeof out), 0);
    T_EQ_STR(out, "x y!");
    T_EQ_INT(http_form_get(f, "flag", out, sizeof out), 0);
    T_EQ_STR(out, "");
    memset(out, 'Q', sizeof out);
    T_EQ_INT(http_form_get(f, "long", out, sizeof out), -1);
    T_EQ_STR(out, ""); /* before: "0123456" without a terminator */
    memset(out, 'Q', sizeof out);
    T_EQ_INT(http_form_get(f, "c", out, sizeof out), -1);
    T_EQ_STR(out, "");
    memset(out, 'Q', sizeof out);
    T_EQ_INT(http_form_get(f, "d", out, sizeof out), -1);
    T_EQ_STR(out, "");
    memset(out, 'Q', sizeof out);
    T_EQ_INT(http_form_get(f, "e", out, sizeof out), -1);
    T_EQ_STR(out, "");
    memset(out, 'Q', sizeof out);
    T_EQ_INT(http_form_get(f, "missing", out, sizeof out), -1);
    T_EQ_STR(out, "");
    out[0] = 'Q';
    T_EQ_INT(http_form_get(f, "a", out, 0), -1); /* must not write */
    T_EQ_INT(out[0], 'Q');
}

static void test_cookie_get(void)
{
    static const char *reqs[] = {"Cookie: a=1; sid=abc\r\n", "Cookie: sid=0123456789\r\n", "Cookie: x=1\r\n"};
    static const char *want[] = {"ok:abc", "absent:\r", "absent:\r"};
    hs h;
    http_config cfg;
    size_t i;
    http_config_defaults(&cfg);
    T_CASE("http_cookie_get: a too-long value reads as absent and empty");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < 3; i++) {
        sock_t c = client(&h);
        char req[128], got[1024];
        size_t n = 0;
        memcpy(req, "GET /cookie HTTP/1.1\r\n", 22);
        n = 22;
        memcpy(req + n, reqs[i], strlen(reqs[i]));
        n += strlen(reqs[i]);
        memcpy(req + n, "\r\n", 2);
        n += 2;
        send_all(&h, c, req, n);
        read_until(&h, c, got, sizeof got, want[i][0] == 'o' ? "ok:" : "absent:", 1, 2000, NULL);
        {
            /* Body is at the end; append \r to mark "nothing after". */
            size_t gl = strlen(got);
            if (gl + 1 < sizeof got) {
                got[gl] = '\r';
                got[gl + 1] = '\0';
            }
        }
        T_ASSERT(strstr(got, want[i]) != NULL);
        sock_close(c);
    }
    hs_stop(&h);
}

static void test_upgrade(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[1024];
    size_t n;
    static const char req[] = "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\n"
                              "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\nearly";
    http_config_defaults(&cfg);
    T_CASE("an upgraded connection gets every byte, from right after the request");
    if (hs_start(&h, &cfg) != 0) {
        T_ASSERT(0);
        return;
    }
    c = client(&h);
    send_all(&h, c, req, sizeof req - 1);
    n = read_until(&h, c, got, sizeof got, "early", 1, 2000, NULL);
    T_ASSERT(count(got, n, "HTTP/1.1 101 Switching Protocols\r\n") == 1);
    T_ASSERT(count(got, n, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") == 1);
    T_ASSERT(count(got, n, "\r\n\r\nearly") == 1);
    T_ASSERT(h.up != NULL);
    send_all(&h, c, "later", 5);
    n = read_until(&h, c, got, sizeof got, "later", 1, 2000, NULL);
    T_ASSERT(count(got, n, "later") == 1);
    send_all(&h, c, "QUIT", 4);
    {
        long long end = loop_now_ms() + 2000;
        long k = 0;
        while (loop_now_ms() < end) {
            pass(&h, 10);
            k = sock_recv(c, got, sizeof got);
            if (k == 0)
                break;
        }
        T_EQ_INT(k, 0); /* the server closed it */
    }
    T_EQ_INT(h.up_closed, 0); /* ended by the owner: no on_close */
    sock_close(c);

    T_CASE("a client that leaves an upgraded connection runs on_close");
    c = client(&h);
    send_all(&h, c, req, sizeof req - 1);
    (void)read_until(&h, c, got, sizeof got, "early", 1, 2000, NULL);
    T_ASSERT(h.up != NULL);
    sock_close(c);
    {
        long long end = loop_now_ms() + 2000;
        while (h.up_closed == 0 && loop_now_ms() < end)
            pass(&h, 10);
    }
    T_EQ_INT(h.up_closed, 1);

    T_CASE("a plain GET to the upgrade route is refused");
    c = client(&h);
    send_all(&h, c, "GET /ws HTTP/1.1\r\n\r\n", 20);
    n = read_until(&h, c, got, sizeof got, "\r\n\r\n", 1, 2000, NULL);
    T_ASSERT(count(got, n, "HTTP/1.1 400") == 1);
    sock_close(c);
    hs_stop(&h);
}

void suite_http(void)
{
    test_upgrade();
    test_dispatch_budget();
    test_pipelined_bodies();
    test_trickled_body();
    test_accept_batch();
    test_trusted_proxy_cap();
    test_stream_discards_input();
    test_stream_slow_reader();
    test_handler_timeout();
    test_pipelined_behind_held();
    test_bad_requests();
    test_connection_tokens();
    test_header_injection();
    test_form_get();
    test_cookie_get();
}
