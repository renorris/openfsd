/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Cluster admin client: see admin.h. */
#include "cluster/admin.h"

#include <stdlib.h>
#include <string.h>

#include "cluster/rsm.h"
#include "core/text.h"
#include "net/loop.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"

struct cadmin {
    loop *l;
    tp_endpoint *ep;
    tp_driver *drv;
    tp_conn *c;
    int established, closed;
    cnet_rx rx;
    uint64_t next_rid;
    /* the answer being waited for */
    uint64_t want;
    int got;
    long long status;
    buf *out;
};

static void on_event(void *ud, const tp_event *ev)
{
    cadmin *a = ud;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        a->established = 1;
        break;
    case TP_EV_MESSAGE: {
        int rc = cnet_rx_feed(&a->rx, ev->data, ev->len);
        rsm_rd r;
        uint64_t rid;
        long long st;
        if (rc < 0) {
            tp_conn_close(ev->conn, TP_CLOSE_PROTOCOL, TE(server_cluster_log_closed_bad_message));
            break;
        }
        if (rc == 0 || a->rx.kind != CNET_ADMIN_RESP)
            break;
        rsm_rd_init(&r, a->rx.b.p, a->rx.b.len);
        rid = rsm_get_u64(&r);
        st = rsm_get_i64(&r);
        if (r.err || rid != a->want)
            break;
        a->got = 1;
        a->status = st;
        if (a->out)
            buf_put(a->out, (const char *)a->rx.b.p + 16, a->rx.b.len - 16);
        break;
    }
    case TP_EV_FAILOVER:
        /* A single server: the handshake or the connection timed out. */
        cnet_rx_free(&a->rx);
        cnet_rx_init(&a->rx);
        if (!a->established)
            a->closed = 1;
        break;
    case TP_EV_CLOSED:
        a->closed = 1;
        a->c = NULL;
        break;
    default:
        break;
    }
}

/* Run the loop until *flag is set, the connection closed, or the deadline. */
static int pump(cadmin *a, const int *flag, long long deadline)
{
    while (!*flag && !a->closed) {
        long long now = loop_now_ms();
        int wait = tp_driver_timeout_ms(a->drv);
        if (now >= deadline)
            return -1;
        if (deadline - now < wait)
            wait = (int)(deadline - now);
        if (loop_run_once(a->l, wait) < 0)
            return -1;
        tp_driver_service(a->drv);
    }
    return *flag ? 0 : -1;
}

void cadmin_close(cadmin *a)
{
    if (a == NULL)
        return;
    if (a->c) {
        tp_conn_close(a->c, TP_CLOSE_NORMAL, TE(server_cluster_log_closed_done));
        tp_driver_flush(a->drv);
    }
    if (a->drv)
        tp_driver_free(a->drv);
    if (a->ep)
        tp_endpoint_free(a->ep);
    if (a->l)
        loop_free(a->l);
    cnet_rx_free(&a->rx);
    free(a);
}

cadmin *cadmin_open(const char *cluster_id, const noise_keypair *key, const cnet_peer *target, unsigned timeout_ms)
{
    cadmin *a = calloc(1, sizeof *a);
    tp_config tc;
    tp_peer tp;
    cnet_hello h;
    uint8_t hello[128];
    size_t hn;
    udp_sock us;
    if (a == NULL)
        return NULL;
    cnet_rx_init(&a->rx);
    memset(&h, 0, sizeof h);
    h.kind = CNET_HELLO_ADMIN;
    if (strlen(cluster_id) > CNET_CLUSTER_ID_MAX)
        goto fail;
    memcpy(h.cluster, cluster_id, strlen(cluster_id) + 1);
    hn = cnet_hello_encode(&h, hello, sizeof hello);
    if (hn == 0 || cnet_addr(target->host, target->port, &tp.addr) != 0)
        goto fail;
    memcpy(tp.pub, target->pub, 32);
    a->l = loop_new();
    if (a->l == NULL)
        goto fail;
    if (udp_open(&us, strchr(target->host, ':') ? "::" : "0.0.0.0", 0, 0) != 0)
        goto fail;
    tp_config_default(&tc);
    tc.static_key = *key;
    tc.accept_incoming = 0;
    tc.max_conns = 4;
    tc.stream_send_max = (size_t)32 << 20;
    tc.budget_bytes_per_s = (uint64_t)64 << 20;
    tc.failover_us = (uint64_t)timeout_ms * 1000u;
    tc.on_event = on_event;
    tc.ud = a;
    a->ep = tp_endpoint_new(&tc, tp_driver_now());
    if (a->ep == NULL) {
        udp_close(&us);
        goto fail;
    }
    a->drv = tp_driver_new(a->l, us, a->ep);
    if (a->drv == NULL) {
        udp_close(&us);
        goto fail;
    }
    a->c = tp_endpoint_connect(a->ep, tp_driver_now(), &tp, 1, hello, hn, NULL, 0, a);
    if (a->c == NULL)
        goto fail;
    tp_driver_service(a->drv);
    if (pump(a, &a->established, loop_now_ms() + timeout_ms) != 0)
        goto fail;
    return a;
fail:
    cadmin_close(a);
    return NULL;
}

int cadmin_call(cadmin *a, int cmd, const void *args, size_t n, long long *status, buf *out, unsigned timeout_ms)
{
    buf b;
    int rc;
    if (a->c == NULL || a->closed)
        return -1;
    buf_init(&b, CNET_MAX_MSG);
    a->want = ++a->next_rid;
    rsm_put_u64(&b, a->want);
    rsm_put_u8(&b, (unsigned)cmd);
    if (n)
        buf_put(&b, args, n);
    rc = b.err ? -1 : cnet_send(a->c, CNET_ADMIN_REQ, b.p, b.len, (size_t)30 << 20);
    buf_free(&b);
    if (rc != 0)
        return -1;
    a->got = 0;
    a->out = out;
    tp_driver_flush(a->drv);
    rc = pump(a, &a->got, loop_now_ms() + timeout_ms);
    a->out = NULL;
    if (rc != 0)
        return -1;
    *status = a->status;
    return 0;
}
