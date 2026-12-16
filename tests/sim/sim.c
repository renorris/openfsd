/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Deterministic Raft simulation. See sim.h and docs/clustering.md. */
#include "sim.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cluster/kv.h"
#include "cluster/raft_node.h"
#include "cluster/rsm.h"
#include "core/slice.h"
#include "lincheck.h"
#include "store/store.h"

#define MAX_SLOTS 16
#define MAX_CLIENTS 8
#define N_KEYS 4
#define TICK_MS 20
#define HEARTBEAT_MS 50
#define ELECTION_MS 300
#define DRIFT_PCT 5
#define CLIENT_TIMEOUT_MS 2000
#define HEAL_LEADER_MS 5000
#define HEAL_CLIENTS_STOP_MS 6000
#define HEAL_TOTAL_MS 11000
#define LIN_MAX_STATES 2000000

enum { EV_DELIVER, EV_TICK, EV_CLIENT, EV_CTIMEOUT, EV_FAULT, EV_OPER, EV_RESTART, EV_RETRY };
enum { SLOT_FREE = 0, SLOT_JOINING, SLOT_MEMBER, SLOT_RETIRED };
enum { OP_PUT, OP_CAS, OP_READ_LEASE, OP_READ_INDEX, OP_GET, OP_CLAIM, OP_RELEASE, OP_AUDIT };

/* Store mode: keys 1..N_KEYS/2 are config rows (registers written with
 * config_set), the rest are sectors (claimed by unique sessions: a claim is
 * CAS(0 -> session), a release CAS(session -> 0)). Audit appends carry a
 * proposer id and sequence and are sometimes proposed twice, at two nodes:
 * each acknowledged one must be in the final database exactly once. */
#define STORE_FIRST_SECTOR (N_KEYS / 2 + 1)
#define SECTOR_LEASE_FOREVER (1ll << 60)
#define AUDIT_DUP_COOKIE 0xffffffffffull

typedef struct {
    uint64_t t, seq;
    int type, slot;
    uint64_t a, b;
    unsigned char *data;
    size_t len;
} event;

typedef struct sim sim;

typedef struct {
    sim *s;
    int slot, state, up, witness, founder, want_voter;
    raft_id id;
    memfs *fs;
    raft_node *node;
    kv_store kv;
    rsm *rs;           /* store mode, full members */
    char dbpath[512];
    uint32_t rate_pm;
    uint64_t base_sim, base_local;
    uint64_t checked_term;
    uint64_t gen, starts;
    int crash_where;
    char prefix[24];
} snode;

typedef struct {
    int busy, slot, kind;
    uint64_t opseq, key;
    size_t hist;
    uint64_t last[N_KEYS + 1];
} client;

typedef struct {
    uint64_t key;
    lin_op op;
    int dropped;
    int client, mode;
    raft_id node;
} hist_op;

typedef struct {
    int set;
    uint64_t term, hash, state, min_term;
} oracle;

typedef struct {
    uint64_t val;
    int acked;
} audit_rec;

struct sim {
    raftsim_opts o;
    raftsim_result *res;
    uint64_t rng, now, seq;
    event *heap;
    size_t nheap, capheap;
    snode n[MAX_SLOTS];
    int nslots;
    raft_id next_id;
    unsigned char block[MAX_SLOTS][MAX_SLOTS];
    int drop_pct, dup_pct, delay_max, spike_pct;
    uint32_t crash_rate; /* per 100000 crash-point calls */
    client cl[MAX_CLIENTS];
    int ncl;
    uint64_t think_max, paused_until;
    int clients_on;
    uint64_t val_seq;
    hist_op *h;
    size_t nh, caph;
    oracle *orc;
    size_t norc;
    raft_id *term_leader;
    size_t nterm;
    raft_id *lease_holder;
    size_t nlease;
    raft_id wiped[MAX_SLOTS * 4];
    int nwiped;
    int failed, phase;
    uint64_t heal_at, chaos_events, healed_leader_at;
    uint64_t snapshot_every;
    raft_conf boot;
    buf cmd;
    /* store mode */
    char dbdir[400];
    unsigned long long dbtag;
    audit_rec *aud;
    size_t naud, capaud;
    long long *fence[N_KEYS + 1]; /* fence[key][term] = session that holds the sector in that term */
    size_t nfence[N_KEYS + 1];
};

/* ------------------------------------------------------------------ */

static uint64_t rnd64(sim *s)
{
    uint64_t z = (s->rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint64_t rnd(sim *s, uint64_t n)
{
    return n ? rnd64(s) % n : 0;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void fail(sim *s, const char *fmt, ...)
{
    va_list ap;
    if (s->failed)
        return;
    s->failed = 1;
    va_start(ap, fmt);
    vsnprintf(s->res->why, sizeof s->res->why, fmt, ap);
    va_end(ap);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void trace(sim *s, const char *fmt, ...)
{
    va_list ap;
    if (!s->o.verbose)
        return;
    fprintf(stderr, "[%8llu] ", (unsigned long long)s->now);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static uint64_t local_now(const sim *s, const snode *sn)
{
    return sn->base_local + (s->now - sn->base_sim) * sn->rate_pm / 1000u;
}

static void set_rate(sim *s, snode *sn, uint32_t rate_pm)
{
    sn->base_local = local_now(s, sn);
    sn->base_sim = s->now;
    sn->rate_pm = rate_pm;
}

static uint32_t random_rate(sim *s)
{
    return (uint32_t)(1000 - DRIFT_PCT * 10 + rnd(s, DRIFT_PCT * 20 + 1));
}

/* ---- event heap ---- */

static int ev_less(const event *a, const event *b)
{
    return a->t < b->t || (a->t == b->t && a->seq < b->seq);
}

static void push(sim *s, uint64_t t, int type, int slot, uint64_t a, uint64_t b,
                 const unsigned char *data, size_t len)
{
    event e;
    size_t i;
    if (s->nheap == s->capheap) {
        size_t nc = s->capheap ? s->capheap * 2 : 1024;
        event *nh = realloc(s->heap, nc * sizeof *nh);
        if (nh == NULL) {
            fail(s, "out of memory");
            return;
        }
        s->heap = nh;
        s->capheap = nc;
    }
    memset(&e, 0, sizeof e);
    e.t = t;
    e.seq = ++s->seq;
    e.type = type;
    e.slot = slot;
    e.a = a;
    e.b = b;
    if (len) {
        e.data = malloc(len);
        if (e.data == NULL) {
            fail(s, "out of memory");
            return;
        }
        memcpy(e.data, data, len);
        e.len = len;
    }
    i = s->nheap++;
    while (i > 0) {
        size_t p = (i - 1) / 2;
        if (!ev_less(&e, &s->heap[p]))
            break;
        s->heap[i] = s->heap[p];
        i = p;
    }
    s->heap[i] = e;
}

static int pop(sim *s, event *out)
{
    event last;
    size_t i = 0;
    if (s->nheap == 0)
        return 0;
    *out = s->heap[0];
    last = s->heap[--s->nheap];
    for (;;) {
        size_t l = 2 * i + 1, r = l + 1, m = i;
        const event *best = &last;
        if (l < s->nheap && ev_less(&s->heap[l], best)) {
            m = l;
            best = &s->heap[l];
        }
        if (r < s->nheap && ev_less(&s->heap[r], best))
            m = r;
        if (m == i)
            break;
        s->heap[i] = s->heap[m];
        i = m;
    }
    if (s->nheap)
        s->heap[i] = last;
    return 1;
}

/* ---- lookup ---- */

static snode *by_id(sim *s, raft_id id)
{
    int i;
    for (i = 0; i < s->nslots; i++)
        if (s->n[i].state != SLOT_FREE && s->n[i].id == id)
            return &s->n[i];
    return NULL;
}

static const raft *core(const snode *sn)
{
    return raft_node_core(sn->node);
}

/* The up node that believes it leads in the highest term. */
static snode *leader(sim *s)
{
    int i;
    snode *best = NULL;
    uint64_t bt = 0;
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        raft_status st;
        if (!sn->up)
            continue;
        raft_status_get(core(sn), &st);
        if (st.role == RAFT_LEADER && st.term >= bt) {
            best = sn;
            bt = st.term;
        }
    }
    return best;
}

/* ---- history ---- */

static size_t hist_add(sim *s, uint64_t key, int kind)
{
    hist_op *h;
    if (s->nh == s->caph) {
        size_t nc = s->caph ? s->caph * 2 : 256;
        hist_op *nhp = realloc(s->h, nc * sizeof *nhp);
        if (nhp == NULL) {
            fail(s, "out of memory");
            return 0;
        }
        s->h = nhp;
        s->caph = nc;
    }
    h = &s->h[s->nh];
    memset(h, 0, sizeof *h);
    h->key = key;
    h->op.kind = kind;
    h->op.call = s->now;
    h->op.ret = LIN_PENDING;
    return s->nh++;
}

/* ---- oracle (state machine safety) ---- */

static uint64_t fnv(const unsigned char *p, size_t n, uint64_t h)
{
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static uint64_t entry_hash(const raft_entry *e)
{
    unsigned char t = e->type;
    return fnv(e->data, e->len, fnv(&t, 1, 0xcbf29ce484222325ull));
}

static oracle *orc_at(sim *s, uint64_t idx)
{
    if (idx >= s->norc) {
        size_t nc = s->norc ? s->norc : 256;
        oracle *no;
        while (nc <= idx)
            nc *= 2;
        no = realloc(s->orc, nc * sizeof *no);
        if (no == NULL) {
            fail(s, "out of memory");
            return NULL;
        }
        memset(no + s->norc, 0, (nc - s->norc) * sizeof *no);
        s->orc = no;
        s->norc = nc;
    }
    return &s->orc[idx];
}

static uint64_t sm_state(const snode *sn)
{
    return sn->rs ? rsm_chain(sn->rs) : kv_hash(&sn->kv);
}

static void sm_apply(void *ctx, const raft_entry *e, buf *result)
{
    snode *sn = ctx;
    sim *s = sn->s;
    oracle *o;
    raft_status st;
    uint64_t h, state;
    if (sn->rs)
        rsm_sm.apply(sn->rs, e, result);
    else
        kv_sm.apply(&sn->kv, e, result);
    o = orc_at(s, e->index);
    if (o == NULL)
        return;
    raft_status_get(core(sn), &st);
    h = entry_hash(e);
    state = sm_state(sn);
    if (!o->set) {
        o->set = 1;
        o->term = e->term;
        o->hash = h;
        o->state = state;
        o->min_term = st.term;
        return;
    }
    if (o->term != e->term || o->hash != h)
        fail(s, "state machine safety: node %llu applied a different entry at %llu (term %llu, want %llu)",
             (unsigned long long)sn->id, (unsigned long long)e->index,
             (unsigned long long)e->term, (unsigned long long)o->term);
    else if (o->state != state)
        fail(s, "state diverged: node %llu at index %llu", (unsigned long long)sn->id,
             (unsigned long long)e->index);
    if (st.term < o->min_term)
        o->min_term = st.term;
}

static int sm_save(void *ctx, buf *out)
{
    snode *sn = ctx;
    if (sn->rs)
        return rsm_sm.save(sn->rs, out);
    return kv_sm.save(&sn->kv, out);
}

static int sm_restore(void *ctx, const unsigned char *p, size_t n)
{
    snode *sn = ctx;
    sim *s = sn->s;
    oracle *o;
    int rc;
    if (sn->rs) {
        rc = rsm_sm.restore(sn->rs, p, n);
        if (rc != 0)
            return rc;
        o = orc_at(s, rsm_applied(sn->rs));
        if (o && o->set && o->state != rsm_chain(sn->rs))
            fail(s, "snapshot at %llu restored on node %llu differs from the applied state",
                 (unsigned long long)rsm_applied(sn->rs), (unsigned long long)sn->id);
        return 0;
    }
    kv_free(&sn->kv);
    rc = kv_sm.restore(&sn->kv, p, n);
    if (rc != 0)
        return rc;
    o = orc_at(s, sn->kv.applied);
    if (o && o->set && o->state != kv_hash(&sn->kv))
        fail(s, "snapshot at %llu restored on node %llu differs from the applied state",
             (unsigned long long)sn->kv.applied, (unsigned long long)sn->id);
    return 0;
}

static const raft_sm sim_sm = {sm_apply, sm_save, sm_restore};

/* ---- clients ---- */

static void client_done(sim *s, int c)
{
    s->cl[c].busy = 0;
    push(s, s->now + 1 + rnd(s, s->think_max), EV_CLIENT, -1, (uint64_t)c, 0, NULL, 0);
}

static void client_unknown(sim *s, int c)
{
    client *cl = &s->cl[c];
    hist_op *h = &s->h[cl->hist];
    if (h->op.kind == LIN_READ)
        h->dropped = 1; /* a read that never returned constrains nothing */
    if (s->o.store && (cl->kind == OP_CLAIM || cl->kind == OP_RELEASE))
        cl->last[cl->key] = 0; /* we may or may not hold it: release nothing we are not sure of */
    s->res->ops_unknown++;
    client_done(s, c);
}

static client *client_for(sim *s, uint64_t cookie)
{
    uint64_t c = cookie >> 40;
    client *cl;
    if (c >= (uint64_t)s->ncl)
        return NULL;
    cl = &s->cl[c];
    if (!cl->busy || cl->opseq != (cookie & ((1ull << 40) - 1)))
        return NULL;
    return cl;
}

static uint64_t get_u64le(const unsigned char *p)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static long long *fence_at(sim *s, uint64_t key, long long term)
{
    if (term < 0 || term > 10000000)
        return NULL;
    if ((size_t)term >= s->nfence[key]) {
        size_t nc = s->nfence[key] ? s->nfence[key] : 64;
        long long *na;
        while (nc <= (size_t)term)
            nc *= 2;
        na = realloc(s->fence[key], nc * sizeof *na);
        if (na == NULL) {
            fail(s, "out of memory");
            return NULL;
        }
        memset(na + s->nfence[key], 0, (nc - s->nfence[key]) * sizeof *na);
        s->fence[key] = na;
        s->nfence[key] = nc;
    }
    return &s->fence[key][term];
}

/* At most one owner per sector per fencing term, over every claim result. */
static void note_owner(sim *s, uint64_t key, const store_sector *x)
{
    long long *f;
    if (x->owner_session == 0)
        return;
    f = fence_at(s, key, x->term);
    if (f == NULL)
        return;
    if (*f == 0)
        *f = x->owner_session;
    else if (*f != x->owner_session)
        fail(s, "sector %llu: sessions %llx and %llx both own fencing term %lld", (unsigned long long)key,
             (unsigned long long)*f, (unsigned long long)x->owner_session, x->term);
}

static audit_rec *audit_find(sim *s, uint64_t val)
{
    size_t i;
    for (i = 0; i < s->naud; i++)
        if (s->aud[i].val == val)
            return &s->aud[i];
    return NULL;
}

static void store_prop_done(sim *s, snode *sn, client *cl, hist_op *h, const unsigned char *res, size_t n)
{
    rsm_rd r;
    int rc = rsm_result_rc(&r, res, n);
    (void)sn;
    h->op.ret = s->now;
    switch (cl->kind) {
    case OP_PUT:
        if (rc != 0)
            fail(s, "config_set returned %d", rc);
        cl->last[cl->key] = h->op.a;
        break;
    case OP_CLAIM: {
        store_sector x;
        rsm_dec_sector(&r, &x);
        if (r.err) {
            fail(s, "malformed claim result");
            break;
        }
        if (rc == 0) {
            if ((uint64_t)x.owner_session != h->op.b) {
                fail(s, "claim by %llx returned owner %llx", (unsigned long long)h->op.b,
                     (unsigned long long)x.owner_session);
                break;
            }
            h->op.ok = 1;
            h->op.out = 0;
            s->res->claims_ok++;
            cl->last[cl->key] = h->op.b;
        } else if (rc == STORE_CONFLICT) {
            h->op.ok = 0;
            h->op.out = (uint64_t)x.owner_session;
            cl->last[cl->key] = 0;
        } else {
            fail(s, "claim returned %d", rc);
            break;
        }
        note_owner(s, cl->key, &x);
        break;
    }
    case OP_RELEASE:
        if (rc == 0) {
            h->op.ok = 1;
            h->op.out = h->op.a;
        } else if (rc == STORE_NOT_FOUND) {
            h->op.ok = 0;
            h->op.any_out = 1;
        } else {
            fail(s, "release returned %d", rc);
        }
        cl->last[cl->key] = 0;
        break;
    case OP_AUDIT: {
        audit_rec *a = audit_find(s, h->op.a);
        if (rc != 0)
            fail(s, "audit append returned %d", rc);
        else if (a)
            a->acked = 1;
        break;
    }
    default:
        fail(s, "unexpected store op %d", cl->kind);
        break;
    }
}

static void cb_prop(void *ctx, uint64_t cookie, int status, const unsigned char *res, size_t n)
{
    snode *sn = ctx;
    sim *s = sn->s;
    client *cl = client_for(s, cookie);
    hist_op *h;
    int c;
    if (cl == NULL)
        return;
    c = (int)(cl - s->cl);
    h = &s->h[cl->hist];
    if (status == RAFT_OK && s->o.store) {
        store_prop_done(s, sn, cl, h, res, n);
        if (s->failed)
            return;
        s->res->ops_ok++;
        client_done(s, c);
    } else if (status == RAFT_OK) {
        h->op.ret = s->now;
        if (cl->kind == OP_CAS) {
            if (n != 9) {
                fail(s, "cas result has %lu bytes", (unsigned long)n);
                return;
            }
            h->op.ok = res[0];
            h->op.out = get_u64le(res + 1);
            cl->last[cl->key] = h->op.ok ? h->op.b : h->op.out;
        } else if (cl->kind == OP_GET) {
            if (n != 8) {
                fail(s, "get result has %lu bytes", (unsigned long)n);
                return;
            }
            h->op.out = get_u64le(res);
            cl->last[cl->key] = h->op.out;
        } else {
            cl->last[cl->key] = h->op.a;
        }
        s->res->ops_ok++;
        trace(s, "client %d op %llu ok", c, (unsigned long long)cl->opseq);
        client_done(s, c);
    } else if (status == RAFT_ELOST) {
        h->dropped = 1;
        s->res->ops_failed++;
        client_done(s, c);
    } else {
        client_unknown(s, c);
    }
}

/* A register's value in a member's local database. */
static uint64_t store_read(sim *s, snode *sn, uint64_t key)
{
    store *d = rsm_local(sn->rs);
    if (key >= STORE_FIRST_SECTOR) {
        store_sector x;
        char name[32];
        int rc;
        snprintf(name, sizeof name, "S%llu", (unsigned long long)key);
        rc = store_sector_get(d, name, &x);
        if (rc == STORE_NOT_FOUND)
            return 0;
        if (rc != 0) {
            fail(s, "sector_get failed");
            return 0;
        }
        return (uint64_t)x.owner_session;
    } else {
        char k[32], v[64];
        uint64_t val = 0;
        int rc;
        snprintf(k, sizeof k, "k%llu", (unsigned long long)key);
        rc = store_config_get(d, k, v, sizeof v);
        if (rc == STORE_NOT_FOUND)
            return 0;
        if (rc != 0 || slice_to_u64(slice_cstr(v), 10, &val) != 0)
            fail(s, "config_get failed");
        return val;
    }
}

static void cb_read(void *ctx, uint64_t cookie, int status)
{
    snode *sn = ctx;
    sim *s = sn->s;
    client *cl = client_for(s, cookie);
    hist_op *h;
    int c;
    if (cl == NULL)
        return;
    c = (int)(cl - s->cl);
    h = &s->h[cl->hist];
    if (status == RAFT_OK) {
        h->op.ret = s->now;
        h->op.out = sn->rs ? store_read(s, sn, cl->key) : kv_get(&sn->kv, cl->key);
        cl->last[cl->key] = h->op.out;
        s->res->reads_ok++;
        s->res->ops_ok++;
        client_done(s, c);
    } else {
        h->dropped = 1;
        s->res->ops_failed++;
        client_done(s, c);
    }
}

/* ---- network ---- */

static void cb_send(void *ctx, raft_id to, const unsigned char *p, size_t n)
{
    snode *sn = ctx;
    sim *s = sn->s;
    snode *dst = by_id(s, to);
    uint64_t delay;
    int copies = 1, k;
    if (s->o.verbose > 1) {
        raft_msg m;
        static raft_entry ents[RAFT_MAX_MSG_ENTRIES];
        if (raft_msg_decode(p, n, &m, ents, RAFT_MAX_MSG_ENTRIES) == RAFT_OK)
            trace(s, "  msg %d %llu->%llu t%llu idx %llu lt %llu c %llu n %u fl %x ctx %llu hint %llu/%llu%s",
                  m.type, (unsigned long long)m.from, (unsigned long long)m.to,
                  (unsigned long long)m.term, (unsigned long long)m.index,
                  (unsigned long long)m.log_term, (unsigned long long)m.commit, m.n_entries,
                  m.flags, (unsigned long long)m.ctx, (unsigned long long)m.hint_index,
                  (unsigned long long)m.hint_term,
                  (dst == NULL || s->block[sn->slot][dst->slot]) ? " BLOCKED" : "");
    }
    if (dst == NULL || s->block[sn->slot][dst->slot])
        return;
    if (n > 1 && p[1] == RAFT_MSG_SNAPSHOT)
        s->res->snapshots_sent++;
    if ((int)rnd(s, 100) < s->drop_pct)
        return;
    if ((int)rnd(s, 100) < s->dup_pct)
        copies = 2;
    for (k = 0; k < copies; k++) {
        delay = 1 + rnd(s, (uint64_t)s->delay_max);
        if (k == 1 && rnd(s, 2))
            delay += rnd(s, 800); /* an old copy replayed much later */
        if ((int)rnd(s, 100) < s->spike_pct)
            delay += 100 + rnd(s, 900);
        push(s, s->now + delay, EV_DELIVER, dst->slot, to, 0, p, n);
    }
}

static int cb_crash(void *ctx, int where)
{
    snode *sn = ctx;
    sim *s = sn->s;
    if (s->crash_rate && rnd(s, 100000) < s->crash_rate) {
        sn->crash_where = where;
        return 1;
    }
    return 0;
}

/* ---- node lifecycle ---- */

static void node_start(sim *s, snode *sn);

static void node_stop(sim *s, snode *sn, int torn)
{
    int c;
    if (!sn->up)
        return;
    for (c = 0; c < s->ncl; c++)
        if (s->cl[c].busy && s->cl[c].slot == sn->slot)
            client_unknown(s, c);
    raft_node_close(sn->node);
    sn->node = NULL;
    kv_free(&sn->kv);
    rsm_close(sn->rs);
    sn->rs = NULL;
    sn->up = 0;
    sn->gen++;
    memfs_crash(sn->fs, rnd64(s), torn);
}

static void node_crash(sim *s, snode *sn, uint64_t down_ms, int torn)
{
    if (!sn->up)
        return;
    trace(s, "crash node %llu%s", (unsigned long long)sn->id, torn ? " (torn)" : "");
    node_stop(s, sn, torn);
    s->res->crashes++;
    if (torn)
        s->res->torn++;
    if (rnd(s, 2))
        down_ms = 1 + rnd(s, 60);
    push(s, s->now + down_ms, EV_RESTART, sn->slot, sn->gen, 0, NULL, 0);
}

/* After every call into a node: did a crash point fire? */
static void after_call(sim *s, snode *sn)
{
    if (sn->up && raft_node_failed(sn->node))
        fail(s, "node %llu storage failed", (unsigned long long)sn->id);
    if (sn->up && raft_node_crashed(sn->node))
        node_crash(s, sn, 10 + rnd(s, 1500), sn->crash_where == RAFT_CRASH_BEFORE_SYNC);
}

static void node_start(sim *s, snode *sn)
{
    raft_node_options o;
    raft_node_io io;
    int rc;
    raft_node_options_default(&o, sn->id, s->o.seed * 1000003u + sn->id * 7919u + sn->starts);
    sn->starts++;
    o.raft.heartbeat_ms = HEARTBEAT_MS;
    o.raft.election_ms = ELECTION_MS;
    o.raft.drift_pct = DRIFT_PCT;
    o.raft.max_inflight = 4;
    o.raft.max_msg_bytes = 200;
    o.raft.max_apply_bytes = 300;
    o.snapshot_every = s->snapshot_every;
    o.chunk_bytes = s->o.store ? 16384 : 48; /* a database image is ~100 KiB */
    o.request_ms = 3000;
    memset(&io, 0, sizeof io);
    io.ctx = sn;
    io.send = cb_send;
    io.proposal_done = cb_prop;
    io.read_done = cb_read;
    io.crash_point = cb_crash;
    kv_init(&sn->kv);
    if (s->o.store && !sn->witness) {
        sn->rs = rsm_open(sn->dbpath, NULL);
        if (sn->rs == NULL) {
            fail(s, "node %llu: cannot open %s", (unsigned long long)sn->id, sn->dbpath);
            return;
        }
    }
    sn->crash_where = 0;
    sn->up = 1;
    sn->checked_term = 0;
    rc = raft_node_open(&sn->node, &o, &rfs_mem, sn->fs, sn->prefix, sn->witness ? NULL : &sim_sm,
                        sn, &io, sn->founder ? &s->boot : NULL, local_now(s, sn));
    if (sn->node == NULL) {
        sn->up = 0;
        fail(s, "node %llu failed to open: %s", (unsigned long long)sn->id, raft_strerror(rc));
        return;
    }
    trace(s, "start node %llu", (unsigned long long)sn->id);
    after_call(s, sn);
}

static snode *slot_new(sim *s, int witness, int want_voter)
{
    snode *sn;
    int i;
    for (i = 0; i < MAX_SLOTS; i++)
        if (s->n[i].state == SLOT_FREE)
            break;
    if (i == MAX_SLOTS)
        return NULL;
    if (i >= s->nslots)
        s->nslots = i + 1;
    sn = &s->n[i];
    memset(sn, 0, sizeof *sn);
    sn->s = s;
    sn->slot = i;
    sn->state = SLOT_JOINING;
    sn->id = ++s->next_id;
    sn->witness = witness;
    sn->want_voter = want_voter;
    sn->fs = memfs_new();
    sn->rate_pm = random_rate(s);
    sn->base_sim = s->now;
    sn->base_local = 1000000 + rnd(s, 1000000);
    memcpy(sn->prefix, "node", 5);
    if (s->o.store)
        snprintf(sn->dbpath, sizeof sn->dbpath, "%s/openfsd-sim-%llx-%llu-%llu.db", s->dbdir, s->dbtag,
                 (unsigned long long)s->o.seed, (unsigned long long)sn->id);
    if (sn->fs == NULL)
        fail(s, "out of memory");
    push(s, s->now + rnd(s, TICK_MS) + 1, EV_TICK, i, 0, 0, NULL, 0);
    return sn;
}

static void remove_db(snode *sn)
{
    static const char *const sfx[] = {"", "-wal", "-shm", "-journal"};
    char p[600];
    size_t i;
    if (sn->dbpath[0] == '\0')
        return;
    for (i = 0; i < sizeof sfx / sizeof sfx[0]; i++) {
        snprintf(p, sizeof p, "%s%s", sn->dbpath, sfx[i]);
        (void)remove(p);
    }
}

static void slot_retire(sim *s, snode *sn)
{
    trace(s, "retire node %llu", (unsigned long long)sn->id);
    node_stop(s, sn, 0);
    memfs_free(sn->fs);
    sn->fs = NULL;
    sn->state = SLOT_RETIRED;
    remove_db(sn);
}

/* ---- invariants ---- */

static raft_id *grow_ids(sim *s, raft_id **arr, size_t *n, uint64_t idx)
{
    if (idx >= *n) {
        size_t nc = *n ? *n : 64;
        raft_id *na;
        while (nc <= idx)
            nc *= 2;
        na = realloc(*arr, nc * sizeof *na);
        if (na == NULL) {
            fail(s, "out of memory");
            return NULL;
        }
        memset(na + *n, 0, (nc - *n) * sizeof *na);
        *arr = na;
        *n = nc;
    }
    return &(*arr)[idx];
}

/* Leader completeness: entries committed in earlier terms are in the log of
 * every later leader. */
static void check_leader_complete(sim *s, snode *sn, const raft_status *st)
{
    uint64_t i;
    for (i = 1; i < s->norc; i++) {
        const oracle *o = &s->orc[i];
        const raft_entry *e;
        if (!o->set || o->min_term >= st->term)
            continue;
        if (i < st->snap_index)
            continue;
        if (i == st->snap_index) {
            if (o->term != st->snap_term)
                fail(s, "leader %llu term %llu: snapshot at %llu has term %llu, committed %llu",
                     (unsigned long long)sn->id, (unsigned long long)st->term,
                     (unsigned long long)i, (unsigned long long)st->snap_term,
                     (unsigned long long)o->term);
            continue;
        }
        e = raft_entry_at(core(sn), i);
        if (e == NULL || e->term != o->term || entry_hash(e) != o->hash) {
            fail(s, "leader completeness: leader %llu (term %llu) lacks committed entry %llu",
                 (unsigned long long)sn->id, (unsigned long long)st->term, (unsigned long long)i);
            return;
        }
    }
}

static void check_log_matching(sim *s)
{
    int a, b;
    for (a = 0; a < s->nslots; a++) {
        for (b = a + 1; b < s->nslots; b++) {
            const raft *ra, *rb;
            raft_status sa, sb;
            uint64_t lo, hi, i, top = 0;
            if (!s->n[a].up || !s->n[b].up)
                continue;
            ra = core(&s->n[a]);
            rb = core(&s->n[b]);
            raft_status_get(ra, &sa);
            raft_status_get(rb, &sb);
            lo = (sa.snap_index > sb.snap_index ? sa.snap_index : sb.snap_index) + 1;
            hi = sa.last_index < sb.last_index ? sa.last_index : sb.last_index;
            for (i = hi; i >= lo && i > 0; i--) {
                if (raft_entry_at(ra, i)->term == raft_entry_at(rb, i)->term) {
                    top = i;
                    break;
                }
            }
            for (i = lo; i <= top; i++) {
                const raft_entry *x = raft_entry_at(ra, i), *y = raft_entry_at(rb, i);
                if (x->term != y->term || entry_hash(x) != entry_hash(y)) {
                    fail(s, "log matching: nodes %llu and %llu agree at %llu but differ at %llu",
                         (unsigned long long)s->n[a].id, (unsigned long long)s->n[b].id,
                         (unsigned long long)top, (unsigned long long)i);
                    return;
                }
            }
        }
    }
}

static void check_invariants(sim *s)
{
    int i, holders = 0;
    raft_id holder = 0;
    for (i = 0; i < s->nslots && !s->failed; i++) {
        snode *sn = &s->n[i];
        raft_status st;
        uint64_t lt;
        if (!sn->up)
            continue;
        raft_status_get(core(sn), &st);
        if (st.term > s->res->max_term)
            s->res->max_term = st.term;
        if (st.commit > st.last_index || st.applied > st.commit)
            fail(s, "node %llu: commit %llu, applied %llu, last %llu", (unsigned long long)sn->id,
                 (unsigned long long)st.commit, (unsigned long long)st.applied,
                 (unsigned long long)st.last_index);
        if (st.role == RAFT_LEADER) {
            raft_id *tl = grow_ids(s, &s->term_leader, &s->nterm, st.term);
            if (tl == NULL)
                return;
            if (*tl == 0) {
                *tl = sn->id;
                s->res->elections++;
                trace(s, "leader %llu term %llu", (unsigned long long)sn->id,
                      (unsigned long long)st.term);
            } else if (*tl != sn->id) {
                fail(s, "election safety: nodes %llu and %llu both lead term %llu",
                     (unsigned long long)*tl, (unsigned long long)sn->id,
                     (unsigned long long)st.term);
                return;
            }
            if (sn->checked_term != st.term) {
                sn->checked_term = st.term;
                check_leader_complete(s, sn, &st);
            }
        }
        lt = raft_lease_term(core(sn), local_now(s, sn));
        if (lt) {
            raft_id *lh = grow_ids(s, &s->lease_holder, &s->nlease, lt);
            if (lh == NULL)
                return;
            if (*lh == 0)
                *lh = sn->id;
            else if (*lh != sn->id)
                fail(s, "two lease holders for fencing term %llu", (unsigned long long)lt);
            holders++;
            if (holders > 1)
                fail(s, "lease: nodes %llu and %llu hold a lease at the same time",
                     (unsigned long long)holder, (unsigned long long)sn->id);
            holder = sn->id;
        }
    }
    if (!s->failed && (s->res->events % 64) == 0)
        check_log_matching(s);
}

/* ---- clients issuing operations ---- */

/* Clients go to the leader, to any node that believes it leads (deposed
 * leaders included: they must not serve stale reads), or anywhere. */
static snode *pick_client_node(sim *s)
{
    snode *cand[MAX_SLOTS], *l;
    int i, n = 0;
    uint64_t r = rnd(s, 100);
    if (r < 35) {
        l = leader(s);
        if (l && !l->witness)
            return l;
    } else if (r < 60) {
        for (i = 0; i < s->nslots; i++) {
            raft_status st;
            if (!s->n[i].up || s->n[i].witness)
                continue;
            raft_status_get(core(&s->n[i]), &st);
            if (st.role == RAFT_LEADER)
                cand[n++] = &s->n[i];
        }
        if (n)
            return cand[rnd(s, (uint64_t)n)];
    }
    for (i = 0; i < s->nslots; i++)
        if (s->n[i].up && !s->n[i].witness)
            cand[n++] = &s->n[i];
    return n ? cand[rnd(s, (uint64_t)n)] : NULL;
}

/* Store mode: one operation through the replicated SQLite state machine. */
static void store_issue(sim *s, int c, snode *sn)
{
    client *cl = &s->cl[c];
    uint64_t r = rnd(s, 100), cookie;
    hist_op *h;
    int rc, lin;
    cl->key = 1 + rnd(s, N_KEYS);
    if (r < 12) {
        cl->kind = OP_AUDIT;
    } else if (r < 50) {
        cl->kind = r < 30 ? OP_READ_LEASE : OP_READ_INDEX;
    } else if (cl->key < STORE_FIRST_SECTOR) {
        cl->kind = OP_PUT;
    } else {
        cl->kind = cl->last[cl->key] && r < 80 ? OP_RELEASE : OP_CLAIM;
    }
    lin = cl->kind == OP_PUT ? LIN_WRITE : cl->kind == OP_CLAIM || cl->kind == OP_RELEASE ? LIN_CAS : LIN_READ;
    cl->opseq++;
    cl->slot = sn->slot;
    cl->hist = hist_add(s, cl->kind == OP_AUDIT ? 0 : cl->key, lin);
    if (s->failed)
        return;
    h = &s->h[cl->hist];
    h->client = c;
    h->mode = cl->kind;
    h->node = sn->id;
    cookie = ((uint64_t)c << 40) | cl->opseq;
    cl->busy = 1;
    buf_reset(&s->cmd);
    switch (cl->kind) {
    case OP_PUT: {
        char k[32], v[32];
        h->op.a = ((uint64_t)(c + 1) << 48) | ++s->val_seq;
        snprintf(k, sizeof k, "k%llu", (unsigned long long)cl->key);
        snprintf(v, sizeof v, "%llu", (unsigned long long)h->op.a);
        rsm_enc_config_set(&s->cmd, k, v);
        break;
    }
    case OP_CLAIM: {
        store_sector x;
        memset(&x, 0, sizeof x);
        snprintf(x.name, sizeof x.name, "S%llu", (unsigned long long)cl->key);
        h->op.a = 0;
        h->op.b = ((uint64_t)(c + 1) << 48) | ++s->val_seq;
        x.owner_cid = c + 1;
        x.owner_session = (long long)h->op.b;
        memcpy(x.callsign, "SIM_CTR", 8);
        x.claimed_at = (long long)s->now;
        x.lease_until = SECTOR_LEASE_FOREVER;
        rsm_enc_sector_claim(&s->cmd, &x, (long long)s->now);
        break;
    }
    case OP_RELEASE: {
        char name[32];
        snprintf(name, sizeof name, "S%llu", (unsigned long long)cl->key);
        h->op.a = cl->last[cl->key];
        h->op.b = 0;
        rsm_enc_sector_release(&s->cmd, name, (long long)h->op.a);
        break;
    }
    case OP_AUDIT: {
        store_audit a;
        audit_rec *ar;
        memset(&a, 0, sizeof a);
        h->op.a = ((uint64_t)(c + 1) << 48) | ++s->val_seq;
        a.at = (long long)s->now;
        memcpy(a.action, "sim", 4);
        snprintf(a.detail, sizeof a.detail, "a%llu", (unsigned long long)h->op.a);
        rsm_enc_audit(&s->cmd, &a);
        rsm_op_set_id(&s->cmd, 100u + (uint64_t)c, h->op.a);
        if (s->naud == s->capaud) {
            size_t nc = s->capaud ? s->capaud * 2 : 256;
            audit_rec *na = realloc(s->aud, nc * sizeof *na);
            if (na == NULL) {
                fail(s, "out of memory");
                return;
            }
            s->aud = na;
            s->capaud = nc;
        }
        ar = &s->aud[s->naud++];
        ar->val = h->op.a;
        ar->acked = 0;
        break;
    }
    default:
        break;
    }
    if (cl->kind == OP_READ_LEASE || cl->kind == OP_READ_INDEX) {
        rc = raft_node_read(sn->node, cookie, cl->kind == OP_READ_LEASE, local_now(s, sn));
    } else {
        rc = raft_node_propose(sn->node, s->cmd.p, s->cmd.len, cookie, local_now(s, sn));
        if (cl->kind == OP_AUDIT && rnd(s, 100) < 40) {
            /* The same write proposed again later, at whichever node leads
             * then, as a retry after a leader change would: it must take
             * effect once. */
            uint64_t later = rnd(s, 1500);
            s->res->audit_dups++;
            push(s, s->now + later, EV_RETRY, -1, (uint64_t)c, 0, (const unsigned char *)s->cmd.p, s->cmd.len);
        }
    }
    if (rc != RAFT_OK) {
        if (cl->busy && cl->opseq == (cookie & ((1ull << 40) - 1))) {
            s->h[cl->hist].dropped = 1;
            cl->busy = 0;
            push(s, s->now + 5 + rnd(s, 40), EV_CLIENT, -1, (uint64_t)c, 0, NULL, 0);
        }
    } else if (cl->busy && cl->opseq == (cookie & ((1ull << 40) - 1))) {
        push(s, s->now + CLIENT_TIMEOUT_MS, EV_CTIMEOUT, -1, (uint64_t)c, cl->opseq, NULL, 0);
    }
    after_call(s, sn);
}

static void client_issue(sim *s, int c)
{
    client *cl = &s->cl[c];
    snode *sn;
    uint64_t r, cookie;
    int rc;
    hist_op *h;
    if (!s->clients_on || cl->busy)
        return;
    if (s->now < s->paused_until) {
        push(s, s->paused_until + rnd(s, 20), EV_CLIENT, -1, (uint64_t)c, 0, NULL, 0);
        return;
    }
    sn = pick_client_node(s);
    if (sn == NULL) {
        push(s, s->now + 50, EV_CLIENT, -1, (uint64_t)c, 0, NULL, 0);
        return;
    }
    if (s->o.store) {
        store_issue(s, c, sn);
        return;
    }
    r = rnd(s, 100);
    cl->kind = r < 30 ? OP_PUT : r < 45 ? OP_CAS : r < 65 ? OP_READ_LEASE : r < 85 ? OP_READ_INDEX : OP_GET;
    cl->key = 1 + rnd(s, N_KEYS);
    cl->opseq++;
    cl->slot = sn->slot;
    cl->hist = hist_add(s, cl->key,
                        cl->kind == OP_PUT ? LIN_WRITE : cl->kind == OP_CAS ? LIN_CAS : LIN_READ);
    if (s->failed)
        return;
    h = &s->h[cl->hist];
    h->client = c;
    h->mode = cl->kind;
    h->node = sn->id;
    cookie = ((uint64_t)c << 40) | cl->opseq;
    cl->busy = 1;
    buf_reset(&s->cmd);
    switch (cl->kind) {
    case OP_PUT:
        h->op.a = ((uint64_t)(c + 1) << 48) | ++s->val_seq;
        kv_cmd_put(&s->cmd, cl->key, h->op.a);
        rc = raft_node_propose(sn->node, s->cmd.p, s->cmd.len, cookie, local_now(s, sn));
        break;
    case OP_CAS:
        h->op.a = rnd(s, 4) ? cl->last[cl->key] : 0;
        h->op.b = ((uint64_t)(c + 1) << 48) | ++s->val_seq;
        kv_cmd_cas(&s->cmd, cl->key, h->op.a, h->op.b);
        rc = raft_node_propose(sn->node, s->cmd.p, s->cmd.len, cookie, local_now(s, sn));
        break;
    case OP_GET:
        kv_cmd_get(&s->cmd, cl->key);
        rc = raft_node_propose(sn->node, s->cmd.p, s->cmd.len, cookie, local_now(s, sn));
        break;
    default:
        rc = raft_node_read(sn->node, cookie, cl->kind == OP_READ_LEASE, local_now(s, sn));
        break;
    }
    if (rc != RAFT_OK) {
        /* refused before it started: not part of the history */
        if (cl->busy && cl->opseq == (cookie & ((1ull << 40) - 1))) {
            s->h[cl->hist].dropped = 1;
            cl->busy = 0;
            push(s, s->now + 5 + rnd(s, 40), EV_CLIENT, -1, (uint64_t)c, 0, NULL, 0);
        }
    } else if (cl->busy && cl->opseq == (cookie & ((1ull << 40) - 1))) {
        push(s, s->now + CLIENT_TIMEOUT_MS, EV_CTIMEOUT, -1, (uint64_t)c, cl->opseq, NULL, 0);
    }
    after_call(s, sn);
}

/* ---- faults ---- */

static int up_slots(sim *s, snode **out)
{
    int i, n = 0;
    for (i = 0; i < s->nslots; i++)
        if (s->n[i].up)
            out[n++] = &s->n[i];
    return n;
}

static int wiped_in_conf(sim *s, const raft_conf *c)
{
    int i;
    for (i = 0; i < s->nwiped; i++)
        if (raft_conf_find(c, s->wiped[i]) >= 0)
            return 1;
    return 0;
}

static uint32_t conf_voters(const raft_conf *c)
{
    uint32_t i, v = 0;
    for (i = 0; i < c->n; i++)
        if (c->m[i].kind != RAFT_LEARNER)
            v++;
    return v;
}

static void try_wipe(sim *s)
{
    snode *l = leader(s), *t, *rep;
    raft_status st;
    if (l == NULL)
        return;
    raft_status_get(core(l), &st);
    /* One disk at a time: the previous loss must be fully repaired. */
    if (st.conf_index > st.commit || wiped_in_conf(s, &st.conf) || conf_voters(&st.conf) < 3)
        return;
    t = by_id(s, st.conf.m[rnd(s, st.conf.n)].id);
    if (t == NULL || t->state == SLOT_RETIRED)
        return;
    {
        int i;
        for (i = 0; i < s->nslots; i++)
            if (s->n[i].state == SLOT_JOINING)
                return; /* wait for the last replacement to join */
    }
    trace(s, "wipe node %llu", (unsigned long long)t->id);
    s->wiped[s->nwiped++] = t->id;
    s->res->wipes++;
    rep = slot_new(s, t->witness, raft_conf_find(&st.conf, t->id) >= 0 &&
                                      st.conf.m[raft_conf_find(&st.conf, t->id)].kind != RAFT_LEARNER);
    slot_retire(s, t);
    if (rep)
        node_start(s, rep);
}

static void fault(sim *s)
{
    snode *ups[MAX_SLOTS];
    int n = up_slots(s, ups), i, j;
    uint64_t r = rnd(s, 100);
    if (r < 12) {
        int kind = (int)rnd(s, 3);
        memset(s->block, 0, sizeof s->block);
        if (kind == 0 && s->nslots) {
            int x = (int)rnd(s, (uint64_t)s->nslots);
            for (i = 0; i < s->nslots; i++)
                s->block[x][i] = s->block[i][x] = 1;
            trace(s, "isolate slot %d", x);
        } else if (kind == 1) {
            unsigned char side[MAX_SLOTS];
            for (i = 0; i < s->nslots; i++)
                side[i] = (unsigned char)rnd(s, 2);
            for (i = 0; i < s->nslots; i++)
                for (j = 0; j < s->nslots; j++)
                    if (side[i] != side[j])
                        s->block[i][j] = 1;
            trace(s, "split partition");
        } else {
            int k, pairs = 1 + (int)rnd(s, 3);
            for (k = 0; k < pairs && s->nslots > 1; k++) {
                int a = (int)rnd(s, (uint64_t)s->nslots), b = (int)rnd(s, (uint64_t)s->nslots);
                if (a != b)
                    s->block[a][b] = 1;
            }
            trace(s, "asymmetric partition");
        }
    } else if (r < 25) {
        memset(s->block, 0, sizeof s->block);
        trace(s, "heal partitions");
    } else if (r < 35) {
        static const int drops[] = {0, 0, 1, 5, 20, 40}, dups[] = {0, 0, 2, 10},
                         delays[] = {2, 10, 30, 100}, spikes[] = {0, 1, 5};
        s->drop_pct = drops[rnd(s, 6)];
        s->dup_pct = dups[rnd(s, 4)];
        s->delay_max = delays[rnd(s, 4)];
        s->spike_pct = spikes[rnd(s, 3)];
        trace(s, "net drop %d dup %d delay %d spike %d", s->drop_pct, s->dup_pct, s->delay_max,
              s->spike_pct);
    } else if (r < 50) {
        if (n) {
            /* one draw per statement: argument evaluation order is unspecified */
            snode *who = ups[rnd(s, (uint64_t)n)];
            uint64_t down = 10 + rnd(s, 3000);
            node_crash(s, who, down, (int)rnd(s, 2));
        }
    } else if (r < 53) {
        for (i = 0; i < 2 && n > 0; i++) {
            n = up_slots(s, ups);
            if (n) {
                snode *who = ups[rnd(s, (uint64_t)n)];
                node_crash(s, who, 10 + rnd(s, 2000), 1);
            }
        }
    } else if (r < 57) {
        try_wipe(s);
    } else if (r < 65) {
        if (n) {
            snode *sn = ups[rnd(s, (uint64_t)n)];
            set_rate(s, sn, random_rate(s));
        }
    } else if (r < 70) {
        static const uint32_t rates[] = {0, 5, 50, 300, 1500};
        s->crash_rate = rates[rnd(s, 5)];
    } else if (r < 82) {
        /* Aim at the leader: cut it off fully, or one way only. */
        snode *l = leader(s);
        if (l) {
            int x = l->slot, mode = (int)rnd(s, 3);
            memset(s->block, 0, sizeof s->block);
            for (i = 0; i < s->nslots; i++) {
                if (i == x)
                    continue;
                if (mode != 1)
                    s->block[i][x] = 1; /* leader hears nothing */
                if (mode != 2 && (mode == 0 || rnd(s, 2)))
                    s->block[x][i] = 1; /* leader reaches only some */
            }
            trace(s, "cut off leader %llu (mode %d)", (unsigned long long)l->id, mode);
        }
    } else if (r < 86) {
        snode *l = leader(s);
        if (l) {
            uint64_t down = 1 + rnd(s, 1000);
            node_crash(s, l, down, (int)rnd(s, 2));
        }
    } else if (r < 90) {
        s->paused_until = s->now + 200 + rnd(s, 1500);
        trace(s, "clients pause");
    }
    push(s, s->now + 30 + rnd(s, 300), EV_FAULT, -1, 0, 0, NULL, 0);
}

/* ---- operator: membership and transfers ---- */

static int conf_op(sim *s, snode *l, int op, raft_id id, uint64_t lnow)
{
    int rc = raft_node_conf(l->node, op, id, lnow);
    if (rc == RAFT_OK)
        s->res->conf_changes++;
    return rc;
}

static void oper(sim *s)
{
    snode *l = leader(s), *t;
    raft_status st;
    uint64_t lnow;
    int i, rc = RAFT_OK;
    uint64_t next = s->now + 100 + rnd(s, 500);
    push(s, next, EV_OPER, -1, 0, 0, NULL, 0);
    if (l == NULL || l->witness)
        return;
    raft_status_get(core(l), &st);
    if (st.conf_index > st.commit || st.self_kind != RAFT_VOTER)
        return;
    lnow = local_now(s, l);
    /* Members no longer in a committed configuration are shut down. */
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        if (sn->state == SLOT_MEMBER && raft_conf_find(&st.conf, sn->id) < 0)
            slot_retire(s, sn);
    }
    /* Repair first. */
    for (i = 0; i < s->nwiped; i++) {
        if (raft_conf_find(&st.conf, s->wiped[i]) >= 0) {
            rc = conf_op(s, l, RAFT_CONF_REMOVE, s->wiped[i], lnow);
            trace(s, "oper: remove wiped %llu: %s", (unsigned long long)s->wiped[i],
                  raft_strerror(rc));
            goto done;
        }
    }
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        if (sn->state != SLOT_JOINING)
            continue;
        if (raft_conf_find(&st.conf, sn->id) >= 0) {
            sn->state = SLOT_MEMBER;
            continue;
        }
        rc = conf_op(s, l, RAFT_CONF_ADD_LEARNER, sn->id, lnow);
        trace(s, "oper: add learner %llu: %s", (unsigned long long)sn->id, raft_strerror(rc));
        goto done;
    }
    for (i = 0; i < (int)st.conf.n; i++) {
        t = by_id(s, st.conf.m[i].id);
        if (t && t->want_voter && st.conf.m[i].kind == RAFT_LEARNER && t->state == SLOT_MEMBER) {
            rc = conf_op(s, l, t->witness ? RAFT_CONF_PROMOTE_WITNESS : RAFT_CONF_PROMOTE,
                                t->id, lnow);
            trace(s, "oper: promote %llu: %s", (unsigned long long)t->id, raft_strerror(rc));
            if (rc == RAFT_OK)
                goto done;
        }
    }
    if (s->phase != 0)
        goto done;
    {
        uint64_t r = rnd(s, 100);
        uint32_t voters = conf_voters(&st.conf);
        t = by_id(s, st.conf.m[rnd(s, st.conf.n)].id);
        if (t == NULL || t->state != SLOT_MEMBER)
            goto done;
        i = raft_conf_find(&st.conf, t->id);
        if (r < 35) {
            if (st.conf.m[i].kind == RAFT_VOTER && t != l) {
                rc = raft_node_transfer(l->node, t->id, lnow);
                trace(s, "oper: transfer to %llu: %s", (unsigned long long)t->id, raft_strerror(rc));
                if (rc == RAFT_OK)
                    s->res->transfers++;
            }
        } else if (r < 42) {
            if (st.conf.n < 7) {
                snode *sp = slot_new(s, 0, (int)rnd(s, 2));
                if (sp) {
                    node_start(s, sp);
                    trace(s, "oper: new spare %llu", (unsigned long long)sp->id);
                }
            }
        } else if (r < 45) {
            if (voters > 3 && st.conf.m[i].kind != RAFT_LEARNER) {
                t->want_voter = 0;
                rc = conf_op(s, l, RAFT_CONF_DEMOTE, t->id, lnow);
                trace(s, "oper: demote %llu: %s", (unsigned long long)t->id, raft_strerror(rc));
            }
        } else if (r < 55) {
            if (st.conf.m[i].kind == RAFT_LEARNER && !t->want_voter) {
                rc = conf_op(s, l, RAFT_CONF_REMOVE, t->id, lnow);
                trace(s, "oper: remove learner %llu: %s", (unsigned long long)t->id,
                      raft_strerror(rc));
            }
        } else if (r < 60) {
            if (voters > 3 && st.conf.m[i].kind != RAFT_LEARNER) {
                rc = conf_op(s, l, RAFT_CONF_REMOVE, t->id, lnow);
                trace(s, "oper: remove voter %llu: %s", (unsigned long long)t->id,
                      raft_strerror(rc));
            }
        } else if (r < 65) {
            if (st.conf.m[i].kind == RAFT_LEARNER && t->want_voter == 0 && !t->witness)
                t->want_voter = 1;
        }
    }
done:
    after_call(s, l);
}

/* ---- phases ---- */

static void begin_heal(sim *s)
{
    int i;
    s->phase = 1;
    s->heal_at = s->now;
    memset(s->block, 0, sizeof s->block);
    s->drop_pct = 0;
    s->dup_pct = 0;
    s->delay_max = 5;
    s->spike_pct = 0;
    s->crash_rate = 0;
    trace(s, "heal");
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        if (!sn->up && (sn->state == SLOT_MEMBER || sn->state == SLOT_JOINING)) {
            sn->gen++;
            node_start(s, sn);
            s->res->restarts++;
        }
    }
}

static void dispatch(sim *s, event *e)
{
    snode *sn = e->slot >= 0 ? &s->n[e->slot] : NULL;
    switch (e->type) {
    case EV_DELIVER:
        if (sn->up && sn->id == e->a) {
            raft_node_receive(sn->node, e->data, e->len, local_now(s, sn));
            after_call(s, sn);
        }
        break;
    case EV_TICK:
        if (sn->state == SLOT_RETIRED || sn->state == SLOT_FREE)
            break;
        if (sn->up) {
            raft_node_tick(sn->node, local_now(s, sn));
            after_call(s, sn);
        }
        push(s, s->now + (uint64_t)TICK_MS * 1000u / sn->rate_pm, EV_TICK, e->slot, 0, 0, NULL, 0);
        break;
    case EV_CLIENT:
        client_issue(s, (int)e->a);
        break;
    case EV_CTIMEOUT: {
        client *cl = &s->cl[e->a];
        if (cl->busy && cl->opseq == e->b)
            client_unknown(s, (int)e->a);
        break;
    }
    case EV_FAULT:
        if (s->phase == 0)
            fault(s);
        break;
    case EV_OPER:
        oper(s);
        break;
    case EV_RETRY: {
        snode *l = leader(s);
        if (l && !l->witness) {
            (void)raft_node_propose(l->node, e->data, e->len, (e->a << 40) | AUDIT_DUP_COOKIE, local_now(s, l));
            after_call(s, l);
        }
        break;
    }
    case EV_RESTART:
        if (!sn->up && sn->gen == e->a && (sn->state == SLOT_MEMBER || sn->state == SLOT_JOINING)) {
            s->res->restarts++;
            node_start(s, sn);
        }
        break;
    default:
        break;
    }
}

static void dump(sim *s)
{
    int i;
    uint32_t k;
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        raft_status st;
        if (!sn->up) {
            fprintf(stderr, "  node %llu down (state %d)\n", (unsigned long long)sn->id, sn->state);
            continue;
        }
        raft_status_get(core(sn), &st);
        fprintf(stderr,
                "  node %llu%s role %d term %llu vote %llu lead %llu commit %llu applied %llu "
                "stable %llu last %llu/%llu snap %llu lease %llu conf@%llu:",
                (unsigned long long)sn->id, sn->witness ? " (witness)" : "", st.role,
                (unsigned long long)st.term, (unsigned long long)st.vote,
                (unsigned long long)st.leader, (unsigned long long)st.commit,
                (unsigned long long)st.applied, (unsigned long long)st.stable,
                (unsigned long long)st.last_index, (unsigned long long)st.last_term,
                (unsigned long long)st.snap_index,
                (unsigned long long)raft_lease_term(core(sn), local_now(s, sn)),
                (unsigned long long)st.conf_index);
        for (k = 0; k < st.conf.n; k++)
            fprintf(stderr, " %llu/%d", (unsigned long long)st.conf.m[k].id, st.conf.m[k].kind);
        fputc('\n', stderr);
        if (st.role == RAFT_LEADER) {
            for (k = 0; k < st.conf.n; k++) {
                raft_peer_info pi;
                if (raft_peer(core(sn), st.conf.m[k].id, &pi) == RAFT_OK)
                    fprintf(stderr, "    peer %llu match %llu next %llu state %d ack %llu\n",
                            (unsigned long long)st.conf.m[k].id, (unsigned long long)pi.match,
                            (unsigned long long)pi.next, pi.state,
                            (unsigned long long)pi.last_ack_ms);
            }
        }
    }
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int count_audit(void *ctx, const store_value *row)
{
    sim *s = ctx;
    uint64_t val;
    audit_rec *a;
    /* audit_log: id, at, actor_cid, action, target, detail */
    if (row[5].n < 2 || row[5].p[0] != 'a' ||
        slice_to_u64(slice_make(row[5].p + 1, row[5].n - 1), 10, &val) != 0)
        return 0;
    a = audit_find(s, val);
    if (a == NULL) {
        fail(s, "audit row a%llu was never written", (unsigned long long)val);
        return 1;
    }
    if (a->acked < 0) {
        fail(s, "audit write a%llu applied twice", (unsigned long long)val);
        return 1;
    }
    a->acked = a->acked ? -1 : -2; /* seen: -1 acked, -2 not acked */
    return 0;
}

/* Every full member holds the same rows; each acknowledged audit write is
 * there exactly once, and no write is there twice. */
static void store_final_checks(sim *s, const raft_status *ls)
{
    snode *ref = NULL;
    int i;
    size_t k, which = 0;
    const store_table *audit = store_table_named("audit_log");
    for (i = 0; i < s->nslots && !s->failed; i++) {
        snode *sn = &s->n[i];
        int rc;
        if (!sn->up || sn->witness || sn->rs == NULL || raft_conf_find(&ls->conf, sn->id) < 0)
            continue;
        if (ref == NULL) {
            ref = sn;
            continue;
        }
        rc = store_compare(rsm_local(ref->rs), rsm_local(sn->rs), &which);
        if (rc != 0)
            fail(s, "databases of nodes %llu and %llu differ (table %s)", (unsigned long long)ref->id,
                 (unsigned long long)sn->id, rc > 0 ? store_tables[which].name : "?");
    }
    if (ref == NULL || s->failed || audit == NULL)
        return;
    if (store_dump(rsm_local(ref->rs), audit, count_audit, s) != 0 && !s->failed)
        fail(s, "audit dump failed");
    for (k = 0; k < s->naud && !s->failed; k++)
        if (s->aud[k].acked == 1)
            fail(s, "acknowledged audit write a%llu is missing", (unsigned long long)s->aud[k].val);
}

static void final_checks(sim *s)
{
    snode *l = leader(s);
    raft_status ls;
    int i;
    uint64_t key;
    if (s->healed_leader_at == 0) {
        fail(s, "liveness: no leader with a lease within %d ms of healing", HEAL_LEADER_MS);
        return;
    }
    if (l == NULL || raft_lease_term(core(l), local_now(s, l)) == 0) {
        fail(s, "liveness: no leader holding a lease at the end");
        return;
    }
    raft_status_get(core(l), &ls);
    for (i = 0; i < s->nslots; i++) {
        snode *sn = &s->n[i];
        raft_status st;
        if (!sn->up || raft_conf_find(&ls.conf, sn->id) < 0)
            continue;
        raft_status_get(core(sn), &st);
        if (st.commit != ls.commit || st.applied != ls.commit) {
            fail(s, "liveness: node %llu at commit %llu applied %llu, leader %llu commit %llu",
                 (unsigned long long)sn->id, (unsigned long long)st.commit,
                 (unsigned long long)st.applied, (unsigned long long)l->id,
                 (unsigned long long)ls.commit);
            return;
        }
        if (!sn->witness && !l->witness && sm_state(sn) != sm_state(l)) {
            fail(s, "final state differs between %llu and %llu", (unsigned long long)sn->id,
                 (unsigned long long)l->id);
            return;
        }
    }
    for (i = 0; i < s->ncl; i++)
        if (s->cl[i].busy) {
            fail(s, "client %d still waiting at the end", i);
            return;
        }
    if (s->o.store) {
        store_final_checks(s, &ls);
        if (s->failed)
            return;
    }
    /* Linearizability per key, ending with a read of the final value. */
    {
        snode *full = NULL;
        lin_op *ops = malloc((s->nh + 1) * sizeof *ops);
        uint64_t *vals = malloc((s->nh + 1) * sizeof *vals);
        size_t n, k, nv;
        if (ops == NULL || vals == NULL) {
            free(ops);
            free(vals);
            fail(s, "out of memory");
            return;
        }
        for (i = 0; i < s->nslots; i++)
            if (s->n[i].up && !s->n[i].witness && raft_conf_find(&ls.conf, s->n[i].id) >= 0)
                full = &s->n[i];
        for (key = 1; key <= N_KEYS && !s->failed; key++) {
            n = 0;
            nv = 0;
            for (k = 0; k < s->nh; k++) {
                const hist_op *h = &s->h[k];
                if (h->key != key || h->dropped)
                    continue;
                if (h->op.kind == LIN_READ && h->op.ret == LIN_PENDING)
                    continue;
                ops[n++] = h->op;
                if (h->op.kind == LIN_WRITE)
                    vals[nv++] = h->op.a;
            }
            /* Written values are unique, so a duplicate means a bug in the test. */
            qsort(vals, nv, sizeof *vals, cmp_u64);
            for (k = 1; k < nv; k++)
                if (vals[k] == vals[k - 1])
                    fail(s, "test bug: duplicate write value");
            if (full) {
                memset(&ops[n], 0, sizeof ops[n]);
                ops[n].kind = LIN_READ;
                ops[n].out = full->rs ? store_read(s, full, key) : kv_get(&full->kv, key);
                ops[n].call = s->now;
                ops[n].ret = s->now;
                n++;
            }
            {
                int lr = lin_check(ops, n, LIN_MAX_STATES);
                s->res->lin_checked++;
                if (lr == 0) {
                    fail(s, "linearizability violated on key %llu (%lu ops)",
                         (unsigned long long)key, (unsigned long)n);
                    if (s->o.verbose) {
                        for (k = 0; k < s->nh; k++) {
                            const hist_op *h = &s->h[k];
                            if (h->key != key || h->dropped)
                                continue;
                            fprintf(stderr, "  op c%d mode %d node %llu [%llu, %lld] a %llx b %llx out %llx ok %d\n",
                                    h->client, h->mode, (unsigned long long)h->node,
                                    (unsigned long long)h->op.call,
                                    h->op.ret == LIN_PENDING ? -1LL : (long long)h->op.ret,
                                    (unsigned long long)h->op.a, (unsigned long long)h->op.b,
                                    (unsigned long long)h->op.out, h->op.ok);
                        }
                    }
                }
                else if (lr < 0)
                    s->res->lin_gaveup++;
            }
        }
        free(ops);
        free(vals);
    }
}

int raftsim_run(const raftsim_opts *o, raftsim_result *res)
{
    sim *s = calloc(1, sizeof *s);
    event e;
    int i, nv, witness;
    uint64_t r;
    if (s == NULL)
        return 0;
    memset(res, 0, sizeof *res);
    s->o = *o;
    s->res = res;
    s->rng = o->seed * 0x2545f4914f6cdd1dull + 0x1234567ull;
    s->delay_max = 10;
    s->crash_rate = 5;
    buf_init(&s->cmd, 4096);
    if (o->store) {
        /* $TMPDIR, else Windows' %TEMP% / %TMP%, else /tmp */
        const char *t = getenv("TMPDIR");
        if (t == NULL || t[0] == '\0')
            t = getenv("TEMP");
        if (t == NULL || t[0] == '\0')
            t = getenv("TMP");
        snprintf(s->dbdir, sizeof s->dbdir, "%s", t && t[0] && strlen(t) < 300 ? t : "/tmp");
        if (strlen(s->dbdir) > 1 && s->dbdir[strlen(s->dbdir) - 1] == '/')
            s->dbdir[strlen(s->dbdir) - 1] = '\0';
        /* Names only: unique per process and run, never part of the replay. */
        s->dbtag = (unsigned long long)(size_t)s ^ ((unsigned long long)time(NULL) << 20);
    }
    {
        static const uint64_t every[] = {6, 20, 64};
        s->snapshot_every = every[rnd(s, 3)];
    }
    r = rnd(s, 100);
    nv = r < 55 ? 3 : r < 80 ? 5 : 2;
    witness = r >= 80;
    res->voters = nv + witness;
    res->witness = witness;
    s->boot.n = 0;
    for (i = 0; i < nv + witness; i++) {
        snode *sn = slot_new(s, i == nv, 1);
        sn->founder = 1;
        sn->state = SLOT_MEMBER;
        s->boot.m[s->boot.n].id = sn->id;
        s->boot.m[s->boot.n].kind = i == nv ? RAFT_WITNESS : RAFT_VOTER;
        s->boot.n++;
    }
    if (rnd(s, 5) == 0) {
        snode *sn = slot_new(s, 0, 0);
        sn->founder = 1;
        sn->state = SLOT_MEMBER;
        s->boot.m[s->boot.n].id = sn->id;
        s->boot.m[s->boot.n].kind = RAFT_LEARNER;
        s->boot.n++;
    }
    for (i = 0; i < s->nslots; i++)
        node_start(s, &s->n[i]);
    s->clients_on = 1;
    s->ncl = 2 + (int)rnd(s, MAX_CLIENTS - 1);
    {
        static const uint64_t thinks[] = {10, 50, 50, 400};
        s->think_max = thinks[rnd(s, 4)];
    }
    for (i = 0; i < s->ncl; i++)
        push(s, s->now + 100 + rnd(s, 100), EV_CLIENT, -1, (uint64_t)i, 0, NULL, 0);
    push(s, 200, EV_FAULT, -1, 0, 0, NULL, 0);
    push(s, 300, EV_OPER, -1, 0, 0, NULL, 0);

    while (!s->failed && pop(s, &e)) {
        s->now = e.t;
        dispatch(s, &e);
        free(e.data);
        res->events++;
        if (s->failed)
            break;
        check_invariants(s);
        if (s->phase == 0) {
            if (++s->chaos_events >= o->steps)
                begin_heal(s);
        } else {
            if (s->healed_leader_at == 0) {
                snode *l = leader(s);
                if (l && raft_lease_term(core(l), local_now(s, l)))
                    s->healed_leader_at = s->now;
                else if (s->now > s->heal_at + HEAL_LEADER_MS)
                    fail(s, "liveness: no leader with a lease %d ms after healing", HEAL_LEADER_MS);
            }
            if (s->clients_on && s->now >= s->heal_at + HEAL_CLIENTS_STOP_MS)
                s->clients_on = 0;
            if (s->now >= s->heal_at + HEAL_TOTAL_MS)
                break;
        }
    }
    res->sim_ms = s->now;
    if (!s->failed)
        final_checks(s);
    if (s->failed && o->verbose)
        dump(s);
    res->ok = !s->failed;

    for (i = 0; i < s->nslots; i++) {
        if (s->n[i].node)
            raft_node_close(s->n[i].node);
        kv_free(&s->n[i].kv);
        rsm_close(s->n[i].rs);
        remove_db(&s->n[i]);
        memfs_free(s->n[i].fs);
    }
    free(s->aud);
    for (i = 0; i <= N_KEYS; i++)
        free(s->fence[i]);
    while (pop(s, &e))
        free(e.data);
    free(s->heap);
    free(s->h);
    free(s->orc);
    free(s->term_leader);
    free(s->lease_holder);
    buf_free(&s->cmd);
    free(s);
    return res->ok;
}
