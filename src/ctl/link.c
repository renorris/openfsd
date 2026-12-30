/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl: lifecycle, links (transport connections and in-process pairs),
 * event dispatch to the roles, small maps. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "crypto/crypto.h"
#include "ctl/edge.h"
#include "net/clock.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2/msg.h"

#define TICK_US 33333u
/* What a link between servers may send, in place of the limit for one client:
 * the positions of a crowded edge, and the voice of hundreds of talkers. */
#define LINK_BUDGET (16u << 20)

/* ---- maps ------------------------------------------------------------------------- */

static size_t mh(uint64_t k, size_t cap)
{
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    return (size_t)k & (cap - 1u);
}

static int map_grow(ctl_map *m)
{
    /* mostly tombstones: rehash in place */
    size_t ncap = m->cap == 0 ? 64u : m->n * 4u < m->cap ? m->cap : m->cap * 2u, i;
    uint64_t *nk = calloc(ncap, sizeof *nk);
    uint32_t *nv = calloc(ncap, sizeof *nv);
    if (nk == NULL || nv == NULL) {
        free(nk);
        free(nv);
        return -1;
    }
    for (i = 0; i < m->cap; i++) {
        if (m->k[i] > 1u) {
            size_t j = mh(m->k[i], ncap);
            while (nk[j] != 0)
                j = (j + 1u) & (ncap - 1u);
            nk[j] = m->k[i];
            nv[j] = m->v[i];
        }
    }
    free(m->k);
    free(m->v);
    m->k = nk;
    m->v = nv;
    m->cap = ncap;
    m->used = m->n;
    return 0;
}

/* Keys are stored + 2 (0 empty, 1 deleted). */
int ctl_map_put(ctl_map *m, uint64_t key, uint32_t v)
{
    uint64_t k = key + 2u;
    size_t i;
    if ((m->used + 1u) * 2u > m->cap && map_grow(m) != 0)
        return -1;
    i = mh(k, m->cap);
    while (m->k[i] != 0) {
        if (m->k[i] == k) {
            m->v[i] = v;
            return 0;
        }
        i = (i + 1u) & (m->cap - 1u);
    }
    m->k[i] = k;
    m->v[i] = v;
    m->n++;
    m->used++;
    return 0;
}

int ctl_map_get(const ctl_map *m, uint64_t key, uint32_t *v)
{
    uint64_t k = key + 2u;
    size_t i;
    if (m->cap == 0)
        return 0;
    i = mh(k, m->cap);
    while (m->k[i] != 0) {
        if (m->k[i] == k) {
            *v = m->v[i];
            return 1;
        }
        i = (i + 1u) & (m->cap - 1u);
    }
    return 0;
}

void ctl_map_del(ctl_map *m, uint64_t key)
{
    uint64_t k = key + 2u;
    size_t i;
    if (m->cap == 0)
        return;
    i = mh(k, m->cap);
    while (m->k[i] != 0) {
        if (m->k[i] == k) {
            m->k[i] = 1u;
            m->n--;
            return;
        }
        i = (i + 1u) & (m->cap - 1u);
    }
}

void ctl_map_free(ctl_map *m)
{
    free(m->k);
    free(m->v);
    memset(m, 0, sizeof *m);
}

/* ---- clocks ------------------------------------------------------------------------- */

uint64_t ctl_now_us(ctl *c)
{
    if (c->cfg.clock)
        return c->cfg.clock(c->cfg.clock_ud);
    return tp_driver_now();
}

long long ctl_unix_ms(ctl *c)
{
    if (c->cfg.unix_ms)
        return c->cfg.unix_ms(c->cfg.unix_ud);
    return clock_unix_s() * 1000;
}

void ctl_rand(ctl *c, void *out, size_t n)
{
    if (c->cfg.random)
        c->cfg.random(c->cfg.random_ud, out, n);
    else
        (void)crypto_random(out, n);
}

size_t ctl_token_keys(void *ud, uint8_t (*out)[32], size_t cap)
{
    ctl_keys *k = ud;
    size_t i;
    if (k == NULL)
        return 0;
    for (i = 0; i < k->n && i < cap; i++)
        memcpy(out[i], k->k[i], 32);
    return i;
}

/* ---- links -------------------------------------------------------------------------- */

static ctl_link *link_new(ctl *c, int kind)
{
    ctl_link *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->magic = V2SRV_FOREIGN_MAGIC;
    l->kind = kind;
    l->c = c;
    l->opened_us = ctl_now_us(c);
    buf_init(&l->inbox, 64u << 20);
    l->next = c->links;
    c->links = l;
    return l;
}

/* What we take: voice on links between edges and relays, accounts from the core. */
static uint32_t our_caps(const ctl *c)
{
    int voice = c->relay != NULL ? c->cfg.voice_out != NULL : c->edge != NULL && c->edge->voice != NULL;
    return (voice ? CTL_CAP_VOICE : 0u) | (c->edge != NULL && c->relay == NULL ? CTL_CAP_ACCOUNT : 0u);
}

ctl_link *link_open(ctl *c, const tp_peer *to, uint8_t lk, int role, void *user)
{
    ctl_link *l;
    uint8_t hello[CTL_HELLO_LEN];
    ctl_hello h;
    if (c->ep == NULL)
        return NULL;
    l = link_new(c, LK_TP);
    if (l == NULL)
        return NULL;
    h.role = c->relay ? CTL_ROLE_RELAY : CTL_ROLE_EDGE;
    h.link = lk;
    h.id = c->cfg.id;
    h.inc = c->inc;
    h.caps = our_caps(c);
    (void)ctl_hello_encode(&h, hello, sizeof hello);
    l->hello = h;
    l->opener = 1;
    l->role = role;
    l->user = user;
    memcpy(l->remote_key, to->pub, 32);
    l->conn = tp_endpoint_connect(c->ep, ctl_now_us(c), to, 1, hello, sizeof hello, NULL, 0, l);
    if (l->conn == NULL) {
        l->dead = 1;
        return NULL;
    }
    return l;
}

int link_send(ctl_link *l, const void *p, size_t n)
{
    if (l == NULL || l->dead || !l->up || n == 0 || n > CTL_MSG_MAX)
        return -1;
    if (l->kind == LK_LOCAL) {
        ctl_link *o = l->other;
        uint8_t h[4];
        if (o == NULL || o->dead)
            return -1;
        h[0] = (uint8_t)(n >> 24);
        h[1] = (uint8_t)(n >> 16);
        h[2] = (uint8_t)(n >> 8);
        h[3] = (uint8_t)n;
        buf_put(&o->inbox, h, 4);
        buf_put(&o->inbox, p, n);
        return o->inbox.err ? -1 : 0;
    }
    if (l->conn == NULL || tp_conn_send_message(l->conn, p, n) != 0) {
        log_warn(TE(server_ctl_log_link_full), (unsigned)l->hello.id);
        link_close(l, TE(server_ctl_log_closed_send_buffer));
        return -1;
    }
    return 0;
}

int link_send_buf(ctl_link *l, const buf *b)
{
    if (b->err)
        return -1;
    return link_send(l, b->p, b->len);
}

int link_dgram(ctl_link *l, uint8_t type, const void *p, size_t n)
{
    if (l == NULL || l->dead || !l->up || l->kind != LK_TP || l->conn == NULL)
        return -1;
    return tp_conn_queue_datagram(l->conn, type, p, n, 1, 0);
}

size_t link_pending(const ctl_link *l)
{
    if (l == NULL || l->kind != LK_TP || l->conn == NULL)
        return 0;
    return tp_conn_stream_pending(l->conn);
}

static void dispatch_down(ctl *c, ctl_link *l)
{
    switch (l->role) {
    case LR_CORE_EDGE:
        if (c->core)
            core_on_down(c->core, l);
        break;
    case LR_RELAY_IN:
        if (c->relay)
            relay_on_down(c->relay, l);
        break;
    default:
        if (c->edge)
            edge_on_down(c->edge, l);
        break;
    }
}

void link_close(ctl_link *l, const char *why)
{
    ctl *c;
    if (l == NULL || l->dead)
        return;
    c = l->c;
    l->dead = 1;
    l->up = 0;
    if (l->kind == LK_TP && l->conn != NULL) {
        tp_conn *conn = l->conn;
        l->conn = NULL;
        tp_conn_set_user(conn, NULL);
        tp_conn_close(conn, TP_CLOSE_APP, why ? why : TE(server_ctl_log_closed_unknown));
    }
    if (l->kind == LK_LOCAL && l->other != NULL && !l->other->dead) {
        ctl_link *o = l->other;
        o->dead = 1;
        o->up = 0;
        o->other = NULL;
        l->other = NULL;
        dispatch_down(c, o);
    }
    dispatch_down(c, l);
}

void link_local_pair(ctl *c, ctl_link **edge_side, ctl_link **core_side)
{
    ctl_link *a = link_new(c, LK_LOCAL), *b = link_new(c, LK_LOCAL);
    *edge_side = a;
    *core_side = b;
    if (a == NULL || b == NULL)
        return;
    a->other = b;
    b->other = a;
    a->up = b->up = 1;
    a->opener = 1;
    a->role = LR_EDGE_CORE;
    b->role = LR_CORE_EDGE;
    a->hello.role = b->hello.role = CTL_ROLE_EDGE;
    a->hello.link = b->hello.link = CTL_LINK_CORE;
    a->hello.id = b->hello.id = c->cfg.id;
    a->hello.inc = b->hello.inc = c->inc;
    memcpy(a->remote_key, c->cfg.key.pub, 32);
    memcpy(b->remote_key, c->cfg.key.pub, 32);
}

static void dispatch_msg(ctl *c, ctl_link *l, const uint8_t *p, size_t n)
{
    switch (l->role) {
    case LR_CORE_EDGE:
        if (c->core)
            core_on_msg(c->core, l, p, n);
        break;
    case LR_RELAY_IN:
        if (c->relay)
            relay_on_msg(c->relay, l, p, n);
        break;
    default:
        if (c->edge)
            edge_on_msg(c->edge, l, p, n);
        break;
    }
}

void link_service(ctl *c)
{
    ctl_link **pp, *l;
    int rounds;
    /* Local queues: a message may answer with another, so go round a few
     * times (each round drains what was queued before it). */
    for (rounds = 0; rounds < 4; rounds++) {
        int any = 0;
        for (l = c->links; l; l = l->next) {
            size_t off = 0;
            buf in;
            if (l->kind != LK_LOCAL || l->dead || l->inbox.len == 0)
                continue;
            any = 1;
            in = l->inbox;
            buf_init(&l->inbox, 64u << 20);
            while (off + 4u <= in.len && !l->dead) {
                const uint8_t *q = (const uint8_t *)in.p + off;
                size_t n = (size_t)q[0] << 24 | (size_t)q[1] << 16 | (size_t)q[2] << 8 | q[3];
                if (off + 4u + n > in.len)
                    break;
                dispatch_msg(c, l, q + 4, n);
                off += 4u + n;
            }
            buf_free(&in);
        }
        if (!any)
            break;
    }
    /* Free closed links. */
    pp = &c->links;
    while ((l = *pp) != NULL) {
        if (l->dead && !l->tp_held) {
            *pp = l->next;
            buf_free(&l->inbox);
            free(l);
        } else {
            pp = &l->next;
        }
    }
}

/* ---- transport events -------------------------------------------------------------- */

int ctl_tp_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                  void **user)
{
    ctl *c = ud;
    ctl_hello h;
    ctl_link *l;
    int r = -1;
    *reply_len = 0;
    if (ctl_hello_decode(info->payload, info->len, &h) != 0)
        return c->v2 ? -2 : -1;
    l = link_new(c, LK_TP);
    if (l == NULL)
        return -1;
    l->hello = h;
    memcpy(l->remote_key, info->remote_static, 32);
    if (h.link == CTL_LINK_CORE && c->core != NULL) {
        l->role = LR_CORE_EDGE;
        r = core_accept(c->core, l, &h);
    } else if (h.link == CTL_LINK_PEER && c->edge != NULL && !c->relay) {
        l->role = LR_PEER_IN;
        r = edge_accept(c->edge, l, &h);
    } else if (h.link == CTL_LINK_RELAY && c->relay != NULL) {
        l->role = LR_RELAY_IN;
        r = relay_accept(c->relay, l, &h);
    }
    if (r != 0) {
        l->dead = 1;
        return -1;
    }
    if (h.link != CTL_LINK_CORE && cap >= CTL_CAPS_LEN) {
        ctl_caps_encode(our_caps(c), reply);
        *reply_len = CTL_CAPS_LEN;
    }
    l->tp_held = 1;
    *user = l;
    return 0;
}

void ctl_tp_event(void *ud, const tp_event *ev)
{
    ctl *c = ud;
    ctl_link *l = ev->user;
    if (l == NULL || l->magic != V2SRV_FOREIGN_MAGIC)
        return;
    if (c == NULL)
        c = l->c;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        l->tp_held = 0;
        if (l->dead) {
            /* Closed while its handshake was under way: the connection
             * goes too, and no longer points at the link. */
            tp_conn_set_user(ev->conn, NULL);
            tp_conn_close(ev->conn, TP_CLOSE_APP, TE(server_ctl_log_closed_unknown));
            break;
        }
        l->conn = ev->conn;
        l->up = 1;
        if (l->role != LR_CORE_EDGE && l->role != LR_EDGE_CORE) {
            uint32_t theirs = l->opener ? ctl_caps_decode(ev->data, ev->len) : l->hello.caps;
            tp_conn_set_budget(l->conn, LINK_BUDGET);
            l->voice = tp_conn_set_caps(l->conn, our_caps(c) & CTL_CAP_VOICE ? V2_CAP_VOICE : 0u,
                                        theirs & CTL_CAP_VOICE ? V2_CAP_VOICE : 0u);
        }
        if (l->role == LR_CORE_EDGE) {
            /* the core speaks when the edge registers */
        } else if (l->role != LR_RELAY_IN && c->edge) {
            edge_on_up(c->edge, l);
        }
        break;
    case TP_EV_MESSAGE:
        if (!l->dead)
            dispatch_msg(c, l, ev->data, ev->len);
        break;
    case TP_EV_DATAGRAM:
        if (l->dead)
            break;
        if (l->role == LR_RELAY_IN) {
            if (c->relay)
                relay_on_dgram(c->relay, l, ev->dgram_type, ev->data, ev->len);
        } else if (c->edge && l->role != LR_CORE_EDGE) {
            edge_on_dgram(c->edge, l, ev->dgram_type, ev->data, ev->len);
        }
        break;
    case TP_EV_FAILOVER:
        /* One server per link: silence means the far end is gone; the
         * role opens a new link when it wants one. */
        link_close(l, TE(server_ctl_log_closed_silent));
        break;
    case TP_EV_CLOSED:
        l->tp_held = 0;
        l->conn = NULL;
        if (!l->dead) {
            l->dead = 1;
            l->up = 0;
            dispatch_down(c, l);
        }
        break;
    default:
        break;
    }
}

/* ---- lifecycle ---------------------------------------------------------------------- */

void ctl_config_defaults(ctl_config *c)
{
    memset(c, 0, sizeof *c);
    c->id = 1;
    c->region = "";
    c->relay_policy = CTL_RELAY_AUTO;
    c->margin_nm = 30;
    c->lease_ms = 3000;
    c->orphan_ms = 120000;
}

ctl *ctl_new(const ctl_config *cfg)
{
    ctl *c = calloc(1, sizeof *c);
    size_t n;
    if (c == NULL)
        return NULL;
    c->cfg = *cfg;
    n = cfg->region ? strlen(cfg->region) : 0;
    if (n > CTL_REGION_MAX)
        n = CTL_REGION_MAX;
    memcpy(c->region, cfg->region ? cfg->region : "", n);
    c->region[n] = '\0';
    c->cfg.region = c->region;
    n = cfg->public_host ? strlen(cfg->public_host) : 0;
    if (n >= sizeof c->public_host)
        n = sizeof c->public_host - 1u;
    memcpy(c->public_host, cfg->public_host ? cfg->public_host : "", n);
    c->public_host[n] = '\0';
    c->cfg.public_host = c->public_host;
    c->cfg.core_links = NULL; /* copied by the core */
    if (c->cfg.keys == NULL)
        c->cfg.keys = &c->own_keys;
    ctl_rand(c, &c->inc, sizeof c->inc);
    if (c->inc == 0)
        c->inc = 1;
    buf_init(&c->mb, CTL_MSG_MAX + 256u);
    buf_init(&c->mb2, CTL_MSG_MAX + 256u);
    c->cfg.core_links = cfg->core_links;
    if (cfg->core && (c->core = core_new(c)) == NULL) {
        ctl_free(c);
        return NULL;
    }
    if ((cfg->edge || cfg->relay) && (c->edge = edge_new(c)) == NULL) {
        ctl_free(c);
        return NULL;
    }
    if (cfg->relay && (c->relay = relay_new(c)) == NULL) {
        ctl_free(c);
        return NULL;
    }
    return c;
}

void ctl_stop(ctl *c)
{
    ctl_link *l;
    if (c == NULL)
        return;
    for (l = c->links; l; l = l->next) {
        if (l->kind == LK_TP && l->conn != NULL) {
            tp_conn *conn = l->conn;
            l->conn = NULL;
            tp_conn_set_user(conn, NULL);
            tp_conn_close(conn, TP_CLOSE_APP, TE(server_ctl_log_closed_stopping));
        }
        l->dead = 1;
        l->up = 0;
    }
    if (c->edge)
        edge_stop(c->edge);
    c->v2 = NULL;
    c->ep = NULL;
}

void ctl_free(ctl *c)
{
    ctl_link *l, *next;
    if (c == NULL)
        return;
    /* Quietly: no callbacks into roles that are going away. */
    for (l = c->links; l; l = l->next) {
        if (l->kind == LK_TP && l->conn != NULL) {
            tp_conn *conn = l->conn;
            l->conn = NULL;
            tp_conn_set_user(conn, NULL);
            tp_conn_close(conn, TP_CLOSE_APP, TE(server_ctl_log_closed_stopping));
        }
        l->dead = 1;
    }
    edge_free(c->edge);
    core_free(c->core);
    relay_free(c->relay);
    for (l = c->links; l; l = next) {
        next = l->next;
        buf_free(&l->inbox);
        free(l);
    }
    buf_free(&c->mb);
    buf_free(&c->mb2);
    crypto_wipe_mem(&c->cfg.key, sizeof c->cfg.key);
    free(c);
}

static void hook_event(void *ud, const tp_event *ev) { ctl_tp_event(ud, ev); }

static int hook_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                       void **user)
{
    return ctl_tp_accept(ud, info, reply, cap, reply_len, user);
}

static void run_tick(ctl *c)
{
    uint64_t now = ctl_now_us(c);
    c->now_us = now;
    link_service(c);
    if (c->core)
        core_tick(c->core, now);
    if (c->edge)
        edge_tick(c->edge, now);
    link_service(c);
}

static void hook_tick(void *ud) { run_tick(ud); }
static int hook_busy(void *ud)
{
    ctl *c = ud;
    return (c->core && core_busy(c->core)) || (c->edge && edge_busy(c->edge));
}
static void hook_pass(void *ud)
{
    ctl *c = ud;
    if (c->edge)
        edge_pass(c->edge);
}

static void hook_each(void *ud, v2srv_each_fn fn, void *ctx)
{
    ctl *c = ud;
    if (c->core)
        core_each_remote(c->core, c->edge ? edge_id(c->edge) : 0, fn, ctx);
}

static void hook_account(void *ud, const v2srv_account *a) { core_account(((ctl *)ud)->core, a); }

static int hook_core_kick(void *ud, uint64_t id, const char *reason)
{
    return core_kick(((ctl *)ud)->core, id, reason);
}

void ctl_v2srv_config(ctl *c, v2srv_config *vc)
{
    vc->hooks.ud = c;
    vc->hooks.accept = hook_accept;
    vc->hooks.event = hook_event;
    vc->hooks.tick = hook_tick;
    vc->hooks.busy = hook_busy;
    vc->hooks.pass = hook_pass;
    vc->net_epoch = 1; /* clients on different edges share network time (P2P, failover) */
    if (c->core) {
        vc->hooks.each = hook_each;
        vc->hooks.account = hook_account;
    }
    if (c->edge)
        edge_hooks(c->edge, vc, c->core == NULL);
    if (c->core && !c->edge) {
        vc->no_clients = 1;
        vc->hooks.kick = hook_core_kick;
    }
    if (c->core && vc->token_keys == NULL) {
        /* Sign resume tokens with the keys the core hands its edges, so
         * they verify on every edge. */
        vc->token_keys = core_token_keys;
        vc->token_keys_ud = c;
    }
}

int ctl_attach(ctl *c, v2srv *v)
{
    c->v2 = v;
    c->ep = v2srv_endpoint(v);
    if (c->edge)
        edge_attach(c->edge, v);
    return 0;
}

int ctl_attach_endpoint(ctl *c, tp_endpoint *ep)
{
    c->ep = ep;
    if (c->edge)
        edge_attach(c->edge, NULL);
    return 0;
}

uint64_t ctl_poll(ctl *c, uint64_t now_us)
{
    if (now_us >= c->next_tick_us) {
        run_tick(c);
        c->next_tick_us = now_us + TICK_US;
    }
    return c->next_tick_us;
}

void ctl_drain(ctl *c)
{
    if (c->edge)
        edge_drain(c->edge);
}

size_t ctl_to_move(ctl *c) { return c->edge ? edge_to_move(c->edge) : 0; }

void ctl_get_stats(ctl *c, ctl_stats *st)
{
    memset(st, 0, sizeof *st);
    if (c->edge)
        edge_stats(c->edge, st);
    if (c->core)
        core_stats(c->core, st);
    if (c->relay)
        relay_stats(c->relay, st);
}

static const char *role_name(const ctl *c)
{
    if (c->relay)
        return "relay";
    if (c->core && c->edge)
        return "all-in-one";
    if (c->core)
        return "core";
    return "edge";
}

int ctl_ready(ctl *c, char *why, size_t cap)
{
    const char *r = NULL;
    if (c->edge && !c->core && !edge_registered(c->edge))
        r = TE(server_ctl_log_not_ready_edge);
    else if (c->relay) {
        ctl_stats st;
        ctl_get_stats(c, &st);
        if (!st.registered)
            r = TE(server_ctl_log_not_ready_relay);
    }
    if (r == NULL)
        return 1;
    if (cap) {
        size_t n = strlen(r) < cap - 1u ? strlen(r) : cap - 1u;
        memcpy(why, r, n);
        why[n] = '\0';
    }
    return 0;
}

static void put_num(buf *b, unsigned long long v)
{
    char t[24];
    size_t n = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        buf_putc(b, t[--n]);
}

void ctl_ready_json(ctl *c, buf *out)
{
    ctl_stats st;
    ctl_get_stats(c, &st);
    buf_puts(out, "{\"role\":\"");
    buf_puts(out, role_name(c));
    buf_puts(out, "\",\"id\":");
    put_num(out, c->cfg.id);
    if (c->edge && !c->core) {
        buf_puts(out, ",\"registered\":");
        buf_puts(out, st.registered ? "true" : "false");
    }
    if (c->edge) {
        buf_puts(out, ",\"peers\":");
        put_num(out, st.peers);
        buf_puts(out, ",\"peers_up\":");
        put_num(out, st.peers_up);
    }
    if (c->core) {
        buf_puts(out, ",\"edges\":");
        put_num(out, st.edges_alive);
        buf_puts(out, ",\"sessions\":");
        put_num(out, st.sessions);
    }
    buf_putc(out, '}');
}

void ctl_metrics(ctl *c, buf *out)
{
    if (c->edge)
        edge_metrics(c->edge, out);
    if (c->core)
        core_metrics(c->core, out);
    if (c->relay) {
        ctl_stats st;
        ctl_get_stats(c, &st);
        buf_puts(out, "# TYPE openfsd_relay_forwarded_total counter\nopenfsd_relay_forwarded_total{kind=\"message\"} ");
        put_num(out, st.relayed_msgs);
        buf_puts(out, "\nopenfsd_relay_forwarded_total{kind=\"datagram\"} ");
        put_num(out, st.relayed_dgrams);
        buf_puts(out, "\n# TYPE openfsd_relay_dropped_total counter\nopenfsd_relay_dropped_total ");
        put_num(out, st.relay_drops);
        buf_puts(out, "\n# TYPE openfsd_relay_voice_total counter\nopenfsd_relay_voice_total{result=\"forwarded\"} ");
        put_num(out, st.relayed_voice);
        buf_puts(out, "\nopenfsd_relay_voice_total{result=\"dropped\"} ");
        put_num(out, st.relay_voice_drops);
        buf_putc(out, '\n');
    }
}

void ctl_canary_report(ctl *c, const char *path, int ok, unsigned latency_ms)
{
    if (c->core)
        core_canary(c->core, path, ok, latency_ms);
}

void ctl_dump(ctl *c)
{
    if (c->edge && !c->relay)
        plane_dump(c->edge);
}
