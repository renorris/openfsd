/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas side of the ATC client support: hub connections (src/nas/hub.c)
 * over a real loopback socket. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "nas_client.h"
#include "suites.h"

#include "http/http.h"
#include "nas/hub.h"
#include "net/loop.h"

typedef struct {
    loop *l;
    http_server *srv;
    int port;
    nas_hub *hubs[8];
    int nhubs;
    int opened, closed;
    char last_auth[128];
} hubsrv;

static void hs_open(void *ud, nas_hub *h)
{
    hubsrv *t = ud;
    (void)h;
    t->opened++;
}

static void hs_close(void *ud, nas_hub *h)
{
    hubsrv *t = ud;
    (void)h;
    t->closed++;
}

/* Echo(x) -> x; Void() -> void; Fail() -> error; Call() -> calls Hello(1, "a") first. */
static void hs_invoke(void *ud, nas_hub *h, const sr_msg *m)
{
    (void)ud;
    if (slice_eq_cstr(m->target, "Echo")) {
        buf *b = nas_hub_begin_result(h, m->invocation_id);
        mp_reader r;
        uint32_t n;
        mp_reader_init(&r, m->args.p, m->args.n);
        mp_read_array(&r, &n);
        buf_put(b, m->args.p + r.off, m->args.n - r.off);
        nas_hub_send(h);
    } else if (slice_eq_cstr(m->target, "Call")) {
        buf *b = nas_hub_begin_call(h, "Hello", 2);
        mp_int(b, 1);
        mp_str(b, "a");
        nas_hub_send(h);
        nas_hub_complete_void(h, m->invocation_id);
    } else if (slice_eq_cstr(m->target, "Bye")) {
        nas_hub_complete_void(h, m->invocation_id);
        nas_hub_close(h, "Bye now");
    } else if (slice_eq_cstr(m->target, "Void")) {
        nas_hub_complete_void(h, m->invocation_id);
    } else {
        nas_hub_complete_error(h, m->invocation_id, "No such method");
    }
}

static void hs_handler(void *ctx, http_req *r)
{
    hubsrv *t = ctx;
    slice p = http_path(r);
    slice a = http_header(r, "Authorization");
    size_t k = a.n < sizeof t->last_auth - 1 ? a.n : sizeof t->last_auth - 1;
    memcpy(t->last_auth, a.p, k);
    t->last_auth[k] = '\0';
    if (slice_eq_cstr(p, "/hub/negotiate")) {
        static const char body[] = "{\"negotiateVersion\":0,\"connectionId\":\"abc\",\"availableTransports\":"
                                   "[{\"transport\":\"WebSockets\",\"transferFormats\":[\"Binary\"]}]}";
        http_respond(r, 200, "application/json", NULL, body, sizeof body - 1);
        return;
    }
    if (slice_eq_cstr(p, "/hub")) {
        nas_hub_config cfg;
        nas_hub *h;
        memset(&cfg, 0, sizeof cfg);
        cfg.on_open = hs_open;
        cfg.on_invoke = hs_invoke;
        cfg.on_close = hs_close;
        cfg.ud = t;
        cfg.ping_ms = 100;
        h = nas_hub_accept(r, &cfg);
        if (h == NULL) {
            http_respond(r, 400, "text/plain", NULL, "", 0);
            return;
        }
        t->hubs[t->nhubs++] = h;
        return;
    }
    http_respond(r, 404, "text/plain", NULL, "", 0);
}

static void hs_pump(void *ud, int ms)
{
    hubsrv *t = ud;
    int i;
    loop_run_once(t->l, ms);
    http_flush(t->srv);
    for (i = 0; i < t->nhubs; i++)
        nas_hub_tick(t->hubs[i], loop_now_ms());
}

static void test_hub(void)
{
    hubsrv t;
    http_config cfg;
    nc c;
    buf a;
    int i;
    memset(&t, 0, sizeof t);
    memset(&c, 0, sizeof c);
    t.l = loop_new();
    http_config_defaults(&cfg);
    cfg.listen_addr = "127.0.0.1:0";
    cfg.handler = hs_handler;
    cfg.ctx = &t;
    t.srv = http_start(&cfg, t.l, &t.port);
    T_ASSERT(t.srv != NULL);
    c.pump = hs_pump;
    c.pump_ud = &t;
    c.port = t.port;

    T_CASE("hub: negotiate, upgrade and handshake");
    T_EQ_INT(nc_connect(&c, "/hub", "tok123"), 0);
    T_EQ_STR(c.conn_id, "abc");
    T_EQ_STR(t.last_auth, "Bearer tok123");
    T_EQ_INT(t.opened, 1);

    T_CASE("hub: invocations are completed");
    buf_init(&a, 1u << 20);
    mp_str(&a, "round trip");
    T_EQ_INT(nc_invoke(&c, "Echo", &a, 1, 2000), 3);
    {
        mp_reader r;
        slice s;
        mp_reader_init(&r, c.done_value.p, c.done_value.len);
        T_EQ_INT(mp_read_str(&r, &s), 0);
        T_EQ_SLICE(s, "round trip");
    }
    T_EQ_INT(nc_invoke(&c, "Void", NULL, 0, 2000), 2);
    T_EQ_INT(nc_invoke(&c, "Nope", NULL, 0, 2000), 1);
    T_EQ_STR(c.done_error, "No such method");

    T_CASE("hub: the server calls client methods");
    T_EQ_INT(nc_invoke(&c, "Call", NULL, 0, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "Hello", 1000);
        T_ASSERT(k != NULL);
        if (k) {
            mp_reader r;
            uint32_t n;
            int64_t v;
            mp_reader_init(&r, k->args.p, k->args.len);
            T_EQ_INT(mp_read_array(&r, &n), 0);
            T_EQ_INT(n, 2);
            T_EQ_INT(mp_read_i64(&r, &v), 0);
            T_EQ_INT(v, 1);
        }
    }

    T_CASE("hub: big messages span WebSocket frames");
    buf_reset(&a);
    {
        char *big = malloc(300000);
        memset(big, 'z', 300000);
        mp_str_n(&a, big, 300000);
        free(big);
    }
    T_EQ_INT(nc_invoke(&c, "Echo", &a, 1, 5000), 3);
    T_EQ_INT(c.done_value.len, 300005);

    T_CASE("hub: a message may span WebSocket messages");
    c.split = 1;
    T_EQ_INT(nc_invoke(&c, "Echo", &a, 1, 5000), 3);
    T_EQ_INT(c.done_value.len, 300005);
    T_EQ_INT(nc_invoke(&c, "Void", NULL, 0, 2000), 2);
    c.split = 0;

    T_CASE("hub: pings keep coming");
    nc_clear(&c);
    nc_spin(&c, 300);
    T_ASSERT(!c.closed);

    T_CASE("hub: the server closes with a reason");
    T_EQ_INT(nc_invoke(&c, "Bye", NULL, 0, 2000), 2);
    nc_spin(&c, 200);
    T_ASSERT(c.closed);
    T_EQ_INT(t.closed, 1);
    nc_close(&c);

    T_CASE("hub: a client that just leaves is noticed");
    memset(&c, 0, sizeof c);
    c.pump = hs_pump;
    c.pump_ud = &t;
    c.port = t.port;
    T_EQ_INT(nc_connect(&c, "/hub", NULL), 0);
    nc_close(&c);
    {
        long long end = loop_now_ms() + 2000;
        while (t.closed < 2 && loop_now_ms() < end)
            hs_pump(&t, 10);
    }
    T_EQ_INT(t.closed, 2);

    buf_free(&a);
    for (i = 0; i < t.nhubs; i++)
        nas_hub_free(t.hubs[i]);
    http_stop(t.srv);
    loop_free(t.l);
}

void suite_nas(void) { test_hub(); }
