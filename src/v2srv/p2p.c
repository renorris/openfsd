/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server-vetted peer to peer: tickets (core), rendezvous and spot checks
 * (edge). See p2p.h and docs/p2p.md. Loop thread only, except the store
 * jobs (device keys, blocks), which find their session again by id. */
#include "v2srv/p2p.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "v2/p2p.h"

#define RANGE_HYST_PCT 120u        /* a ticket survives up to 120% of the range */
#define RENEW_LEFT_S 60u           /* renew while less than this is left */
#define NEW_PER_PASS 4u            /* new tickets per session per pass */
#define QUERY_MAX 64u
#define SAMPLE_PER_S 0.5           /* spot-check reports per reporter: 1 per 2 s, bursts of 4 */
#define SAMPLE_BURST 4.0
#define SAMPLE_TOL_MIN_CM 5000u    /* 50 m on top of 1.5 x the sender's uplink position budget */
#define SUSPEND_REPORTERS 2u       /* distinct reporters of mismatches before P2P is suspended */
#define BAD_LIMIT 5                /* refused-message strikes: not in good standing */

typedef struct v2s_ticket v2s_ticket;
struct v2s_ticket {
    uint64_t id;
    uint64_t a, b;                 /* a: the Noise initiator (the lower session id) */
    uint8_t key_a[32], key_b[32];
    uint32_t not_before, not_after;
    uint8_t path_a, path_b;        /* PEER_STATUS from a (b): how it receives the other */
    uint8_t remote;                /* the other party is on another edge (the core issued it) */
    long long renew_asked;         /* remote: when renewal was last asked for (wall ms) */
};

struct v2s_p2p_sess {
    uint8_t tpub[32];              /* the client's transport static key */
    tp_addr refl;                  /* reflexive address: what our transport sees */
    uint8_t have_refl;
    tp_addr local[V2S_P2P_MAX_LOCAL];
    uint8_t nlocal;
    uint8_t mode;                  /* V2_P2P_* (off until the client says otherwise) */
    char group[V2_P2P_GROUP_MAX + 1];
    uint8_t have_dev;              /* a device key is registered in this session */
    uint8_t dev[32];
    int blocks[V2S_P2P_MAX_BLOCKS];/* accounts this account blocked */
    size_t nblocks;
    uint8_t blocks_loaded;
    v2s_ticket *t[V2S_P2P_MAX_PEERS];
    uint8_t nt;
    uint32_t direct[V2S_P2P_MAX_PEERS]; /* observers that get this session's state directly */
    uint8_t ndirect;
    /* limits (token buckets, refilled lazily) */
    double req_tok, rdv_tok, blk_tok, smp_tok;
    long long req_t, rdv_t, blk_t, sample_t;
    /* standing */
    unsigned mismatches;
    uint64_t reporters[SUSPEND_REPORTERS];
    uint8_t nreporters;
    uint8_t suspended;
    /* remote candidates asked for (hooks.p2p_want), at most once per 2 s each */
    uint64_t asked[8];
    long long asked_t[8];
};

typedef struct {
    uint8_t tk[32];                /* the token key it derives from */
    uint8_t pub[32], sec[64];
} sign_key;

struct v2s_p2p {
    v2s_idmap tickets;             /* id -> v2s_ticket */
    size_t nt;
    sign_key kc[V2S_TOKEN_KEYS];   /* derived ticket keys, most recent first */
    size_t nkc;
    buf tb;                        /* ticket encoding */
};

typedef struct v2s_p2p_sess psess;

static void send_candidates_remote(v2srv *v, uint64_t to, v2s_sess *from, uint64_t id);

/* ---- small helpers ------------------------------------------------------------------ */

static void p2p_random(v2srv *v, void *out, size_t n)
{
    if (v->cfg.random)
        v->cfg.random(v->cfg.random_ud, out, n);
    else if (crypto_random(out, n) != 0)
        memset(out, 0, n);
}

static uint32_t unix_s(const v2srv *v) { return (uint32_t)(v2s_unix_ms(v) / 1000); }

static int take(double *tok, long long *t, long long now, double per_s, double burst)
{
    if (*t == 0) {
        *tok = burst;
        *t = now;
    }
    *tok += (double)(now - *t) * per_s / 1000.0;
    if (*tok > burst)
        *tok = burst;
    *t = now;
    if (*tok < 1.0)
        return 0;
    *tok -= 1.0;
    return 1;
}

static psess *ps(const v2s_sess *s) { return s ? s->p2p : NULL; }

static uint64_t other_of(const v2s_ticket *t, uint64_t id) { return t->a == id ? t->b : t->a; }

/* The world slot of a session: ours, or one another edge publishes here. */
static uint32_t slot_of(v2srv *v, uint64_t id)
{
    v2s_sess *o = v2s_find(v, id);
    if (o != NULL)
        return o->slot;
    return v->cfg.hooks.remote_slot ? v->cfg.hooks.remote_slot(v->cfg.hooks.ud, id) : WORLD_NONE;
}

/* The account of a session here or elsewhere (0: unknown). */
static int cid_of(v2srv *v, uint64_t id)
{
    v2s_sess *o = v2s_find(v, id);
    uint32_t slot;
    world_ent *e;
    if (o != NULL)
        return o->cid;
    slot = slot_of(v, id);
    e = slot != WORLD_NONE ? world_get(v->wd, slot) : NULL;
    return e != NULL ? (int)e->info.cid : 0;
}

static uint32_t range_cm(const v2srv *v)
{
    double nm = v->cfg.p2p_range_nm > 0 ? v->cfg.p2p_range_nm : 5.0;
    if (nm > 50.0)
        nm = 50.0;
    return (uint32_t)(nm * (double)V2_NM_CM);
}

static unsigned peer_cap(const v2srv *v)
{
    unsigned c = v->cfg.p2p_peer_cap ? v->cfg.p2p_peer_cap : 8u;
    return c > V2S_P2P_MAX_PEERS ? V2S_P2P_MAX_PEERS : c;
}

static uint32_t lifetime_s(const v2srv *v)
{
    uint32_t l = v->cfg.p2p_ticket_s ? v->cfg.p2p_ticket_s : 300u;
    return l < 2u * RENEW_LEFT_S ? 2u * RENEW_LEFT_S : l;
}

/* ---- ticket keys: Ed25519 derived from the token keys --------------------------------- */

void v2s_ticket_key(const uint8_t token_key[32], uint8_t pub[32], uint8_t sec[64])
{
    static const char label[] = "openfsd p2p ticket key v1";
    uint8_t seed[32];
    blake2b(seed, sizeof seed, token_key, 32, (const uint8_t *)label, sizeof label - 1u);
    ed25519_keypair(pub, sec, seed);
    crypto_wipe_mem(seed, sizeof seed);
}

int v2s_ticket_sign(const uint8_t sec[64], v2_msg *m, buf *out)
{
    static const uint8_t zero[V2_SIG_LEN] = {0};
    uint8_t sig[V2_SIG_LEN];
    size_t len;
    if (m->type != V2_MSG_PEER_TICKET)
        return -1;
    m->u.ticket.sig = slice_make((const char *)zero, sizeof zero);
    m->ext = slice_make(NULL, 0);
    buf_reset(out);
    if (v2_msg_encode(out, m) != V2_MSG_OK || out->err ||
        v2_ticket_signed_len((const uint8_t *)out->p, out->len, &len) != 0 || len + V2_SIG_LEN != out->len)
        return -1;
    ed25519_sign(sig, sec, (const uint8_t *)out->p, len);
    memcpy(out->p + len, sig, sizeof sig);
    m->u.ticket.sig = slice_make(out->p + len, V2_SIG_LEN);
    return 0;
}

int v2s_ticket_verify(const uint8_t (*pubs)[32], size_t npubs, uint32_t now_s, const uint8_t *p, size_t n,
                      v2_msg *out)
{
    size_t i, len;
    const v2_ticket *t = &out->u.ticket;
    if (v2_ticket_signed_len(p, n, &len) != 0 || v2_msg_decode(slice_make((const char *)p, n), out) != V2_MSG_OK)
        return -1;
    /* The signature covers everything but itself: nothing may follow it. */
    if (out->ext.n != 0 || len + V2_SIG_LEN != n)
        return -1;
    if (now_s + V2S_TICKET_SKEW_S < t->not_before || now_s >= t->not_after || t->not_after <= t->not_before ||
        !(t->allowed & V2_P2P_ALLOWED_STATE) || (t->allowed & ~(uint64_t)V2_P2P_ALLOWED_STATE) != 0 ||
        t->session_a >= t->session_b || t->ticket_id == 0)
        return -1;
    for (i = 0; i < npubs; i++)
        if (ed25519_verify((const uint8_t *)t->sig.p, pubs[i], p, len) == 0)
            return 0;
    return -1;
}

static const sign_key *derive(v2srv *v, const uint8_t tk[32])
{
    struct v2s_p2p *p = v->p2p;
    size_t i;
    for (i = 0; i < p->nkc; i++)
        if (memcmp(p->kc[i].tk, tk, 32) == 0)
            return &p->kc[i];
    if (p->nkc == V2S_TOKEN_KEYS) {
        crypto_wipe_mem(&p->kc[V2S_TOKEN_KEYS - 1u], sizeof p->kc[0]);
        p->nkc--;
    }
    memmove(&p->kc[1], &p->kc[0], p->nkc * sizeof p->kc[0]);
    memcpy(p->kc[0].tk, tk, 32);
    v2s_ticket_key(tk, p->kc[0].pub, p->kc[0].sec);
    p->nkc++;
    return &p->kc[0];
}

/* Encode t as a PEER_TICKET into m (sig points at sig[]), signed with the newest key. */
static int ticket_msg(v2srv *v, const v2s_ticket *t, v2_msg *m)
{
    struct v2s_p2p *p = v->p2p;
    uint8_t keys[V2S_TOKEN_KEYS][32];
    const sign_key *k;
    (void)v2s_token_keys(v, keys);
    k = derive(v, keys[0]);
    crypto_wipe_mem(keys, sizeof keys);
    v2_msg_init(m, V2_MSG_PEER_TICKET);
    m->u.ticket.ticket_id = t->id;
    m->u.ticket.not_before = t->not_before;
    m->u.ticket.not_after = t->not_after;
    m->u.ticket.session_a = t->a;
    m->u.ticket.key_a = slice_make((const char *)t->key_a, 32);
    m->u.ticket.session_b = t->b;
    m->u.ticket.key_b = slice_make((const char *)t->key_b, 32);
    m->u.ticket.allowed = V2_P2P_ALLOWED_STATE;
    return v2s_ticket_sign(k->sec, m, &p->tb); /* p->tb holds the signed message */
}

/* ---- the edge: verify a ticket, release addresses --------------------------------------- */

/* Verify an encoded ticket as an edge would: signature by any token key,
 * within its validity. 0 and the decoded message, or -1. */
static int edge_verify(v2srv *v, const uint8_t *p, size_t n, v2_msg *out)
{
    uint8_t keys[V2S_TOKEN_KEYS][32], pubs[V2S_TOKEN_KEYS][32];
    size_t nk, i;
    nk = v2s_token_keys(v, keys);
    for (i = 0; i < nk; i++)
        memcpy(pubs[i], derive(v, keys[i])->pub, 32);
    crypto_wipe_mem(keys, sizeof keys);
    return v2s_ticket_verify((const uint8_t(*)[32])pubs, nk, unix_s(v), p, n, out);
}

static int addr_public_ok(const tp_addr *a)
{
    static const uint8_t zero[16] = {0};
    if (a->port == 0)
        return 0;
    if (a->family == 4)
        return memcmp(a->ip, zero, 4) != 0 && a->ip[0] != 127 && a->ip[0] < 224;
    if (a->family == 6)
        return memcmp(a->ip, zero, 16) != 0 && a->ip[0] != 0xff &&
               !(memcmp(a->ip, zero, 15) == 0 && a->ip[15] == 1);
    return 0;
}

static void put_addr(v2_rendezvous *r, const tp_addr *a)
{
    unsigned i;
    if (r->count >= V2_MAX_NET_ADDRS || !addr_public_ok(a))
        return;
    for (i = 0; i < r->count; i++)
        if (r->a[i].family == a->family && r->a[i].port == a->port &&
            memcmp(r->a[i].addr.p, a->ip, a->family == 4 ? 4u : 16u) == 0)
            return;
    r->a[r->count].family = a->family;
    r->a[r->count].addr = slice_make((const char *)a->ip, a->family == 4 ? 4u : 16u);
    r->a[r->count].port = a->port;
    r->count++;
}

/* Send `to` the candidates of `from` for ticket id, IPv6 first. */
static void send_candidates(v2srv *v, v2s_sess *to, v2s_sess *from, uint64_t id)
{
    psess *f = ps(from);
    v2_msg m;
    unsigned i;
    v2_msg_init(&m, V2_MSG_RENDEZVOUS);
    m.u.rendezvous.ticket_id = id;
    for (i = 0; i < f->nlocal; i++)
        if (f->local[i].family == 6)
            put_addr(&m.u.rendezvous, &f->local[i]);
    if (f->have_refl && f->refl.family == 6)
        put_addr(&m.u.rendezvous, &f->refl);
    if (f->have_refl && f->refl.family == 4)
        put_addr(&m.u.rendezvous, &f->refl);
    for (i = 0; i < f->nlocal; i++)
        if (f->local[i].family == 4)
            put_addr(&m.u.rendezvous, &f->local[i]);
    if (v2s_send(to, &m) == 0)
        v->st.p2p_rendezvous++;
}

/* The only way an address leaves this server: for a ticket the edge
 * verified itself, each party gets the other's candidates. `which` limits
 * it to the candidates of one party (0: both directions). */
static void edge_release(v2srv *v, const uint8_t *tp, size_t tn, uint64_t which)
{
    v2_msg m;
    v2s_sess *a, *b;
    if (edge_verify(v, tp, tn, &m) != 0) {
        log_warn("v2: p2p: a ticket failed verification at the edge; no addresses released");
        return;
    }
    a = v2s_find(v, m.u.ticket.session_a);
    b = v2s_find(v, m.u.ticket.session_b);
    if ((a == NULL) != (b == NULL)) {
        /* The other party is on another edge: ours goes there, its comes
         * from its own edge (which verified the same ticket). */
        v2s_sess *mine = a ? a : b;
        const slice *key = a ? &m.u.ticket.key_a : &m.u.ticket.key_b;
        uint64_t other = a ? m.u.ticket.session_b : m.u.ticket.session_a;
        if (v2s_online(mine) && ps(mine) != NULL && memcmp(ps(mine)->tpub, key->p, 32) == 0 &&
            (which == 0 || which == mine->id))
            send_candidates_remote(v, other, mine, m.u.ticket.ticket_id);
        return;
    }
    if (a == NULL || b == NULL || !v2s_online(a) || !v2s_online(b) || ps(a) == NULL || ps(b) == NULL ||
        memcmp(ps(a)->tpub, m.u.ticket.key_a.p, 32) != 0 || memcmp(ps(b)->tpub, m.u.ticket.key_b.p, 32) != 0)
        return;
    if (which == 0 || which == a->id)
        send_candidates(v, b, a, m.u.ticket.ticket_id);
    if (which == 0 || which == b->id)
        send_candidates(v, a, b, m.u.ticket.ticket_id);
}

/* A remote party's edge gets `from`'s candidates (routed to the session). */
static void send_candidates_remote(v2srv *v, uint64_t to, v2s_sess *from, uint64_t id)
{
    psess *f = ps(from);
    v2_msg m;
    unsigned i;
    if (v->cfg.hooks.route == NULL)
        return;
    v2_msg_init(&m, V2_MSG_RENDEZVOUS);
    m.u.rendezvous.ticket_id = id;
    for (i = 0; i < f->nlocal; i++)
        if (f->local[i].family == 6)
            put_addr(&m.u.rendezvous, &f->local[i]);
    if (f->have_refl && f->refl.family == 6)
        put_addr(&m.u.rendezvous, &f->refl);
    if (f->have_refl && f->refl.family == 4)
        put_addr(&m.u.rendezvous, &f->refl);
    for (i = 0; i < f->nlocal; i++)
        if (f->local[i].family == 4)
            put_addr(&m.u.rendezvous, &f->local[i]);
    buf_reset(&v->mb);
    if (v2_msg_encode(&v->mb, &m) != V2_MSG_OK || v->mb.err)
        return;
    if (v->cfg.hooks.route(v->cfg.hooks.ud, to, (const uint8_t *)v->mb.p, v->mb.len) == 0)
        v->st.p2p_rendezvous++;
}

/* ---- direct peers and Demand -------------------------------------------------------------- */

/* Rebuild s's list of observers that receive it directly. */
static void refresh_direct(v2srv *v, v2s_sess *s)
{
    psess *p = ps(s);
    unsigned i;
    if (p == NULL)
        return;
    p->ndirect = 0;
    for (i = 0; i < p->nt; i++) {
        const v2s_ticket *t = p->t[i];
        uint8_t path = t->a == s->id ? t->path_b : t->path_a; /* what the other side reports */
        v2s_sess *o = v2s_find(v, other_of(t, s->id));
        if (path == V2_PATH_DIRECT && o != NULL && o->slot != WORLD_NONE)
            p->direct[p->ndirect++] = o->slot;
    }
    if (s->slot != WORLD_NONE)
        world_set_direct(v->wd, s->slot, p->direct, p->ndirect);
}

/* ---- tickets ----------------------------------------------------------------------------------- */

static void detach(psess *p, const v2s_ticket *t)
{
    unsigned i;
    for (i = 0; p && i < p->nt; i++)
        if (p->t[i] == t) {
            p->t[i] = p->t[--p->nt];
            return;
        }
}

static void send_revoke(v2s_sess *s, uint64_t id, uint8_t reason)
{
    v2_msg m;
    if (s == NULL || s->conn == NULL)
        return;
    v2_msg_init(&m, V2_MSG_PEER_TICKET_REVOKE);
    m.u.ticket_revoke.ticket_id = id;
    m.u.ticket_revoke.reason = reason;
    (void)v2s_send(s, &m);
}

/* End t: tell a and b (each its own reason), forget it. A remote party
 * hears through its edge (notify: not when its edge ended it). */
static void revoke_ex(v2srv *v, v2s_ticket *t, uint8_t reason_a, uint8_t reason_b, int notify)
{
    v2s_sess *a = v2s_find(v, t->a), *b = v2s_find(v, t->b);
    send_revoke(a, t->id, reason_a);
    send_revoke(b, t->id, reason_b);
    if (t->remote && notify && v->cfg.hooks.p2p_end != NULL)
        v->cfg.hooks.p2p_end(v->cfg.hooks.ud, t->id, a ? t->b : t->a, a ? reason_b : reason_a);
    detach(ps(a), t);
    detach(ps(b), t);
    v->st.p2p_direct -= (size_t)(t->path_a == V2_PATH_DIRECT) + (size_t)(t->path_b == V2_PATH_DIRECT);
    v2s_idmap_del(&v->p2p->tickets, t->id, t);
    v->p2p->nt--;
    v->st.p2p_revoked++;
    free(t);
    refresh_direct(v, a);
    refresh_direct(v, b);
}

static void revoke(v2srv *v, v2s_ticket *t, uint8_t reason_a, uint8_t reason_b)
{
    revoke_ex(v, t, reason_a, reason_b, 1);
}

/* Revoke t because s did something: s hears `why`, the other only ENDED. */
static void revoke_by(v2srv *v, v2s_ticket *t, const v2s_sess *s, uint8_t why)
{
    if (t->a == s->id)
        revoke(v, t, why, V2_REVOKE_ENDED);
    else
        revoke(v, t, V2_REVOKE_ENDED, why);
}

static int has_blocked(const psess *p, int cid)
{
    size_t i;
    for (i = 0; i < p->nblocks; i++)
        if (p->blocks[i] == cid)
            return 1;
    return 0;
}

/* In good standing for P2P: online pilot, opted in, device key registered,
 * blocks known, not suspended by spot checks, no recent refusals. */
static int standing_ok(const v2s_sess *s)
{
    const psess *p = ps(s);
    return p != NULL && v2s_online(s) && !s->closing_queued && s->role == V2_ROLE_PILOT && p->mode != V2_P2P_OFF &&
           p->have_dev && p->blocks_loaded && !p->suspended && s->bad < BAD_LIMIT && s->slot != WORLD_NONE;
}

static int settings_ok(const v2s_sess *a, const v2s_sess *b)
{
    const psess *pa = ps(a), *pb = ps(b);
    return v2_p2p_pair_allowed(pa->mode, slice_cstr(pa->group), pb->mode, slice_cstr(pb->group)) &&
           !has_blocked(pa, b->cid) && !has_blocked(pb, a->cid);
}

static int dist_cm(v2srv *v, const v2s_sess *a, const v2s_sess *b, uint32_t *d)
{
    uint32_t la, oa, lb, ob;
    int32_t aa, ab;
    if (!world_pass_pos(v->wd, a->slot, &la, &oa, &aa) || !world_pass_pos(v->wd, b->slot, &lb, &ob, &ab))
        return -1;
    *d = world_dist_cm(la, oa, aa, lb, ob, ab);
    return 0;
}

static int dist_slot_cm(v2srv *v, uint32_t sa, uint32_t sb, uint32_t *d)
{
    uint32_t la, oa, lb, ob;
    int32_t aa, ab;
    if (sa == WORLD_NONE || sb == WORLD_NONE || !world_pass_pos(v->wd, sa, &la, &oa, &aa) ||
        !world_pass_pos(v->wd, sb, &lb, &ob, &ab))
        return -1;
    *d = world_dist_cm(la, oa, aa, lb, ob, ab);
    return 0;
}

static v2s_ticket *find_with(const v2s_sess *a, uint64_t other)
{
    const psess *p = ps(a);
    unsigned i;
    for (i = 0; p && i < p->nt; i++)
        if (other_of(p->t[i], a->id) == other)
            return p->t[i];
    return NULL;
}

static v2s_ticket *find_pair(const v2s_sess *a, const v2s_sess *b)
{
    const psess *p = ps(a);
    unsigned i;
    for (i = 0; p && i < p->nt; i++)
        if (other_of(p->t[i], a->id) == b->id)
            return p->t[i];
    return NULL;
}

/* May a and b get a new ticket? Every rule; nothing tells a client which failed. */
static int pair_ok_new(v2srv *v, const v2s_sess *a, const v2s_sess *b)
{
    uint32_t d;
    unsigned cap = peer_cap(v);
    return v->cfg.p2p && a != b && a->id != b->id && standing_ok(a) && standing_ok(b) && settings_ok(a, b) &&
           ps(a)->nt < cap && ps(b)->nt < cap && dist_cm(v, a, b, &d) == 0 && d <= range_cm(v);
}

static void send_ticket(v2srv *v, const v2s_ticket *t)
{
    v2_msg m;
    v2s_sess *a = v2s_find(v, t->a), *b = v2s_find(v, t->b);
    if (ticket_msg(v, t, &m) != 0)
        return;
    if (a)
        (void)v2s_send(a, &m);
    if (b)
        (void)v2s_send(b, &m);
}

static void issue(v2srv *v, v2s_sess *x, v2s_sess *y)
{
    struct v2s_p2p *p = v->p2p;
    v2s_sess *a = x->id < y->id ? x : y, *b = x->id < y->id ? y : x;
    v2s_ticket *t = calloc(1, sizeof *t);
    v2_msg m;
    uint32_t now = unix_s(v);
    if (t == NULL)
        return;
    do
        p2p_random(v, &t->id, sizeof t->id);
    while (t->id <= 1u || v2s_idmap_get(&p->tickets, t->id) != NULL);
    t->a = a->id;
    t->b = b->id;
    memcpy(t->key_a, ps(a)->tpub, 32);
    memcpy(t->key_b, ps(b)->tpub, 32);
    t->not_before = now > V2S_TICKET_SKEW_S ? now - V2S_TICKET_SKEW_S : 0u;
    t->not_after = now + lifetime_s(v);
    if (v2s_idmap_add(&p->tickets, t->id, t) != 0) {
        free(t);
        return;
    }
    p->nt++;
    ps(a)->t[ps(a)->nt++] = t;
    ps(b)->t[ps(b)->nt++] = t;
    v->st.p2p_issued++;
    if (ticket_msg(v, t, &m) != 0) {
        revoke(v, t, V2_REVOKE_ENDED, V2_REVOKE_ENDED);
        return;
    }
    (void)v2s_send(a, &m);
    (void)v2s_send(b, &m);
    /* The edge releases addresses against the signed bytes, nothing else. */
    edge_release(v, (const uint8_t *)p->tb.p, p->tb.len, 0);
    log_debug("v2: p2p: ticket %016llx for %s (%016llx) and %s (%016llx)", (unsigned long long)t->id, a->label,
              (unsigned long long)a->id, b->label, (unsigned long long)b->id);
}

/* Resend a party's candidates to its peers (its address changed, or it
 * reported new local ones). */
static void readvertise(v2srv *v, v2s_sess *s)
{
    psess *p = ps(s);
    unsigned i;
    for (i = 0; p && i < p->nt; i++) {
        v2_msg m;
        if (ticket_msg(v, p->t[i], &m) == 0)
            edge_release(v, (const uint8_t *)v->p2p->tb.p, v->p2p->tb.len, s->id);
    }
}

static void revoke_all(v2srv *v, v2s_sess *s, uint8_t why)
{
    psess *p = ps(s);
    while (p && p->nt > 0)
        revoke_by(v, p->t[p->nt - 1u], s, why);
}

/* Re-check every ticket of s after its settings, blocks or standing changed. */
static void recheck(v2srv *v, v2s_sess *s, uint8_t why)
{
    psess *p = ps(s);
    unsigned i = 0;
    while (p && i < p->nt) {
        v2s_ticket *t = p->t[i];
        v2s_sess *o = v2s_find(v, other_of(t, s->id));
        if (t->remote) {
            /* the other side's rules are its edge's and the core's */
            int ocid = cid_of(v, other_of(t, s->id));
            if (!standing_ok(s) || p->mode == V2_P2P_OFF || (ocid > 0 && has_blocked(p, ocid)))
                revoke_by(v, t, s, why);
            else
                i++;
            continue;
        }
        if (o == NULL || !standing_ok(s) || !standing_ok(o) || !settings_ok(s, o))
            revoke_by(v, t, s, why); /* p->t[i] now holds another ticket */
        else
            i++;
    }
}

/* ---- lifecycle ------------------------------------------------------------------------------- */

int v2s_p2p_init(v2srv *v)
{
    v->p2p = calloc(1, sizeof *v->p2p);
    if (v->p2p == NULL)
        return -1;
    buf_init(&v->p2p->tb, V2_MSG_MAX);
    return 0;
}

void v2s_p2p_free(v2srv *v)
{
    struct v2s_p2p *p = v->p2p;
    size_t i;
    if (p == NULL)
        return;
    for (i = 0; i < p->tickets.cap; i++)
        if (p->tickets.k && p->tickets.k[i] > 1u && p->tickets.v[i] != NULL)
            free(p->tickets.v[i]);
    v2s_idmap_free(&p->tickets);
    buf_free(&p->tb);
    crypto_wipe_mem(p->kc, sizeof p->kc);
    free(p);
    v->p2p = NULL;
}

void v2s_p2p_established(v2s_sess *s, const uint8_t *remote_static, const tp_addr *addr)
{
    if (s->p2p == NULL)
        s->p2p = calloc(1, sizeof *s->p2p);
    if (s->p2p == NULL)
        return;
    if (remote_static)
        memcpy(s->p2p->tpub, remote_static, 32);
    if (addr) {
        s->p2p->refl = *addr;
        s->p2p->have_refl = 1;
    }
}

const uint8_t *v2s_p2p_conn_key(const v2s_sess *s)
{
    const psess *p = ps(s);
    static const uint8_t zero[32];
    return p == NULL || memcmp(p->tpub, zero, 32) == 0 ? NULL : p->tpub;
}

void v2s_p2p_address(v2s_sess *s, const tp_addr *addr)
{
    psess *p = ps(s);
    if (p == NULL || (p->have_refl && tp_addr_eq(&p->refl, addr)))
        return;
    p->refl = *addr;
    p->have_refl = 1;
    readvertise(s->srv, s);
}

typedef struct {
    v2s_job j;
    store *db;
    uint64_t session;
    int cid;
    int rc;
    int blocks[V2S_P2P_MAX_BLOCKS];
    int n;
} blocks_job;

static void blocks_run(v2s_job *vj)
{
    blocks_job *b = (blocks_job *)vj;
    b->rc = store_block_list(b->db, b->cid, b->blocks, (int)V2S_P2P_MAX_BLOCKS, &b->n);
}

static void blocks_done(v2s_job *vj)
{
    blocks_job *b = (blocks_job *)vj;
    v2s_sess *s = v2s_find(vj->v, b->session);
    if (s != NULL && ps(s) != NULL && s->cid == b->cid) {
        if (b->rc == 0) {
            memcpy(ps(s)->blocks, b->blocks, (size_t)b->n * sizeof b->blocks[0]);
            ps(s)->nblocks = (size_t)b->n;
            ps(s)->blocks_loaded = 1;
        } else {
            log_warn("v2: p2p: cannot read the blocks of cid %d; no tickets for %016llx", b->cid,
                     (unsigned long long)b->session);
        }
    }
    free(b);
}

typedef struct {
    v2srv *v;
    uint64_t session;
    int cid;
} blocks_hook;

static void blocks_hook_done(void *ctx, int rc, const int *cids, int n)
{
    blocks_hook *h = ctx;
    v2s_sess *s = v2s_find(h->v, h->session);
    if (s != NULL && ps(s) != NULL && s->cid == h->cid) {
        if (rc == 0 && n >= 0 && n <= (int)V2S_P2P_MAX_BLOCKS) {
            memcpy(ps(s)->blocks, cids, (size_t)n * sizeof cids[0]);
            ps(s)->nblocks = (size_t)n;
            ps(s)->blocks_loaded = 1;
        } else {
            log_warn("v2: p2p: cannot read the blocks of cid %d from the core; no tickets for %016llx", h->cid,
                     (unsigned long long)h->session);
        }
    }
    free(h);
}

void v2s_p2p_online(v2s_sess *s)
{
    v2srv *v = s->srv;
    blocks_job *b;
    if (s->p2p == NULL)
        s->p2p = calloc(1, sizeof *s->p2p);
    if (s->p2p == NULL || !v->cfg.p2p || s->role != V2_ROLE_PILOT)
        return;
    if (v->cfg.hooks.p2p_blocks != NULL) {
        /* An edge: the core's store has them. */
        blocks_hook *h = calloc(1, sizeof *h);
        if (h == NULL)
            return;
        h->v = v;
        h->session = s->id;
        h->cid = s->cid;
        v->cfg.hooks.p2p_blocks(v->cfg.hooks.ud, s->cid, blocks_hook_done, h);
        return;
    }
    b = calloc(1, sizeof *b);
    if (b == NULL)
        return;
    b->db = v2s_db(v);
    b->session = s->id;
    b->cid = s->cid;
    b->j.run = blocks_run;
    b->j.done = blocks_done;
    v2s_submit(v, &b->j);
}

void v2s_p2p_takeover(v2s_sess *old, v2s_sess *fresh)
{
    v2srv *v = old->srv;
    psess *o = ps(old), *f = ps(fresh);
    if (o == NULL || f == NULL)
        return;
    revoke_all(v, old, V2_REVOKE_ENDED);
    memcpy(o->tpub, f->tpub, 32);
    o->refl = f->refl;
    o->have_refl = f->have_refl;
    o->nlocal = 0;
    o->mode = V2_P2P_OFF; /* the client says again (its choice may have changed meanwhile) */
    o->group[0] = '\0';
    /* have_dev stays: the resume token proves it is the same session */
}

void v2s_p2p_leave(v2s_sess *s)
{
    v2srv *v = s->srv;
    psess *p = ps(s);
    while (p && p->nt > 0) {
        v2s_ticket *t = p->t[p->nt - 1u];
        uint8_t mine = s->unbind_reason == V2_UNBIND_KILLED ? V2_REVOKE_BANNED : V2_REVOKE_ENDED;
        revoke_by(v, t, s, mine);
    }
    if (p && s->slot != WORLD_NONE)
        world_set_direct(v->wd, s->slot, NULL, 0);
}

void v2s_p2p_device_ok(v2s_sess *s, const uint8_t pub[32])
{
    psess *p = ps(s);
    if (p == NULL)
        return;
    memcpy(p->dev, pub, 32);
    if (!p->have_dev)
        s->srv->st.p2p_device_keys++;
    p->have_dev = 1;
}

void v2s_p2p_sess_free(v2s_sess *s)
{
    if (s->p2p) {
        crypto_wipe_mem(s->p2p, sizeof *s->p2p);
        free(s->p2p);
        s->p2p = NULL;
    }
}

/* ---- the pass: range rules and new tickets ------------------------------------------------------ */

typedef struct {
    v2s_sess *s;
    uint32_t d;
} cand;

/* Ask the core for a ticket with a session on another edge (or to renew
 * one), at most once per 2 s per peer. 1 if asked. */
static int want_remote(v2srv *v, v2s_sess *s, uint64_t other, uint64_t ticket)
{
    psess *p = ps(s);
    v2srv_p2p_party me;
    long long now = v2s_wall_ms(v);
    unsigned i, slot = 0;
    for (i = 0; i < 8u; i++) {
        if (p->asked[i] == other) {
            if (now - p->asked_t[i] < 2000)
                return 0;
            slot = i;
            break;
        }
        if (p->asked_t[i] < p->asked_t[slot])
            slot = i;
    }
    p->asked[slot] = other;
    p->asked_t[slot] = now;
    memset(&me, 0, sizeof me);
    me.session = s->id;
    me.cid = s->cid;
    memcpy(me.tpub, p->tpub, 32);
    me.mode = p->mode;
    memcpy(me.group, p->group, sizeof me.group < sizeof p->group ? sizeof me.group : sizeof p->group);
    me.group[sizeof me.group - 1u] = '\0';
    me.nt = p->nt;
    v->cfg.hooks.p2p_want(v->cfg.hooks.ud, &me, other, ticket);
    return 1;
}

static int cand_cmp(const void *x, const void *y)
{
    const cand *a = x, *b = y;
    return a->d < b->d ? -1 : a->d > b->d;
}

void v2s_p2p_pass(v2srv *v)
{
    v2s_sess *s;
    uint32_t keep = (uint32_t)((uint64_t)range_cm(v) * RANGE_HYST_PCT / 100u);
    if (v->p2p == NULL || !v->cfg.p2p)
        return;
    /* Live tickets: out of range (or a party gone) ends them, for both. */
    for (s = v->all; s; s = s->all_next) {
        psess *p = ps(s);
        unsigned i = 0;
        while (p && i < p->nt) {
            v2s_ticket *t = p->t[i];
            v2s_sess *o;
            uint32_t d;
            if (t->remote) {
                /* ours to check: the other party's edge checks too */
                if (dist_slot_cm(v, s->slot, slot_of(v, other_of(t, s->id)), &d) != 0 || d > keep)
                    revoke(v, t, V2_REVOKE_RANGE, V2_REVOKE_RANGE);
                else
                    i++;
                continue;
            }
            if (t->a != s->id) {
                i++;
                continue;
            }
            o = v2s_find(v, t->b);
            if (o == NULL || dist_cm(v, s, o, &d) != 0 || d > keep)
                revoke(v, t, V2_REVOKE_RANGE, V2_REVOKE_RANGE);
            else
                i++;
        }
    }
    /* New tickets, nearest first, under the caps. */
    for (s = v->all; s; s = s->all_next) {
        uint32_t lat, lon, slots[QUERY_MAX];
        int32_t alt;
        cand c[QUERY_MAX];
        size_t n, i, k = 0;
        unsigned made = 0, wanted = 0;
        if (!standing_ok(s) || ps(s)->nt >= peer_cap(v) || !world_pass_pos(v->wd, s->slot, &lat, &lon, &alt))
            continue;
        n = world_query(v->wd, lat, lon, range_cm(v), slots, QUERY_MAX);
        if (n > QUERY_MAX)
            n = QUERY_MAX;
        for (i = 0; i < n; i++) {
            world_ent *e = world_get(v->wd, slots[i]);
            v2s_sess *o;
            uint32_t d;
            if (e != NULL && (e->flags & WE_REMOTE) && e->info.kind == V2_ROLE_PILOT && v->cfg.p2p &&
                v->cfg.hooks.p2p_want != NULL && wanted < NEW_PER_PASS && find_with(s, e->session) == NULL &&
                !has_blocked(ps(s), (int)e->info.cid) && dist_slot_cm(v, s->slot, slots[i], &d) == 0 &&
                d <= range_cm(v))
                wanted += (unsigned)want_remote(v, s, e->session, 0);
            if (e == NULL || !(e->flags & WE_V2) || slots[i] == s->slot)
                continue;
            o = e->user;
            if (o == NULL || o->id <= s->id || !standing_ok(o) || find_pair(s, o) != NULL ||
                dist_cm(v, s, o, &c[k].d) != 0)
                continue; /* each pair once: from its lower id */
            c[k++].s = o;
        }
        qsort(c, k, sizeof c[0], cand_cmp);
        for (i = 0; i < k && made < NEW_PER_PASS; i++)
            if (pair_ok_new(v, s, c[i].s)) {
                issue(v, s, c[i].s);
                made++;
            }
    }
}

/* Every second: renew what is about to expire, expire what was not renewed. */
void v2s_p2p_housekeep(v2srv *v)
{
    v2s_sess *s;
    uint32_t now = unix_s(v);
    if (v->p2p == NULL)
        return;
    for (s = v->all; s; s = s->all_next) {
        psess *p = ps(s);
        unsigned i = 0;
        while (p && i < p->nt) {
            v2s_ticket *t = p->t[i];
            v2s_sess *o;
            if (t->remote) {
                /* The core renews it (both edges ask); we expire it. */
                if (now >= t->not_after || !v->cfg.p2p) {
                    revoke(v, t, V2_REVOKE_EXPIRED, V2_REVOKE_EXPIRED);
                    continue;
                }
                if (t->not_after - now < RENEW_LEFT_S && standing_ok(s) && v->cfg.hooks.p2p_want != NULL &&
                    v2s_wall_ms(v) - t->renew_asked >= 5000) {
                    t->renew_asked = v2s_wall_ms(v);
                    (void)want_remote(v, s, other_of(t, s->id), t->id);
                }
                i++;
                continue;
            }
            if (t->a != s->id) {
                i++;
                continue;
            }
            o = v2s_find(v, t->b);
            if (now >= t->not_after || !v->cfg.p2p) {
                revoke(v, t, V2_REVOKE_EXPIRED, V2_REVOKE_EXPIRED);
                continue;
            }
            if (t->not_after - now < RENEW_LEFT_S && o != NULL && standing_ok(s) && standing_ok(o) && settings_ok(s, o)) {
                t->not_before = now > V2S_TICKET_SKEW_S ? now - V2S_TICKET_SKEW_S : 0u;
                t->not_after = now + lifetime_s(v);
                send_ticket(v, t);
                v->st.p2p_renewed++;
            }
            i++;
        }
    }
}

/* ---- messages --------------------------------------------------------------------------------- */

static void refuse(v2s_sess *s, uint8_t code, uint32_t type)
{
    s->srv->st.p2p_refused++;
    v2s_error(s, code, type, 0, NULL, code == V2_EC_P2P_REFUSED ? "Peering not available" : NULL);
}

static void on_prefs(v2s_sess *s, const v2_p2p_prefs *pr)
{
    psess *p = ps(s);
    uint8_t old = p->mode;
    p->mode = pr->mode;
    memcpy(p->group, pr->group.p, pr->group.n);
    p->group[pr->group.n] = '\0';
    if (p->mode == V2_P2P_OFF)
        p->nlocal = 0; /* nothing kept that is not needed */
    if (old != V2_P2P_OFF || p->nt > 0)
        recheck(s->srv, s, V2_REVOKE_SETTING);
}

static void on_ticket_request(v2s_sess *s, uint64_t peer)
{
    v2srv *v = s->srv;
    psess *p = ps(s);
    v2s_sess *o = v2s_find(v, peer);
    v2s_ticket *t;
    if (!take(&p->req_tok, &p->req_t, v2s_wall_ms(v), 2.0, 8.0)) {
        refuse(s, V2_EC_RATE_LIMITED, V2_MSG_PEER_TICKET_REQUEST);
        return;
    }
    if (o != NULL && (t = find_pair(s, o)) != NULL) {
        v2_msg m;
        if (ticket_msg(v, t, &m) == 0) {
            (void)v2s_send(s, &m);
            edge_release(v, (const uint8_t *)v->p2p->tb.p, v->p2p->tb.len, o->id);
        }
        return;
    }
    if (o == NULL) {
        /* A pilot on another edge: the core issues (when its edge asks too). */
        uint32_t d;
        t = find_with(s, peer);
        if (t != NULL) {
            v2_msg m;
            if (ticket_msg(v, t, &m) == 0)
                (void)v2s_send(s, &m);
            return;
        }
        if (v->cfg.p2p && v->cfg.hooks.p2p_want != NULL && standing_ok(s) && p->nt < peer_cap(v) &&
            !has_blocked(p, cid_of(v, peer)) && dist_slot_cm(v, s->slot, slot_of(v, peer), &d) == 0 &&
            d <= range_cm(v)) {
            (void)want_remote(v, s, peer, 0);
            return;
        }
    }
    if (o == NULL || !pair_ok_new(v, s, o)) {
        refuse(s, V2_EC_P2P_REFUSED, V2_MSG_PEER_TICKET_REQUEST); /* never says why */
        return;
    }
    issue(v, s, o);
}

static int local_ok(const v2_net_addr *a, tp_addr *out)
{
    memset(out, 0, sizeof *out);
    out->family = a->family;
    memcpy(out->ip, a->addr.p, a->addr.n);
    out->port = a->port;
    return addr_public_ok(out);
}

static void on_rendezvous(v2s_sess *s, const v2_rendezvous *r)
{
    v2srv *v = s->srv;
    psess *p = ps(s);
    unsigned i;
    if (r->ticket_id != 0) {
        refuse(s, V2_EC_SYNTAX, V2_MSG_RENDEZVOUS); /* clients report only their own */
        return;
    }
    if (!take(&p->rdv_tok, &p->rdv_t, v2s_wall_ms(v), 0.2, 3.0)) {
        refuse(s, V2_EC_RATE_LIMITED, V2_MSG_RENDEZVOUS);
        return;
    }
    if (p->mode == V2_P2P_OFF)
        return; /* not kept for someone who does not take part */
    p->nlocal = 0;
    for (i = 0; i < r->count && p->nlocal < V2S_P2P_MAX_LOCAL; i++)
        if (local_ok(&r->a[i], &p->local[p->nlocal]))
            p->nlocal++;
    readvertise(v, s);
}

static v2s_ticket *my_ticket(v2s_sess *s, uint64_t id)
{
    v2s_ticket *t = v2s_idmap_get(&s->srv->p2p->tickets, id);
    return t != NULL && (t->a == s->id || t->b == s->id) ? t : NULL;
}

static void on_status(v2s_sess *s, const v2_peer_status *st)
{
    v2srv *v = s->srv;
    v2s_ticket *t = my_ticket(s, st->ticket_id);
    uint8_t *path;
    if (t == NULL)
        return; /* ended meanwhile */
    path = t->a == s->id ? &t->path_a : &t->path_b;
    if (*path == st->path)
        return;
    if (*path == V2_PATH_DIRECT && v->st.p2p_direct > 0)
        v->st.p2p_direct--;
    *path = st->path;
    if (*path == V2_PATH_DIRECT)
        v->st.p2p_direct++;
    /* s reports how it receives the other: the other's Demand changes. */
    refresh_direct(v, v2s_find(v, other_of(t, s->id)));
}

/* Spot check: compare a state the peer sent directly with its own uplink. */
static void on_sample(v2s_sess *s, const v2_peer_sample *smp)
{
    v2srv *v = s->srv;
    psess *p = ps(s);
    v2s_ticket *t = my_ticket(s, smp->ticket_id);
    v2s_sess *o;
    v2_state_reader r;
    v2_state_rec rec;
    v2_motion m;
    const v2_motion *base = NULL, *exact;
    v2_pose ps_, pb;
    uint32_t d, tol;
    unsigned i;
    long long now = v2s_wall_ms(v);
    if (t == NULL || !take(&p->smp_tok, &p->sample_t, now, SAMPLE_PER_S, SAMPLE_BURST))
        return; /* over the limit: dropped quietly (it is only a check) */
    o = v2s_find(v, other_of(t, s->id));
    if (o == NULL || o->slot == WORLD_NONE || v2_p2p_state_check((const uint8_t *)smp->state.p, smp->state.n) != 1 ||
        v2_state_open(&r, (const uint8_t *)smp->state.p, smp->state.n) != 0 || v2_state_next(&r, &rec) != 1 ||
        v2_state_resolve(&rec, NULL, o->have_disc ? &o->last_disc : NULL, &m) != 0)
        return;
    v->st.p2p_samples++;
    /* Shared sequence numbers: the same state, if the uplink carried it. */
    exact = v2_hist_find(&o->hist, m.seq);
    if (exact != NULL && exact->t0 == m.t0) {
        base = exact;
        tol = 100u; /* 1 m: it must be the same state */
    } else {
        /* Otherwise the newest uplink state at or before the sample's time. */
        for (i = 0; i < o->hist.n; i++) {
            const v2_motion *h = &o->hist.s[i];
            if (v2_time_diff(m.t0, h->t0) >= 0 && (base == NULL || v2_time_diff(h->t0, base->t0) > 0))
                base = h;
        }
        if (base == NULL)
            return; /* nothing to compare with yet */
        {
            world_ent *e = world_get(v->wd, o->slot);
            uint32_t budget = e ? e->demand.pos_cm : 50000u;
            /* the uplink's model is within its budget of the truth */
            tol = budget + budget / 2u + SAMPLE_TOL_MIN_CM;
        }
    }
    v2_pose_of(&m, &ps_);
    v2_model(base, m.t0, &pb);
    d = v2_dist_cm(&ps_, &pb, (m.flags & V2_MF_ON_GROUND) != 0);
    if (d <= tol)
        return;
    v->st.p2p_mismatches++;
    log_warn("v2: p2p: %s (%016llx) sent %s (%016llx) a state %u m from its own uplink (seq %u, tolerance %u m)",
             o->label, (unsigned long long)o->id, s->label, (unsigned long long)s->id, d / 100u, (unsigned)m.seq,
             tol / 100u);
    {
        psess *op = ps(o);
        unsigned k;
        int known = 0;
        op->mismatches++;
        for (k = 0; k < op->nreporters; k++)
            known |= op->reporters[k] == s->id;
        if (!known && op->nreporters < SUSPEND_REPORTERS)
            op->reporters[op->nreporters++] = s->id;
        if (op->nreporters >= SUSPEND_REPORTERS && !op->suspended) {
            /* Two different peers saw it: no longer in good standing. */
            op->suspended = 1;
            log_warn("v2: p2p: %s (%016llx, cid %d) suspended from peer to peer: mismatches reported by %u peers",
                     o->label, (unsigned long long)o->id, o->cid, (unsigned)op->nreporters);
            revoke_all(v, o, V2_REVOKE_ENDED);
        }
    }
}

typedef struct {
    v2s_job j;
    store *db;
    int cid, blocked, on;
    long long now;
} block_job;

static void block_run(v2s_job *vj)
{
    block_job *b = (block_job *)vj;
    if (store_block_set(b->db, b->cid, b->blocked, b->on, b->now) != 0)
        log_warn("v2: p2p: storing a block of cid %d by cid %d failed", b->blocked, b->cid);
}

static void block_done(v2s_job *vj) { free(vj); }

static void on_block(v2s_sess *s, const v2_user_block *ub)
{
    v2srv *v = s->srv;
    psess *p = ps(s);
    v2s_sess *x;
    int subj_cid = cid_of(v, ub->subject);
    block_job *b;
    if (!take(&p->blk_tok, &p->blk_t, v2s_wall_ms(v), 1.0, 5.0)) {
        refuse(s, V2_EC_RATE_LIMITED, V2_MSG_USER_BLOCK);
        return;
    }
    if (subj_cid <= 0) {
        v2s_error(s, V2_EC_NO_SUCH_SESSION, V2_MSG_USER_BLOCK, ub->subject, NULL, NULL);
        return;
    }
    if (subj_cid == s->cid)
        return;
    /* Every online session of this account learns it now. */
    for (x = v->all; x; x = x->all_next) {
        psess *xp = ps(x);
        size_t i;
        if (xp == NULL || x->cid != s->cid || !x->logged_in)
            continue;
        if (ub->block && !has_blocked(xp, subj_cid) && xp->nblocks < V2S_P2P_MAX_BLOCKS)
            xp->blocks[xp->nblocks++] = subj_cid;
        if (!ub->block)
            for (i = 0; i < xp->nblocks; i++)
                if (xp->blocks[i] == subj_cid) {
                    xp->blocks[i] = xp->blocks[--xp->nblocks];
                    break;
                }
        if (ub->block)
            recheck(v, x, V2_REVOKE_BLOCKED);
    }
    if (v->cfg.hooks.p2p_block_put != NULL) {
        v->cfg.hooks.p2p_block_put(v->cfg.hooks.ud, s->cid, subj_cid, ub->block);
        return;
    }
    b = calloc(1, sizeof *b);
    if (b == NULL)
        return;
    b->db = v2s_db(v);
    b->cid = s->cid;
    b->blocked = subj_cid;
    b->on = ub->block;
    b->now = v2s_unix_ms(v) / 1000;
    b->j.run = block_run;
    b->j.done = block_done;
    v2s_submit(v, &b->j);
}

int v2s_p2p_on_message(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    switch (m->type) {
    case V2_MSG_P2P_PREFS:
    case V2_MSG_PEER_TICKET_REQUEST:
    case V2_MSG_RENDEZVOUS:
    case V2_MSG_PEER_STATUS:
    case V2_MSG_PEER_SAMPLE:
    case V2_MSG_USER_BLOCK:
        break;
    default:
        return 0;
    }
    if (!v->cfg.p2p || ps(s) == NULL) {
        refuse(s, V2_EC_UNKNOWN_MESSAGE, m->type);
        return 1;
    }
    switch (m->type) {
    case V2_MSG_P2P_PREFS: on_prefs(s, &m->u.p2p_prefs); break;
    case V2_MSG_PEER_TICKET_REQUEST: on_ticket_request(s, m->u.ticket_request.peer); break;
    case V2_MSG_RENDEZVOUS: on_rendezvous(s, &m->u.rendezvous); break;
    case V2_MSG_PEER_STATUS: on_status(s, &m->u.peer_status); break;
    case V2_MSG_PEER_SAMPLE: on_sample(s, &m->u.peer_sample); break;
    case V2_MSG_USER_BLOCK: on_block(s, &m->u.user_block); break;
    default: break;
    }
    return 1;
}

void v2s_p2p_stats(const v2srv *v, v2srv_stats *out)
{
    out->p2p_tickets = v->p2p ? v->p2p->nt : 0u;
}

/* ---- across edges (src/ctl) --------------------------------------------------------------------- */

int v2srv_ticket_sign(const uint8_t token_key[32], v2_msg *m, buf *out)
{
    uint8_t pub[32], sec[64];
    int rc;
    v2s_ticket_key(token_key, pub, sec);
    rc = v2s_ticket_sign(sec, m, out);
    crypto_wipe_mem(sec, sizeof sec);
    return rc;
}

int v2srv_p2p_ticket_in(v2srv *v, const uint8_t *tp, size_t tn)
{
    struct v2s_p2p *pp = v->p2p;
    v2_msg m;
    v2s_sess *a, *b, *mine;
    const slice *key;
    v2s_ticket *t;
    if (pp == NULL || !v->cfg.p2p || edge_verify(v, tp, tn, &m) != 0)
        return -1;
    a = v2s_find(v, m.u.ticket.session_a);
    b = v2s_find(v, m.u.ticket.session_b);
    if ((a == NULL) == (b == NULL))
        return -1; /* both here (we issue those) or neither */
    mine = a ? a : b;
    key = a ? &m.u.ticket.key_a : &m.u.ticket.key_b;
    if (!standing_ok(mine) || memcmp(ps(mine)->tpub, key->p, 32) != 0)
        return -1;
    t = v2s_idmap_get(&pp->tickets, m.u.ticket.ticket_id);
    if (t != NULL && (!t->remote || (t->a != mine->id && t->b != mine->id)))
        return -1;
    if (t == NULL) {
        if (ps(mine)->nt >= peer_cap(v) || find_with(mine, a ? m.u.ticket.session_b : m.u.ticket.session_a))
            return -1;
        t = calloc(1, sizeof *t);
        if (t == NULL)
            return -1;
        t->id = m.u.ticket.ticket_id;
        t->a = m.u.ticket.session_a;
        t->b = m.u.ticket.session_b;
        memcpy(t->key_a, m.u.ticket.key_a.p, 32);
        memcpy(t->key_b, m.u.ticket.key_b.p, 32);
        t->remote = 1;
        if (v2s_idmap_add(&pp->tickets, t->id, t) != 0) {
            free(t);
            return -1;
        }
        pp->nt++;
        ps(mine)->t[ps(mine)->nt++] = t;
        v->st.p2p_issued++;
    } else {
        v->st.p2p_renewed++;
    }
    t->not_before = m.u.ticket.not_before;
    t->not_after = m.u.ticket.not_after;
    (void)v2s_send(mine, &m);
    edge_release(v, tp, tn, mine->id);
    log_debug("v2: p2p: ticket %016llx from the core for %s (%016llx) and %016llx on another edge",
              (unsigned long long)t->id, mine->label, (unsigned long long)mine->id,
              (unsigned long long)other_of(t, mine->id));
    return 0;
}

void v2srv_p2p_revoke_in(v2srv *v, uint64_t ticket, uint8_t reason)
{
    v2s_ticket *t = v->p2p ? v2s_idmap_get(&v->p2p->tickets, ticket) : NULL;
    if (t != NULL && t->remote)
        revoke_ex(v, t, reason, reason, 0);
}
