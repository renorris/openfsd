/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What stays of a server that handed over: whoever connects is told where it
 * is now. A client that has an old address, or was away, comes here as long
 * as this runs. No store, no accounts, no sessions: it cannot serve. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "handoff/handoff.h"
#include "handoff/wire.h"
#include "net/loop.h"
#include "net/svc.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"

#define STAY_US 5000000u /* a client that was told goes at once; whoever does not is closed */
#define MAX_CONNS 4096u

typedef struct guest {
    tp_conn *conn;
    uint64_t until;
    int is_taker;
    struct guest *next; /* in the order they came, so in that of until */
} guest;

typedef struct {
    const ho_state *st;
    ho_places there;
    unsigned edge_id;
    uint8_t pub[32];
    guest *first, **last;
    unsigned long told;
} redirect;

static uint64_t now_us(void) { return tp_driver_now(); }

static void unlink_guest(redirect *r, guest *q)
{
    guest **at;
    for (at = &r->first; *at != NULL && *at != q; at = &(*at)->next)
        ;
    if (*at == NULL)
        return;
    *at = q->next;
    if (r->last == &q->next)
        r->last = at;
}

static int on_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len, void **user)
{
    redirect *r = ud;
    int taker = ho_is_hello(info->payload, info->len) != 0;
    guest *q;
    (void)reply, (void)cap;
    *reply_len = 0;
    if (taker && !crypto_ct_equal(info->remote_static, r->pub, 32))
        return -1;
    q = calloc(1, sizeof *q);
    if (q == NULL)
        return -1;
    q->is_taker = taker;
    q->until = now_us() + STAY_US;
    *r->last = q;
    r->last = &q->next;
    *user = q;
    return 0;
}

static void send_client(redirect *r, guest *q)
{
    buf b;
    /* Higher than the list it was sent off with, if it was: else it takes it
     * for one it knows. */
    uint32_t serial = (uint32_t)(loop_unix_us() / 1000000);
    if ((int32_t)(serial - r->st->serial) <= 0)
        serial = r->st->serial + 1u;
    buf_init(&b, V2_MSG_MAX);
    if (ho_edge_list(&b, serial, r->edge_id, r->pub, &r->there.a[0], &r->there) == 0 &&
        tp_conn_send_message(q->conn, b.p, b.len) == 0)
        r->told++;
    buf_free(&b);
}

static void answer_taker(redirect *r, guest *q, const uint8_t *p, size_t n)
{
    ho_msg m, a;
    buf b;
    if (ho_decode(p, n, &m) != 0 || m.type != HO_ASK)
        return;
    memset(&a, 0, sizeof a);
    if (m.want == HO_RESUME && memcmp(m.id, r->st->id, sizeof m.id) == 0) {
        a.type = HO_COMMIT; /* it did not hear so before */
        a.data = slice_cstr(r->st->killed);
    } else {
        a.type = HO_NO;
        a.code = HO_NO_MOVED;
        a.as = slice_cstr(r->st->peer);
    }
    buf_init(&b, TP_MAX_MESSAGE);
    if (ho_encode(&b, &a) == 0)
        (void)tp_conn_send_message(q->conn, b.p, b.len);
    buf_free(&b);
}

static void on_event(void *ud, const tp_event *ev)
{
    redirect *r = ud;
    guest *q = ev->user;
    if (q == NULL)
        return;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        q->conn = ev->conn;
        if (!q->is_taker)
            send_client(r, q);
        break;
    case TP_EV_MESSAGE:
        if (q->is_taker)
            answer_taker(r, q, ev->data, ev->len);
        break;
    case TP_EV_CLOSED:
        unlink_guest(r, q);
        free(q);
        break;
    default: break;
    }
}

/* Closes those that stayed. How long until the next one is due, ms; -1: none. */
static int see_off(redirect *r)
{
    uint64_t now = now_us();
    guest *q = r->first, *next;
    for (; q != NULL && q->until <= now; q = next) {
        next = q->next;
        if (q->conn != NULL)
            tp_conn_close(q->conn, TP_CLOSE_NORMAL, "");
        else
            q->until = now + STAY_US; /* half open: the transport gives it up */
    }
    for (q = r->first; q != NULL && q->conn == NULL; q = q->next)
        ;
    return q != NULL ? (int)((q->until > now ? q->until - now : 0) / 1000u) + 1 : -1;
}

int handoff_check(const char *db_path)
{
    ho_state *st = calloc(1, sizeof *st);
    int rc = st == NULL || ho_state_read(db_path, st) != 0 ? -1 : st->state == HO_ST_MOVED;
    if (rc == 0 && st->state == HO_ST_PENDING) {
        handoff_undecided(db_path, st);
        rc = -1;
    }
    free(st);
    return rc;
}

void handoff_killed(const char *db_path, buf *out)
{
    ho_state *st = calloc(1, sizeof *st);
    if (st != NULL && ho_state_read(db_path, st) == 0 && st->state == HO_ST_TAKEN)
        buf_puts(out, st->killed);
    free(st);
}

void handoff_cannot_redirect(const char *db_path)
{
    ho_state *st = calloc(1, sizeof *st);
    if (st != NULL && ho_state_read(db_path, st) == 0)
        log_error(TE(server_handoff_log_belongs_elsewhere), db_path, st->peer);
    free(st);
}

int handoff_redirect_main(const char *db_path, const char *listen, const noise_keypair *key, unsigned edge_id,
                          int hidden, volatile sig_atomic_t *stop)
{
    redirect r;
    ho_state *st = calloc(1, sizeof *st);
    tp_config tc;
    tp_endpoint *ep = NULL;
    tp_driver *drv = NULL;
    loop *l = NULL;
    udp_sock sock;
    char host[256];
    uint16_t port = 0;
    int rc = 1;
    memset(&r, 0, sizeof r);
    r.st = st;
    r.edge_id = edge_id;
    r.last = &r.first;
    memcpy(r.pub, key->pub, sizeof r.pub);
    if (st == NULL || ho_state_read(db_path, st) != 0 || st->state != HO_ST_MOVED)
        goto out;
    if (ho_places_parse(slice_cstr(st->peer), &r.there) != 0 || (l = loop_new()) == NULL)
        goto out;
    if (v2srv_split_listen(listen, host, sizeof host, &port) != 0 || udp_open(&sock, host, port, UDP_ANSWER_FROM) != 0) {
        log_error(TE(server_handoff_log_cannot_listen), listen);
        goto out;
    }
    tp_config_default(&tc);
    tc.static_key = *key;
    tc.accept_incoming = 1;
    tc.hidden = hidden;
    tc.max_conns = MAX_CONNS;
    tc.on_accept = on_accept;
    tc.on_event = on_event;
    tc.ud = &r;
    ep = tp_endpoint_new(&tc, now_us());
    crypto_wipe_mem(&tc.static_key, sizeof tc.static_key);
    drv = ep != NULL ? tp_driver_new(l, sock, ep) : NULL;
    if (drv == NULL) {
        udp_close(&sock);
        goto out;
    }
    log_info(TE(server_handoff_log_redirecting), st->peer);
    while (!*stop) {
        int stay = see_off(&r), wait, wd = svc_watchdog(loop_now_ms());
        tp_driver_flush(drv);
        wait = tp_driver_timeout_ms(drv);
        if (stay >= 0 && stay < wait)
            wait = stay;
        if (wd >= 0 && wd < wait)
            wait = wd;
        if (loop_run_once(l, wait) < 0)
            goto out;
        tp_driver_service(drv);
    }
    (void)tp_driver_goodbye(drv, 100);
    log_info(TE(server_handoff_log_redirected), r.told);
    rc = 0;
out:
    tp_driver_free(drv);
    if (ep != NULL)
        tp_endpoint_free(ep);
    while (r.first != NULL) {
        guest *q = r.first;
        r.first = q->next;
        free(q);
    }
    if (l != NULL)
        loop_free(l);
    free(st);
    return rc;
}
