/* HTTP server tests against a real loopback socket, driven by the loop. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "http/http.h"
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
} hs;

static void on_stream_close(void *ud)
{
    hs *h = ud;
    h->stream_closed++;
    h->stream = NULL;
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

void suite_http(void)
{
    test_dispatch_budget();
    test_pipelined_bodies();
    test_trickled_body();
}
