/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HTTP server tests against a real loopback socket, driven by the loop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "http/http.h"
#include "net/loop.h"
#include "net/sock.h"
#ifndef _WIN32
#include <sys/socket.h>
#endif

typedef struct {
    loop *l;
    http_server *srv;
    int port;
    int calls;
    http_req *held;     /* a request the handler did not answer yet */
    http_req *stream;   /* an open event stream */
    int stream_closed;  /* on_close ran */
    http_shared *big;   /* the body of /big */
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

/* Routes: /hold (answer later), /stream (event stream), anything else echoes
 * the method, path and body. /big is a shared body, /known marks the
 * connection as signed in, /slower asks to wait. */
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
    if (slice_eq_cstr(p, "/stream")) {
        if (http_stream_begin(r, "text/event-stream", NULL, on_stream_close, h) == 0)
            h->stream = r;
        else
            http_respond(r, 503, "text/plain", NULL, "", 0);
        return;
    }
    if (slice_eq_cstr(p, "/big")) {
        http_respond_shared(r, 200, "text/plain", NULL, "<", h->big, ">");
        return;
    }
    if (slice_eq_cstr(p, "/slower")) {
        http_hold(r, 150);
        http_respond(r, 429, "text/plain", NULL, "wait", 4);
        return;
    }
    if (slice_eq_cstr(p, "/known"))
        http_set_known(r);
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

static void test_answer_before_close(void)
{
    enum { MUCH = 100 * 1024 };
    hs h;
    http_config cfg;
    sock_t c;
    static char much[MUCH], got[4096];
    size_t n = 0;
    long r = -1;
    long long end;
    http_config_defaults(&cfg);
    T_CASE("a head that is too long: its sender gets the answer, and no reset");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    memset(much, 'a', sizeof much);
    memcpy(much, "GET / HTTP/1.1\r\nX: ", 19);
    while (n < sizeof much && (r = sock_send(c, much + n, sizeof much - n)) > 0)
        n += (size_t)r;
    T_ASSERT(n > cfg.max_head + 1);
    n = 0;
    end = loop_now_ms() + 5000;
    while ((r = sock_recv(c, got + n, sizeof got - 1 - n)) != 0 && r != -2 && loop_now_ms() < end) {
        if (r > 0)
            n += (size_t)r;
        else
            pass(&h, 5);
    }
    got[n] = '\0';
    T_ASSERT(strstr(got, " 431 ") != NULL);
    T_EQ_INT((int)r, 0);
    sock_close(c);
    hs_stop(&h);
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
    send_all(&h, a, "GET /hold HTTP/1.1\r\n\r\n", strlen("GET /hold HTTP/1.1\r\n\r\n"));
    pass(&h, 50);
    T_ASSERT(h.held != NULL);
    b = client(&h);
    read_until(&h, b, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1); /* max_conns = 1, and somebody waits for the answer of the first */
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

/* A loop that sleeps for as long as http_wait_ms says finds something to do in
 * http_tick then, and not a moment before. */
static int slept(hs *h, int most)
{
    int t = http_wait_ms(h->srv, loop_now_ms(), 3600000);
    if (t > most)
        return -1;
    if (t > 40) {
        long long until = loop_now_ms() + t - 40; /* close before it: nothing is over yet */
        while ((t = (int)(until - loop_now_ms())) > 0) /* a wait may end a moment early */
            pass(h, t);
        http_tick(h->srv);
        if (http_wait_ms(h->srv, loop_now_ms(), 3600000) > 40)
            return -2;
    }
    while ((t = http_wait_ms(h->srv, loop_now_ms(), 3600000)) > 0 && t <= most)
        (void)loop_run_once(h->l, t);
    http_tick(h->srv);
    http_flush(h->srv);
    return 0;
}

static void test_wait(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[256];
    int closed;
    http_config_defaults(&cfg);
    cfg.idle_timeout_ms = 250;
    cfg.head_timeout_ms = 150;
    cfg.handler_timeout_ms = 200;
    cfg.stream_out_limit = 64u * 1024 * 1024;
    T_CASE("sleep: without a connection nothing is due");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    T_EQ_INT(http_wait_ms(h.srv, loop_now_ms(), 3600000), 3600000);

    T_CASE("sleep: a connection that nothing comes from is closed when its time is over");
    c = client(&h);
    send_all(&h, c, "GET /a HTTP/1.1\r\n\r\n", strlen("GET /a HTTP/1.1\r\n\r\n"));
    read_until(&h, c, got, sizeof got, "GET /a", 1, 1000, &closed);
    T_EQ_INT(http_wait_ms(h.srv, loop_now_ms(), 7), 7);
    T_EQ_INT(slept(&h, 251), 0);
    read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1);
    T_EQ_INT(http_wait_ms(h.srv, loop_now_ms(), 3600000), 3600000);
    sock_close(c);

    T_CASE("sleep: half a request");
    c = client(&h);
    send_all(&h, c, "GET /a HT", 9);
    pass(&h, 20);
    T_EQ_INT(slept(&h, 152), 0); /* and a millisecond for the 9 bytes */
    read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1);
    sock_close(c);

    T_CASE("sleep: a request without an answer");
    c = client(&h);
    send_all(&h, c, "GET /hold HTTP/1.1\r\n\r\n", strlen("GET /hold HTTP/1.1\r\n\r\n"));
    pass(&h, 20);
    T_ASSERT(h.held != NULL);
    T_EQ_INT(slept(&h, 201), 0);
    read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
    T_EQ_INT(closed, 1);
    if (h.held) {
        http_respond(h.held, 200, "text/plain", NULL, "late", 4);
        h.held = NULL;
    }
    sock_close(c);

    T_CASE("sleep: a stream costs nothing, unless its reader has stopped");
    c = open_stream(&h);
    T_EQ_INT(http_wait_ms(h.srv, loop_now_ms(), 3600000), 3600000);
    fill_stream(&h, 16u * 1024 * 1024);
    T_EQ_INT(slept(&h, 251), 0);
    T_EQ_INT(h.stream_closed, 1);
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

/* ---- places ---- */

static void say(hs *h, sock_t c, const char *text) { send_all(h, c, text, strlen(text)); }

static void ask(hs *h, sock_t c, const char *path)
{
    char rq[128], got[1024];
    snprintf(rq, sizeof rq, "GET %s HTTP/1.1\r\n\r\n", path);
    send_all(h, c, rq, strlen(rq));
    read_until(h, c, got, sizeof got, "GET ", 1, 2000, NULL);
}

static int is_closed(hs *h, sock_t c)
{
    char got[1024];
    int closed;
    read_until(h, c, got, sizeof got, NULL, 0, 30, &closed);
    return closed;
}

static unsigned long long dropped(const hs *h, int why)
{
    http_stats st;
    http_get_stats(h->srv, &st);
    return st.dropped[why];
}

/* Let the clock go on, so that one thing is before the other. */
static void moment(hs *h)
{
    long long now = loop_now_ms();
    while (loop_now_ms() < now + 3)
        pass(h, 1);
}

static void test_room(int per_ip)
{
    hs h;
    http_config cfg;
    sock_t c[6], more[4];
    http_stats st;
    char got[256];
    int i, closed;
    http_config_defaults(&cfg);
    if (per_ip)
        cfg.max_conns_per_ip = 6;
    else
        cfg.max_conns = 6;
    T_CASE(per_ip ? "places: an address at its cap closes its own idle connections"
                  : "places: all taken: the one that is idle for longest goes, and nobody who waits or watches");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < 6; i++) {
        c[i] = client(&h);
        moment(&h);
    }
    say(&h, c[0], "GET /hold HTTP/1.1\r\n\r\n"); /* waits for its answer */
    say(&h, c[1], "GET /stream HTTP/1.1\r\n\r\n");
    ask(&h, c[2], "/known");                                /* signed in */
    moment(&h);
    ask(&h, c[4], "/x");
    moment(&h);
    say(&h, c[3], "GET /half");
    pass(&h, 20);
    moment(&h);
    ask(&h, c[5], "/x");
    moment(&h);
    T_ASSERT(h.held != NULL && h.stream != NULL);

    more[0] = client(&h); /* c[4] is idle for longest */
    ask(&h, more[0], "/x");
    T_EQ_INT(is_closed(&h, c[4]), 1);
    more[1] = client(&h); /* then the half request */
    ask(&h, more[1], "/known");
    T_EQ_INT(is_closed(&h, c[3]), 1);
    T_EQ_INT(is_closed(&h, c[5]), 0);
    more[2] = client(&h);
    ask(&h, more[2], "/known");
    T_EQ_INT(is_closed(&h, c[5]), 1);
    more[3] = client(&h);
    ask(&h, more[3], "/known");
    T_EQ_INT(is_closed(&h, more[0]), 1);
    T_EQ_INT(is_closed(&h, c[2]), 0); /* signed in: there was always another */
    T_EQ_INT((int)dropped(&h, HTTP_DROP_ROOM), 4);
    c[3] = client(&h); /* now all others are, and it is the oldest */
    ask(&h, c[3], "/x");
    T_EQ_INT(is_closed(&h, c[2]), 1);
    T_EQ_INT(h.stream_closed, 0);
    http_respond(h.held, 200, "text/plain", NULL, "done", 4);
    h.held = NULL;
    read_until(&h, c[0], got, sizeof got, "done", 1, 1000, &closed);
    T_ASSERT(strstr(got, "done") != NULL);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.connections, 6);
    T_EQ_INT((int)st.refused, 0);
    for (i = 0; i < 6; i++)
        sock_close(c[i]);
    for (i = 0; i < 4; i++)
        sock_close(more[i]);
    hs_stop(&h);
}

/* ---- people from other addresses ---- */

static char comes_from[64]; /* the next ones; "": this computer */

static void as_from(char *ip, size_t cap)
{
    if (comes_from[0] && strlen(comes_from) < cap)
        memcpy(ip, comes_from, strlen(comes_from) + 1);
}

static sock_t client_from(hs *h, const char *ip)
{
    sock_t c;
    snprintf(comes_from, sizeof comes_from, "%s", ip);
    sock_test_peers(as_from);
    c = client(h);
    sock_test_peers(NULL);
    return c;
}

static void test_site_places(void)
{
    hs h;
    http_config cfg;
    sock_t c[5], other;
    char ip[64];
    http_stats st;
    int i;
    http_config_defaults(&cfg);
    cfg.max_conns_per_ip = 3;
    cfg.max_conns_per_48 = 4;
    T_CASE("places: an IPv6 /48 at its cap closes its own idle connections, whichever /64 they are from");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    other = client_from(&h, "2001:db8:6::1");
    ask(&h, other, "/x"); /* idle for longest, but of another /48 */
    moment(&h);
    for (i = 0; i < 5; i++) {
        snprintf(ip, sizeof ip, "2001:db8:5:%d::1", i);
        c[i] = client_from(&h, ip);
        ask(&h, c[i], "/x");
        moment(&h);
    }
    T_EQ_INT(is_closed(&h, c[0]), 1);
    for (i = 1; i < 5; i++)
        T_EQ_INT(is_closed(&h, c[i]), 0);
    T_EQ_INT(is_closed(&h, other), 0);
    T_EQ_INT((int)dropped(&h, HTTP_DROP_ROOM), 1);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.connections, 5);
    for (i = 0; i < 5; i++)
        sock_close(c[i]);
    sock_close(other);
    hs_stop(&h);
}

/* An event at a school: everybody has the website open. */
static void test_shared_address(void)
{
    enum { PEOPLE = 300 };
    hs h;
    http_config cfg;
    http_stats st;
    static sock_t c[PEOPLE];
    int i;
    http_config_defaults(&cfg);
    T_CASE("places: 300 people behind one address have a connection each, and nobody loses theirs");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < PEOPLE; i++) {
        c[i] = client(&h);
        ask(&h, c[i], "/x");
    }
    T_EQ_INT((int)dropped(&h, HTTP_DROP_ROOM), 0);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.connections, PEOPLE);
    T_EQ_INT((int)st.refused, 0);
    for (i = 0; i < PEOPLE; i++)
        sock_close(c[i]);
    hs_stop(&h);
}

/* ---- bodies ---- */

static size_t small_bodies(void *ctx, const http_req *r)
{
    (void)ctx;
    return slice_eq_cstr(http_path(r), "/upload") ? 60000 : slice_eq_cstr(http_method(r), "POST") ? 100 : 0;
}

static void test_body_limits(void)
{
    hs h;
    http_config cfg;
    sock_t c, a, b;
    http_stats st;
    char got[2048];
    static char blob[60000];
    int closed;
    size_t i;
    static const struct {
        const char *head, *status;
    } cases[] = {{"GET /a HTTP/1.1\r\nContent-Length: 1\r\n\r\n", " 413 "},
                 {"POST /a HTTP/1.1\r\nContent-Length: 101\r\n\r\n", " 413 "},
                 {"POST /upload HTTP/1.1\r\nContent-Length: 60001\r\n\r\n", " 413 "},
                 {"POST /upload HTTP/1.1\r\nContent-Length: 99999999999\r\n\r\n", " 413 "}};
    http_config_defaults(&cfg);
    cfg.body_max = small_bodies;
    cfg.max_body_total = 100000;
    T_CASE("bodies: what the request may not have is refused before it is read");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        c = client(&h);
        say(&h, c, cases[i].head);
        read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
        T_ASSERT(strstr(got, cases[i].status) != NULL && closed);
        sock_close(c);
    }
    T_EQ_INT(h.calls, 0);
    c = client(&h);
    say(&h, c, "GET /a HTTP/1.1\r\nContent-Length: 0\r\n\r\n");
    read_until(&h, c, got, sizeof got, "GET /a", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 200 ") != NULL);

    T_CASE("bodies: too many bytes under way: the largest gives way, a small one never notices");
    memset(blob, 'x', sizeof blob);
    a = client(&h);
    say(&h, a, "POST /upload HTTP/1.1\r\nContent-Length: 50000\r\n\r\nabc");
    pass(&h, 20);
    b = client(&h);
    say(&h, b, "POST /upload HTTP/1.1\r\nContent-Length: 49000\r\n\r\nabc");
    pass(&h, 20);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.body_bytes, 99000 + 2 * 48); /* with both heads */
    say(&h, c, "POST /small HTTP/1.1\r\nContent-Length: 100\r\n\r\n");
    pass(&h, 20);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.body_bytes, 99000 + 2 * 48 + 145);
    send_all(&h, c, blob, 100);
    read_until(&h, c, got, sizeof got, "POST /small", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 200 ") != NULL);
    T_EQ_INT(is_closed(&h, a), 0);
    sock_close(c);
    c = client(&h);
    say(&h, c, "POST /upload HTTP/1.1\r\nContent-Length: 40000\r\n\r\n");
    read_until(&h, a, got, sizeof got, NULL, 0, 1000, &closed);
    T_ASSERT(strstr(got, " 503 ") != NULL && closed);
    send_all(&h, c, blob, 40000);
    read_until(&h, c, got, sizeof got, "POST /upload", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 200 ") != NULL);
    sock_close(a);
    a = client(&h);
    say(&h, a, "POST /upload HTTP/1.1\r\nContent-Length: 60000\r\n\r\n");
    read_until(&h, a, got, sizeof got, NULL, 0, 1000, &closed);
    T_ASSERT(strstr(got, " 503 ") != NULL && closed); /* itself the largest */
    T_EQ_INT((int)dropped(&h, HTTP_DROP_MEMORY), 2);
    sock_close(a);
    sock_close(b);
    sock_close(c);
    for (i = 0; i < 20; i++)
        pass(&h, 1);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.body_bytes, 0);
    hs_stop(&h);
}

static void test_slow_sender(void)
{
    hs h;
    http_config cfg;
    sock_t c, d;
    static char blob[60000];
    char got[1024];
    int i;
    http_config_defaults(&cfg);
    cfg.head_timeout_ms = 200;
    T_CASE("a body that keeps coming has time, one that trickles is cut off");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    memset(blob, 'x', sizeof blob);
    c = client(&h);
    d = client(&h);
    say(&h, c, "POST /c HTTP/1.1\r\nContent-Length: 9000\r\n\r\n");
    say(&h, d, "POST /d HTTP/1.1\r\nContent-Length: 9000\r\n\r\n");
    for (i = 0; i < 8; i++) { /* 400 ms */
        long long end = loop_now_ms() + 50;
        send_all(&h, c, blob, 1000);
        (void)sock_send(d, blob, 1); /* closed at some time */
        while (loop_now_ms() < end)
            pass(&h, 5);
        http_tick(h.srv);
    }
    send_all(&h, c, blob, 1000);
    read_until(&h, c, got, sizeof got, "POST /c", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 200 ") != NULL);
    T_EQ_INT(is_closed(&h, d), 1);
    T_EQ_INT((int)dropped(&h, HTTP_DROP_SLOW), 1);
    sock_close(c);
    sock_close(d);
    hs_stop(&h);
}

/* ---- answers ---- */

static void test_shared(void)
{
    enum { SIZE = 3 * 1024 * 1024, N = 24 };
    hs h;
    http_config cfg;
    http_stats st;
    buf b;
    sock_t c[N];
    static char got[SIZE + 4096];
    size_t n, i;
    http_config_defaults(&cfg);
    cfg.idle_timeout_ms = 60000;
    T_CASE("a shared body: every reader has all of it, and it is in memory once");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    buf_init(&b, SIZE);
    for (i = 0; i < SIZE; i++)
        buf_putc(&b, (char)('a' + i % 26));
    h.big = http_shared_new(&b);
    T_ASSERT(h.big != NULL && b.len == 0 && b.p == NULL);
    T_EQ_INT((int)http_shared_body(h.big).n, SIZE);
    for (i = 0; i < N; i++) {
        c[i] = client(&h);
        say(&h, c[i], "GET /big HTTP/1.1\r\n\r\nGET /after HTTP/1.1\r\n\r\n");
        for (n = 0; n < 100 && h.calls <= (int)i; n++)
            pass(&h, 20);
    }
    T_EQ_INT(h.calls, N); /* the next one waits until the first was read */
    http_get_stats(h.srv, &st);
    T_ASSERT(st.out_bytes >= SIZE && st.out_bytes < SIZE + N * 1024);
    http_shared_free(h.big); /* a new one took its place: the readers still have it */
    h.big = NULL;
    for (i = 0; i < N; i++) {
        size_t k, head;
        n = read_until(&h, c[i], got, sizeof got, "GET /after", 1, 10000, NULL);
        T_ASSERT(strstr(got, "Content-Length: 3145730\r\n") != NULL);
        head = (size_t)(strstr(got, "\r\n\r\n<") + 5 - got);
        T_ASSERT(n > head + SIZE && got[head + SIZE] == '>');
        for (k = 0; k < SIZE && got[head + k] == (char)('a' + k % 26); k++)
            ;
        T_EQ_INT((int)k, SIZE);
        sock_close(c[i]);
        if (i == 1)
            i = N - 2; /* the others leave in the middle of it */
    }
    for (i = 2; i < N - 1; i++)
        sock_close(c[i]);
    hs_stop(&h);

    T_CASE("a shared body in a stream: what comes after it stays after it");
    cfg.stream_out_limit = 8u * 1024 * 1024;
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < SIZE; i++)
        buf_putc(&b, 'z');
    h.big = http_shared_new(&b);
    c[0] = open_stream(&h);
    T_EQ_INT(http_stream_write_shared(h.stream, "(", h.big, ")"), 0);
    T_EQ_INT(http_stream_write(h.stream, "one", 3), 0);
    T_EQ_INT(http_stream_write_shared(h.stream, "[", h.big, "]"), 0);
    T_EQ_INT(http_stream_write(h.stream, "two", 3), 0);
    http_shared_free(h.big);
    n = read_until(&h, c[0], got, sizeof got, ")one[", 1, 10000, NULL);
    T_ASSERT(got[0] == '(' && got[SIZE] == 'z' && memcmp(got + SIZE + 1, ")one[", 5) == 0);
    n -= SIZE + 6;
    n += read_until(&h, c[0], got, sizeof got, "]two", 1, 10000, NULL);
    T_EQ_INT((int)n, SIZE + 4);
    sock_close(c[0]);
    hs_stop(&h);
}

static void test_out_total(void)
{
    hs h;
    http_config cfg;
    http_stats st;
    sock_t c[4];
    int i, left = 0;
    http_config_defaults(&cfg);
    cfg.max_out_total = 8u * 1024 * 1024;
    cfg.stream_out_limit = 64u * 1024 * 1024;
    T_CASE("too much that nobody reads: what has waited for longest is closed until it fits");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (i = 0; i < 4; i++) {
        c[i] = open_stream(&h);
        fill_stream(&h, 7u * 1024 * 1024); /* some of it is in the sockets */
        moment(&h);
        http_get_stats(h.srv, &st);
        T_ASSERT(st.out_bytes <= 8u * 1024 * 1024);
    }
    T_ASSERT(h.stream_closed >= 1 && h.stream_closed <= 3);
    T_EQ_INT((int)dropped(&h, HTTP_DROP_MEMORY), h.stream_closed);
    http_get_stats(h.srv, &st);
    left = (int)st.connections;
    T_EQ_INT(left, 4 - h.stream_closed);
    for (i = 0; i < 4; i++)
        sock_close(c[i]);
    hs_stop(&h);
}

/* /big is a body of n bytes of its own from now on. */
static void new_big(hs *h, size_t n)
{
    static char part[65536];
    buf b;
    size_t i;
    http_shared_free(h->big);
    memset(part, 'v', sizeof part);
    buf_init(&b, n);
    for (i = 0; i < n; i += sizeof part)
        buf_put(&b, part, sizeof part);
    h->big = http_shared_new(&b);
}

static void ask_big(hs *h, sock_t c)
{
    int was = h->calls, i;
    say(h, c, "GET /big HTTP/1.1\r\n\r\n");
    for (i = 0; i < 200 && h->calls == was; i++)
        pass(h, 5);
    pass(h, 1);
}

static void test_shared_total(void)
{
    enum { MB = 1024 * 1024, N = 24 }; /* far more than a socket takes */
    hs h;
    http_config cfg;
    http_stats st;
    sock_t c[N], honest[2];
    char ip[64];
    int i, site;
    http_config_defaults(&cfg);
    cfg.max_out_total = 48u * MB;
    T_CASE("a shared body that nobody has read yet counts once, however many wait for it");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    new_big(&h, 8u * MB);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.out_bytes, 0); /* the owner's own */
    for (i = 0; i < 5; i++) {
        c[i] = client(&h);
        ask_big(&h, c[i]);
    }
    http_get_stats(h.srv, &st);
    T_ASSERT(st.out_bytes >= 8u * MB && st.out_bytes < 8u * MB + 5 * 1024);
    T_EQ_INT((int)dropped(&h, HTTP_DROP_MEMORY), 0);
    for (i = 0; i < 5; i++)
        sock_close(c[i]);
    for (i = 0; i < 20; i++)
        pass(&h, 1);
    http_get_stats(h.srv, &st);
    T_EQ_INT((int)st.out_bytes, 0);
    http_shared_free(h.big);
    h.big = NULL;
    hs_stop(&h);

    for (site = 0; site < 2; site++) {
        T_CASE(site ? "and an IPv6 /48 counts as one when somebody has to give way"
                    : "old versions of a shared body: who collects them loses them, not who reads one slowly");
        T_EQ_INT(hs_start(&h, &cfg), 0);
        for (i = 0; i < 2; i++) { /* the first to wait, with more than any one /64 below */
            new_big(&h, 8u * MB);
            honest[i] = client_from(&h, "192.0.2.1");
            ask_big(&h, honest[i]);
        }
        moment(&h);
        for (i = 0; i < N; i++) {
            snprintf(ip, sizeof ip, site ? "2001:db8:5:%d::1" : "192.0.2.2", i);
            new_big(&h, 4u * MB);
            c[i] = client_from(&h, ip);
            ask_big(&h, c[i]);
            moment(&h);
            http_get_stats(h.srv, &st);
            T_ASSERT(st.out_bytes <= 48u * MB);
        }
        T_ASSERT(dropped(&h, HTTP_DROP_MEMORY) >= N - 8);
        http_get_stats(h.srv, &st);
        T_EQ_INT((int)st.connections, 2 + N - (int)dropped(&h, HTTP_DROP_MEMORY));
        for (i = 0; i < N; i++)
            sock_close(c[i]);
        for (i = 0; i < 20; i++)
            pass(&h, 1);
        http_get_stats(h.srv, &st);
        T_EQ_INT((int)st.connections, 2); /* both of the honest one's */
        T_ASSERT(st.out_bytes >= 8u * MB && st.out_bytes <= 16u * MB + 1024);
        for (i = 0; i < 2; i++)
            sock_close(honest[i]);
        http_shared_free(h.big);
        h.big = NULL;
        hs_stop(&h);
    }
}

static void test_slow_reader_rate(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    buf b;
    static char got[256 * 1024];
    const size_t size = 8u * 1024 * 1024;
    size_t i, n = 0;
    long long end, t0;
    int closed = 0, small = 64 * 1024;
    http_config_defaults(&cfg);
    cfg.idle_timeout_ms = 300;
    T_CASE("an answer that is read slowly is sent to its end, however long that takes");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    buf_init(&b, size);
    for (i = 0; i < size; i++)
        buf_putc(&b, 'q');
    h.big = http_shared_new(&b);
    c = client(&h);
    /* Linux would take megabytes for it at once, and then nothing for as long as those are being read. */
    (void)setsockopt(c, SOL_SOCKET, SO_RCVBUF, (const char *)&small, sizeof small);
    say(&h, c, "GET /big HTTP/1.1\r\n\r\n");
    t0 = loop_now_ms();
    end = t0 + 60000;
    while (n < size && !closed && loop_now_ms() < end) {
        long long until = loop_now_ms() + 12;
        n += read_until(&h, c, got, sizeof got, NULL, 0, 1000, &closed);
        while (loop_now_ms() < until)
            pass(&h, 2);
        http_tick(h.srv);
    }
    T_ASSERT(n >= size && !closed);
    T_ASSERT(loop_now_ms() - t0 > 3 * 300);
    http_shared_free(h.big);
    sock_close(c);
    hs_stop(&h);
}

static void test_hold(void)
{
    hs h;
    http_config cfg;
    sock_t c;
    char got[1024];
    long long end;
    http_config_defaults(&cfg);
    T_CASE("whoever was asked to wait is not read before that");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    c = client(&h);
    say(&h, c, "GET /slower HTTP/1.1\r\n\r\nGET /b HTTP/1.1\r\n\r\n");
    read_until(&h, c, got, sizeof got, "wait", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 429 Too Many Requests") != NULL);
    end = loop_now_ms() + 80;
    while (loop_now_ms() < end) {
        pass(&h, 5);
        http_tick(h.srv);
    }
    T_EQ_INT(h.calls, 1);
    T_ASSERT(http_wait_ms(h.srv, loop_now_ms(), 60000) <= 75); /* the loop knows when to go on */
    end = loop_now_ms() + 100;
    while (loop_now_ms() < end)
        pass(&h, 5);
    http_tick(h.srv);
    read_until(&h, c, got, sizeof got, "GET /b", 1, 1000, NULL);
    T_ASSERT(strstr(got, " 200 ") != NULL);
    sock_close(c);
    hs_stop(&h);
}

static void test_pass_budget(void)
{
    enum { N = 40 };
    hs h;
    http_config cfg;
    sock_t c[N];
    char got[8192];
    size_t i, k;
    static char rq[16 * 19];
    http_config_defaults(&cfg);
    T_CASE("pipelined requests of many connections: a bounded number per pass, and one of each at least");
    T_EQ_INT(hs_start(&h, &cfg), 0);
    for (k = 0; k < 16; k++)
        memcpy(rq + k * 19, "GET /x HTTP/1.1\r\n\r\n", 19);
    for (i = 0; i < N; i++)
        c[i] = client(&h);
    for (i = 0; i < N; i++)
        T_EQ_INT((int)sock_send(c[i], rq, sizeof rq), (int)sizeof rq);
    pass(&h, 200);
    T_ASSERT(h.calls <= N + 256);
    for (i = 0; i < N; i++) {
        size_t n = read_until(&h, c[i], got, sizeof got, "GET /x", 16, 3000, NULL);
        T_EQ_INT(count(got, n, "HTTP/1.1 200 OK"), 16);
        sock_close(c[i]);
    }
    T_EQ_INT(h.calls, N * 16);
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

void suite_http(void)
{
    test_answer_before_close();
    test_dispatch_budget();
    test_pipelined_bodies();
    test_trickled_body();
    test_accept_batch();
    test_trusted_proxy_cap();
    test_stream_discards_input();
    test_stream_slow_reader();
    test_handler_timeout();
    test_wait();
    test_pipelined_behind_held();
    test_room(0);
    test_room(1);
    test_site_places();
    test_shared_address();
    test_body_limits();
    test_slow_sender();
    test_shared();
    test_out_total();
    test_shared_total();
    test_slow_reader_rate();
    test_hold();
    test_pass_budget();
    test_bad_requests();
    test_connection_tokens();
    test_header_injection();
    test_form_get();
    test_cookie_get();
}
