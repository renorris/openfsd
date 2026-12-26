/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Raft node: the ready loop. See raft_node.h. */
#include "cluster/raft_node.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "text/server.h"

#define MAX_PROPOSALS 65536u
#define MAX_READS 65536u

typedef struct {
    uint64_t index, term, cookie, deadline;
} proposal;

enum { RD_WAIT_INDEX = 0, RD_WAIT_APPLY = 1 };

typedef struct {
    uint64_t ctx, cookie, index, deadline;
    int state;
} pending_rd;

struct raft_node {
    raft_node_options o;
    raft *r;
    rstore st;
    const raft_sm *sm;
    void *smc;
    raft_node_io io;
    buf snap;      /* latest local snapshot bytes, for sending */
    raft_snap_meta snap_meta;
    buf recv;      /* snapshot being received */
    buf enc;
    buf result;
    raft_entry *dec;
    proposal *props;
    size_t n_props, cap_props;
    pending_rd *reads;
    size_t n_reads, cap_reads;
    uint64_t read_seq;
    uint64_t now;
    int crashed, failed;
};

void raft_node_options_default(raft_node_options *o, raft_id id, uint64_t seed)
{
    memset(o, 0, sizeof *o);
    raft_options_default(&o->raft, id, seed);
    o->snapshot_every = 1024;
    o->chunk_bytes = 256u << 10;
    o->max_snapshot = (size_t)256 << 20;
    o->request_ms = 0;
}

static int grow(void **p, size_t *cap, size_t need, size_t size)
{
    size_t nc;
    void *np;
    if (need <= *cap)
        return 0;
    nc = *cap ? *cap * 2 : 16;
    while (nc < need)
        nc *= 2;
    np = realloc(*p, nc * size);
    if (np == NULL)
        return -1;
    *p = np;
    *cap = nc;
    return 0;
}

static void fail(raft_node *n, int rc)
{
    if (!n->failed)
        log_error(TE(server_cluster_log_node_storage_failed), (unsigned long long)n->o.raft.id, raft_strerror(rc));
    n->failed = 1;
}

static int crash_at(raft_node *n, int where)
{
    if (n->io.crash_point && n->io.crash_point(n->io.ctx, where)) {
        n->crashed = 1;
        return 1;
    }
    return 0;
}

static void send_msg(raft_node *n, const raft_msg *src)
{
    raft_msg m = *src;
    if (m.type == RAFT_MSG_SNAPSHOT) {
        uint64_t total = n->snap.len, len;
        if (n->snap_meta.index != m.snap.index || n->sm == NULL)
            return;
        if (m.offset > total)
            m.offset = total;
        len = total - m.offset;
        if (len > n->o.chunk_bytes)
            len = n->o.chunk_bytes;
        m.total = total;
        m.chunk_len = (uint32_t)len;
        m.chunk = len ? (const unsigned char *)n->snap.p + m.offset : NULL;
        if (m.offset + len == total)
            m.flags |= RAFT_F_LAST;
    }
    buf_reset(&n->enc);
    if (raft_msg_encode(&m, &n->enc) != RAFT_OK || n->enc.err)
        return;
    if (n->io.send)
        n->io.send(n->io.ctx, m.to, (const unsigned char *)n->enc.p, n->enc.len);
}

static void resolve_props(raft_node *n, const raft_entry *e, const buf *res)
{
    size_t i, k = 0;
    for (i = 0; i < n->n_props; i++) {
        proposal *p = &n->props[i];
        if (p->index == e->index) {
            int ok = p->term == e->term;
            if (n->io.proposal_done)
                n->io.proposal_done(n->io.ctx, p->cookie, ok ? RAFT_OK : RAFT_ELOST,
                                    ok ? (const unsigned char *)res->p : NULL, ok ? res->len : 0);
            continue;
        }
        n->props[k++] = *p;
    }
    n->n_props = k;
}

/* Proposals at or below a snapshot we installed: their fate is unknown here. */
static void drop_props_upto(raft_node *n, uint64_t index)
{
    size_t i, k = 0;
    for (i = 0; i < n->n_props; i++) {
        proposal *p = &n->props[i];
        if (p->index <= index) {
            if (n->io.proposal_done)
                n->io.proposal_done(n->io.ctx, p->cookie, RAFT_EUNKNOWN, NULL, 0);
            continue;
        }
        n->props[k++] = *p;
    }
    n->n_props = k;
}

static void serve_reads(raft_node *n, uint64_t applied)
{
    size_t i, k = 0;
    for (i = 0; i < n->n_reads; i++) {
        pending_rd *p = &n->reads[i];
        if (p->state == RD_WAIT_APPLY && p->index <= applied) {
            if (n->io.read_done)
                n->io.read_done(n->io.ctx, p->cookie, RAFT_OK);
            continue;
        }
        n->reads[k++] = *p;
    }
    n->n_reads = k;
}

static void note_read_state(raft_node *n, const raft_read_state *rs)
{
    size_t i;
    for (i = 0; i < n->n_reads; i++) {
        pending_rd *p = &n->reads[i];
        if (p->ctx != rs->ctx || p->state != RD_WAIT_INDEX)
            continue;
        if (rs->status != RAFT_OK) {
            uint64_t cookie = p->cookie;
            n->reads[i] = n->reads[--n->n_reads];
            if (n->io.read_done)
                n->io.read_done(n->io.ctx, cookie, rs->status);
        } else {
            p->state = RD_WAIT_APPLY;
            p->index = rs->index;
        }
        return;
    }
}

static void maybe_snapshot(raft_node *n)
{
    raft_status s;
    raft_snap_meta meta;
    int rc;
    raft_status_get(n->r, &s);
    if (n->sm) {
        buf tmp;
        if (s.applied <= s.snap_index || s.applied - s.snap_index < n->o.snapshot_every)
            return;
        buf_init(&tmp, n->o.max_snapshot);
        if (n->sm->save(n->smc, &tmp) != 0 || tmp.err) {
            buf_free(&tmp);
            return; /* try again later */
        }
        if (raft_compact(n->r, s.applied) != RAFT_OK) {
            buf_free(&tmp);
            return;
        }
        meta = *raft_snapshot(n->r);
        rc = rstore_save_snapshot(&n->st, &meta, tmp.p, tmp.len);
        if (rc != RAFT_OK) {
            buf_free(&tmp);
            fail(n, rc);
            return;
        }
        buf_free(&n->snap);
        n->snap = tmp;
        n->snap_meta = meta;
    } else {
        uint64_t f = raft_witness_floor(n->r);
        if (f <= s.snap_index || f - s.snap_index < n->o.snapshot_every)
            return;
        if (raft_compact(n->r, f) != RAFT_OK)
            return;
        meta = *raft_snapshot(n->r);
        rc = rstore_save_snapshot(&n->st, &meta, NULL, 0);
        if (rc != RAFT_OK) {
            fail(n, rc);
            return;
        }
        n->snap_meta = meta;
    }
}

static int process(raft_node *n)
{
    while (!n->crashed && !n->failed && raft_has_ready(n->r)) {
        raft_ready rd;
        size_t i;
        int rc = RAFT_OK;
        raft_status s;

        raft_ready_get(n->r, &rd);
        if (rd.has_chunk && n->sm) {
            if (rd.chunk_offset == 0)
                buf_reset(&n->recv);
            if (n->recv.len == rd.chunk_offset)
                buf_put(&n->recv, rd.chunk, rd.chunk_len);
            else
                n->recv.err = 1;
        }
        if (rd.snap_install) {
            const void *data = n->sm ? n->recv.p : NULL;
            size_t len = n->sm ? n->recv.len : 0;
            if (n->sm && n->recv.err) {
                fail(n, RAFT_ECORRUPT);
                return RAFT_EIO;
            }
            rc = rstore_save_snapshot(&n->st, &rd.snap, data, len);
            if (rc == RAFT_OK && n->sm && n->sm->restore(n->smc, n->recv.p ? (const unsigned char *)n->recv.p : (const unsigned char *)"", n->recv.len) != 0)
                rc = RAFT_ECORRUPT;
            if (rc != RAFT_OK) {
                fail(n, rc);
                return RAFT_EIO;
            }
            if (n->sm) {
                buf t = n->snap;
                n->snap = n->recv;
                n->recv = t;
                buf_reset(&n->recv);
            }
            n->snap_meta = rd.snap;
            drop_props_upto(n, rd.snap.index);
        }
        if (rd.n_entries)
            rc = rstore_append(&n->st, rd.entries, rd.n_entries);
        if (rc == RAFT_OK && rd.hs_changed)
            rc = rstore_set_hs(&n->st, &rd.hs);
        if (rc != RAFT_OK) {
            fail(n, rc);
            return RAFT_EIO;
        }
        if (crash_at(n, RAFT_CRASH_BEFORE_SYNC))
            return RAFT_OK;
        rc = rstore_sync(&n->st);
        if (rc != RAFT_OK) {
            fail(n, rc);
            return RAFT_EIO;
        }
        if (crash_at(n, RAFT_CRASH_AFTER_SYNC))
            return RAFT_OK;
        for (i = 0; i < rd.n_msgs; i++)
            send_msg(n, &rd.msgs[i]);
        if (crash_at(n, RAFT_CRASH_AFTER_SEND))
            return RAFT_OK;
        for (i = 0; i < rd.n_committed; i++) {
            const raft_entry *e = &rd.committed[i];
            buf_reset(&n->result);
            if (n->sm)
                n->sm->apply(n->smc, e, &n->result);
            if (n->n_props)
                resolve_props(n, e, &n->result);
        }
        for (i = 0; i < rd.n_reads; i++)
            note_read_state(n, &rd.reads[i]);
        raft_advance(n->r, &rd);
        raft_status_get(n->r, &s);
        serve_reads(n, s.applied);
        maybe_snapshot(n);
    }
    return n->failed ? RAFT_EIO : RAFT_OK;
}

int raft_node_open(raft_node **out, const raft_node_options *o, const rfs_ops *fs, void *fsc,
                   const char *prefix, const raft_sm *sm, void *sm_ctx, const raft_node_io *io,
                   const raft_conf *bootstrap, uint64_t now_ms)
{
    raft_node *n;
    rstore_state st;
    raft_init_state init;
    int rc;

    *out = NULL;
    n = calloc(1, sizeof *n);
    if (n == NULL)
        return RAFT_ENOMEM;
    n->o = *o;
    if (n->o.snapshot_every == 0)
        n->o.snapshot_every = 1024;
    if (n->o.chunk_bytes == 0 || n->o.chunk_bytes > RAFT_MAX_CHUNK)
        n->o.chunk_bytes = 256u << 10;
    if (n->o.max_snapshot == 0)
        n->o.max_snapshot = (size_t)256 << 20;
    if (n->o.request_ms == 0)
        n->o.request_ms = 10ull * (o->raft.election_ms ? o->raft.election_ms : 1000);
    n->sm = sm;
    n->smc = sm_ctx;
    {
        /* Read ids must not repeat across restarts: a late answer to the
         * previous process's read would otherwise match a new read. */
        uint64_t z = o->raft.seed ^ (now_ms * 0x9e3779b97f4a7c15ull) ^ 0x5bd1e995ull;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        n->read_seq = (z ^ (z >> 31)) & ~((uint64_t)1 << 63);
    }
    if (io)
        n->io = *io;
    n->now = now_ms;
    buf_init(&n->snap, n->o.max_snapshot);
    buf_init(&n->recv, n->o.max_snapshot);
    buf_init(&n->enc, RAFT_MAX_MSG);
    buf_init(&n->result, RAFT_MAX_ENTRY);
    n->dec = malloc(sizeof(raft_entry) * RAFT_MAX_MSG_ENTRIES);
    if (n->dec == NULL) {
        raft_node_close(n);
        return RAFT_ENOMEM;
    }

    rc = rstore_open(&n->st, fs, fsc, prefix, &st);
    if (rc != RAFT_OK) {
        rstore_state_free(&st);
        raft_node_close(n);
        return rc;
    }
    init.hs = st.hs;
    init.snap = st.snap;
    init.entries = st.entries;
    init.n_entries = st.n_entries;
    {
        raft_options ro = o->raft;
        ro.stateless = sm == NULL;
        n->r = raft_new(&ro, &init, bootstrap, now_ms);
    }
    if (n->r == NULL) {
        rstore_state_free(&st);
        raft_node_close(n);
        return RAFT_ECORRUPT;
    }
    n->snap_meta = st.snap;
    if (st.snap.index && sm) {
        if (sm->restore(sm_ctx, st.snap_data.p ? (const unsigned char *)st.snap_data.p : (const unsigned char *)"", st.snap_data.len) != 0) {
            rstore_state_free(&st);
            raft_node_close(n);
            return RAFT_ECORRUPT;
        }
        buf_free(&n->snap);
        n->snap = st.snap_data;
        buf_init(&st.snap_data, 0);
    }
    rstore_state_free(&st);
    *out = n;
    return process(n);
}

void raft_node_close(raft_node *n)
{
    if (n == NULL)
        return;
    raft_free(n->r);
    rstore_close(&n->st);
    buf_free(&n->snap);
    buf_free(&n->recv);
    buf_free(&n->enc);
    buf_free(&n->result);
    free(n->dec);
    free(n->props);
    free(n->reads);
    free(n);
}

static int usable(const raft_node *n)
{
    if (n->failed)
        return RAFT_EIO;
    if (n->crashed)
        return RAFT_EBUSY;
    return RAFT_OK;
}

static void expire(raft_node *n)
{
    size_t i, k = 0;
    for (i = 0; i < n->n_props; i++) {
        if (n->props[i].deadline <= n->now) {
            if (n->io.proposal_done)
                n->io.proposal_done(n->io.ctx, n->props[i].cookie, RAFT_EUNKNOWN, NULL, 0);
            continue;
        }
        n->props[k++] = n->props[i];
    }
    n->n_props = k;
    for (i = 0, k = 0; i < n->n_reads; i++) {
        if (n->reads[i].deadline <= n->now) {
            if (n->io.read_done)
                n->io.read_done(n->io.ctx, n->reads[i].cookie, RAFT_EUNKNOWN);
            continue;
        }
        n->reads[k++] = n->reads[i];
    }
    n->n_reads = k;
}

/* Advance time: timers may fire, requests may expire. */
static int set_time(raft_node *n, uint64_t now_ms)
{
    int rc = usable(n);
    if (rc != RAFT_OK)
        return rc;
    if (now_ms > n->now)
        n->now = now_ms;
    raft_tick(n->r, n->now);
    expire(n);
    return RAFT_OK;
}

int raft_node_tick(raft_node *n, uint64_t now_ms)
{
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    return process(n);
}

int raft_node_receive(raft_node *n, const unsigned char *p, size_t len, uint64_t now_ms)
{
    raft_msg m;
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    rc = raft_msg_decode(p, len, &m, n->dec, RAFT_MAX_MSG_ENTRIES);
    if (rc != RAFT_OK)
        return rc;
    rc = raft_step(n->r, &m);
    process(n);
    return rc;
}

int raft_node_propose(raft_node *n, const void *data, size_t len, uint64_t cookie, uint64_t now_ms)
{
    proposal p;
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    if (n->sm == NULL)
        return RAFT_ENOTLEADER;
    if (n->n_props >= MAX_PROPOSALS)
        return RAFT_EBUSY;
    if (grow((void **)&n->props, &n->cap_props, n->n_props + 1, sizeof p) != 0)
        return RAFT_ENOMEM;
    rc = raft_propose(n->r, data, len, &p.index, &p.term);
    if (rc != RAFT_OK) {
        process(n);
        return rc;
    }
    p.cookie = cookie;
    p.deadline = n->now + n->o.request_ms;
    n->props[n->n_props++] = p;
    return process(n);
}

int raft_node_read(raft_node *n, uint64_t cookie, int lease_ok, uint64_t now_ms)
{
    pending_rd p;
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    if (n->sm == NULL)
        return RAFT_ENOTLEADER;
    if (n->n_reads >= MAX_READS)
        return RAFT_EBUSY;
    if (grow((void **)&n->reads, &n->cap_reads, n->n_reads + 1, sizeof p) != 0)
        return RAFT_ENOMEM;
    p.ctx = ++n->read_seq;
    p.cookie = cookie;
    p.index = 0;
    p.state = RD_WAIT_INDEX;
    p.deadline = n->now + n->o.request_ms;
    rc = raft_read(n->r, p.ctx, lease_ok);
    if (rc != RAFT_OK) {
        process(n);
        return rc;
    }
    n->reads[n->n_reads++] = p;
    return process(n);
}

int raft_node_conf(raft_node *n, int op, raft_id id, uint64_t now_ms)
{
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    rc = raft_propose_conf(n->r, op, id, NULL, NULL);
    process(n);
    return n->failed ? RAFT_EIO : rc;
}

int raft_node_transfer(raft_node *n, raft_id to, uint64_t now_ms)
{
    int rc = set_time(n, now_ms);
    if (rc != RAFT_OK)
        return rc;
    rc = raft_transfer(n->r, to);
    process(n);
    return n->failed ? RAFT_EIO : rc;
}

int raft_node_crashed(const raft_node *n)
{
    return n->crashed;
}

int raft_node_failed(const raft_node *n)
{
    return n->failed;
}

const raft *raft_node_core(const raft_node *n)
{
    return n->r;
}
