/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A cluster group node: thread, transport, Raft node, replicated store and
 * the group services. See group.h and docs/clustering.md. */
#include "cluster/group.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cluster/raft_node.h"
#include "cluster/raft_store.h"
#include "core/compat.h"
#include "core/json.h"
#include "core/log.h"
#include "core/metrics.h"
#include "core/text.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "net/fs.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/udp.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/server.h"
#include "transport/driver.h"

#define TICK_MS 25u
#define MAINT_MS 500u
#define DIR_PUSH_MS 5000u
#define FWD_RESEND_MS 2000u
#define STREAM_MAX ((size_t)24 << 20)
#define FWD_BIT ((uint64_t)1 << 63)

enum { SRC_CONFIG = 1, SRC_DIR = 2, SRC_PUSH = 4 };
enum { RQ_WRITE = 1, RQ_READ, RQ_CALL };

typedef struct {
    uint64_t id;
    int role;
    char addr[RSM_ADDR_MAX];
    tp_addr ta;
    uint8_t pub[32];
    int src;
    tp_conn *out, *in;
    uint64_t out_rx, in_rx; /* transport clock (us) of the last message */
    int compat, compat_min; /* from its hello (0: not heard since this node started) */
    char version[CNET_VERSION_MAX + 1];
} peer;

typedef struct conn_st {
    group *g;
    uint64_t peer;  /* 0 for admin connections */
    int out, admin;
    tp_conn *c;
    cnet_rx rx;
    struct conn_st *next; /* list of live connections */
} conn_st;

typedef struct req req;
typedef void (*req_cb)(group *g, req *r);

struct req {
    int kind;
    uint64_t id;
    buf op;
    buf res;
    int status, done, waiter, inflight, keep_id;
    uint64_t deadline, next_try, sent_at, fwd_to;
    int (*call)(group *g, void *arg);
    void *call_arg;
    req_cb cb;      /* group thread completion (internal requests) */
    conn_st *conn;  /* admin request it answers */
    uint64_t rid;   /* admin request id */
    uint64_t arg;
    long long arg2;
    req *next;
};

typedef struct {
    uint64_t cookie, peer, rid;
} fwd;

struct group {
    group_config cfg;
    cnet_peer cpeers[GROUP_MAX_PEERS];
    char cluster_id[CNET_CLUSTER_ID_MAX + 1];
    char dir[512], raft_prefix[600], db_path[600];
    int role;

    thread_t th;
    int thread_started;
    mutex_t mu;
    cond_t cv;
    int stopping, stopped; /* under mu */
    sock_t wake[2];
    req *inq;              /* under mu */

    /* group thread */
    loop *l;
    udp_sock us;
    tp_endpoint *ep;
    tp_driver *drv;
    raft_node *node;
    rfs_stdio_ctx fsc;
    rsm *rs;
    store *rstore;
    peer peers[GROUP_MAX_PEERS];
    size_t n_peers;
    rsm_member pushed[RSM_MAX_MEMBERS];
    size_t n_pushed;
    req *pend;
    fwd *fwds;
    size_t n_fwds, cap_fwds;
    uint64_t next_id, next_seq, next_fwd;
    conn_st *conns;
    uint64_t meta_seen;
    uint64_t conf_seen; /* the Raft configuration refresh_peers() last went by */
    uint64_t last_leader, last_term;
    long long leader_since, leaderless_since;
    long long last_push;
    int maint_busy;
    int failed;
    int level_target;          /* the level every member supports (0: one unknown) */
    long long level_since;     /* when level_target was first seen above the group's level (0: not) */

    /* published state (under mu) */
    group_status snap;
    long long snap_lease_until;
    uint64_t chunks_sent, elections, leader_changes, term_changes;
    uint64_t writes_ok, writes_failed, writes_retried, forwards_served, reads_ok, reads_failed;
};

store *repl_store_new(group *g); /* replstore.c */
void repl_store_free(store *s);

static long long now_ms(void) { return loop_now_ms(); }

/* ------------------------------------------------------------------ */
/* configuration                                                       */

void group_config_defaults(group_config *c)
{
    memset(c, 0, sizeof *c);
    c->heartbeat_ms = 250;
    c->election_ms = 1000;
    c->spare_after_ms = 5u * 60u * 1000u;
    c->write_timeout_ms = 8000;
    c->read_timeout_ms = 5000;
    c->snapshot_every = 1024;
    c->compat = OPENFSD_COMPAT;
    c->compat_min = OPENFSD_COMPAT_MIN;
    c->level_after_ms = 10 * 60 * 1000;
}

static const cnet_peer *cfg_peer(const group *g, uint64_t id)
{
    size_t i;
    for (i = 0; i < g->cfg.n_peers; i++)
        if (g->cpeers[i].id == id)
            return &g->cpeers[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* peers and connections (group thread)                                */

static peer *peer_find(group *g, uint64_t id)
{
    size_t i;
    for (i = 0; i < g->n_peers; i++)
        if (g->peers[i].id == id)
            return &g->peers[i];
    return NULL;
}

static void conn_forget(group *g, tp_conn *c)
{
    size_t i;
    for (i = 0; i < g->n_peers; i++) {
        if (g->peers[i].out == c)
            g->peers[i].out = NULL;
        if (g->peers[i].in == c)
            g->peers[i].in = NULL;
    }
}

static void peer_close(group *g, peer *p)
{
    if (p->out)
        tp_conn_close(p->out, TP_CLOSE_NORMAL, TE(server_cluster_log_closed_peer_changed));
    if (p->in)
        tp_conn_close(p->in, TP_CLOSE_NORMAL, TE(server_cluster_log_closed_peer_changed));
    (void)g;
    p->out = p->in = NULL;
}

/* The hello that opens a connection carries no release (`full` 0): a
 * member of a release before levels refuses a longer one. The accepting
 * side's answer carries it (`full` 1): those releases ignore an answer. Every
 * member connects to every other, so each learns all the others' releases
 * from the answers to its own connections. */
static void hello_for(const group *g, int kind, int full, uint8_t *out, size_t cap, size_t *n)
{
    cnet_hello h;
    memset(&h, 0, sizeof h);
    h.kind = kind;
    h.node_id = g->cfg.node_id;
    memcpy(h.cluster, g->cluster_id, strlen(g->cluster_id) + 1);
    if (full) {
        h.compat = g->cfg.compat;
        h.compat_min = g->cfg.compat_min;
        snprintf(h.version, sizeof h.version, "%.*s", (int)CNET_VERSION_MAX, OPENFSD_VERSION);
    }
    *n = cnet_hello_encode(&h, out, cap);
}

/* What a peer's hello said about its release. A hello without levels is
 * from a release before them: level 1. */
static void peer_heard(peer *p, const cnet_hello *h)
{
    p->compat = h->compat > 0 ? h->compat : 1;
    p->compat_min = h->compat_min > 0 ? h->compat_min : 1;
    memcpy(p->version, h->version, sizeof p->version);
}

static void peer_connect(group *g, peer *p)
{
    tp_peer tp;
    uint8_t hello[128];
    size_t hn;
    conn_st *cs;
    if (p->out || p->id == g->cfg.node_id)
        return;
    cs = calloc(1, sizeof *cs);
    if (cs == NULL)
        return;
    cs->g = g;
    cs->peer = p->id;
    cs->out = 1;
    cnet_rx_init(&cs->rx);
    tp.addr = p->ta;
    memcpy(tp.pub, p->pub, 32);
    hello_for(g, CNET_HELLO_PEER, 0, hello, sizeof hello, &hn);
    cs->c = tp_endpoint_connect(g->ep, tp_driver_now(), &tp, 1, hello, hn, NULL, 0, cs);
    if (cs->c == NULL) {
        cnet_rx_free(&cs->rx);
        free(cs);
        return;
    }
    cs->next = g->conns;
    g->conns = cs;
    p->out = cs->c;
}

/* Upsert a peer from a source; returns it. */
static peer *peer_set(group *g, uint64_t id, int role, const char *addr, const uint8_t pub[32], int src)
{
    peer *p = peer_find(g, id);
    char host[CNET_HOST_MAX + 1];
    uint16_t port;
    tp_addr ta;
    if (cnet_parse_hostport(addr, strlen(addr), host, sizeof host, &port) != 0 || cnet_addr(host, port, &ta) != 0)
        return NULL;
    if (p == NULL) {
        if (g->n_peers == GROUP_MAX_PEERS)
            return NULL;
        p = &g->peers[g->n_peers++];
        memset(p, 0, sizeof *p);
        p->id = id;
    } else if (memcmp(p->pub, pub, 32) != 0 || !tp_addr_eq(&p->ta, &ta)) {
        peer_close(g, p);
    }
    p->role = role;
    snprintf(p->addr, sizeof p->addr, "%s", addr);
    p->ta = ta;
    memcpy(p->pub, pub, 32);
    p->src |= src;
    return p;
}

/* Rebuild the peer table from the config, the directory and pushes. The
 * directory wins over a push, which wins over the config. */
static void refresh_peers(group *g)
{
    rsm_member *dir = calloc(RSM_MAX_MEMBERS, sizeof *dir);
    size_t nd = 0, i, k;
    raft_status st;
    if (dir == NULL)
        return;
    memset(&st, 0, sizeof st);
    if (g->node)
        raft_status_get(raft_node_core(g->node), &st);
    g->conf_seen = st.conf_index;
    if (g->rs)
        nd = rsm_members(g->rs, dir, RSM_MAX_MEMBERS);
    for (i = 0; i < g->n_peers; i++)
        g->peers[i].src = 0;
    for (i = 0; i < g->cfg.n_peers; i++) {
        char a[RSM_ADDR_MAX];
        const cnet_peer *c = &g->cpeers[i];
        cnet_format_hostport(c->host, c->port, a, sizeof a);
        (void)peer_set(g, c->id, c->role, a, c->pub, SRC_CONFIG);
    }
    for (i = 0; i < g->n_pushed; i++)
        (void)peer_set(g, g->pushed[i].id, g->pushed[i].role, g->pushed[i].addr, g->pushed[i].pub, SRC_PUSH);
    for (i = 0; i < nd; i++)
        (void)peer_set(g, dir[i].id, dir[i].role, dir[i].addr, dir[i].pub, SRC_DIR);
    /* Drop peers no source names any more (removed members). A member in
     * the directory but not in the config is kept, and so is one that a
     * newer directory removed only once the directory is non-empty. One
     * that left the directory but is still in the Raft configuration is
     * kept too: its vote counts until reconcile() has removed it there,
     * and in a group of two nothing can be decided without it. */
    for (i = 0, k = 0; i < g->n_peers; i++) {
        peer *p = &g->peers[i];
        int keep = p->src != 0;
        if (nd > 0 && !(p->src & SRC_DIR) && p->id != g->cfg.node_id)
            keep = raft_conf_find(&st.conf, p->id) >= 0;
        if (!keep) {
            peer_close(g, p);
            continue;
        }
        if (k != i)
            g->peers[k] = *p;
        k++;
    }
    g->n_peers = k;
    for (i = 0; i < g->n_peers; i++) {
        peer *p = &g->peers[i];
        if (p->id == g->cfg.node_id)
            g->role = p->role;
        else
            peer_connect(g, p);
    }
    free(dir);
}

static tp_conn *best_conn(group *g, peer *p)
{
    int oe = p->out && tp_conn_established(p->out), ie = p->in && tp_conn_established(p->in);
    (void)g;
    if (oe && ie)
        return p->out_rx >= p->in_rx ? p->out : p->in;
    return oe ? p->out : ie ? p->in : NULL;
}

static size_t room(tp_conn *c)
{
    size_t pend = tp_conn_stream_pending(c);
    return pend >= STREAM_MAX ? 0 : STREAM_MAX - pend;
}

static int send_peer(group *g, uint64_t id, int kind, const void *p, size_t n)
{
    peer *pr = peer_find(g, id);
    tp_conn *c = pr ? best_conn(g, pr) : NULL;
    if (c == NULL)
        return -1;
    return cnet_send(c, kind, p, n, room(c));
}

/* ------------------------------------------------------------------ */
/* requests                                                            */

static req *req_new(int kind)
{
    req *r = calloc(1, sizeof *r);
    if (r == NULL)
        return NULL;
    r->kind = kind;
    buf_init(&r->op, RAFT_MAX_ENTRY);
    buf_init(&r->res, RAFT_MAX_ENTRY);
    return r;
}

static void req_free(req *r)
{
    if (r == NULL)
        return;
    buf_free(&r->op);
    buf_free(&r->res);
    free(r);
}

/* Unlink r from the pending list and finish it. The last touch for a
 * waited-on request: its thread frees it once done is set. */
static void complete(group *g, req *r, int status)
{
    req **pp;
    for (pp = &g->pend; *pp; pp = &(*pp)->next)
        if (*pp == r) {
            *pp = r->next;
            break;
        }
    r->next = NULL;
    r->status = status;
    mutex_lock(&g->mu);
    if (r->kind == RQ_WRITE) {
        if (status == 0)
            g->writes_ok++;
        else
            g->writes_failed++;
    } else if (r->kind == RQ_READ) {
        if (status == 0)
            g->reads_ok++;
        else
            g->reads_failed++;
    }
    mutex_unlock(&g->mu);
    if (r->waiter) {
        mutex_lock(&g->mu);
        r->done = 1;
        cond_broadcast(&g->cv);
        mutex_unlock(&g->mu);
        return;
    }
    r->done = 1;
    if (r->cb)
        r->cb(g, r);
    req_free(r);
}

static req *find_req(group *g, uint64_t id)
{
    req *r;
    for (r = g->pend; r; r = r->next)
        if (r->id == id && !r->done)
            return r;
    return NULL;
}

static void enqueue_local(group *g, req *r)
{
    long long now = now_ms();
    r->id = ++g->next_id;
    if (r->kind == RQ_WRITE && !r->keep_id)
        rsm_op_set_id(&r->op, g->cfg.node_id, ++g->next_seq);
    if (r->deadline == 0)
        r->deadline = (uint64_t)now + (r->kind == RQ_READ ? g->cfg.read_timeout_ms : g->cfg.write_timeout_ms);
    r->next_try = (uint64_t)now;
    r->next = g->pend;
    g->pend = r;
}

static void wake(group *g)
{
    char b = 1;
    (void)sock_send(g->wake[1], &b, 1);
}

/* From any thread but the group's: hand r over and wait for it. */
static int submit_wait(group *g, req *r)
{
    int st;
    r->waiter = 1;
    mutex_lock(&g->mu);
    if (g->stopping) {
        mutex_unlock(&g->mu);
        return -1;
    }
    r->next = g->inq;
    g->inq = r;
    mutex_unlock(&g->mu);
    wake(g);
    mutex_lock(&g->mu);
    while (!r->done)
        cond_wait(&g->cv, &g->mu);
    st = r->status;
    mutex_unlock(&g->mu);
    return st;
}

static void take_inq(group *g)
{
    req *list, *next;
    mutex_lock(&g->mu);
    list = g->inq;
    g->inq = NULL;
    mutex_unlock(&g->mu);
    for (; list; list = next) {
        next = list->next;
        enqueue_local(g, list);
    }
}

/* ------------------------------------------------------------------ */
/* raft node callbacks (group thread)                                  */

static void reply_fwd(group *g, uint64_t peer_id, uint64_t rid, int status, const unsigned char *res, size_t n)
{
    buf b;
    buf_init(&b, RAFT_MAX_ENTRY + 64);
    rsm_put_u64(&b, rid);
    rsm_put_i64(&b, status);
    if (n)
        buf_put(&b, res, n);
    if (!b.err)
        (void)send_peer(g, peer_id, CNET_FWD_RESP, b.p, b.len);
    buf_free(&b);
}

static void cb_send(void *ctx, raft_id to, const unsigned char *p, size_t n)
{
    group *g = ctx;
    if (n > 1 && p[1] == RAFT_MSG_SNAPSHOT) {
        mutex_lock(&g->mu);
        g->chunks_sent++;
        mutex_unlock(&g->mu);
    }
    (void)send_peer(g, to, CNET_RAFT, p, n);
}

static void retry_soon(group *g, req *r, unsigned ms)
{
    r->inflight = 0;
    r->next_try = (uint64_t)now_ms() + ms;
    mutex_lock(&g->mu);
    g->writes_retried++;
    mutex_unlock(&g->mu);
}

static void cb_proposal(void *ctx, uint64_t cookie, int status, const unsigned char *res, size_t n)
{
    group *g = ctx;
    req *r;
    if (cookie & FWD_BIT) {
        size_t i;
        for (i = 0; i < g->n_fwds; i++) {
            if (g->fwds[i].cookie != cookie)
                continue;
            reply_fwd(g, g->fwds[i].peer, g->fwds[i].rid, status == RAFT_OK ? 0 : GROUP_ENOTLEADER, res,
                      status == RAFT_OK ? n : 0);
            g->fwds[i] = g->fwds[--g->n_fwds];
            break;
        }
        return;
    }
    r = find_req(g, cookie);
    if (r == NULL || r->inflight != 1)
        return;
    if (status == RAFT_OK) {
        buf_reset(&r->res);
        buf_put(&r->res, res, n);
        complete(g, r, 0);
    } else {
        /* Lost or unknown: propose again; the state machine applies a
         * retried write once. */
        retry_soon(g, r, 20);
    }
}

static void cb_read(void *ctx, uint64_t cookie, int status)
{
    group *g = ctx;
    req *r = find_req(g, cookie);
    if (r == NULL || r->inflight != 1)
        return;
    if (status == RAFT_OK)
        complete(g, r, 0);
    else
        retry_soon(g, r, 20);
}

/* ------------------------------------------------------------------ */
/* message handling                                                    */

static void handle_fwd_req(group *g, uint64_t from, const unsigned char *p, size_t n)
{
    rsm_rd r;
    uint64_t rid, cookie;
    raft_status st;
    int rc;
    rsm_rd_init(&r, p, n);
    rid = rsm_get_u64(&r);
    if (r.err || g->node == NULL)
        return;
    raft_status_get(raft_node_core(g->node), &st);
    if (st.role != RAFT_LEADER || g->rs == NULL) {
        reply_fwd(g, from, rid, GROUP_ENOTLEADER, NULL, 0);
        return;
    }
    if (g->n_fwds == g->cap_fwds) {
        size_t nc = g->cap_fwds ? g->cap_fwds * 2 : 64;
        fwd *nf = nc <= 65536 ? realloc(g->fwds, nc * sizeof *nf) : NULL;
        if (nf == NULL) {
            reply_fwd(g, from, rid, GROUP_EBUSY, NULL, 0);
            return;
        }
        g->fwds = nf;
        g->cap_fwds = nc;
    }
    cookie = FWD_BIT | ++g->next_fwd;
    g->fwds[g->n_fwds].cookie = cookie;
    g->fwds[g->n_fwds].peer = from;
    g->fwds[g->n_fwds].rid = rid;
    g->n_fwds++;
    mutex_lock(&g->mu);
    g->forwards_served++;
    mutex_unlock(&g->mu);
    rc = raft_node_propose(g->node, p + 8, n - 8, cookie, (uint64_t)now_ms());
    if (rc != RAFT_OK) {
        size_t i;
        for (i = 0; i < g->n_fwds; i++)
            if (g->fwds[i].cookie == cookie) {
                g->fwds[i] = g->fwds[--g->n_fwds];
                reply_fwd(g, from, rid, GROUP_ENOTLEADER, NULL, 0);
                break;
            }
    }
}

static void handle_fwd_resp(group *g, const unsigned char *p, size_t n)
{
    rsm_rd r;
    uint64_t rid;
    long long status;
    req *q;
    rsm_rd_init(&r, p, n);
    rid = rsm_get_u64(&r);
    status = rsm_get_i64(&r);
    if (r.err)
        return;
    q = find_req(g, rid);
    if (q == NULL || q->inflight != 2)
        return;
    if (status == 0) {
        buf_reset(&q->res);
        buf_put(&q->res, p + 16, n - 16);
        complete(g, q, 0);
    } else {
        retry_soon(g, q, 30);
    }
}

static void handle_dir(group *g, const unsigned char *p, size_t n)
{
    rsm_rd r;
    uint32_t cnt, i;
    rsm_member *xs;
    if (g->rs) /* full members have the directory itself */
        return;
    xs = calloc(RSM_MAX_MEMBERS, sizeof *xs);
    if (xs == NULL)
        return;
    rsm_rd_init(&r, p, n);
    cnt = rsm_get_u32(&r);
    if (cnt > RSM_MAX_MEMBERS) {
        free(xs);
        return;
    }
    for (i = 0; i < cnt; i++) {
        xs[i].id = rsm_get_u64(&r);
        xs[i].role = (uint8_t)rsm_get_u8(&r);
        rsm_get_str(&r, xs[i].addr, sizeof xs[i].addr);
        rsm_get_raw(&r, xs[i].pub, 32);
    }
    if (!r.err && (cnt != g->n_pushed || memcmp(xs, g->pushed, cnt * sizeof *xs) != 0)) {
        memcpy(g->pushed, xs, cnt * sizeof *xs);
        g->n_pushed = cnt;
        refresh_peers(g);
    }
    free(xs);
}

static void handle_admin(group *g, conn_st *cs, const unsigned char *p, size_t n);

static void on_message(group *g, conn_st *cs, int kind, const unsigned char *p, size_t n)
{
    if (cs->admin) {
        if (kind == CNET_ADMIN_REQ)
            handle_admin(g, cs, p, n);
        return;
    }
    switch (kind) {
    case CNET_RAFT:
        if (g->node)
            (void)raft_node_receive(g->node, p, n, (uint64_t)now_ms());
        break;
    case CNET_FWD_REQ:
        handle_fwd_req(g, cs->peer, p, n);
        break;
    case CNET_FWD_RESP:
        handle_fwd_resp(g, p, n);
        break;
    case CNET_DIR:
        handle_dir(g, p, n);
        break;
    default:
        break;
    }
}

static int key_allowed_admin(group *g, const uint8_t *k)
{
    size_t i;
    for (i = 0; i < g->n_peers; i++)
        if (crypto_ct_equal(g->peers[i].pub, k, 32))
            return 1;
    for (i = 0; i < g->cfg.n_admin_keys; i++)
        if (crypto_ct_equal(g->cfg.admin_keys[i], k, 32))
            return 1;
    return 0;
}

static int on_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                     void **user)
{
    group *g = ud;
    cnet_hello h;
    conn_st *cs;
    *reply_len = 0;
    if (cnet_hello_decode(info->payload, info->len, &h) != 0 || strcmp(h.cluster, g->cluster_id) != 0)
        return -1;
    if (h.kind == CNET_HELLO_PEER) {
        peer *p = peer_find(g, h.node_id);
        if (p == NULL || h.node_id == g->cfg.node_id || !crypto_ct_equal(p->pub, info->remote_static, 32))
            return -1;
        if (h.compat > 0)
            peer_heard(p, &h); /* a later release may say it here already */
        /* Answer with ours, release and levels included. */
        hello_for(g, CNET_HELLO_PEER, 1, reply, cap, reply_len);
    } else if (!key_allowed_admin(g, info->remote_static)) {
        return -1;
    }
    cs = calloc(1, sizeof *cs);
    if (cs == NULL)
        return -1;
    cs->g = g;
    cs->peer = h.kind == CNET_HELLO_PEER ? h.node_id : 0;
    cs->admin = h.kind == CNET_HELLO_ADMIN;
    cnet_rx_init(&cs->rx);
    cs->next = g->conns;
    g->conns = cs;
    *user = cs;
    return 0;
}

static void conn_free(group *g, conn_st *cs)
{
    conn_st **pp;
    req *r;
    for (pp = &g->conns; *pp; pp = &(*pp)->next)
        if (*pp == cs) {
            *pp = cs->next;
            break;
        }
    for (r = g->pend; r; r = r->next)
        if (r->conn == cs)
            r->conn = NULL;
    cnet_rx_free(&cs->rx);
    free(cs);
}

static void on_event(void *ud, const tp_event *ev)
{
    group *g = ud;
    conn_st *cs = ev->user;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        if (cs == NULL)
            break;
        cs->c = ev->conn;
        if (!cs->admin && !cs->out) {
            peer *p = peer_find(g, cs->peer);
            if (p) {
                p->in = ev->conn;
                p->in_rx = tp_driver_now();
            }
        } else if (cs->out) {
            peer *p = peer_find(g, cs->peer);
            cnet_hello h;
            if (p) {
                p->out_rx = tp_driver_now();
                memset(&h, 0, sizeof h);
                /* An empty answer: a release before levels (level 1). */
                if (ev->len == 0 || (cnet_hello_decode(ev->data, ev->len, &h) == 0 && h.node_id == p->id))
                    peer_heard(p, &h);
            }
        }
        break;
    case TP_EV_MESSAGE: {
        int rc;
        if (cs == NULL)
            break;
        if (!cs->admin) {
            peer *p = peer_find(g, cs->peer);
            if (p && p->out == ev->conn)
                p->out_rx = tp_driver_now();
            else if (p && p->in == ev->conn)
                p->in_rx = tp_driver_now();
        }
        rc = cnet_rx_feed(&cs->rx, ev->data, ev->len);
        if (rc < 0) {
            tp_conn_close(ev->conn, TP_CLOSE_PROTOCOL, TE(server_cluster_log_closed_bad_message));
            break;
        }
        if (rc == 1)
            on_message(g, cs, cs->rx.kind, (const unsigned char *)cs->rx.b.p, cs->rx.b.len);
        break;
    }
    case TP_EV_FAILOVER:
        if (cs) {
            cnet_rx_free(&cs->rx);
            cnet_rx_init(&cs->rx);
        }
        break;
    case TP_EV_CLOSED:
        conn_forget(g, ev->conn);
        if (cs)
            conn_free(g, cs);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* pending requests (group thread)                                     */

static void run_one(group *g, req *r, const raft_status *st, int fast_fail, long long now)
{
    int rc;
    if (r->kind == RQ_CALL) {
        complete(g, r, r->call(g, r->call_arg));
        return;
    }
    if (g->failed || g->rs == NULL) {
        complete(g, r, -1);
        return;
    }
    if ((uint64_t)now >= r->deadline || (fast_fail && !r->inflight)) {
        complete(g, r, GROUP_EUNAVAILABLE);
        return;
    }
    if (r->inflight == 2) {
        if (st->leader != r->fwd_to || (uint64_t)now - r->sent_at > FWD_RESEND_MS)
            r->inflight = 0; /* resend: applied once anyway */
        else
            return;
    }
    if (r->inflight || (uint64_t)now < r->next_try)
        return;
    if (r->kind == RQ_READ) {
        uint64_t id = r->id;
        r->inflight = 1;
        rc = raft_node_read(g->node, id, 1, (uint64_t)now);
        if (rc != RAFT_OK && (r = find_req(g, id)) != NULL && r->inflight == 1) {
            r->inflight = 0;
            r->next_try = (uint64_t)now + 20;
        }
        return;
    }
    if (st->leader == g->cfg.node_id) {
        uint64_t id = r->id;
        r->inflight = 1;
        rc = raft_node_propose(g->node, r->op.p, r->op.len, id, (uint64_t)now);
        if (rc != RAFT_OK && (r = find_req(g, id)) != NULL && r->inflight == 1) {
            r->inflight = 0;
            r->next_try = (uint64_t)now + 20;
        }
    } else if (st->leader != 0) {
        buf b;
        buf_init(&b, RAFT_MAX_ENTRY + 16);
        rsm_put_u64(&b, r->id);
        buf_put(&b, r->op.p, r->op.len);
        if (!b.err && send_peer(g, st->leader, CNET_FWD_REQ, b.p, b.len) == 0) {
            r->inflight = 2;
            r->fwd_to = st->leader;
            r->sent_at = (uint64_t)now;
        } else {
            r->next_try = (uint64_t)now + 50;
        }
        buf_free(&b);
    } else {
        r->next_try = (uint64_t)now + 50;
    }
}

static void run_pending(group *g)
{
    long long now = now_ms();
    raft_status st;
    req *r;
    uint64_t ids[256];
    size_t n = 0, i;
    int fast_fail;
    if (g->node == NULL || g->pend == NULL)
        return;
    raft_status_get(raft_node_core(g->node), &st);
    fast_fail = st.leader == 0 && g->leaderless_since && now - g->leaderless_since > 2 * (long long)g->cfg.election_ms;
    /* By id: a call into the node may finish (and free) other requests. */
    for (r = g->pend; r && n < sizeof ids / sizeof ids[0]; r = r->next)
        ids[n++] = r->id;
    for (i = 0; i < n; i++) {
        r = find_req(g, ids[i]);
        if (r == NULL)
            continue;
        if (r->kind != RQ_CALL && g->node)
            raft_status_get(raft_node_core(g->node), &st);
        run_one(g, r, &st, fast_fail, now);
    }
}

/* Internal write from the group thread; cb runs when it finishes. */
static req *internal_write(group *g, req_cb cb)
{
    req *r = req_new(RQ_WRITE);
    if (r == NULL)
        return NULL;
    r->cb = cb;
    (void)g;
    return r;
}

static void internal_submit(group *g, req *r)
{
    if (r->op.err) {
        req_free(r);
        return;
    }
    enqueue_local(g, r);
}

/* ------------------------------------------------------------------ */
/* maintenance (group thread)                                          */

static void maint_done(group *g, req *r)
{
    rsm_rd rd;
    int rc = r->status == 0 ? rsm_result_rc(&rd, r->res.p, r->res.len) : r->status;
    g->maint_busy = 0;
    if (rc != 0)
        log_warn(TE(server_cluster_log_maintenance_failed), rc);
}

static int conf_kind(const raft_conf *c, uint64_t id)
{
    int i = raft_conf_find(c, id);
    return i < 0 ? -1 : c->m[i].kind;
}

/* Hand leadership to a caught-up full voter (before this leader leaves). */
static void transfer_away(group *g, const raft_status *st)
{
    uint32_t i;
    for (i = 0; i < st->conf.n; i++) {
        raft_peer_info pi;
        const raft_member *m = &st->conf.m[i];
        if (m->id == g->cfg.node_id || m->kind != RAFT_VOTER)
            continue;
        if (raft_peer(raft_node_core(g->node), m->id, &pi) == RAFT_OK && pi.match >= st->commit) {
            if (raft_node_transfer(g->node, m->id, (uint64_t)now_ms()) == RAFT_OK)
                log_info(TE(server_cluster_log_leader_leaving), (unsigned long long)m->id);
            return;
        }
    }
}

/* op: RAFT_CONF_ADD_LEARNER, _DEMOTE or _REMOVE. */
static void conf_change(group *g, int op, uint64_t id)
{
    int rc = raft_node_conf(g->node, op, id, (uint64_t)now_ms());
    unsigned long long node = (unsigned long long)id;
    const char *err = raft_strerror(rc);
    if (rc == RAFT_ENOTREADY || rc == RAFT_EBUSY)
        return;
    if (op == RAFT_CONF_ADD_LEARNER) {
        if (rc == RAFT_OK)
            log_info(TE(server_cluster_log_adding), node);
        else
            log_warn(TE(server_cluster_log_adding_failed), node, err);
    } else if (op == RAFT_CONF_DEMOTE) {
        if (rc == RAFT_OK)
            log_info(TE(server_cluster_log_demoting), node);
        else
            log_warn(TE(server_cluster_log_demoting_failed), node, err);
    } else {
        if (rc == RAFT_OK)
            log_info(TE(server_cluster_log_removing), node);
        else
            log_warn(TE(server_cluster_log_removing_failed), node, err);
    }
}

/* Drive the Raft configuration toward the directory, one change at a
 * time: additions and promotions first, then demotions and removals. */
static void reconcile(group *g, const raft_status *st, const rsm_member *dir, size_t nd)
{
    size_t i;
    int pending_promotion = 0;
    if (st->conf_index > st->commit)
        return;
    for (i = 0; i < nd; i++) {
        int k = conf_kind(&st->conf, dir[i].id);
        if (k < 0) {
            conf_change(g, RAFT_CONF_ADD_LEARNER, dir[i].id);
            return;
        }
        if (k == RAFT_LEARNER && (dir[i].role == RSM_ROLE_VOTER || dir[i].role == RSM_ROLE_WITNESS)) {
            int rc = raft_node_conf(g->node, dir[i].role == RSM_ROLE_VOTER ? RAFT_CONF_PROMOTE
                                                                         : RAFT_CONF_PROMOTE_WITNESS,
                                    dir[i].id, (uint64_t)now_ms());
            if (rc == RAFT_OK) {
                log_info(TE(server_cluster_log_promoted), (unsigned long long)dir[i].id, cnet_role_name(dir[i].role));
                return;
            }
            pending_promotion = 1;
        }
    }
    if (pending_promotion)
        return; /* keep the old voters until the new one can vote */
    for (i = 0; i < nd; i++) {
        int k = conf_kind(&st->conf, dir[i].id);
        if (dir[i].role == RSM_ROLE_SPARE && (k == RAFT_VOTER || k == RAFT_WITNESS)) {
            if (dir[i].id == g->cfg.node_id)
                transfer_away(g, st);
            else
                conf_change(g, RAFT_CONF_DEMOTE, dir[i].id);
            return;
        }
    }
    for (i = 0; i < st->conf.n; i++) {
        uint64_t id = st->conf.m[i].id;
        size_t k;
        int found = 0;
        for (k = 0; k < nd; k++)
            if (dir[k].id == id)
                found = 1;
        if (found)
            continue;
        if (id == g->cfg.node_id)
            transfer_away(g, st);
        else
            conf_change(g, RAFT_CONF_REMOVE, id);
        return;
    }
}

/* A voter dead longer than the threshold: give its vote to a live,
 * caught-up spare. */
static void promote_spare(group *g, const raft_status *st, const rsm_member *dir, size_t nd, long long now)
{
    uint32_t i;
    size_t k;
    if (g->cfg.spare_after_ms == UINT64_MAX || g->maint_busy)
        return;
    for (i = 0; i < st->conf.n; i++) {
        const raft_member *m = &st->conf.m[i];
        raft_peer_info pi;
        long long last;
        if (m->id == g->cfg.node_id || m->kind == RAFT_LEARNER)
            continue;
        if (raft_peer(raft_node_core(g->node), m->id, &pi) != RAFT_OK)
            continue;
        last = (long long)pi.last_ack_ms > g->leader_since ? (long long)pi.last_ack_ms : g->leader_since;
        if (now - last < (long long)g->cfg.spare_after_ms)
            continue;
        for (k = 0; k < nd; k++) {
            raft_peer_info sp;
            req *r;
            if (dir[k].role != RSM_ROLE_SPARE || conf_kind(&st->conf, dir[k].id) != RAFT_LEARNER)
                continue;
            if (raft_peer(raft_node_core(g->node), dir[k].id, &sp) != RAFT_OK || sp.match < st->commit ||
                now - (long long)sp.last_ack_ms > 2000)
                continue;
            r = internal_write(g, maint_done);
            if (r == NULL)
                return;
            rsm_op_begin(&r->op, RSM_MEMBER_REPLACE);
            rsm_put_u64(&r->op, m->id);
            rsm_put_u64(&r->op, dir[k].id);
            g->maint_busy = 1;
            internal_submit(g, r);
            log_warn(TE(server_cluster_log_spare_promoted), (unsigned long long)m->id, (now - last) / 1000,
                     (unsigned long long)dir[k].id);
            return;
        }
    }
}

static void push_dir(group *g, const rsm_member *dir, size_t nd)
{
    buf b;
    size_t i;
    buf_init(&b, 65536);
    rsm_put_u32(&b, (uint32_t)nd);
    for (i = 0; i < nd; i++) {
        rsm_put_u64(&b, dir[i].id);
        rsm_put_u8(&b, dir[i].role);
        rsm_put_str(&b, dir[i].addr);
        rsm_put_raw(&b, dir[i].pub, 32);
    }
    for (i = 0; i < g->n_peers && !b.err; i++)
        if (g->peers[i].id != g->cfg.node_id)
            (void)send_peer(g, g->peers[i].id, CNET_DIR, b.p, b.len);
    buf_free(&b);
}

/* The group's level rises to the lowest level any member supports, once
 * every member (configuration and directory, this node included) has been
 * heard from and has supported it for level_after_ms: a rolling update
 * that is still going, or a member that went back to an older release,
 * holds it. It never falls. */
static void raise_level(group *g, const raft_status *st, const rsm_member *dir, size_t nd, long long now)
{
    int level = rsm_level(g->rs), target = g->cfg.compat;
    size_t i;
    for (i = 0; i < st->conf.n + nd; i++) {
        uint64_t id = i < st->conf.n ? st->conf.m[i].id : dir[i - st->conf.n].id;
        const peer *p;
        if (id == g->cfg.node_id)
            continue;
        p = peer_find(g, id);
        if (p == NULL || p->compat == 0) {
            target = 0;
            break;
        }
        if (p->compat < target)
            target = p->compat;
    }
    if (target != g->level_target)
        g->level_since = 0;
    g->level_target = target;
    if (target <= level) {
        g->level_since = 0;
        return;
    }
    if (g->level_since == 0) {
        g->level_since = now;
        log_info(TE(server_cluster_log_level_soon), level + 1, (unsigned long long)(g->cfg.level_after_ms / 1000));
    }
    if ((uint64_t)(now - g->level_since) < g->cfg.level_after_ms || g->maint_busy)
        return;
    {
        req *r = internal_write(g, maint_done);
        if (r == NULL)
            return;
        /* One level at a time: each level's migration runs on its own. */
        rsm_op_begin(&r->op, RSM_LEVEL_SET);
        rsm_put_u32(&r->op, (uint32_t)(level + 1));
        g->maint_busy = 1;
        g->level_since = 0;
        internal_submit(g, r);
        log_info(TE(server_cluster_log_level_raising), level + 1);
    }
}

static void maintenance(group *g, long long now)
{
    raft_status st;
    rsm_member *dir;
    size_t nd = 0;
    if (g->node == NULL || g->failed)
        return;
    raft_status_get(raft_node_core(g->node), &st);
    if (st.role != RAFT_LEADER || g->rs == NULL || st.self_kind != RAFT_VOTER)
        return;
    if (raft_lease_term(raft_node_core(g->node), (uint64_t)now) == 0)
        return; /* not yet committed in this term */
    dir = calloc(RSM_MAX_MEMBERS, sizeof *dir);
    if (dir == NULL)
        return;
    nd = rsm_members(g->rs, dir, RSM_MAX_MEMBERS);
    if (nd == 0) {
        /* A new group: record the founders (the configuration, with the
         * addresses and keys from the operator's peer list). */
        if (!g->maint_busy) {
            rsm_member *xs = calloc(RSM_MAX_MEMBERS, sizeof *xs);
            size_t n = 0;
            uint32_t i;
            req *r;
            for (i = 0; xs && i < st.conf.n; i++) {
                const cnet_peer *c = cfg_peer(g, st.conf.m[i].id);
                if (c == NULL)
                    continue;
                xs[n].id = c->id;
                xs[n].role = (uint8_t)c->role;
                cnet_format_hostport(c->host, c->port, xs[n].addr, sizeof xs[n].addr);
                memcpy(xs[n].pub, c->pub, 32);
                n++;
            }
            if (xs && n == st.conf.n && (r = internal_write(g, maint_done)) != NULL) {
                rsm_enc_members(&r->op, xs, n);
                g->maint_busy = 1;
                internal_submit(g, r);
                log_info(TE(server_cluster_log_founding), (unsigned)n);
            } else if (xs && n != st.conf.n) {
                log_warn(TE(server_cluster_log_peers_incomplete));
            }
            free(xs);
        }
        free(dir);
        return;
    }
    if (!g->maint_busy) {
        rsm_key k;
        if (rsm_keys(g->rs, &k, 1) == 0) {
            req *r = internal_write(g, maint_done);
            uint8_t key[32];
            if (r && crypto_random(key, sizeof key) == 0) {
                rsm_op_begin(&r->op, RSM_KEY_ADD);
                rsm_put_i64(&r->op, (long long)time(NULL));
                rsm_put_raw(&r->op, key, 32);
                crypto_wipe_mem(key, sizeof key);
                g->maint_busy = 1;
                internal_submit(g, r);
                log_info(TE(server_cluster_log_token_key_made));
            } else {
                req_free(r);
            }
        }
    }
    raise_level(g, &st, dir, nd, now);
    reconcile(g, &st, dir, nd);
    promote_spare(g, &st, dir, nd, now);
    if (now - g->last_push >= DIR_PUSH_MS) {
        g->last_push = now;
        push_dir(g, dir, nd);
    }
    free(dir);
}

/* ------------------------------------------------------------------ */
/* published status                                                    */

static void publish(group *g, long long now)
{
    raft_status st;
    group_status *s;
    rsm_member *dir = NULL;
    size_t nd = 0, i;
    if (g->node == NULL)
        return;
    raft_status_get(raft_node_core(g->node), &st);
    if (st.leader != g->last_leader) {
        if (st.leader != 0) {
            g->leader_changes++;
            if (st.leader == g->cfg.node_id) {
                g->elections++;
                g->leader_since = now;
                log_info(TE(server_cluster_log_leading), (unsigned long long)st.term);
            } else {
                log_info(TE(server_cluster_log_leader), (unsigned long long)st.leader, (unsigned long long)st.term);
            }
            g->leaderless_since = 0;
        } else {
            g->leaderless_since = now;
            log_warn(TE(server_cluster_log_no_leader), (unsigned long long)st.term);
        }
        g->last_leader = st.leader;
    }
    if (st.term != g->last_term) {
        g->term_changes++;
        g->last_term = st.term;
    }
    if (g->rs) {
        dir = calloc(RSM_MAX_MEMBERS, sizeof *dir);
        if (dir)
            nd = rsm_members(g->rs, dir, RSM_MAX_MEMBERS);
    }
    mutex_lock(&g->mu);
    s = &g->snap;
    s->id = g->cfg.node_id;
    s->role = g->role;
    s->raft_role = st.role;
    s->term = st.term;
    s->leader = st.leader;
    s->commit = st.commit;
    s->applied = st.applied;
    s->last_index = st.last_index;
    s->snap_index = st.snap_index;
    s->lease_term = raft_lease_term(raft_node_core(g->node), (uint64_t)now);
    g->snap_lease_until = s->lease_term ? (long long)raft_lease_until(raft_node_core(g->node)) : 0;
    s->failed = g->failed;
    s->halted[0] = '\0';
    s->level = 0;
    if (g->rs) {
        (void)rsm_halted(g->rs, s->halted, sizeof s->halted);
        s->level = rsm_level(g->rs);
    }
    s->compat = g->cfg.compat;
    s->compat_min = g->cfg.compat_min;
    s->level_target = st.role == RAFT_LEADER ? g->level_target : 0;
    s->level_wait_ms = -1;
    if (st.role == RAFT_LEADER && g->level_since && g->level_target > s->level) {
        long long left = (long long)g->cfg.level_after_ms - (now - g->level_since);
        s->level_wait_ms = left > 0 ? left : 0;
    }
    s->writable = !g->failed && st.leader != 0 &&
                  (st.leader != g->cfg.node_id || s->lease_term != 0);
    s->leaderless_ms = st.leader == 0 && g->leaderless_since ? now - g->leaderless_since : 0;
    s->elections = g->elections;
    s->leader_changes = g->leader_changes;
    s->term_changes = g->term_changes;
    if (g->rs)
        rsm_snap_counts(g->rs, &s->snapshots_saved, &s->snapshots_restored);
    s->snapshot_chunks_sent = g->chunks_sent;
    s->writes_ok = g->writes_ok;
    s->writes_failed = g->writes_failed;
    s->writes_retried = g->writes_retried;
    s->forwards_served = g->forwards_served;
    s->reads_ok = g->reads_ok;
    s->reads_failed = g->reads_failed;
    s->n_members = 0;
    /* Members: the configuration, then directory entries not (yet) in it. */
    for (i = 0; i < st.conf.n + nd && s->n_members < GROUP_MAX_PEERS; i++) {
        group_member *m = &s->members[s->n_members];
        uint64_t id;
        peer *p;
        size_t k;
        if (i < st.conf.n) {
            id = st.conf.m[i].id;
        } else {
            id = dir[i - st.conf.n].id;
            if (raft_conf_find(&st.conf, id) >= 0)
                continue;
        }
        memset(m, 0, sizeof *m);
        m->id = id;
        m->kind = conf_kind(&st.conf, id);
        m->role = m->kind == RAFT_WITNESS ? CNET_ROLE_WITNESS : m->kind == RAFT_LEARNER ? CNET_ROLE_SPARE : CNET_ROLE_VOTER;
        for (k = 0; k < nd; k++)
            if (dir[k].id == id) {
                m->role = dir[k].role;
                snprintf(m->addr, sizeof m->addr, "%s", dir[k].addr);
            }
        p = peer_find(g, id);
        if (p) {
            if (m->addr[0] == '\0')
                snprintf(m->addr, sizeof m->addr, "%s", p->addr);
            /* The transport keeps connections alive (keepalives every
             * second) and closes one silent for 10 s. */
            m->connected = id == g->cfg.node_id || (p->out && tp_conn_established(p->out)) ||
                           (p->in && tp_conn_established(p->in));
            m->compat = p->compat;
            m->compat_min = p->compat_min;
            memcpy(m->version, p->version, sizeof m->version);
        }
        if (id == g->cfg.node_id) {
            m->compat = g->cfg.compat;
            m->compat_min = g->cfg.compat_min;
            snprintf(m->version, sizeof m->version, "%.*s", (int)CNET_VERSION_MAX, OPENFSD_VERSION);
        }
        m->last_ack_ms = -1;
        if (st.role == RAFT_LEADER) {
            raft_peer_info pi;
            if (id == g->cfg.node_id) {
                m->match = st.last_index;
                m->last_ack_ms = 0;
            } else if (raft_peer(raft_node_core(g->node), id, &pi) == RAFT_OK) {
                m->match = pi.match;
                if (pi.last_ack_ms)
                    m->last_ack_ms = now - (long long)pi.last_ack_ms;
            }
        }
        s->n_members++;
    }
    mutex_unlock(&g->mu);
    free(dir);
}

/* ------------------------------------------------------------------ */
/* admin commands (group thread)                                       */

static void admin_reply(group *g, conn_st *cs, uint64_t rid, long long status, const void *p, size_t n)
{
    buf b;
    conn_st *x;
    for (x = g->conns; x; x = x->next)
        if (x == cs)
            break;
    if (x == NULL || cs->c == NULL)
        return;
    buf_init(&b, CNET_MAX_MSG);
    rsm_put_u64(&b, rid);
    rsm_put_i64(&b, status);
    if (n)
        buf_put(&b, p, n);
    if (!b.err)
        (void)cnet_send(cs->c, CNET_ADMIN_RESP, b.p, b.len, room(cs->c));
    buf_free(&b);
}

static void admin_write_done(group *g, req *r)
{
    rsm_rd rd;
    long long id = 0;
    int rc = r->status;
    if (rc == 0) {
        rc = rsm_result_rc(&rd, r->res.p, r->res.len);
        id = rsm_get_i64(&rd); /* audit id for drill writes; 0 otherwise */
        if (rd.err)
            id = 0;
    }
    if (r->conn) {
        unsigned char t[8];
        size_t i;
        for (i = 0; i < 8; i++)
            t[i] = (unsigned char)(((uint64_t)id >> (8 * i)) & 0xffu);
        admin_reply(g, r->conn, r->rid, rc, t, 8);
    }
}

typedef struct {
    buf *b;
    long long after, last;
    unsigned n, max;
} scan_ctx;

static int scan_row(void *ctx, const store_value *row)
{
    scan_ctx *sc = ctx;
    uint64_t seq;
    /* audit_log: id, at, actor_cid, action, target, detail */
    if (row[0].i <= sc->after)
        return 0;
    if (sc->n >= sc->max)
        return 1;
    sc->last = row[0].i;
    if (row[3].n != 11 || memcmp(row[3].p, "drill.write", 11) != 0)
        return 0;
    if (row[5].n < 2 || row[5].p[0] != 'd' || slice_to_u64(slice_make(row[5].p + 1, row[5].n - 1), 10, &seq) != 0)
        return 0;
    rsm_put_i64(sc->b, row[0].i);
    rsm_put_u64(sc->b, seq);
    sc->n++;
    return 0;
}

static void admin_read_done(group *g, req *r)
{
    buf out;
    buf_init(&out, CNET_MAX_MSG - 64);
    if (r->status != 0) {
        admin_reply(g, r->conn, r->rid, r->status, NULL, 0);
        buf_free(&out);
        return;
    }
    if (r->arg == CNET_ADM_DIGEST) {
        size_t i;
        buf_puts(&out, "{\"applied\":");
        buf_put_u64(&out, rsm_applied(g->rs));
        for (i = 0; i < store_n_tables; i++) {
            unsigned char d[32];
            long long rows = 0;
            char hex[65];
            size_t k;
            if (store_digest(rsm_local(g->rs), &store_tables[i], d, &rows) != 0)
                break;
            for (k = 0; k < 32; k++)
                snprintf(hex + 2 * k, 3, "%02x", d[k]);
            buf_puts(&out, ",\"");
            buf_puts(&out, store_tables[i].name);
            buf_puts(&out, "\":\"");
            buf_put_i64(&out, rows);
            buf_putc(&out, ':');
            buf_puts(&out, hex);
            buf_putc(&out, '"');
        }
        buf_putc(&out, '}');
        admin_reply(g, r->conn, r->rid, out.err ? -1 : 0, out.p, out.len);
    } else {
        /* drill scan: u32 count, i64 last id, then (i64 id, u64 seq) pairs */
        scan_ctx sc;
        buf rows;
        const store_table *t = store_table_named("audit_log");
        buf_init(&rows, CNET_MAX_MSG - 128);
        sc.b = &rows;
        sc.after = (long long)r->arg2;
        sc.last = sc.after;
        sc.n = 0;
        sc.max = 200000;
        if (t)
            (void)store_dump(rsm_local(g->rs), t, scan_row, &sc);
        rsm_put_u32(&out, sc.n);
        rsm_put_i64(&out, sc.last);
        buf_put(&out, rows.p, rows.len);
        admin_reply(g, r->conn, r->rid, out.err || rows.err ? -1 : 0, out.p, out.len);
        buf_free(&rows);
    }
    buf_free(&out);
}

static int call_nothing(group *g, void *arg)
{
    (void)g;
    (void)arg;
    return 0;
}

/* Refused, and why: in English, as the group does not know who asks. */
static void admin_refuse(group *g, conn_st *cs, uint64_t rid, const char *why)
{
    admin_reply(g, cs, rid, -1, why, strlen(why));
}

static void handle_admin(group *g, conn_st *cs, const unsigned char *p, size_t n)
{
    rsm_rd rd;
    uint64_t rid;
    unsigned cmd;
    rsm_rd_init(&rd, p, n);
    rid = rsm_get_u64(&rd);
    cmd = rsm_get_u8(&rd);
    if (rd.err)
        return;
    switch (cmd) {
    case CNET_ADM_STATUS: {
        group_status *st = malloc(sizeof *st);
        buf out;
        if (st == NULL)
            return;
        buf_init(&out, 1 << 20);
        publish(g, now_ms());
        group_status_get(g, st);
        group_status_json(st, &out);
        admin_reply(g, cs, rid, out.err ? -1 : 0, out.p, out.len);
        buf_free(&out);
        free(st);
        return;
    }
    case CNET_ADM_ADD:
    case CNET_ADM_REMOVE:
    case CNET_ADM_ROTATE_KEY:
    case CNET_ADM_DRILL_WRITE: {
        req *r;
        if (g->rs == NULL) {
            admin_refuse(g, cs, rid, TE(server_cluster_log_admin_witness));
            return;
        }
        r = internal_write(g, admin_write_done);
        if (r == NULL)
            return;
        r->conn = cs;
        r->rid = rid;
        if (cmd == CNET_ADM_ADD) {
            size_t len;
            const unsigned char *t = rsm_get_bytes(&rd, &len);
            cnet_peer cp;
            rsm_member m;
            if (t == NULL || cnet_parse_peer((const char *)t, len, &cp) != 0) {
                admin_refuse(g, cs, rid, TE(server_cluster_log_admin_bad_peer));
                req_free(r);
                return;
            }
            memset(&m, 0, sizeof m);
            m.id = cp.id;
            m.role = (uint8_t)cp.role;
            cnet_format_hostport(cp.host, cp.port, m.addr, sizeof m.addr);
            memcpy(m.pub, cp.pub, 32);
            rsm_enc_members(&r->op, &m, 1);
        } else if (cmd == CNET_ADM_REMOVE) {
            uint64_t id = rsm_get_u64(&rd);
            rsm_op_begin(&r->op, RSM_MEMBER_DEL);
            rsm_put_u64(&r->op, id);
        } else if (cmd == CNET_ADM_ROTATE_KEY) {
            uint8_t key[32];
            if (crypto_random(key, sizeof key) != 0) {
                req_free(r);
                return;
            }
            rsm_op_begin(&r->op, RSM_KEY_ADD);
            rsm_put_i64(&r->op, (long long)time(NULL));
            rsm_put_raw(&r->op, key, 32);
            crypto_wipe_mem(key, sizeof key);
        } else {
            store_audit a;
            uint64_t origin = rsm_get_u64(&rd), seq = rsm_get_u64(&rd);
            memset(&a, 0, sizeof a);
            a.at = (long long)time(NULL);
            memcpy(a.action, "drill.write", 12);
            snprintf(a.detail, sizeof a.detail, "d%llu", (unsigned long long)seq);
            rsm_enc_audit(&r->op, &a);
            rsm_op_set_id(&r->op, origin, seq);
            r->keep_id = 1;
            if (origin == 0 || origin == g->cfg.node_id)
                rd.err = 1;
        }
        if (rd.err) {
            admin_refuse(g, cs, rid, TE(server_cluster_log_admin_bad_request));
            req_free(r);
            return;
        }
        internal_submit(g, r);
        return;
    }
    case CNET_ADM_TRANSFER: {
        uint64_t to = rsm_get_u64(&rd);
        raft_status st;
        int rc;
        raft_status_get(raft_node_core(g->node), &st);
        if (st.role != RAFT_LEADER) {
            unsigned char t[8];
            size_t i;
            for (i = 0; i < 8; i++)
                t[i] = (unsigned char)((st.leader >> (8 * i)) & 0xffu);
            admin_reply(g, cs, rid, GROUP_ENOTLEADER, t, 8);
            return;
        }
        rc = raft_node_transfer(g->node, to, (uint64_t)now_ms());
        admin_reply(g, cs, rid, rc == RAFT_OK ? 0 : -1, raft_strerror(rc), strlen(raft_strerror(rc)));
        return;
    }
    case CNET_ADM_DRILL_SCAN:
    case CNET_ADM_DIGEST: {
        req *r;
        if (g->rs == NULL) {
            admin_refuse(g, cs, rid, TE(server_cluster_log_admin_witness));
            return;
        }
        int local = (int)rsm_get_u8(&rd);
        r = req_new(local ? RQ_CALL : RQ_READ);
        if (r == NULL)
            return;
        r->call = call_nothing;
        r->cb = admin_read_done;
        r->conn = cs;
        r->rid = rid;
        r->arg = cmd;
        if (cmd == CNET_ADM_DRILL_SCAN) {
            long long after = rsm_get_i64(&rd);
            r->arg2 = after > 0 ? after : 0;
        }
        if (rd.err) {
            req_free(r);
            admin_refuse(g, cs, rid, TE(server_cluster_log_admin_bad_request));
            return;
        }
        enqueue_local(g, r);
        return;
    }
    default:
        admin_refuse(g, cs, rid, TE(server_cluster_log_admin_unknown));
        return;
    }
}

/* ------------------------------------------------------------------ */
/* the thread                                                          */

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    char tmp[64];
    (void)l;
    (void)events;
    (void)ud;
    while (sock_recv(s, tmp, sizeof tmp) > 0) {
    }
}

static void group_thread(void *arg)
{
    group *g = arg;
    long long next_tick = now_ms(), next_maint = now_ms() + MAINT_MS;
    uint64_t meta = 0;
    for (;;) {
        long long now;
        int wait, stop;
        mutex_lock(&g->mu);
        stop = g->stopping;
        mutex_unlock(&g->mu);
        if (stop)
            break;
        now = now_ms();
        wait = tp_driver_timeout_ms(g->drv);
        if (next_tick - now < wait)
            wait = next_tick - now < 0 ? 0 : (int)(next_tick - now);
        if (g->pend && wait > 10)
            wait = 10;
        if (loop_run_once(g->l, wait) < 0) {
            log_error(TE(server_cluster_log_loop_failed));
            break;
        }
        now = now_ms();
        take_inq(g);
        if (now >= next_tick) {
            next_tick = now + TICK_MS;
            if (g->node && !g->failed)
                (void)raft_node_tick(g->node, (uint64_t)now);
        }
        if (g->node && !g->failed && raft_node_failed(g->node)) {
            g->failed = 1;
            log_error(TE(server_cluster_log_storage_failed));
        }
        if (g->rs && !g->failed && rsm_halted(g->rs, NULL, 0)) {
            g->failed = 1;
            log_error(TE(server_cluster_log_halted_for_good));
        }
        if (g->rs && (meta = rsm_meta_version(g->rs)) != g->meta_seen) {
            g->meta_seen = meta;
            refresh_peers(g);
        }
        if (now >= next_maint) {
            size_t i;
            next_maint = now + MAINT_MS;
            if (g->node && !g->failed) {
                raft_status st;
                raft_status_get(raft_node_core(g->node), &st);
                if (st.conf_index != g->conf_seen && st.conf_index <= st.commit)
                    refresh_peers(g); /* a removed member has left the configuration */
            }
            /* Reopen an outgoing connection the transport closed. */
            for (i = 0; i < g->n_peers; i++)
                if (g->peers[i].id != g->cfg.node_id && g->peers[i].out == NULL)
                    peer_connect(g, &g->peers[i]);
            maintenance(g, now);
        }
        run_pending(g);
        tp_driver_service(g->drv);
        publish(g, now);
    }
    /* Fail whatever is still waiting. */
    take_inq(g);
    while (g->pend)
        complete(g, g->pend, -1);
}

static int open_node(group *g)
{
    raft_node_options o;
    raft_node_io io;
    raft_conf boot;
    uint64_t seed;
    int rc, has_boot = 0;
    size_t i;
    if (crypto_random(&seed, sizeof seed) != 0)
        return -1;
    raft_node_options_default(&o, g->cfg.node_id, seed);
    o.raft.heartbeat_ms = g->cfg.heartbeat_ms;
    o.raft.election_ms = g->cfg.election_ms;
    o.raft.max_msg_bytes = 256u << 10;
    o.snapshot_every = g->cfg.snapshot_every;
    o.chunk_bytes = 256u << 10;
    memset(&io, 0, sizeof io);
    io.ctx = g;
    io.send = cb_send;
    io.proposal_done = cb_proposal;
    io.read_done = cb_read;
    memset(&boot, 0, sizeof boot);
    if (g->cfg.bootstrap) {
        /* Sorted by id, so every founder writes the same entry. */
        cnet_peer sorted[GROUP_MAX_PEERS];
        size_t a, b;
        memcpy(sorted, g->cpeers, g->cfg.n_peers * sizeof *sorted);
        for (a = 1; a < g->cfg.n_peers; a++)
            for (b = a; b > 0 && sorted[b - 1].id > sorted[b].id; b--) {
                cnet_peer t = sorted[b];
                sorted[b] = sorted[b - 1];
                sorted[b - 1] = t;
            }
        if (g->cfg.n_peers > RAFT_MAX_MEMBERS)
            return -1;
        for (i = 0; i < g->cfg.n_peers; i++) {
            boot.m[i].id = sorted[i].id;
            boot.m[i].kind = (uint8_t)(sorted[i].role == CNET_ROLE_WITNESS ? RAFT_WITNESS
                                       : sorted[i].role == CNET_ROLE_SPARE ? RAFT_LEARNER : RAFT_VOTER);
        }
        boot.n = (uint32_t)g->cfg.n_peers;
        if (!raft_conf_valid(&boot)) {
            log_error(TE(server_cluster_log_peers_invalid));
            return -1;
        }
        has_boot = 1;
    }
    rfs_stdio_init(&g->fsc);
    rc = raft_node_open(&g->node, &o, &rfs_stdio, &g->fsc, g->raft_prefix, g->rs ? &rsm_sm : NULL, g->rs, &io,
                        has_boot ? &boot : NULL, (uint64_t)now_ms());
    if (g->node == NULL) {
        log_error(TE(server_cluster_log_no_raft_log), g->dir, raft_strerror(rc));
        return -1;
    }
    {
        raft_status st;
        raft_status_get(raft_node_core(g->node), &st);
        if (st.last_index == 0 && st.snap_index == 0)
            log_info(TE(server_cluster_log_log_empty));
        else
            log_info(TE(server_cluster_log_log_position), (unsigned long long)g->cfg.node_id,
                     (unsigned long long)st.snap_index, (unsigned long long)st.last_index,
                     (unsigned long long)st.term);
    }
    return 0;
}

/* ---- seeding a new group ---- */

/* The seeded snapshot's position. Index 1 is where every node that was
 * founded with --cluster-bootstrap holds its first configuration, in term
 * 1; the seed is in term 2, so a node founded the other way can never
 * match the seed's log by index and term (it is refused, not mixed in). */
#define SEED_INDEX 1u
#define SEED_TERM 2u

static int rstore_empty(const char *prefix, rfs_stdio_ctx *fsc, raft_status *out)
{
    rstore st;
    rstore_state s;
    int rc = rstore_open(&st, &rfs_stdio, fsc, prefix, &s);
    memset(out, 0, sizeof *out);
    if (rc == RAFT_OK) {
        out->term = s.hs.term;
        out->snap_index = s.snap.index;
        out->last_index = s.snap.index + s.n_entries;
    }
    rstore_state_free(&s);
    rstore_close(&st);
    if (rc != RAFT_OK) {
        log_error(TE(server_cluster_log_seed_no_raft_log), prefix, raft_strerror(rc));
        return -1;
    }
    return out->term == 0 && out->snap_index == 0 && out->last_index == 0 ? 1 : 0;
}

int group_seed(const group_config *c, const char *source, long long *rows, uint64_t *bytes)
{
    char prefix[600], db_path[600], work[600];
    const cnet_peer *self = NULL;
    rsm_member *dir = NULL;
    rsm *m = NULL;
    raft_node_options o;
    raft_snap_meta meta;
    raft_hard_state hs;
    raft_status st;
    rfs_stdio_ctx fsc;
    rstore rs;
    rstore_state s;
    buf img;
    size_t i;
    int rc = -1, e, wrote = 0;

    raft_node_options_default(&o, c->node_id ? c->node_id : 1, 1);
    buf_init(&img, o.max_snapshot); /* what a member accepts */
    rfs_stdio_init(&fsc);
    if (c->dir == NULL || strlen(c->dir) > 400 || c->n_peers == 0 || c->n_peers > GROUP_MAX_PEERS ||
        c->n_peers > RSM_MAX_MEMBERS) {
        log_error(TE(server_cluster_log_seed_bad_config));
        goto out;
    }
    for (i = 0; i < c->n_peers; i++)
        if (c->peers[i].id == c->node_id)
            self = &c->peers[i];
    if (self == NULL || self->role != CNET_ROLE_VOTER) {
        log_error(TE(server_cluster_log_seed_not_voter), (unsigned long long)c->node_id);
        goto out;
    }
    snprintf(prefix, sizeof prefix, "%s/raft", c->dir);
    snprintf(db_path, sizeof db_path, "%s/store.db", c->dir);
    snprintf(work, sizeof work, "%s/seed-source.db", c->dir);
    if (fs_mkdir(c->dir) != 0) {
        log_error(TE(server_cluster_log_seed_no_directory), c->dir);
        goto out;
    }
    e = rstore_empty(prefix, &fsc, &st);
    if (e < 0)
        goto out;
    if (e == 0) {
        log_error(TE(server_cluster_log_seed_not_empty), c->dir, (unsigned long long)st.term,
                  (unsigned long long)st.last_index);
        goto out;
    }

    /* The directory: every member of --peers with its role, address and key. */
    dir = calloc(RSM_MAX_MEMBERS, sizeof *dir);
    if (dir == NULL)
        goto out;
    for (i = 0; i < c->n_peers; i++) {
        dir[i].id = c->peers[i].id;
        dir[i].role = (uint8_t)c->peers[i].role;
        cnet_format_hostport(c->peers[i].host, c->peers[i].port, dir[i].addr, sizeof dir[i].addr);
        memcpy(dir[i].pub, c->peers[i].pub, 32);
    }
    m = rsm_open(db_path, NULL);
    if (m == NULL || rsm_seed(m, source, work, dir, c->n_peers, SEED_INDEX, rows) != 0)
        goto out;
    if (rsm_sm.save(m, &img) != 0 || img.err) {
        log_error(TE(server_cluster_log_seed_too_large), (unsigned long long)(o.max_snapshot >> 20));
        goto out;
    }
    rsm_close(m);
    m = NULL;

    /* The first snapshot: the seeded state, with this node as the only
     * voter. Once it leads, it adds the other members of the directory as
     * learners, sends them this snapshot and promotes them (maintenance). */
    memset(&meta, 0, sizeof meta);
    meta.index = SEED_INDEX;
    meta.term = SEED_TERM;
    meta.conf.n = 1;
    meta.conf.m[0].id = c->node_id;
    meta.conf.m[0].kind = RAFT_VOTER;
    memset(&hs, 0, sizeof hs);
    hs.term = SEED_TERM;
    hs.commit = SEED_INDEX;
    wrote = 1;
    e = rstore_open(&rs, &rfs_stdio, &fsc, prefix, &s);
    rstore_state_free(&s);
    if (e == RAFT_OK)
        e = rstore_save_snapshot(&rs, &meta, img.p, img.len);
    if (e == RAFT_OK)
        e = rstore_set_hs(&rs, &hs);
    if (e == RAFT_OK)
        e = rstore_sync(&rs);
    rstore_close(&rs);
    if (e != RAFT_OK) {
        log_error(TE(server_cluster_log_seed_write_failed), c->dir, raft_strerror(e));
        goto out;
    }
    if (bytes)
        *bytes = img.len;
    rc = 0;
out:
    rsm_close(m);
    rfs_stdio_close(&fsc);
    if (rc != 0) {
        (void)remove(db_path);
        if (wrote) {
            /* The log was empty before: leave it empty, so the seed can be retried. */
            char p[620];
            snprintf(p, sizeof p, "%s.log", prefix);
            (void)remove(p);
            snprintf(p, sizeof p, "%s.snap", prefix);
            (void)remove(p);
        }
    }
    free(dir);
    buf_free(&img);
    return rc;
}

static void on_config_hook(void *ctx, const char *key)
{
    group *g = ctx;
    if (g->cfg.on_config)
        g->cfg.on_config(g->cfg.hook_ctx, key);
}

static void group_free(group *g)
{
    conn_st *cs, *next;
    if (g->rstore)
        repl_store_free(g->rstore);
    raft_node_close(g->node);
    rfs_stdio_close(&g->fsc);
    if (g->drv)
        tp_driver_free(g->drv);
    else if (g->us.fd != SOCK_INVALID)
        udp_close(&g->us);
    if (g->ep)
        tp_endpoint_free(g->ep);
    for (cs = g->conns; cs; cs = next) {
        next = cs->next;
        cnet_rx_free(&cs->rx);
        free(cs);
    }
    if (g->l) {
        loop_remove(g->l, g->wake[0]);
        loop_free(g->l);
    }
    if (g->wake[0] != SOCK_INVALID) {
        sock_close(g->wake[0]);
        sock_close(g->wake[1]);
    }
    rsm_close(g->rs);
    free(g->fwds);
    mutex_destroy(&g->mu);
    cond_destroy(&g->cv);
    free(g);
}

group *group_start(const group_config *c)
{
    group *g;
    const cnet_peer *self;
    tp_config tc;
    char host[CNET_HOST_MAX + 1];
    uint16_t port;

    if (c->cluster_id == NULL || strlen(c->cluster_id) == 0 || strlen(c->cluster_id) > CNET_CLUSTER_ID_MAX ||
        c->node_id == 0 || c->dir == NULL || strlen(c->dir) > 400 || c->n_peers > GROUP_MAX_PEERS) {
        log_error(TE(server_cluster_log_bad_config));
        return NULL;
    }
    g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    g->cfg = *c;
    memcpy(g->cpeers, c->peers, c->n_peers * sizeof *c->peers);
    g->cfg.peers = g->cpeers;
    if (g->cfg.heartbeat_ms == 0)
        g->cfg.heartbeat_ms = 250;
    if (g->cfg.election_ms == 0)
        g->cfg.election_ms = 1000;
    if (g->cfg.write_timeout_ms == 0)
        g->cfg.write_timeout_ms = 8000;
    if (g->cfg.read_timeout_ms == 0)
        g->cfg.read_timeout_ms = 5000;
    if (g->cfg.snapshot_every == 0)
        g->cfg.snapshot_every = 1024;
    if (g->cfg.compat <= 0)
        g->cfg.compat = OPENFSD_COMPAT;
    if (g->cfg.compat_min <= 0 || g->cfg.compat_min > g->cfg.compat)
        g->cfg.compat_min = g->cfg.compat < OPENFSD_COMPAT_MIN ? g->cfg.compat : OPENFSD_COMPAT_MIN;
    if (g->cfg.level_after_ms == 0)
        g->cfg.level_after_ms = 10 * 60 * 1000;
    memcpy(g->cluster_id, c->cluster_id, strlen(c->cluster_id) + 1);
    snprintf(g->dir, sizeof g->dir, "%s", c->dir);
    snprintf(g->raft_prefix, sizeof g->raft_prefix, "%s/raft", c->dir);
    snprintf(g->db_path, sizeof g->db_path, "%s/store.db", c->dir);
    mutex_init(&g->mu);
    cond_init(&g->cv);
    g->wake[0] = g->wake[1] = SOCK_INVALID;
    g->us.fd = SOCK_INVALID;
    {
        /* Sequence numbers of this process's writes: a random start, so a
         * restart never reuses one the state machine still remembers. */
        uint64_t r = 0;
        (void)crypto_random(&r, sizeof r);
        g->next_seq = (r >> 2) | 1;
    }

    self = cfg_peer(g, c->node_id);
    if (self == NULL) {
        log_error(TE(server_cluster_log_not_in_peers), (unsigned long long)c->node_id);
        goto fail;
    }
    g->role = self->role;
    if (c->listen && c->listen[0]) {
        if (cnet_parse_hostport(c->listen, strlen(c->listen), host, sizeof host, &port) != 0) {
            log_error(TE(server_cluster_log_bad_listen_address), c->listen);
            goto fail;
        }
    } else {
        snprintf(host, sizeof host, "::"); /* IPv4 and IPv6: members may have either */
        port = self->port;
    }
    if (fs_mkdir(c->dir) != 0) {
        log_error(TE(server_cluster_log_no_directory), c->dir);
        goto fail;
    }
    if (g->role != CNET_ROLE_WITNESS) {
        rsm_hooks h;
        h.on_config = on_config_hook;
        h.ctx = g;
        g->rs = rsm_open(g->db_path, &h);
        if (g->rs == NULL)
            goto fail;
        rsm_set_compat(g->rs, g->cfg.compat, g->cfg.compat_min);
    }
    if (open_node(g) != 0)
        goto fail;

    if (sock_pair(g->wake) != 0)
        goto fail;
    g->l = loop_new();
    if (g->l == NULL || loop_add(g->l, g->wake[0], LOOP_READ, on_wake, g) != 0)
        goto fail;
    if (udp_open(&g->us, host, port, UDP_ANSWER_FROM) != 0) {
        log_error(TE(server_cluster_log_no_listen), host, (unsigned)port);
        goto fail;
    }
    tp_config_default(&tc);
    tc.static_key = c->key;
    tc.accept_incoming = 1;
    tc.hidden = 0; /* members of the release before the knock have none */
    tc.max_conns = 256;
    tc.max_half_open = 64;
    tc.handshake_rate = 50;
    tc.handshake_burst = 100;
    tc.budget_bytes_per_s = (uint64_t)256 << 20;
    tc.stream_send_max = STREAM_MAX + ((size_t)1 << 20);
    tc.failover_us = 3000000;
    tc.idle_timeout_us = 10000000;
    tc.on_event = on_event;
    tc.on_accept = on_accept;
    tc.ud = g;
    g->ep = tp_endpoint_new(&tc, tp_driver_now());
    if (g->ep == NULL)
        goto fail;
    g->drv = tp_driver_new(g->l, g->us, g->ep);
    if (g->drv == NULL)
        goto fail;
    refresh_peers(g);
    if (g->rs) {
        g->meta_seen = rsm_meta_version(g->rs);
        g->rstore = repl_store_new(g);
        if (g->rstore == NULL)
            goto fail;
    }
    publish(g, now_ms());
    if (thread_start(&g->th, group_thread, g) != 0)
        goto fail;
    g->thread_started = 1;
    log_info(TE(server_cluster_log_listening), (unsigned long long)c->node_id, cnet_role_name(g->role), g->cluster_id,
             host, (unsigned)port, (unsigned)c->n_peers);
    return g;
fail:
    group_free(g);
    return NULL;
}

void group_stop(group *g)
{
    if (g == NULL)
        return;
    mutex_lock(&g->mu);
    g->stopping = 1;
    mutex_unlock(&g->mu);
    if (g->thread_started) {
        wake(g);
        thread_join(g->th);
    }
    group_free(g);
}

/* ------------------------------------------------------------------ */
/* public API                                                          */

store *group_store(group *g) { return g ? g->rstore : NULL; }
store *group_local_store(group *g) { return g && g->rs ? rsm_local(g->rs) : NULL; }

void group_status_get(group *g, group_status *st)
{
    mutex_lock(&g->mu);
    *st = g->snap;
    mutex_unlock(&g->mu);
}

uint64_t group_leader(group *g, uint64_t *term)
{
    uint64_t l;
    mutex_lock(&g->mu);
    l = g->snap.leader;
    if (term)
        *term = g->snap.term;
    mutex_unlock(&g->mu);
    return l;
}

uint64_t group_lease_term(group *g)
{
    uint64_t t;
    long long now = now_ms();
    mutex_lock(&g->mu);
    t = g->snap.lease_term && now < g->snap_lease_until ? g->snap.lease_term : 0;
    mutex_unlock(&g->mu);
    return t;
}

int group_writable(group *g)
{
    int w;
    mutex_lock(&g->mu);
    w = g->snap.writable;
    mutex_unlock(&g->mu);
    return w;
}

int group_ready(group *g, char *why, size_t cap)
{
    group_status st;
    group_status_get(g, &st);
    if (st.halted[0]) {
        snprintf(why, cap, TE(server_cluster_log_not_ready_halted), st.halted);
        return 0;
    }
    if (st.failed) {
        snprintf(why, cap, TE(server_cluster_log_not_ready_storage));
        return 0;
    }
    if (st.leader == 0) {
        snprintf(why, cap, TE(server_cluster_log_not_ready_no_leader));
        return 0;
    }
    if (!st.writable) {
        snprintf(why, cap, TE(server_cluster_log_not_ready_no_majority));
        return 0;
    }
    if (st.role != CNET_ROLE_WITNESS && st.commit > st.applied + 1000) {
        snprintf(why, cap, TE(server_cluster_log_not_ready_behind), (unsigned long long)(st.commit - st.applied));
        return 0;
    }
    return 1;
}

int group_propose(group *g, const void *op, size_t n, buf *result)
{
    req *r;
    int st;
    if (g == NULL || g->rs == NULL || n < RSM_HDR || n > RAFT_MAX_ENTRY)
        return -1;
    {
        /* A write of a level the group has not reached would stop its older
         * members: refuse it here (the caller falls back or fails). */
        int lv = rsm_op_level(rsm_op_code(op, n));
        if (lv == 0 || lv > rsm_level(g->rs))
            return -1;
    }
    r = req_new(RQ_WRITE);
    if (r == NULL)
        return -1;
    buf_put(&r->op, op, n);
    st = submit_wait(g, r);
    if (st == 0 && result)
        buf_put(result, r->res.p, r->res.len);
    req_free(r);
    return st;
}

int group_level(group *g) { return g != NULL && g->rs != NULL ? rsm_level(g->rs) : 0; }

int group_barrier(group *g)
{
    req *r;
    int st;
    if (g == NULL || g->rs == NULL)
        return -1;
    r = req_new(RQ_READ);
    if (r == NULL)
        return -1;
    st = submit_wait(g, r);
    req_free(r);
    return st;
}

static int propose_rc(group *g, buf *op, rsm_rd *rd, buf *res)
{
    int rc;
    if (op->err)
        return -1;
    rc = group_propose(g, op->p, op->len, res);
    if (rc != 0)
        return rc;
    return rsm_result_rc(rd, res->p, res->len);
}

int group_sector_claim(group *g, const char *name, int cid, long long session, const char *callsign,
                       unsigned lease_s, store_sector *out)
{
    store_sector c, x;
    buf op, res;
    rsm_rd rd;
    long long now = (long long)time(NULL);
    int rc;
    if (name == NULL || strlen(name) >= STORE_SECTOR_MAX || callsign == NULL || strlen(callsign) >= STORE_CALLSIGN_MAX)
        return -1;
    memset(&c, 0, sizeof c);
    memcpy(c.name, name, strlen(name) + 1);
    memcpy(c.callsign, callsign, strlen(callsign) + 1);
    c.owner_cid = cid;
    c.owner_session = session;
    c.claimed_at = now;
    c.lease_until = now + (long long)lease_s;
    buf_init(&op, 4096);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_sector_claim(&op, &c, now);
    rc = propose_rc(g, &op, &rd, &res);
    if (rc == 0 || rc == STORE_CONFLICT) {
        rsm_dec_sector(&rd, &x);
        if (rd.err)
            rc = -1;
        else if (out)
            *out = x;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

int group_sector_hold(group *g, const char *name, long long session, unsigned grace_s, store_sector *out)
{
    store_sector cur;
    int rc = group_sector_get(g, name, &cur);
    if (rc != 0)
        return rc;
    if (cur.owner_session != session)
        return STORE_NOT_FOUND;
    rc = group_sector_claim(g, name, cur.owner_cid, session, cur.callsign, grace_s, out);
    return rc == STORE_CONFLICT ? STORE_NOT_FOUND : rc;
}

int group_sector_release(group *g, const char *name, long long session)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    if (name == NULL || strlen(name) >= STORE_SECTOR_MAX)
        return -1;
    buf_init(&op, 256);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_sector_release(&op, name, session);
    rc = propose_rc(g, &op, &rd, &res);
    buf_free(&op);
    buf_free(&res);
    return rc;
}

int group_sector_get(group *g, const char *name, store_sector *out)
{
    int rc = group_barrier(g);
    if (rc != 0)
        return rc;
    return store_sector_get(rsm_local(g->rs), name, out);
}

size_t group_token_keys(group *g, rsm_key *out, size_t cap)
{
    rsm_key k[RSM_MAX_KEYS];
    size_t n;
    if (g == NULL || g->rs == NULL)
        return 0;
    n = rsm_keys(g->rs, k, RSM_MAX_KEYS);
    rsm_keys_order(k, n, (long long)time(NULL));
    if (n > cap)
        n = cap;
    if (n > 0)
        memcpy(out, k, n * sizeof *k);
    crypto_wipe_mem(k, sizeof k);
    return n;
}

int group_token_key_rotate(group *g)
{
    buf op, res;
    rsm_rd rd;
    uint8_t key[32];
    int rc;
    if (crypto_random(key, sizeof key) != 0)
        return -1;
    buf_init(&op, 256);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_KEY_ADD);
    rsm_put_i64(&op, (long long)time(NULL));
    rsm_put_raw(&op, key, 32);
    crypto_wipe_mem(key, sizeof key);
    rc = propose_rc(g, &op, &rd, &res);
    crypto_wipe_mem(op.p, op.len);
    buf_free(&op);
    buf_free(&res);
    return rc;
}

int group_member_add(group *g, const cnet_peer *p)
{
    buf op, res;
    rsm_rd rd;
    rsm_member m;
    int rc;
    memset(&m, 0, sizeof m);
    m.id = p->id;
    m.role = (uint8_t)p->role;
    cnet_format_hostport(p->host, p->port, m.addr, sizeof m.addr);
    memcpy(m.pub, p->pub, 32);
    buf_init(&op, 1024);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_members(&op, &m, 1);
    rc = propose_rc(g, &op, &rd, &res);
    buf_free(&op);
    buf_free(&res);
    return rc;
}

int group_member_remove(group *g, uint64_t id)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 256);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_MEMBER_DEL);
    rsm_put_u64(&op, id);
    rc = propose_rc(g, &op, &rd, &res);
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int call_transfer(group *g, void *arg)
{
    raft_status st;
    uint64_t to = *(uint64_t *)arg;
    raft_status_get(raft_node_core(g->node), &st);
    if (st.role != RAFT_LEADER)
        return GROUP_ENOTLEADER;
    return raft_node_transfer(g->node, to, (uint64_t)now_ms()) == RAFT_OK ? 0 : -1;
}

int group_transfer(group *g, uint64_t to)
{
    req *r = req_new(RQ_CALL);
    int st;
    if (r == NULL)
        return -1;
    r->call = call_transfer;
    r->call_arg = &to;
    st = submit_wait(g, r);
    req_free(r);
    return st;
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */

static const char *raft_role_name(int r)
{
    switch (r) {
    case RAFT_LEADER: return "leader";
    case RAFT_CANDIDATE: return "candidate";
    case RAFT_PRECANDIDATE: return "precandidate";
    default: return "follower";
    }
}

static const char *kind_name(int k)
{
    switch (k) {
    case RAFT_VOTER: return "voter";
    case RAFT_WITNESS: return "witness";
    case RAFT_LEARNER: return "learner";
    default: return "none";
    }
}

void group_status_json(const group_status *st, buf *out)
{
    size_t i;
    buf_puts(out, "{\"id\":");
    buf_put_u64(out, st->id);
    buf_puts(out, ",\"role\":\"");
    buf_puts(out, cnet_role_name(st->role));
    buf_puts(out, "\",\"state\":\"");
    buf_puts(out, raft_role_name(st->raft_role));
    buf_puts(out, "\",\"term\":");
    buf_put_u64(out, st->term);
    buf_puts(out, ",\"leader\":");
    buf_put_u64(out, st->leader);
    buf_puts(out, ",\"writable\":");
    buf_puts(out, st->writable ? "true" : "false");
    buf_puts(out, ",\"commit\":");
    buf_put_u64(out, st->commit);
    buf_puts(out, ",\"applied\":");
    buf_put_u64(out, st->applied);
    buf_puts(out, ",\"last_index\":");
    buf_put_u64(out, st->last_index);
    buf_puts(out, ",\"snapshot_index\":");
    buf_put_u64(out, st->snap_index);
    buf_puts(out, ",\"lease_term\":");
    buf_put_u64(out, st->lease_term);
    buf_puts(out, ",\"elections\":");
    buf_put_u64(out, st->elections);
    if (st->level > 0) {
        buf_puts(out, ",\"level\":");
        buf_put_i64(out, st->level);
    }
    buf_puts(out, ",\"compat\":");
    buf_put_i64(out, st->compat);
    buf_puts(out, ",\"compat_min\":");
    buf_put_i64(out, st->compat_min);
    buf_puts(out, ",\"version\":");
    json_put_string(out, OPENFSD_VERSION);
    if (st->level_target > 0) {
        buf_puts(out, ",\"level_target\":");
        buf_put_i64(out, st->level_target);
        buf_puts(out, ",\"level_wait_ms\":");
        buf_put_i64(out, st->level_wait_ms);
    }
    if (st->halted[0]) {
        buf_puts(out, ",\"halted\":");
        json_put_string(out, st->halted);
    }
    buf_puts(out, ",\"members\":[");
    for (i = 0; i < st->n_members; i++) {
        const group_member *m = &st->members[i];
        if (i)
            buf_putc(out, ',');
        buf_puts(out, "{\"id\":");
        buf_put_u64(out, m->id);
        buf_puts(out, ",\"role\":\"");
        buf_puts(out, cnet_role_name(m->role));
        buf_puts(out, "\",\"raft\":\"");
        buf_puts(out, kind_name(m->kind));
        buf_puts(out, "\",\"addr\":\"");
        buf_puts(out, m->addr); /* numeric ip:port, validated on parse */
        buf_puts(out, "\",\"connected\":");
        buf_puts(out, m->connected ? "true" : "false");
        if (m->compat > 0) {
            buf_puts(out, ",\"compat\":");
            buf_put_i64(out, m->compat);
            buf_puts(out, ",\"compat_min\":");
            buf_put_i64(out, m->compat_min);
        }
        if (m->version[0]) {
            buf_puts(out, ",\"version\":");
            json_put_string(out, m->version);
        }
        if (st->raft_role == RAFT_LEADER) {
            buf_puts(out, ",\"match\":");
            buf_put_u64(out, m->match);
            buf_puts(out, ",\"last_ack_ms\":");
            buf_put_i64(out, m->last_ack_ms);
        }
        buf_putc(out, '}');
    }
    buf_puts(out, "]}");
}

void group_ready_json(group *g, buf *out)
{
    uint64_t node, leader, term;
    int role, writable, level;
    char halted[sizeof g->snap.halted];
    mutex_lock(&g->mu);
    node = g->snap.id;
    leader = g->snap.leader;
    term = g->snap.term;
    role = g->snap.role;
    writable = g->snap.writable;
    level = g->snap.level;
    memcpy(halted, g->snap.halted, sizeof halted);
    mutex_unlock(&g->mu);
    buf_puts(out, "{\"node\":");
    buf_put_u64(out, node);
    buf_puts(out, ",\"role\":\"");
    buf_puts(out, cnet_role_name(role));
    buf_puts(out, "\",\"leader\":");
    buf_put_u64(out, leader);
    buf_puts(out, ",\"term\":");
    buf_put_u64(out, term);
    buf_puts(out, ",\"writable\":");
    buf_puts(out, writable ? "true" : "false");
    if (level > 0) {
        buf_puts(out, ",\"level\":");
        buf_put_i64(out, level);
    }
    if (halted[0]) {
        buf_puts(out, ",\"halted\":");
        json_put_string(out, halted);
    }
    buf_putc(out, '}');
}

void group_metrics(group *g, buf *out)
{
    group_status *st = malloc(sizeof *st);
    size_t i;
    if (st == NULL)
        return;
    group_status_get(g, st);
    prom_gauge1(out, "openfsd_cluster_term", TE(server_cluster_metrics_log_term), (double)st->term);
    prom_gauge1(out, "openfsd_cluster_leader", TE(server_cluster_metrics_log_leader), (double)st->leader);
    prom_gauge1(out, "openfsd_cluster_is_leader", TE(server_cluster_metrics_log_is_leader),
                st->raft_role == RAFT_LEADER);
    prom_gauge1(out, "openfsd_cluster_writable", TE(server_cluster_metrics_log_writable), st->writable);
    if (st->level > 0)
        prom_gauge1(out, "openfsd_cluster_level", TE(server_cluster_metrics_log_level), (double)st->level);
    prom_gauge1(out, "openfsd_cluster_halted", TE(server_cluster_metrics_log_halted), st->halted[0] != 0);
    prom_gauge1(out, "openfsd_cluster_leaderless_seconds", TE(server_cluster_metrics_log_leaderless_seconds),
                (double)st->leaderless_ms / 1000.0);
    prom_counter1(out, "openfsd_cluster_elections_total", TE(server_cluster_metrics_log_elections), st->elections);
    prom_counter1(out, "openfsd_cluster_leader_changes_total", TE(server_cluster_metrics_log_leader_changes),
                  st->leader_changes);
    prom_counter1(out, "openfsd_cluster_term_changes_total", TE(server_cluster_metrics_log_term_changes),
                  st->term_changes);
    prom_gauge1(out, "openfsd_cluster_commit_index", TE(server_cluster_metrics_log_commit_index), (double)st->commit);
    prom_gauge1(out, "openfsd_cluster_applied_index", TE(server_cluster_metrics_log_applied_index),
                (double)st->applied);
    prom_gauge1(out, "openfsd_cluster_apply_lag", TE(server_cluster_metrics_log_apply_lag),
                (double)(st->commit - st->applied));
    prom_counter1(out, "openfsd_cluster_snapshots_saved_total", TE(server_cluster_metrics_log_snapshots_saved),
                  st->snapshots_saved);
    prom_counter1(out, "openfsd_cluster_snapshots_restored_total", TE(server_cluster_metrics_log_snapshots_restored),
                  st->snapshots_restored);
    prom_counter1(out, "openfsd_cluster_snapshot_chunks_sent_total",
                  TE(server_cluster_metrics_log_snapshot_chunks_sent), st->snapshot_chunks_sent);
    prom_counter1(out, "openfsd_cluster_writes_total", TE(server_cluster_metrics_log_writes), st->writes_ok);
    prom_counter1(out, "openfsd_cluster_writes_failed_total", TE(server_cluster_metrics_log_writes_failed),
                  st->writes_failed);
    prom_counter1(out, "openfsd_cluster_writes_retried_total", TE(server_cluster_metrics_log_writes_retried),
                  st->writes_retried);
    prom_counter1(out, "openfsd_cluster_forwarded_writes_total", TE(server_cluster_metrics_log_forwarded_writes),
                  st->forwards_served);
    prom_counter1(out, "openfsd_cluster_reads_total", TE(server_cluster_metrics_log_reads), st->reads_ok);
    prom_counter1(out, "openfsd_cluster_reads_failed_total", TE(server_cluster_metrics_log_reads_failed),
                  st->reads_failed);
    if (st->raft_role == RAFT_LEADER) {
        prom_head(out, "openfsd_cluster_replication_lag", "gauge", TE(server_cluster_metrics_log_replication_lag));
        for (i = 0; i < st->n_members; i++) {
            char lbl[64];
            snprintf(lbl, sizeof lbl, "node=\"%llu\"", (unsigned long long)st->members[i].id);
            prom_u64(out, "openfsd_cluster_replication_lag", lbl,
                     st->last_index > st->members[i].match ? st->last_index - st->members[i].match : 0);
        }
        prom_head(out, "openfsd_cluster_member_last_ack_seconds", "gauge",
                  TE(server_cluster_metrics_log_last_ack_seconds));
        for (i = 0; i < st->n_members; i++) {
            char lbl[64];
            snprintf(lbl, sizeof lbl, "node=\"%llu\"", (unsigned long long)st->members[i].id);
            prom_f64(out, "openfsd_cluster_member_last_ack_seconds", lbl,
                     st->members[i].last_ack_ms < 0 ? -1.0 : (double)st->members[i].last_ack_ms / 1000.0);
        }
    }
    free(st);
}
