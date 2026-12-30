/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl edge: the link to the core (registration, lease, requests,
 * directory, subscriptions, edge list) and the hooks the v2 server calls.
 * The edge-to-edge data plane is in plane.c. A relay runs only the core
 * link part (it registers and learns the directory). See ctl.h. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/compat.h"
#include "core/log.h"
#include "core/text.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "ctl/edge.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2/msg.h"

void ctl_put_sector(buf *b, const store_sector *s);
void ctl_get_sector(cr *r, store_sector *s);
void ctl_put_fp(buf *b, const store_flightplan *fp);
void ctl_get_fp(cr *r, store_flightplan *fp);

#define CORE_RETRY_US 250000u
#define MAX_PENDING 20000u

uint16_t edge_id(ctl_edge *e) { return e->c->cfg.id; }
int edge_registered(ctl_edge *e) { return e->registered; }

/* ---- the core link ------------------------------------------------------------------------ */

static void core_send(ctl_edge *e, const buf *b)
{
    if (e->registered && e->core != NULL)
        (void)link_send_buf(e->core, b);
}

static void send_register(ctl_edge *e)
{
    buf *b = &e->c->mb;
    buf_reset(b);
    cw_u8(b, CT_REGISTER);
    cw_u16(b, e->c->cfg.id);
    cw_u64(b, e->c->inc);
    cw_u8(b, e->draining ? CTL_EF_DRAINING : 0u);
    cw_str(b, e->c->region);
    cw_str(b, e->c->public_host);
    cw_u16(b, e->c->cfg.public_port);
    cw_u32(b, e->v ? (uint32_t)v2srv_cfg(e->v)->max_sessions : 0u);
    /* appended: its release (a core before them ignores them) */
    cw_u16(b, OPENFSD_COMPAT);
    cw_u16(b, OPENFSD_COMPAT_MIN);
    cw_str(b, OPENFSD_VERSION);
    (void)link_send_buf(e->core, b);
}

static void core_connect(ctl_edge *e, uint64_t now)
{
    if (e->core != NULL)
        return;
    e->registered = 0;
    if (e->c->core != NULL && !e->use_remote) {
        ctl_link *a, *b;
        link_local_pair(e->c, &a, &b);
        if (a == NULL || b == NULL)
            return;
        a->user = e;
        e->core = a;
        send_register(e);
        return;
    }
    if (e->ncores == 0)
        return;
    e->core_idx %= e->ncores;
    e->core = link_open(e->c, &e->cores[e->core_idx], CTL_LINK_CORE, LR_EDGE_CORE, e);
    e->core_opened_us = now;
    if (e->core == NULL)
        e->core_retry_us = now + CORE_RETRY_US;
}

static void add_core(ctl_edge *e, const tp_peer *p, int first)
{
    size_t i;
    for (i = 0; i < e->ncores; i++) {
        if (tp_addr_eq(&e->cores[i].addr, &p->addr) && memcmp(e->cores[i].pub, p->pub, 32) == 0) {
            if (first)
                e->core_idx = i;
            return;
        }
    }
    if (e->ncores == sizeof e->cores / sizeof e->cores[0])
        return;
    e->cores[e->ncores] = *p;
    if (first)
        e->core_idx = e->ncores;
    e->ncores++;
}

static int link_to_peer(const char *link, tp_peer *p)
{
    joinlink jl;
    udp_addr ua;
    if (joinlink_parse(slice_cstr(link), &jl) != 0 || udp_addr_parse(&ua, jl.host, jl.port != 0 ? jl.port : JOINLINK_PORT) != 0)
        return -1;
    memset(p, 0, sizeof *p);
    tp_addr_from_udp(&p->addr, &ua);
    memcpy(p->pub, jl.pub, 32);
    return 0;
}

static void pending_send_all(ctl_edge *e);

static void each_local_up(void *ctx, const v2srv_session_view *s)
{
    ctl_edge *e = ctx;
    v2srv_session_info si;
    uint8_t fac = 0, nf;
    uint32_t range, fq[V2_MAX_FREQS];
    char ip[64];
    memset(&si, 0, sizeof si);
    if (s->ip != NULL) {
        v2srv_bare_ip(s->ip, ip);
        si.ip = ip;
    }
    si.id = s->id;
    si.label = s->label;
    si.cid = s->cid;
    si.rating = s->rating;
    si.role = s->role;
    if (v2srv_atc_of(e->v, s->id, &fac, &range, &nf, fq))
        si.facility = fac;
    edge_session(e, V2SRV_SESSION_UP, &si);
}

/* A session was killed here. */
static void h_killed(void *ud, uint64_t id)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    buf *b = &e->c->mb;
    buf_reset(b);
    cw_u8(b, CT_KILLED);
    cw_u16(b, 1);
    cw_u64(b, id);
    core_send(e, b);
}

/* All that are remembered here, for a core that is new or was away. */
static void tell_killed(ctl_edge *e)
{
    size_t i;
    uint64_t id;
    for (i = 0; (id = v2srv_killed_at(e->v, i)) != 0; i++)
        h_killed(e->c, id);
}

static void on_void(ctl_edge *e, cr *r)
{
    unsigned n = cr_u16(r), i;
    for (i = 0; i < n; i++) {
        uint64_t id = cr_u64(r);
        if (r->err)
            break;
        if (id != 0 && e->v != NULL)
            v2srv_session_killed(e->v, id);
    }
}

static void on_account(ctl_edge *e, cr *r)
{
    unsigned n = cr_u16(r), i;
    for (i = 0; i < n; i++) {
        v2srv_account a;
        memset(&a, 0, sizeof a);
        a.cid = (int)(cr_u32(r) & 0x7fffffffu);
        a.epoch = cr_u32(r);
        a.why = (uint8_t)cr_u8(r);
        a.until = cr_i64(r);
        if (r->err)
            break;
        if (e->v != NULL)
            v2srv_account_told(e->v, &a);
    }
}

/* u8 n, n x fix32: the network's token keys, all of them or (-1) none. */
static int take_keys(ctl_edge *e, cr *r)
{
    ctl_keys *k = e->c->cfg.keys;
    uint8_t keys[CTL_MAX_KEYS][32];
    unsigned i, n = cr_u8(r);
    if (r->err || n == 0 || n > CTL_MAX_KEYS)
        return -1;
    memset(keys, 0, sizeof keys);
    for (i = 0; i < n; i++)
        cr_fix(r, keys[i], 32);
    if (!r->err) {
        memcpy(k->k, keys, sizeof keys);
        k->n = n;
    }
    crypto_wipe_mem(keys, sizeof keys);
    return r->err ? -1 : 0;
}

static void on_welcome(ctl_edge *e, cr *r)
{
    uint64_t term = cr_u64(r);
    (void)cr_u32(r);
    (void)cr_u16(r);
    if (take_keys(e, r) != 0)
        return;
    e->term = term;
    e->registered = 1;
    if (e->core_down_since_us) {
        log_info(TE(server_ctl_log_edge_registered_again), (unsigned)e->c->cfg.id, (unsigned long long)term,
                 (double)(ctl_now_us(e->c) - e->core_down_since_us) / 1e6);
    } else {
        log_info(TE(server_ctl_log_edge_registered), (unsigned)e->c->cfg.id, (unsigned long long)term);
    }
    e->core_down_since_us = 0;
    if (e->c->relay)
        return;
    /* Rebuild the core's soft state: sessions, subscriptions, then the
     * requests that waited. */
    if (e->v) {
        v2srv_each_local(e->v, each_local_up, e);
        tell_killed(e);
    }
    edge_subs_full(e);
    pending_send_all(e);
    e->next_load_ms = 0;
}

static void on_network(ctl_edge *e, cr *r)
{
    char name[sizeof e->network];
    cr_str(r, name, sizeof name);
    if (!r->err)
        memcpy(e->network, name, sizeof name);
}

static const char *edge_network(void *ctx)
{
    const ctl_edge *e = ctx;
    return e->network;
}

static void on_not_leader(ctl_edge *e, cr *r)
{
    char link[512];
    tp_peer p;
    cr_str(r, link, sizeof link);
    if (!r->err && link[0] && link_to_peer(link, &p) == 0) {
        add_core(e, &p, 1);
        e->use_remote = 1;
        e->core_idx_hint = 1;
        log_info(TE(server_ctl_log_core_not_leader), link);
    } else {
        e->core_idx++;
    }
}

static void on_cores(ctl_edge *e, cr *r)
{
    unsigned n = cr_u8(r), i;
    for (i = 0; i < n && !r->err; i++) {
        char link[512];
        tp_peer p;
        cr_str(r, link, sizeof link);
        if (!r->err && link_to_peer(link, &p) == 0)
            add_core(e, &p, 0);
    }
}

static void on_kill(ctl_edge *e, cr *r)
{
    uint64_t id = cr_u64(r);
    char reason[257];
    cr_str(r, reason, sizeof reason);
    if (!r->err && e->v && v2srv_has_session(e->v, id))
        (void)v2srv_kick(e->v, id, reason);
}

static void on_edgelist(ctl_edge *e, cr *r)
{
    size_t n;
    const uint8_t *p = cr_bytes(r, V2_MSG_MAX, &n);
    if (r->err || e->v == NULL)
        return;
    v2srv_set_edge_list(e->v, n ? p : NULL, n);
}

/* Where sessions live now. CT_MOVED (close = 1) closes a copy here of a
 * session the core placed on another edge. The list at registration
 * (CT_MOVED_ALL) only routes: it was made before the core heard of the
 * sessions here (registering, we tell it again), and a copy here may be
 * the newer one; if it is not, the core says so with a CT_MOVED. */
static void on_moved(ctl_edge *e, cr *r, int close)
{
    unsigned n = cr_u16(r), i;
    for (i = 0; i < n && !r->err; i++) {
        uint64_t id = cr_u64(r);
        uint16_t edge = (uint16_t)cr_u16(r);
        if (r->err)
            break;
        if (edge == 0 || edge == V2_SESSION_EDGE(id))
            ctl_map_del(&e->loc, id);
        else
            (void)ctl_map_put(&e->loc, id, edge);
        /* Resumed elsewhere while its connection here lingers: close it. */
        if (close && edge != 0 && edge != e->c->cfg.id && e->v != NULL)
            (void)v2srv_moved(e->v, id);
    }
}

/* ---- pending requests ---------------------------------------------------------------------- */

static ctl_pending *pending_new(ctl_edge *e, int kind, uint32_t timeout_ms)
{
    ctl_pending *p;
    if (e->npq == MAX_PENDING || (e->stopping && timeout_ms != 0))
        return NULL;
    if (e->npq == e->cappq) {
        size_t nc = e->cappq ? e->cappq * 2u : 64u;
        ctl_pending *np = realloc(e->pq, nc * sizeof *np);
        if (np == NULL)
            return NULL;
        e->pq = np;
        e->cappq = nc;
    }
    p = &e->pq[e->npq++];
    memset(p, 0, sizeof *p);
    p->kind = kind;
    if (++e->next_req == 0)
        e->next_req = 1;
    p->req = e->next_req;
    p->deadline_ms = timeout_ms ? ctl_now_ms(e->c) + timeout_ms : 0;
    return p;
}

/* Keep the request (sent now if the core is there, else at registration). */
static void pending_send(ctl_edge *e, ctl_pending *p)
{
    if (p->msg != NULL)
        (void)link_send(e->core, p->msg, p->len);
}

static void pending_commit(ctl_edge *e, ctl_pending *p, const buf *b)
{
    p->msg = b->err ? NULL : malloc(b->len);
    if (p->msg == NULL) { /* no memory: its time is over, and the next tick says so to whoever waits */
        p->deadline_ms = ctl_now_ms(e->c);
        p->deadline_ms += p->deadline_ms == 0; /* 0 would be never */
        return;
    }
    memcpy(p->msg, b->p, b->len);
    p->len = b->len;
    if (e->registered && e->core)
        pending_send(e, p);
}

static void pending_send_all(ctl_edge *e)
{
    size_t i;
    for (i = 0; i < e->npq && e->registered && e->core; i++)
        pending_send(e, &e->pq[i]);
}

static ctl_pending *pending_find(ctl_edge *e, uint32_t req, size_t *at)
{
    size_t i;
    for (i = 0; i < e->npq; i++) {
        if (e->pq[i].req == req) {
            *at = i;
            return &e->pq[i];
        }
    }
    return NULL;
}

static void pending_free(ctl_pending *p)
{
    crypto_wipe_mem(p->msg, p->len); /* a login's holds the password */
    free(p->msg);
    free(p->local);
}

static void pending_drop(ctl_edge *e, size_t i)
{
    pending_free(&e->pq[i]);
    memmove(&e->pq[i], &e->pq[i + 1u], (e->npq - i - 1u) * sizeof e->pq[0]);
    e->npq--;
}

typedef struct {
    v2srv_claim_done fn;
} claim_cb;

static void search_answer(ctl_edge *e, ctl_pending *p, cr *r)
{
    v2srv_candidate *all;
    size_t n = p->nlocal, i, m = 0;
    unsigned extra = r ? cr_u8(r) : 0u;
    all = calloc(n + extra + 1u, sizeof *all);
    if (all == NULL)
        return;
    if (n)
        memcpy(all, p->local, n * sizeof *all);
    for (i = 0; i < extra && r && !r->err; i++) {
        v2srv_candidate *c = &all[n + m];
        unsigned has;
        uint32_t lat, lon;
        c->id = cr_u64(r);
        c->kind = (uint8_t)cr_u8(r);
        cr_str(r, c->label, sizeof c->label);
        (void)cr_u16(r);
        has = cr_u8(r);
        lat = cr_u32(r);
        lon = cr_u32(r);
        if (r->err)
            break;
        c->dist_dnm = 0xffffffffu;
        if (has && p->have_pos) {
            uint32_t cm = world_dist_cm(p->lat, p->lon, 0, lat, lon, 0);
            c->dist_dnm = cm == UINT32_MAX ? 0xfffffffeu : cm / (V2_NM_CM / 10u);
        }
        m++;
    }
    if (e->v)
        v2srv_label_result(e->v, p->session, p->query_id, all, n + m, p->max);
    free(all);
}

static void on_reply(ctl_edge *e, unsigned type, cr *r)
{
    uint32_t req = cr_u32(r);
    size_t at;
    ctl_pending *p = pending_find(e, req, &at);
    if (p == NULL || r->err)
        return;
    switch (type) {
    case CT_AUTH_R: {
        v2srv_login_res res;
        if (p->kind != PQ_AUTH)
            return;
        res.result = (int)cr_u8(r);
        res.max_rating = (int)cr_u32(r);
        res.language[0] = '\0';
        if (!r->err && r->pos < r->n)
            cr_str(r, res.language, sizeof res.language);
        if (!r->err && r->pos < r->n && cr_u8(r) != 0 && res.result == V2SRV_LOGIN_BUSY)
            res.result = V2SRV_LOGIN_GUESSED;
        res.has_epoch = !r->err && r->pos < r->n;
        res.epoch = res.has_epoch ? cr_u32(r) : 0;
        if (r->err)
            return;
        if (p->done)
            ((void (*)(void *, const v2srv_login_res *))p->done)(p->ctx, &res);
        break;
    }
    case CT_CLAIM_R: {
        v2srv_claim_result res;
        if (p->kind != PQ_CLAIM)
            return;
        res.rc = (int)cr_u32(r);
        ctl_get_sector(r, &res.row);
        res.owner_elsewhere = (int)cr_u8(r);
        if (r->err)
            return;
        if (p->done)
            ((v2srv_claim_done)p->done)(p->ctx, &res);
        break;
    }
    case CT_HELD_R: {
        unsigned n = cr_u8(r), i;
        store_sector rows[64];
        if (p->kind != PQ_HELD)
            return;
        for (i = 0; i < n && i < 64u && !r->err; i++)
            ctl_get_sector(r, &rows[i]);
        if (r->err)
            return;
        if (p->done)
            ((v2srv_held_done)p->done)(p->ctx, rows, (int)i);
        break;
    }
    case CT_FP_R: {
        store_flightplan fp;
        int rc = (int)cr_u32(r);
        if (p->kind != PQ_FP)
            return;
        ctl_get_fp(r, &fp);
        if (r->err)
            return;
        if (p->done)
            ((v2srv_fp_done)p->done)(p->ctx, rc, &fp);
        break;
    }
    case CT_DEVKEY_R: {
        int rc = (int)cr_u32(r);
        if (p->kind != PQ_DEVKEY || r->err)
            return;
        if (p->done)
            ((void (*)(void *, int))p->done)(p->ctx, rc);
        break;
    }
    case CT_SEARCH_R:
        if (p->kind != PQ_SEARCH)
            return;
        search_answer(e, p, r);
        break;
    case CT_P2P_BLOCKS_R: {
        int rc = (int)cr_u32(r), cids[256];
        unsigned n = cr_u16(r), i;
        if (p->kind != PQ_BLOCKS && p->kind != PQ_BLOCK)
            return;
        for (i = 0; i < n && i < 256u; i++)
            cids[i] = (int)cr_u32(r);
        if (r->err)
            return;
        if (p->kind == PQ_BLOCKS && p->done)
            ((v2srv_blocks_done)p->done)(p->ctx, rc, cids, (int)i);
        break;
    }
    default:
        return;
    }
    pending_drop(e, at);
}

/* Those whose time is over; when stopping, all that somebody waits for. */
static void pending_expire(ctl_edge *e)
{
    uint32_t now = ctl_now_ms(e->c);
    size_t i = 0;
    while (i < e->npq) {
        ctl_pending *p = &e->pq[i];
        if (p->deadline_ms == 0 || (!e->stopping && (int32_t)(now - p->deadline_ms) < 0)) {
            i++;
            continue;
        }
        switch (p->kind) {
        case PQ_AUTH: {
            v2srv_login_res res;
            res.result = V2SRV_LOGIN_UNAVAILABLE;
            res.max_rating = 0;
            if (p->done)
                ((void (*)(void *, const v2srv_login_res *))p->done)(p->ctx, &res);
            break;
        }
        case PQ_CLAIM: {
            v2srv_claim_result res;
            memset(&res, 0, sizeof res);
            res.rc = -1;
            if (p->done)
                ((v2srv_claim_done)p->done)(p->ctx, &res);
            break;
        }
        case PQ_HELD:
            if (p->done)
                ((v2srv_held_done)p->done)(p->ctx, NULL, 0);
            break;
        case PQ_DEVKEY:
            if (p->done)
                ((void (*)(void *, int))p->done)(p->ctx, V2_EC_UNAVAILABLE);
            break;
        case PQ_FP:
            if (p->done)
                ((v2srv_fp_done)p->done)(p->ctx, -1, NULL);
            break;
        case PQ_SEARCH:
            search_answer(e, p, NULL);
            break;
        case PQ_BLOCKS:
            if (p->done)
                ((v2srv_blocks_done)p->done)(p->ctx, -1, NULL, 0);
            break;
        default:
            break;
        }
        pending_drop(e, i);
    }
}

/* ---- v2srv hooks: the core's services --------------------------------------------------------- */

static void h_login(void *ud, const v2srv_login_req *req, v2srv_login_done done, void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_AUTH, CTL_AUTH_TIMEOUT_MS);
    buf *b = &e->c->mb;
    if (p == NULL) {
        v2srv_login_res res;
        res.result = V2SRV_LOGIN_UNAVAILABLE;
        res.max_rating = 0;
        done(ctx, &res);
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_AUTH);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)req->cid);
    cw_bytes(b, req->secret, req->secret_len);
    cw_str(b, req->ip ? req->ip : "");
    /* A device-key login: the core checks the signature over this
     * connection's handshake hash, and that the key is registered. */
    cw_u8(b, req->device && req->hash != NULL ? 1u : 0u);
    if (req->device && req->hash != NULL)
        cw_fix(b, req->hash, 64);
    pending_commit(e, p, b);
    buf_reset(b); /* the secret */
    crypto_wipe_mem(b->p, b->cap < 4096u ? b->cap : 4096u);
}

/* Plan writes wait here while the core is away and go in order. A write
 * that arrives late (after the session filed again elsewhere) carries the
 * time of its change, and the store keeps the newer one. */
static void h_fp_put(void *ud, const store_flightplan *fp)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_FP, 0);
    buf *b = &e->c->mb;
    if (p == NULL)
        return;
    buf_reset(b);
    cw_u8(b, CT_FP_PUT);
    cw_u32(b, p->req);
    ctl_put_fp(b, fp);
    pending_commit(e, p, b);
}

static void h_fp_touch(void *ud, int cid, const char *label, long long session)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_FP, 0);
    buf *b = &e->c->mb;
    if (p == NULL)
        return;
    buf_reset(b);
    cw_u8(b, CT_FP_TOUCH);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)cid);
    cw_str(b, label);
    cw_i64(b, session);
    pending_commit(e, p, b);
}

static void h_fp_get(void *ud, int cid, const char *label, v2srv_fp_done done, void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_FP, CTL_REQ_TIMEOUT_MS);
    buf *b = &e->c->mb;
    if (p == NULL) {
        done(ctx, -1, NULL);
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_FP_GET);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)cid);
    cw_str(b, label);
    pending_commit(e, p, b);
}

static void h_claim(void *ud, const store_sector *want, long long now_ms, long long takeover, v2srv_claim_done done,
                    void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_CLAIM, done ? CTL_REQ_TIMEOUT_MS : 0u);
    buf *b = &e->c->mb;
    if (p == NULL) {
        if (done) {
            v2srv_claim_result res;
            memset(&res, 0, sizeof res);
            res.rc = -1;
            done(ctx, &res);
        }
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_CLAIM);
    cw_u32(b, p->req);
    ctl_put_sector(b, want);
    cw_i64(b, now_ms);
    cw_i64(b, takeover);
    pending_commit(e, p, b);
}

static void h_release(void *ud, const char *name, long long session)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_CLAIM, 0);
    buf *b = &e->c->mb;
    if (p == NULL)
        return;
    buf_reset(b);
    cw_u8(b, CT_RELEASE);
    cw_u32(b, p->req);
    cw_str(b, name);
    cw_i64(b, session);
    pending_commit(e, p, b);
}

static void h_held(void *ud, long long session, long long now_ms, v2srv_held_done done, void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_HELD, 30000u);
    buf *b = &e->c->mb;
    (void)now_ms;
    if (p == NULL) {
        done(ctx, NULL, 0);
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_HELD);
    cw_u32(b, p->req);
    cw_i64(b, session);
    pending_commit(e, p, b);
}

static void h_search(void *ud, uint64_t session, uint32_t query_id, const char *label, uint8_t max,
                     const v2srv_candidate *local, size_t nlocal, int have_pos, uint32_t lat, uint32_t lon)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p;
    buf *b = &e->c->mb;
    if (!e->registered || (p = pending_new(e, PQ_SEARCH, 2000u)) == NULL) {
        if (e->v)
            v2srv_label_result(e->v, session, query_id, local, nlocal, max);
        return;
    }
    p->session = session;
    p->query_id = query_id;
    p->max = max;
    p->have_pos = have_pos;
    p->lat = lat;
    p->lon = lon;
    if (nlocal) {
        p->local = malloc(nlocal * sizeof *local);
        if (p->local)
            memcpy(p->local, local, nlocal * sizeof *local);
        p->nlocal = p->local ? nlocal : 0u;
    }
    buf_reset(b);
    cw_u8(b, CT_SEARCH);
    cw_u32(b, p->req);
    cw_str(b, label);
    cw_u8(b, max);
    pending_commit(e, p, b);
}

static int h_kick(void *ud, uint64_t id, const char *reason)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    buf *b = &e->c->mb;
    if (!e->registered)
        return -1;
    buf_reset(b);
    cw_u8(b, CT_KILL_REQ);
    cw_u64(b, id);
    cw_str(b, reason ? reason : "");
    core_send(e, b);
    return 0;
}

void edge_session(ctl_edge *e, int event, const v2srv_session_info *s)
{
    buf *b = &e->c->mb;
    unsigned op = event == V2SRV_SESSION_UP ? CTL_SES_UP
                  : event == V2SRV_SESSION_UPDATE ? CTL_SES_UPDATE
                  : s->held ? CTL_SES_HELD : CTL_SES_DOWN;
    uint32_t now = ctl_now_ms(e->c), up = now;
    if (event == V2SRV_SESSION_UP) {
        if (s->resumed || !ctl_map_get(&e->up_at, s->id, &up)) {
            /* It came online here just now. Not when its UP is only told
             * again (registering with a new core leader): then a copy from
             * another edge that is shadowed here must stay, for when this
             * one, which it may have replaced, leaves. */
            plane_session_local(e, s->id);
            up = now; /* a resume here is the newest copy */
            (void)ctl_map_put(&e->up_at, s->id, up);
        }
    } else if (event == V2SRV_SESSION_DOWN) {
        plane_session_gone(e, s->id);
        ctl_map_del(&e->up_at, s->id);
    } else {
        (void)ctl_map_get(&e->up_at, s->id, &up);
    }
    buf_reset(b);
    cw_u8(b, CT_SESSION);
    cw_u8(b, op);
    cw_u64(b, s->id);
    cw_u32(b, (uint32_t)s->cid);
    cw_u8(b, (unsigned)s->role);
    cw_u8(b, (unsigned)s->rating);
    cw_str(b, s->label ? s->label : "");
    cw_u8(b, s->facility);
    cw_u32(b, now - up); /* how long it has been online here: clocks differ */
    if (op == CTL_SES_UP)
        cw_str(b, s->ip ? s->ip : "");
    core_send(e, b);
}

static void h_session(void *ud, int event, const v2srv_session_info *s) { edge_session(((ctl *)ud)->edge, event, s); }

static int h_route(void *ud, uint64_t to, const uint8_t *msg, size_t n)
{
    return plane_route(((ctl *)ud)->edge, to, 0, msg, n);
}

static void h_broadcast(void *ud, int who, const uint8_t *msg, size_t n)
{
    plane_broadcast(((ctl *)ud)->edge, who, msg, n);
}

static void h_name(void *ud, uint64_t to, uint64_t session, uint8_t kind, const char *label, uint32_t slot)
{
    plane_name(((ctl *)ud)->edge, to, session, kind, label, slot);
}

static int h_remote_atc(void *ud, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq,
                        uint32_t *freq_khz)
{
    return plane_remote_atc(((ctl *)ud)->edge, id, facility, range_nm, nfreq, freq_khz);
}

static int h_remote_info(void *ud, uint64_t id, uint8_t *role, uint8_t *rating)
{
    return plane_remote_info(((ctl *)ud)->edge, id, role, rating);
}

static void h_devkey_put(void *ud, int cid, uint32_t epoch, const uint8_t pub[32], const char *name,
                         void (*done)(void *ctx, int rc), void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_DEVKEY, CTL_REQ_TIMEOUT_MS);
    buf *b = &e->c->mb;
    if (p == NULL) {
        done(ctx, V2_EC_UNAVAILABLE);
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_DEVKEY);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)cid);
    cw_fix(b, pub, 32);
    cw_str(b, name ? name : "");
    cw_u32(b, epoch);
    pending_commit(e, p, b);
}

/* ---- peer to peer across edges: the core issues, we rendezvous ---------------------------------- */

static void h_p2p_want(void *ud, const v2srv_p2p_party *me, uint64_t other, uint64_t ticket)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    buf *b = &e->c->mb;
    buf_reset(b);
    cw_u8(b, CT_P2P_WANT);
    cw_u64(b, me->session);
    cw_u64(b, other);
    cw_u64(b, ticket);
    cw_u32(b, (uint32_t)me->cid);
    cw_fix(b, me->tpub, 32);
    cw_u8(b, me->mode);
    cw_str(b, me->group);
    cw_u8(b, me->nt);
    core_send(e, b);
}

static void p2p_end(ctl_edge *e, uint64_t ticket, uint64_t other, uint8_t reason)
{
    buf *b = &e->c->mb;
    buf_reset(b);
    cw_u8(b, CT_P2P_END);
    cw_u64(b, ticket);
    cw_u64(b, other);
    cw_u8(b, reason);
    core_send(e, b);
}

static void h_p2p_end(void *ud, uint64_t ticket, uint64_t other, uint8_t reason)
{
    p2p_end(((ctl *)ud)->edge, ticket, other, reason);
}

static uint32_t h_remote_slot(void *ud, uint64_t id) { return plane_remote_slot(((ctl *)ud)->edge, id); }

static void h_p2p_blocks(void *ud, int cid, v2srv_blocks_done done, void *ctx)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_BLOCKS, CTL_REQ_TIMEOUT_MS);
    buf *b = &e->c->mb;
    if (p == NULL) {
        done(ctx, -1, NULL, 0);
        return;
    }
    p->done = (ctl_fn)done;
    p->ctx = ctx;
    buf_reset(b);
    cw_u8(b, CT_P2P_BLOCKS);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)cid);
    pending_commit(e, p, b);
}

static void h_p2p_block_put(void *ud, int cid, int blocked, int on)
{
    ctl_edge *e = ((ctl *)ud)->edge;
    ctl_pending *p = pending_new(e, PQ_BLOCK, 0); /* kept (and resent) until the core has it */
    buf *b = &e->c->mb;
    if (p == NULL)
        return;
    buf_reset(b);
    cw_u8(b, CT_P2P_BLOCK);
    cw_u32(b, p->req);
    cw_u32(b, (uint32_t)cid);
    cw_u32(b, (uint32_t)blocked);
    cw_u8(b, on ? 1u : 0u);
    pending_commit(e, p, b);
}

static void on_p2p_ticket(ctl_edge *e, cr *r)
{
    uint64_t ticket = cr_u64(r), mine = cr_u64(r), other = cr_u64(r);
    size_t n;
    const uint8_t *t = cr_bytes(r, V2_MSG_MAX, &n);
    (void)mine;
    if (r->err || t == NULL || e->v == NULL)
        return;
    if (v2srv_p2p_ticket_in(e->v, t, n) != 0)
        p2p_end(e, ticket, other, V2_REVOKE_ENDED); /* not for us now: the other side lets go too */
}

void edge_hooks(ctl_edge *e, v2srv_config *vc, int remote_core)
{
    e->remote_core = remote_core;
    vc->hooks.session = h_session;
    vc->hooks.killed = h_killed;
    vc->hooks.route = h_route;
    vc->hooks.broadcast = h_broadcast;
    vc->hooks.name = h_name;
    vc->hooks.remote_atc = h_remote_atc;
    vc->hooks.remote_info = h_remote_info;
    vc->hooks.search = h_search;
    vc->hooks.kick = h_kick;
    vc->hooks.p2p_want = h_p2p_want;
    vc->hooks.p2p_end = h_p2p_end;
    vc->hooks.remote_slot = h_remote_slot;
    /* Sectors always through the core (in-process for an all-in-one), which
     * knows whether an owner is online on some other edge. */
    vc->authority.ud = e->c;
    vc->authority.claim = h_claim;
    vc->authority.release = h_release;
    vc->held = h_held;
    vc->held_ud = e->c;
    /* Plans too: every copy of a session writes through the core, this
     * node's own included, in the order the core gets them; the store keeps
     * the newest change (store_fp_put). */
    vc->hooks.fp_put = h_fp_put;
    vc->hooks.fp_touch = h_fp_touch;
    vc->hooks.fp_get = h_fp_get;
    edge_voice_hooks(vc);
    if (remote_core) {
        vc->hooks.login = h_login;
        vc->hooks.devkey_put = h_devkey_put;
        vc->hooks.p2p_blocks = h_p2p_blocks;
        vc->hooks.p2p_block_put = h_p2p_block_put;
        vc->network = edge_network;
        vc->network_ctx = e;
        vc->token_keys = ctl_token_keys;
        vc->token_keys_ud = e->c->cfg.keys;
        vc->db = NULL;
    }
}

/* ---- subscriptions ------------------------------------------------------------------------------- */

static void subs_mark(ctl_edge *e, uint32_t lat, uint32_t lon, uint32_t range_cm, uint32_t now)
{
    /* Binary angles: lat = (deg + 90) * 2^32 / 360, lon = deg * 2^32 / 360. */
    double lat_deg = (double)lat * (360.0 / 4294967296.0) - 90.0;
    double r_deg = (double)range_cm / (double)V2_NM_CM / 60.0;
    double rlon = 0.0;
    long la0, la1, lo0, lo1, la, lo;
    double cell_deg = 360.0 / 256.0;
    int i;
    /* Distances are measured with the cosine of the mean latitude, so the
     * circle is widest somewhat nearer the pole than its centre. */
    for (i = 0; i <= 16; i++) {
        double up = r_deg * i / 16.0, c = cos((fabs(lat_deg) + up / 2.0) * 3.14159265358979 / 180.0);
        double half = c > 0.02 ? sqrt(r_deg * r_deg - up * up) / c : 360.0;
        if (fabs(lat_deg) + up > 90.0)
            break;
        if (half > rlon)
            rlon = half;
    }
    la0 = (long)floor((lat_deg + 90.0 - r_deg) / cell_deg);
    la1 = (long)floor((lat_deg + 90.0 + r_deg) / cell_deg);
    if (la0 < 0)
        la0 = 0;
    if (la1 > 255)
        la1 = 255;
    if (rlon >= 180.0) {
        lo0 = 0;
        lo1 = 255;
    } else {
        double lon_deg = (double)lon * (360.0 / 4294967296.0);
        lo0 = (long)floor((lon_deg - rlon) / cell_deg);
        lo1 = (long)floor((lon_deg + rlon) / cell_deg);
    }
    for (la = la0; la <= la1; la++)
        for (lo = lo0; lo <= lo1; lo++)
            e->want_ms[((unsigned)la << 8) | ((unsigned)lo & 0xffu)] = now ? now : 1u;
}

static void subs_flush(ctl_edge *e, int reset)
{
    buf *b = &e->c->mb2;
    uint32_t now = ctl_now_ms(e->c);
    unsigned c, n = 0;
    size_t count_at;
    buf_reset(b);
    cw_u8(b, CT_SUBS);
    cw_u8(b, reset ? 1u : 0u);
    count_at = b->len;
    cw_u16(b, 0);
    for (c = 0; c < CTL_CELLS; c++) {
        int want = e->want_ms[c] != 0 && (int32_t)(now - e->want_ms[c]) <= (int32_t)CTL_CELL_KEEP_MS;
        int has = (int)(((unsigned)e->my_cells[c >> 3] >> (c & 7u)) & 1u);
        if (!want && e->want_ms[c] != 0)
            e->want_ms[c] = 0;
        if (want == has && !(reset && want))
            continue;
        if (want)
            e->my_cells[c >> 3] = (uint8_t)(e->my_cells[c >> 3] | (1u << (c & 7u)));
        else
            e->my_cells[c >> 3] = (uint8_t)(e->my_cells[c >> 3] & ~(1u << (c & 7u)));
        if (n == 3000u) {
            b->p[count_at] = (char)(n >> 8);
            b->p[count_at + 1u] = (char)n;
            core_send(e, b);
            buf_reset(b);
            cw_u8(b, CT_SUBS);
            cw_u8(b, 0);
            count_at = b->len;
            cw_u16(b, 0);
            n = 0;
        }
        cw_u16(b, c);
        cw_u8(b, want ? 1u : 0u);
        n++;
    }
    if (n == 0 && !reset)
        return;
    b->p[count_at] = (char)(n >> 8);
    b->p[count_at + 1u] = (char)n;
    core_send(e, b);
}

void edge_subs_full(ctl_edge *e) { subs_flush(e, 1); }

/* Cells our observers need: each one's range (pilots) or scope (ATC: around
 * its position and each of its visibility centres), plus the margin, so
 * aircraft are here before they come into view, and at least the tenth of
 * the range beyond it to which they stay in view. */
static void subs_update(ctl_edge *e)
{
    world *w = e->w;
    uint32_t s, cap = world_cap(w), now = ctl_now_ms(e->c);
    uint32_t margin = e->c->cfg.margin_nm * V2_NM_CM;
    for (s = 0; s < cap; s++) {
        const world_ent *x = world_get(w, s);
        uint32_t lat, lon, range;
        int32_t alt;
        unsigned k;
        if (x == NULL || (x->flags & WE_REMOTE) || !(x->flags & (WE_V2 | WE_FSD)))
            continue;
        if (!world_pass_pos(w, s, &lat, &lon, &alt))
            continue;
        range = x->info.kind != V2_ROLE_PILOT && x->scope.range_cm > 0 ? x->scope.range_cm : WORLD_PILOT_RANGE_CM;
        range += range / 10u > margin ? range / 10u : margin; /* a scope keeps what it saw for a tenth more */
        subs_mark(e, lat, lon, range, now);
        for (k = 0; k < x->nvis; k++)
            subs_mark(e, x->vis_lat[k], x->vis_lon[k], range, now);
    }
    subs_flush(e, 0);
}

/* ---- load and positions --------------------------------------------------------------------------------- */

typedef struct {
    buf *b;
    unsigned n;
} pos_ctx;

static void each_pos(void *ctx, const v2srv_session_view *s)
{
    pos_ctx *p = ctx;
    double la = (s->lat + 90.0) * (4294967296.0 / 360.0), lo = s->lon * (4294967296.0 / 360.0);
    if (!s->has_pos || p->n >= 1500u)
        return;
    cw_u64(p->b, s->id);
    cw_u32(p->b, (uint32_t)(int64_t)la);
    cw_u32(p->b, (uint32_t)(int32_t)(int64_t)lo);
    cw_u32(p->b, (uint32_t)s->altitude_ft);
    cw_u16(p->b, (unsigned)(s->groundspeed_kt < 0 ? 0 : s->groundspeed_kt));
    cw_u16(p->b, (unsigned)(s->heading < 0 ? 0 : s->heading));
    p->n++;
}

static void send_load(ctl_edge *e)
{
    buf *b = &e->c->mb;
    uint32_t sessions = 0, maxs = 0, pps = 0;
    unsigned up = 0;
    size_t i;
    if (e->v) {
        v2srv_stats st;
        v2srv_get_stats(e->v, &st);
        sessions = (uint32_t)st.sessions;
        maxs = (uint32_t)v2srv_cfg(e->v)->max_sessions;
        pps = (uint32_t)st.rx_pps;
    }
    for (i = 0; i < e->npeers; i++)
        up += e->peers[i]->used && plane_peer_up(e, e->peers[i]) ? 1u : 0u;
    buf_reset(b);
    cw_u8(b, CT_LOAD);
    cw_u32(b, sessions);
    cw_u32(b, maxs);
    cw_u32(b, pps);
    cw_u8(b, e->draining ? CTL_EF_DRAINING : 0u);
    cw_u32(b, up);
    core_send(e, b);
}

static void send_pos(ctl_edge *e)
{
    buf *b = &e->c->mb2;
    pos_ctx p;
    size_t count_at;
    if (e->v == NULL)
        return;
    buf_reset(b);
    cw_u8(b, CT_POS);
    count_at = b->len;
    cw_u16(b, 0);
    p.b = b;
    p.n = 0;
    v2srv_each_local(e->v, each_pos, &p);
    b->p[count_at] = (char)(p.n >> 8);
    b->p[count_at + 1u] = (char)p.n;
    if (p.n)
        core_send(e, b);
}

/* ---- events -------------------------------------------------------------------------------------------- */

void edge_on_msg(ctl_edge *e, ctl_link *l, const uint8_t *p, size_t n)
{
    cr r;
    unsigned type;
    cr_init(&r, p, n);
    type = cr_u8(&r);
    if (l->role != LR_EDGE_CORE) {
        plane_on_msg(e, l, type, &r);
        return;
    }
    if (l != e->core)
        return;
    switch (type) {
    case CT_WELCOME: on_welcome(e, &r); break;
    case CT_NETWORK: on_network(e, &r); break;
    case CT_NOT_LEADER: on_not_leader(e, &r); link_close(l, TE(server_ctl_log_closed_not_leader)); break;
    case CT_CORES: on_cores(e, &r); break;
    case CT_DIR: plane_on_dir(e, &r); break;
    case CT_EDGELIST: on_edgelist(e, &r); break;
    case CT_SUBS_PUSH: plane_on_subs(e, &r); break;
    case CT_MOVED: on_moved(e, &r, 1); break;
    case CT_MOVED_ALL: on_moved(e, &r, 0); break;
    case CT_KILL: on_kill(e, &r); break;
    case CT_VOID: on_void(e, &r); break;
    case CT_ACCOUNT: on_account(e, &r); break;
    case CT_P2P_TICKET: on_p2p_ticket(e, &r); break;
    case CT_P2P_REVOKE: {
        uint64_t t = cr_u64(&r);
        unsigned why = cr_u8(&r);
        if (!r.err && e->v != NULL)
            v2srv_p2p_revoke_in(e->v, t, (uint8_t)why);
        break;
    }
    case CT_KEYS: (void)take_keys(e, &r); break;
    case CT_AUTH_R:
    case CT_CLAIM_R:
    case CT_HELD_R:
    case CT_FP_R:
    case CT_DEVKEY_R:
    case CT_P2P_BLOCKS_R:
    case CT_SEARCH_R: on_reply(e, type, &r); break;
    default: break;
    }
}

void edge_on_up(ctl_edge *e, ctl_link *l)
{
    if (l->role == LR_EDGE_CORE) {
        if (l == e->core)
            send_register(e);
        return;
    }
    plane_on_up(e, l);
}

void edge_on_down(ctl_edge *e, ctl_link *l)
{
    if (l->role == LR_EDGE_CORE) {
        if (l != e->core)
            return;
        e->core = NULL;
        if (e->registered)
            log_warn(TE(server_ctl_log_edge_lost_core), (unsigned)e->c->cfg.id);
        e->registered = 0;
        if (e->core_down_since_us == 0)
            e->core_down_since_us = ctl_now_us(e->c);
        e->core_reconnects++;
        if (e->core_idx_hint)
            e->core_idx_hint = 0; /* NOT_LEADER named the next one */
        else
            e->core_idx++;
        e->core_retry_us = ctl_now_us(e->c) + CORE_RETRY_US;
        return;
    }
    plane_on_down(e, l);
}

void edge_tick(ctl_edge *e, uint64_t now_us)
{
    uint32_t now = (uint32_t)(now_us / 1000u);
    if (e->core == NULL && now_us >= e->core_retry_us)
        core_connect(e, now_us);
    if (e->core != NULL && !e->core->up && e->core->kind == LK_TP && now_us - e->core_opened_us > CTL_LINK_UP_TIMEOUT_US)
        link_close(e->core, TE(server_ctl_log_closed_no_answer));
    if (e->registered && (int32_t)(now - e->next_load_ms) >= 0) {
        send_load(e);
        e->next_load_ms = now + CTL_LOAD_MS;
    }
    if (e->registered && (int32_t)(now - e->next_pos_ms) >= 0) {
        send_pos(e);
        e->next_pos_ms = now + CTL_POS_MS;
    }
    pending_expire(e);
    if (!e->c->relay) {
        plane_tick(e, now_us);
        edge_voice_tick(e, now_us);
    }
}

int edge_busy(const ctl_edge *e) { return !e->registered || e->npq > 0; }

void edge_pass(ctl_edge *e)
{
    if (e->w == NULL)
        return;
    subs_update(e);
    plane_pass(e);
}

void edge_drain(ctl_edge *e)
{
    e->draining = 1;
    e->next_load_ms = 0;
    log_info(TE(server_ctl_log_edge_draining), (unsigned)e->c->cfg.id);
}

size_t edge_to_move(ctl_edge *e)
{
    v2srv_stats vs;
    size_t i;
    for (i = 0; i < e->npeers; i++) {
        const ctl_peer *p = e->peers[i];
        if (p->role == CTL_ROLE_EDGE && !(p->flags & CTL_DF_DRAINING) && plane_peer_up(e, p))
            break;
    }
    if (i == e->npeers || e->v == NULL)
        return 0;
    v2srv_get_stats(e->v, &vs);
    return vs.sessions;
}

/* ---- lifecycle --------------------------------------------------------------------------------------------- */

ctl_edge *edge_new(ctl *c)
{
    ctl_edge *e = calloc(1, sizeof *e);
    size_t i;
    if (e == NULL)
        return NULL;
    e->c = c;
    for (i = 0; i < c->cfg.ncores; i++)
        add_core(e, &c->cfg.cores[i], 0);
    e->core_idx = 0;
    e->use_remote = c->core == NULL;
    if (!c->relay) {
        e->want_ms = calloc(CTL_CELLS, sizeof *e->want_ms);
        e->my_cells = calloc(CTL_CELLS / 8u, 1);
        if (e->want_ms == NULL || e->my_cells == NULL) {
            edge_free(e);
            return NULL;
        }
    }
    buf_init(&e->dg, 2048);
    return e;
}

void edge_attach(ctl_edge *e, v2srv *v)
{
    if (e->w && v == NULL)
        world_set_forward_hook(e->w, NULL, NULL);
    e->v = v;
    e->w = v ? v2srv_world(v) : NULL;
    if (e->w)
        world_set_forward_hook(e->w, plane_forward_hook, e);
    edge_voice_attach(e);
}

/* The v2 server stops after this: whatever waits there for the core hears now
 * that nothing comes, and so does whatever asks from now on. */
void edge_stop(ctl_edge *e)
{
    e->stopping = 1;
    pending_expire(e);
    edge_attach(e, NULL);
}

void edge_free(ctl_edge *e)
{
    size_t i;
    if (e == NULL)
        return;
    if (e->w)
        world_set_forward_hook(e->w, NULL, NULL);
    for (i = 0; i < e->npq; i++)
        pending_free(&e->pq[i]);
    free(e->pq);
    edge_voice_free(e);
    plane_free(e);
    free(e->want_ms);
    free(e->my_cells);
    ctl_map_free(&e->loc);
    ctl_map_free(&e->up_at);
    buf_free(&e->dg);
    free(e);
}

void edge_stats(ctl_edge *e, ctl_stats *st)
{
    size_t i;
    unsigned c;
    st->registered = e->registered;
    st->core_term = e->term;
    st->core_reconnects = e->core_reconnects;
    st->pending = e->npq;
    st->core_down_ms = e->core_down_since_us ? (long long)((ctl_now_us(e->c) - e->core_down_since_us) / 1000u) : 0;
    if (e->my_cells)
        for (c = 0; c < CTL_CELLS / 8u; c++) {
            unsigned x = e->my_cells[c];
            while (x) {
                st->subscribed_cells++;
                x &= x - 1u;
            }
        }
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        if (!p->used || !(p->flags & CTL_DF_ALIVE))
            continue;
        if (p->role == CTL_ROLE_RELAY) {
            st->relays++;
            st->relays_up += p->out != NULL && p->out->up ? 1u : 0u;
        } else {
            st->peers++;
            st->peers_up += plane_peer_up(e, p) ? 1u : 0u;
        }
    }
    plane_stats(e, st);
    edge_voice_stats(e, &st->voice);
}

static void put_u(buf *b, unsigned long long v)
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

static void voice_metrics(const ctl_voice_stats *st, buf *out)
{
    const struct {
        const char *head;
        unsigned long long n;
    } row[] = {
        {"# TYPE openfsd_edge_voice_transmissions gauge\nopenfsd_edge_voice_transmissions{dir=\"out\"} ", st->tx_out},
        {"openfsd_edge_voice_transmissions{dir=\"in\"} ", st->tx_in},
        {"# TYPE openfsd_edge_voice_interest gauge\nopenfsd_edge_voice_interest{of=\"own\"} ", st->own_cells},
        {"openfsd_edge_voice_interest{of=\"peers\"} ", st->peer_cells},
        {"# TYPE openfsd_edge_voice_couplers gauge\nopenfsd_edge_voice_couplers{of=\"own\"} ", st->own_couplers},
        {"openfsd_edge_voice_couplers{of=\"peers\"} ", st->peer_couplers},
        {"# TYPE openfsd_edge_voice_lossy_peers gauge\nopenfsd_edge_voice_lossy_peers ", st->lossy},
        {"# TYPE openfsd_edge_voice_mutes gauge\nopenfsd_edge_voice_mutes ", st->mutes},
        {"# TYPE openfsd_edge_voice_unsure_total counter\nopenfsd_edge_voice_unsure_total ", st->unsure},
        {"# TYPE openfsd_edge_voice_frames_total counter\nopenfsd_edge_voice_frames_total{dir=\"out\"} ",
         st->frames_out},
        {"openfsd_edge_voice_frames_total{dir=\"in\"} ", st->frames_in},
        {"# TYPE openfsd_edge_voice_datagrams_total counter\nopenfsd_edge_voice_datagrams_total{dir=\"out\"} ",
         st->datagrams_out},
        {"openfsd_edge_voice_datagrams_total{dir=\"in\"} ", st->datagrams_in},
        {"# TYPE openfsd_edge_voice_bytes_total counter\nopenfsd_edge_voice_bytes_total{dir=\"out\"} ", st->bytes_out},
        {"openfsd_edge_voice_bytes_total{dir=\"in\"} ", st->bytes_in},
        {"# TYPE openfsd_edge_voice_dropped_total counter\nopenfsd_edge_voice_dropped_total{reason=\"path\"} ",
         st->dropped_path},
        {"openfsd_edge_voice_dropped_total{reason=\"unknown\"} ", st->dropped_unknown},
        {"openfsd_edge_voice_dropped_total{reason=\"limit\"} ", st->dropped_limit},
        {"openfsd_edge_voice_dropped_total{reason=\"malformed\"} ", st->dropped_malformed},
    };
    size_t i;
    for (i = 0; i < sizeof row / sizeof row[0]; i++) {
        buf_puts(out, row[i].head);
        put_u(out, row[i].n);
        buf_putc(out, '\n');
    }
}

void edge_metrics(ctl_edge *e, buf *out)
{
    ctl_stats st;
    memset(&st, 0, sizeof st);
    edge_stats(e, &st);
    buf_puts(out, "# TYPE openfsd_edge_registered gauge\nopenfsd_edge_registered ");
    put_u(out, (unsigned)st.registered);
    buf_puts(out, "\n# TYPE openfsd_edge_core_down_ms gauge\nopenfsd_edge_core_down_ms ");
    put_u(out, (unsigned long long)st.core_down_ms);
    buf_puts(out, "\n# TYPE openfsd_edge_peers gauge\nopenfsd_edge_peers{state=\"known\"} ");
    put_u(out, st.peers);
    buf_puts(out, "\nopenfsd_edge_peers{state=\"up\"} ");
    put_u(out, st.peers_up);
    buf_puts(out, "\n# TYPE openfsd_edge_relays gauge\nopenfsd_edge_relays{state=\"known\"} ");
    put_u(out, st.relays);
    buf_puts(out, "\nopenfsd_edge_relays{state=\"up\"} ");
    put_u(out, st.relays_up);
    buf_puts(out, "\n# TYPE openfsd_edge_subscribed_cells gauge\nopenfsd_edge_subscribed_cells ");
    put_u(out, st.subscribed_cells);
    buf_puts(out, "\n# TYPE openfsd_edge_aircraft gauge\nopenfsd_edge_aircraft{dir=\"published\"} ");
    put_u(out, st.pubs);
    buf_puts(out, "\nopenfsd_edge_aircraft{dir=\"remote\"} ");
    put_u(out, st.remote);
    buf_puts(out, "\n# TYPE openfsd_edge_states_total counter\nopenfsd_edge_states_total{dir=\"out\"} ");
    put_u(out, st.states_out);
    buf_puts(out, "\nopenfsd_edge_states_total{dir=\"in\"} ");
    put_u(out, st.states_in);
    buf_puts(out, "\nopenfsd_edge_states_total{dir=\"resent\"} ");
    put_u(out, st.states_resent);
    buf_puts(out, "\n# TYPE openfsd_edge_routed_total counter\nopenfsd_edge_routed_total{dir=\"out\"} ");
    put_u(out, st.routed_out);
    buf_puts(out, "\nopenfsd_edge_routed_total{dir=\"in\"} ");
    put_u(out, st.routed_in);
    buf_puts(out, "\n# TYPE openfsd_edge_path_switches_total counter\nopenfsd_edge_path_switches_total ");
    put_u(out, st.path_switches);
    buf_puts(out, "\n# TYPE openfsd_edge_core_reconnects_total counter\nopenfsd_edge_core_reconnects_total ");
    put_u(out, st.core_reconnects);
    buf_puts(out, "\n# TYPE openfsd_edge_pending_requests gauge\nopenfsd_edge_pending_requests ");
    put_u(out, st.pending);
    buf_putc(out, '\n');
    if (st.voice.on)
        voice_metrics(&st.voice, out);
}
