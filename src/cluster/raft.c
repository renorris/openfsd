/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Raft consensus core. See raft.h for the contract and docs/clustering.md
 * for the design. References are to Ongaro's thesis ("Consensus: Bridging
 * Theory and Practice", 2014) unless noted. */
#include "cluster/raft.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t index;
    raft_conf conf;
} conf_rec;

typedef struct {
    raft_id id;
    uint64_t match, next;
    int state;
    int probe_sent;
    int recent_active;
    int timeout_sent;
    uint64_t ack_ts;      /* 1 + leader clock of the newest message the peer acked; 0 none */
    uint64_t acked_seq;   /* newest heartbeat round acked */
    uint64_t last_ack_ms;
    uint64_t infl[RAFT_MAX_INFLIGHT]; /* ring of last indexes of appends in flight */
    uint32_t infl_start, infl_count;
    uint64_t snap_index, snap_offset, snap_sent_ms;
} progress;

typedef struct {
    uint64_t ctx;
    raft_id from;
    uint64_t index;
    uint64_t seq; /* heartbeat round confirming it; 0: waiting for the term's first commit */
    int lease;
} pending_read;

struct raft {
    raft_options o;
    uint64_t now;
    uint64_t rng;

    uint64_t term;
    raft_id vote;
    raft_hard_state hs_saved;

    /* In-memory log: ents[i].index == snap.index + 1 + i. */
    raft_entry *ents;
    size_t n, cap;
    raft_snap_meta snap;
    uint64_t commit, applied, stable;
    uint64_t unstable; /* first index not yet handed to storage */

    /* Configurations in the log; confs[0] is the snapshot's (or empty). */
    conf_rec *confs;
    size_t n_confs, cap_confs;

    int role;
    raft_id lead;
    uint64_t elect_start, elect_jitter; /* election timer: start, random part */
    uint64_t leader_contact;
    uint64_t hb_last, cq_last;

    raft_id vote_ids[RAFT_MAX_MEMBERS];
    int vote_val[RAFT_MAX_MEMBERS];
    uint32_t n_votes;

    progress prs[RAFT_MAX_MEMBERS];
    uint32_t n_prs;
    uint64_t term_start;
    raft_id transferee;
    uint64_t transfer_deadline;
    uint64_t lease_forfeit; /* term in which this node gave its lease away */
    uint64_t hb_seq;
    pending_read *preads;
    size_t n_preads, cap_preads;
    int bcast;

    uint64_t floor;

    int recv_active;
    raft_snap_meta recv_meta;
    uint64_t recv_offset;

    /* Ready. */
    raft_msg *msgs;
    size_t n_msgs, cap_msgs;
    raft_read_state *reads;
    size_t n_reads, cap_reads;
    int has_chunk;
    raft_snap_meta chunk_meta;
    uint64_t chunk_off;
    unsigned char *chunk;
    uint32_t chunk_len;
    int install;
    void **grave;
    size_t n_grave, cap_grave;
    int in_ready;
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */

static uint64_t rng_next(raft *r)
{
    /* splitmix64 */
    uint64_t z = (r->rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static void *xrealloc(void *p, size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size)
        return NULL;
    return realloc(p, n * size);
}

static void free_const(const void *p)
{
    free((void *)(uintptr_t)p);
}

static int grow(void **p, size_t *cap, size_t need, size_t size)
{
    size_t nc;
    void *np;
    if (need <= *cap)
        return 0;
    nc = *cap ? *cap * 2 : 8;
    while (nc < need)
        nc *= 2;
    np = xrealloc(*p, nc, size);
    if (np == NULL)
        return -1;
    *p = np;
    *cap = nc;
    return 0;
}

/* Data of entries dropped from the log may still be referenced by queued
 * messages; it is freed at raft_advance. */
static void grave_push(raft *r, const unsigned char *p)
{
    if (p == NULL)
        return;
    if (grow((void **)&r->grave, &r->cap_grave, r->n_grave + 1, sizeof(void *)) != 0)
        return; /* out of memory: leak rather than risk a dangling pointer */
    r->grave[r->n_grave++] = (void *)(uintptr_t)p;
}

static void grave_free(raft *r)
{
    size_t i;
    for (i = 0; i < r->n_grave; i++)
        free(r->grave[i]);
    r->n_grave = 0;
}

static int is_voter_kind(int k)
{
    return k == RAFT_VOTER || k == RAFT_WITNESS;
}

static const raft_conf *conf_cur(const raft *r)
{
    return &r->confs[r->n_confs - 1].conf;
}

static int kind_of(const raft *r, raft_id id)
{
    const raft_conf *c = conf_cur(r);
    int i = raft_conf_find(c, id);
    return i < 0 ? -1 : c->m[i].kind;
}

static int self_kind(const raft *r)
{
    return kind_of(r, r->o.id);
}

static uint32_t n_voters(const raft_conf *c)
{
    uint32_t i, v = 0;
    for (i = 0; i < c->n; i++)
        if (is_voter_kind(c->m[i].kind))
            v++;
    return v;
}

static uint32_t quorum(const raft *r)
{
    return n_voters(conf_cur(r)) / 2 + 1;
}

static uint64_t election_base(const raft *r)
{
    return r->o.election_ms;
}

static uint64_t lease_ms(const raft *r)
{
    uint64_t d = r->o.drift_pct >= 50 ? 49 : r->o.drift_pct;
    return election_base(r) * (100 - d) / (100 + d);
}

/* ------------------------------------------------------------------ */
/* Log                                                                 */

static uint64_t last_index(const raft *r)
{
    return r->snap.index + r->n;
}

static uint64_t last_term(const raft *r)
{
    return r->n ? r->ents[r->n - 1].term : r->snap.term;
}

static raft_entry *ent(const raft *r, uint64_t i)
{
    if (i <= r->snap.index || i > last_index(r))
        return NULL;
    return &r->ents[(size_t)(i - r->snap.index - 1)];
}

/* 1 and *t if the term of entry i is known. */
static int term_at(const raft *r, uint64_t i, uint64_t *t)
{
    const raft_entry *e;
    if (i == r->snap.index) {
        *t = r->snap.term;
        return 1;
    }
    e = ent(r, i);
    if (e == NULL)
        return 0;
    *t = e->term;
    return 1;
}

static int match_term(const raft *r, uint64_t i, uint64_t t)
{
    uint64_t have;
    return term_at(r, i, &have) && have == t;
}

static void progress_sync(raft *r);

static void conf_push(raft *r, uint64_t index, const raft_conf *c)
{
    if (grow((void **)&r->confs, &r->cap_confs, r->n_confs + 1, sizeof(conf_rec)) != 0)
        return;
    r->confs[r->n_confs].index = index;
    r->confs[r->n_confs].conf = *c;
    r->n_confs++;
    if (r->role == RAFT_LEADER)
        progress_sync(r);
}

static void conf_note_entry(raft *r, const raft_entry *e)
{
    raft_conf c;
    if (e->type != RAFT_ENTRY_CONF)
        return;
    if (raft_conf_decode(e->data, e->len, &c) != RAFT_OK)
        return; /* a malformed configuration is ignored (never produced by a leader) */
    conf_push(r, e->index, &c);
}

/* Append a copy of an entry at last_index + 1. */
static int log_append(raft *r, uint64_t term, int type, const void *data, uint32_t len)
{
    raft_entry *e;
    unsigned char *copy = NULL;
    if (grow((void **)&r->ents, &r->cap, r->n + 1, sizeof(raft_entry)) != 0)
        return RAFT_ENOMEM;
    if (len) {
        copy = malloc(len);
        if (copy == NULL)
            return RAFT_ENOMEM;
        memcpy(copy, data, len);
    }
    e = &r->ents[r->n++];
    e->term = term;
    e->index = last_index(r);
    e->type = (uint8_t)type;
    e->len = len;
    e->data = copy;
    conf_note_entry(r, e);
    return RAFT_OK;
}

/* Drop entries at and after `from`. */
static void log_truncate(raft *r, uint64_t from)
{
    while (r->n && last_index(r) >= from) {
        grave_push(r, r->ents[r->n - 1].data);
        r->n--;
    }
    if (r->unstable > from)
        r->unstable = from;
    if (r->stable >= from)
        r->stable = from - 1;
    while (r->n_confs > 1 && r->confs[r->n_confs - 1].index >= from)
        r->n_confs--;
    if (r->role == RAFT_LEADER)
        progress_sync(r);
}

/* Drop entries up to and including `upto` from memory (they are covered by
 * a snapshot). */
static void log_drop_prefix(raft *r, uint64_t upto)
{
    size_t k = 0, i;
    while (k < r->n && r->ents[k].index <= upto) {
        grave_push(r, r->ents[k].data);
        k++;
    }
    if (k) {
        for (i = k; i < r->n; i++)
            r->ents[i - k] = r->ents[i];
        r->n -= k;
    }
}

/* Configuration in effect at index i (latest configuration entry <= i). */
static const raft_conf *conf_at(const raft *r, uint64_t i)
{
    size_t k = r->n_confs;
    while (k > 1 && r->confs[k - 1].index > i)
        k--;
    return &r->confs[k - 1].conf;
}

/* Keep one configuration at or below the snapshot as the base. */
static void confs_rebase(raft *r, uint64_t snap_index, const raft_conf *base)
{
    size_t k = 0, i;
    while (k < r->n_confs && r->confs[k].index <= snap_index)
        k++;
    /* confs[0..k) are at or below the snapshot: replace them with one. */
    if (k == 0) {
        /* cannot happen: confs[0] is always at or below the snapshot */
        return;
    }
    r->confs[0].index = snap_index;
    r->confs[0].conf = *base;
    for (i = k; i < r->n_confs; i++)
        r->confs[1 + i - k] = r->confs[i];
    r->n_confs = 1 + (r->n_confs - k);
}

/* ------------------------------------------------------------------ */
/* Messages                                                            */

static raft_msg *msg_new(raft *r, int type, raft_id to)
{
    raft_msg *m;
    if (grow((void **)&r->msgs, &r->cap_msgs, r->n_msgs + 1, sizeof(raft_msg)) != 0)
        return NULL; /* dropped: Raft tolerates lost messages */
    m = &r->msgs[r->n_msgs++];
    memset(m, 0, sizeof *m);
    m->type = (uint8_t)type;
    m->from = r->o.id;
    m->to = to;
    m->term = r->term;
    return m;
}

static void msgs_clear(raft *r)
{
    size_t i;
    for (i = 0; i < r->n_msgs; i++)
        free_const(r->msgs[i].entries);
    r->n_msgs = 0;
}

static void read_state_push(raft *r, uint64_t ctx, uint64_t index, int status)
{
    raft_read_state *s;
    if (grow((void **)&r->reads, &r->cap_reads, r->n_reads + 1, sizeof *s) != 0)
        return;
    s = &r->reads[r->n_reads++];
    s->ctx = ctx;
    s->index = index;
    s->status = status;
}

/* ------------------------------------------------------------------ */
/* Progress (leader)                                                   */

static progress *pr_find(raft *r, raft_id id)
{
    uint32_t i;
    for (i = 0; i < r->n_prs; i++)
        if (r->prs[i].id == id)
            return &r->prs[i];
    return NULL;
}

static void pr_reset(raft *r, progress *p, raft_id id)
{
    memset(p, 0, sizeof *p);
    p->id = id;
    p->next = last_index(r) + 1;
    p->state = RAFT_PR_PROBE;
    p->last_ack_ms = r->now;
}

/* Make prs[] hold exactly the current members, keeping known progress. */
static void progress_sync(raft *r)
{
    static const progress zero;
    progress old[RAFT_MAX_MEMBERS];
    uint32_t n_old = r->n_prs, i, j;
    const raft_conf *c = conf_cur(r);
    memcpy(old, r->prs, sizeof old);
    r->n_prs = 0;
    for (i = 0; i < c->n; i++) {
        progress *p = &r->prs[r->n_prs++];
        int found = 0;
        for (j = 0; j < n_old; j++) {
            if (old[j].id == c->m[i].id) {
                *p = old[j];
                found = 1;
                break;
            }
        }
        if (!found) {
            *p = zero;
            pr_reset(r, p, c->m[i].id);
        }
    }
}

static int infl_full(const raft *r, const progress *p)
{
    return p->infl_count >= r->o.max_inflight;
}

static void infl_add(raft *r, progress *p, uint64_t idx)
{
    if (infl_full(r, p))
        return;
    p->infl[(p->infl_start + p->infl_count) % r->o.max_inflight] = idx;
    p->infl_count++;
}

static void infl_free_le(raft *r, progress *p, uint64_t idx)
{
    while (p->infl_count && p->infl[p->infl_start] <= idx) {
        p->infl_start = (p->infl_start + 1) % r->o.max_inflight;
        p->infl_count--;
    }
}

static void infl_free_first(raft *r, progress *p)
{
    if (p->infl_count) {
        p->infl_start = (p->infl_start + 1) % r->o.max_inflight;
        p->infl_count--;
    }
}

static void pr_become_probe(progress *p)
{
    p->state = RAFT_PR_PROBE;
    p->probe_sent = 0;
    p->infl_count = 0;
    p->infl_start = 0;
}

static void pr_become_replicate(progress *p)
{
    p->state = RAFT_PR_REPLICATE;
    p->next = p->match + 1;
    p->infl_count = 0;
    p->infl_start = 0;
}

static void pr_ack(raft *r, progress *p, uint64_t ts)
{
    p->recent_active = 1;
    p->last_ack_ms = r->now;
    if (ts + 1 > p->ack_ts && ts <= r->now)
        p->ack_ts = ts + 1;
}

/* Answered within an election timeout. */
static int pr_live(const raft *r, const progress *p)
{
    return r->now - p->last_ack_ms < election_base(r);
}

/* The follower's next entries are still in this log (no snapshot needed). */
static int pr_feedable(const raft *r, const progress *p)
{
    uint64_t t;
    return p->state != RAFT_PR_SNAPSHOT && p->next > r->snap.index && term_at(r, p->next - 1, &t);
}

/* Highest index every full voter holds (for witness compaction). */
static uint64_t leader_floor(const raft *r)
{
    const raft_conf *c = conf_cur(r);
    uint64_t f = UINT64_MAX;
    uint32_t i;
    for (i = 0; i < c->n; i++) {
        uint64_t m;
        progress *p;
        if (c->m[i].kind != RAFT_VOTER)
            continue;
        if (c->m[i].id == r->o.id) {
            m = r->stable;
        } else {
            p = pr_find((raft *)(uintptr_t)r, c->m[i].id);
            m = p ? p->match : 0;
        }
        if (m < f)
            f = m;
    }
    if (f == UINT64_MAX)
        return 0;
    return f < r->commit ? f : r->commit;
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */

static void send_chunk(raft *r, progress *p)
{
    raft_msg *m;
    if (p->snap_index != r->snap.index) {
        p->snap_index = r->snap.index;
        p->snap_offset = 0;
    }
    p->snap_sent_ms = r->now;
    m = msg_new(r, RAFT_MSG_SNAPSHOT, p->id);
    if (m == NULL)
        return;
    m->snap = r->snap;
    m->offset = p->snap_offset;
    m->commit = r->commit;
    m->ts = r->now;
    /* chunk, chunk_len, total and RAFT_F_LAST are filled in by the caller,
     * which holds the snapshot bytes. */
}

/* A leader that may take writes and send snapshots: a full voter with a
 * state machine. Any other leader (a witness, a learner or non-member that
 * won a last-resort election, a stateless node) only brings a full voter up
 * to date and hands leadership to it. */
static int full_leader(const raft *r)
{
    return self_kind(r) == RAFT_VOTER && !r->o.stateless;
}

/* This node holds a state machine snapshot it can send. */
static int can_snapshot(const raft *r)
{
    return self_kind(r) != RAFT_WITNESS && !r->o.stateless && r->snap.index != 0;
}

static void start_snapshot(raft *r, progress *p)
{
    if (!can_snapshot(r))
        return; /* no state to send */
    p->state = RAFT_PR_SNAPSHOT;
    p->snap_index = r->snap.index;
    p->snap_offset = 0;
    p->infl_count = 0;
    send_chunk(r, p);
}

static void send_append(raft *r, progress *p, int allow_empty)
{
    uint64_t prev = p->next - 1, prev_term, last = last_index(r), i;
    uint64_t bytes = 0;
    uint32_t cnt = 0;
    raft_msg *m;
    raft_entry *copy = NULL;

    if (p->id == r->o.id || p->state == RAFT_PR_SNAPSHOT)
        return;
    if (p->state == RAFT_PR_PROBE && p->probe_sent)
        return;
    if (p->state == RAFT_PR_REPLICATE && infl_full(r, p))
        return;
    if (p->next <= r->snap.index || !term_at(r, prev, &prev_term)) {
        start_snapshot(r, p);
        return;
    }
    for (i = p->next; i <= last && cnt < RAFT_MAX_MSG_ENTRIES; i++) {
        const raft_entry *e = ent(r, i);
        if (cnt > 0 && bytes + e->len > r->o.max_msg_bytes)
            break;
        bytes += e->len;
        cnt++;
    }
    if (cnt == 0 && !allow_empty)
        return;
    if (cnt) {
        copy = malloc(sizeof(raft_entry) * cnt);
        if (copy == NULL)
            return;
        memcpy(copy, ent(r, p->next), sizeof(raft_entry) * cnt);
    }
    m = msg_new(r, RAFT_MSG_APPEND, p->id);
    if (m == NULL) {
        free(copy);
        return;
    }
    m->index = prev;
    m->log_term = prev_term;
    m->commit = r->commit;
    m->entries = copy;
    m->n_entries = cnt;
    m->ts = r->now;
    m->floor = leader_floor(r);
    if (p->state == RAFT_PR_REPLICATE) {
        if (cnt) {
            p->next = prev + cnt + 1;
            infl_add(r, p, prev + cnt);
        }
    } else {
        p->probe_sent = 1;
    }
}

static void bcast_append(raft *r)
{
    uint32_t i;
    for (i = 0; i < r->n_prs; i++)
        send_append(r, &r->prs[i], 1);
}

static void bcast_heartbeat(raft *r)
{
    uint32_t i;
    uint64_t floor = leader_floor(r);
    for (i = 0; i < r->n_prs; i++) {
        progress *p = &r->prs[i];
        raft_msg *m;
        if (p->id == r->o.id)
            continue;
        m = msg_new(r, RAFT_MSG_HEARTBEAT, p->id);
        if (m == NULL)
            return;
        m->commit = p->match < r->commit ? p->match : r->commit;
        m->ctx = r->hb_seq;
        m->ts = r->now;
        m->floor = floor;
    }
}

static void send_timeout_now(raft *r, progress *p)
{
    raft_msg *m;
    r->lease_forfeit = r->term; /* the transferee may now win without waiting out leases */
    if (p->timeout_sent)
        return;
    m = msg_new(r, RAFT_MSG_TIMEOUT_NOW, p->id);
    if (m != NULL)
        p->timeout_sent = 1;
}

/* Hand leadership to p once it holds the whole log (TimeoutNow). */
static void transfer_to(raft *r, progress *p)
{
    r->transferee = p->id;
    r->transfer_deadline = r->now + election_base(r);
    p->timeout_sent = 0;
    if (p->match == last_index(r))
        send_timeout_now(r, p);
    else
        send_append(r, p, 1);
}

static void respond(raft *r, const raft_msg *req, int type, uint64_t term, int reject)
{
    raft_msg *m = msg_new(r, type, req->from);
    if (m == NULL)
        return;
    m->term = term;
    if (reject)
        m->flags |= RAFT_F_REJECT;
    m->ts = req->ts;
    m->ctx = req->ctx;
}

/* ------------------------------------------------------------------ */
/* Roles                                                               */

static void reset_election_timer(raft *r)
{
    r->elect_start = r->now;
    r->elect_jitter = rng_next(r) % election_base(r);
}

/* The election timeout by this node's kind now, not when the timer was set:
 * a learner promoted to voter must not keep a learner's timeout until its
 * next reset (a heartbeat restarts the timer but keeps its length). */
static uint64_t election_timeout(const raft *r)
{
    uint64_t base = election_base(r);
    int k = self_kind(r);
    if (k == RAFT_WITNESS)
        base *= 2; /* let full voters win first */
    else if (k != RAFT_VOTER)
        base *= 3; /* learners and non-members: last resort, see promotable() */
    return base + r->elect_jitter;
}

static void read_reply(raft *r, raft_id from, uint64_t ctx, uint64_t index, int status)
{
    if (from == r->o.id) {
        read_state_push(r, ctx, index, status);
    } else {
        raft_msg *m = msg_new(r, RAFT_MSG_READ_INDEX_RESP, from);
        if (m == NULL)
            return;
        m->ctx = ctx;
        m->index = index;
        if (status != RAFT_OK)
            m->flags |= RAFT_F_REJECT;
    }
}

static void fail_pending_reads(raft *r)
{
    size_t i;
    for (i = 0; i < r->n_preads; i++)
        read_reply(r, r->preads[i].from, r->preads[i].ctx, 0, RAFT_ENOTLEADER);
    r->n_preads = 0;
}

static void become_follower(raft *r, uint64_t term, raft_id lead)
{
    if (r->role == RAFT_LEADER)
        fail_pending_reads(r);
    if (term > r->term) {
        r->term = term;
        r->vote = 0;
    }
    r->role = RAFT_FOLLOWER;
    r->lead = lead;
    r->transferee = 0;
    r->bcast = 0;
    reset_election_timer(r);
}

static void become_leader(raft *r)
{
    uint32_t i;
    r->role = RAFT_LEADER;
    r->lead = r->o.id;
    r->transferee = 0;
    r->n_preads = 0;
    r->n_prs = 0;
    progress_sync(r);
    for (i = 0; i < r->n_prs; i++)
        pr_reset(r, &r->prs[i], r->prs[i].id);
    r->term_start = last_index(r) + 1;
    if (log_append(r, r->term, RAFT_ENTRY_NOOP, NULL, 0) != RAFT_OK) {
        become_follower(r, r->term, 0);
        return;
    }
    r->hb_last = r->now;
    r->cq_last = r->now;
    r->bcast = 1;
}

/* Who may campaign. Voters and witnesses, and also, after a much longer
 * timeout, learners and servers outside their own latest configuration
 * (thesis 4.2.2: such a server may still be needed). Example: a learner can
 * hold the newest log after the leader that fed it died, while a voter's
 * uncommitted configuration counts that learner as a voter; only the
 * learner can then collect a majority of its configuration's voters. It
 * counts only those voters, takes no writes, and steps down as soon as its
 * term's first entry commits. */
static int promotable(const raft *r)
{
    return n_voters(conf_cur(r)) > 0;
}

static int vote_tally(raft *r, raft_id id, int granted)
{
    uint32_t i, yes = 0, no = 0;
    const raft_conf *c = conf_cur(r);
    if (!is_voter_kind(kind_of(r, id)))
        return 0;
    for (i = 0; i < r->n_votes; i++)
        if (r->vote_ids[i] == id)
            break;
    if (i == r->n_votes && r->n_votes < RAFT_MAX_MEMBERS) {
        r->vote_ids[i] = id;
        r->vote_val[i] = granted;
        r->n_votes++;
    }
    for (i = 0; i < r->n_votes; i++) {
        if (!is_voter_kind(kind_of(r, r->vote_ids[i])))
            continue;
        if (r->vote_val[i])
            yes++;
        else
            no++;
    }
    (void)c;
    if (yes >= quorum(r))
        return 1;
    if (no >= quorum(r))
        return -1;
    return 0;
}

static void campaign(raft *r, int pre, int transfer)
{
    const raft_conf *c;
    uint32_t i;
    uint64_t vterm;
    int res;
    if (!promotable(r))
        return;
    if (pre) {
        r->role = RAFT_PRECANDIDATE;
        r->lead = 0;
        vterm = r->term + 1;
    } else {
        r->term++;
        r->vote = r->o.id;
        r->role = RAFT_CANDIDATE;
        r->lead = 0;
        vterm = r->term;
    }
    reset_election_timer(r);
    r->n_votes = 0;
    res = vote_tally(r, r->o.id, 1);
    if (res == 1) {
        if (pre)
            campaign(r, 0, transfer);
        else
            become_leader(r);
        return;
    }
    c = conf_cur(r);
    for (i = 0; i < c->n; i++) {
        raft_msg *m;
        if (c->m[i].id == r->o.id || !is_voter_kind(c->m[i].kind))
            continue;
        m = msg_new(r, pre ? RAFT_MSG_PREVOTE : RAFT_MSG_VOTE, c->m[i].id);
        if (m == NULL)
            continue;
        m->term = vterm;
        m->index = last_index(r);
        m->log_term = last_term(r);
        if (transfer)
            m->flags |= RAFT_F_TRANSFER;
    }
}

/* ------------------------------------------------------------------ */
/* Commit, reads, lease                                                */

static void sort_desc(uint64_t *v, uint32_t n)
{
    uint32_t i, j;
    for (i = 1; i < n; i++) {
        uint64_t x = v[i];
        j = i;
        while (j > 0 && v[j - 1] < x) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
}

static uint64_t lease_start_at(const raft *r, uint64_t now)
{
    uint64_t v[RAFT_MAX_MEMBERS];
    uint32_t n = 0, i, q = quorum(r);
    const raft_conf *c = conf_cur(r);
    for (i = 0; i < c->n; i++) {
        if (!is_voter_kind(c->m[i].kind))
            continue;
        if (c->m[i].id == r->o.id) {
            v[n++] = now + 1;
        } else {
            const progress *p = pr_find((raft *)(uintptr_t)r, c->m[i].id);
            v[n++] = p ? p->ack_ts : 0;
        }
    }
    if (n < q)
        return 0;
    sort_desc(v, n);
    return v[q - 1]; /* 1 + leader time; 0: no quorum has acked */
}

static int lease_valid_at(const raft *r, uint64_t now)
{
    uint64_t s;
    if (r->role != RAFT_LEADER || r->commit < r->term_start || r->lease_forfeit == r->term ||
        r->transferee != 0)
        return 0;
    s = lease_start_at(r, now);
    if (s == 0)
        return 0;
    return now < s - 1 + lease_ms(r);
}

static void check_self_removed(raft *r);
static void process_waiting_reads(raft *r);

static int maybe_commit(raft *r)
{
    uint64_t v[RAFT_MAX_MEMBERS], n_idx, t;
    uint32_t n = 0, i, q = quorum(r);
    const raft_conf *c = conf_cur(r);
    for (i = 0; i < c->n; i++) {
        if (!is_voter_kind(c->m[i].kind))
            continue;
        if (c->m[i].id == r->o.id) {
            v[n++] = r->stable;
        } else {
            progress *p = pr_find(r, c->m[i].id);
            v[n++] = p ? p->match : 0;
        }
    }
    if (n == 0 || n < q)
        return 0;
    sort_desc(v, n);
    n_idx = v[q - 1];
    /* Only entries of the current term commit by counting (thesis 3.6.2). */
    if (n_idx <= r->commit || !term_at(r, n_idx, &t) || t != r->term)
        return 0;
    r->commit = n_idx;
    r->bcast = 1;
    process_waiting_reads(r);
    check_self_removed(r);
    return 1;
}

/* A leader that is no longer a voter in a committed configuration steps
 * down (thesis 4.2.2). */
static void check_self_removed(raft *r)
{
    if (r->role != RAFT_LEADER)
        return;
    if (!is_voter_kind(self_kind(r)) && r->confs[r->n_confs - 1].index <= r->commit)
        become_follower(r, r->term, 0);
}

static int read_confirmed(raft *r, uint64_t seq)
{
    const raft_conf *c = conf_cur(r);
    uint32_t i, yes = 0;
    for (i = 0; i < c->n; i++) {
        if (!is_voter_kind(c->m[i].kind))
            continue;
        if (c->m[i].id == r->o.id) {
            yes++;
        } else {
            progress *p = pr_find(r, c->m[i].id);
            if (p && p->acked_seq >= seq)
                yes++;
        }
    }
    return yes >= quorum(r);
}

/* Start confirming a read that may now be served (committed in term). */
static int read_start(raft *r, pending_read *pr)
{
    pr->index = r->commit;
    if ((pr->lease && lease_valid_at(r, r->now)) || quorum(r) == 1 ||
        (n_voters(conf_cur(r)) == 1 && is_voter_kind(self_kind(r)))) {
        read_reply(r, pr->from, pr->ctx, pr->index, RAFT_OK);
        return 1;
    }
    pr->seq = ++r->hb_seq;
    bcast_heartbeat(r);
    r->hb_last = r->now;
    return 0;
}

static void release_reads(raft *r)
{
    size_t i, k = 0;
    for (i = 0; i < r->n_preads; i++) {
        pending_read *p = &r->preads[i];
        if (p->seq != 0 && read_confirmed(r, p->seq)) {
            read_reply(r, p->from, p->ctx, p->index, RAFT_OK);
            continue;
        }
        r->preads[k++] = *p;
    }
    r->n_preads = k;
}

static void process_waiting_reads(raft *r)
{
    size_t i, k = 0;
    if (r->role != RAFT_LEADER || r->commit < r->term_start)
        return;
    for (i = 0; i < r->n_preads; i++) {
        pending_read *p = &r->preads[i];
        if (p->seq == 0 && read_start(r, p))
            continue;
        r->preads[k++] = *p;
    }
    r->n_preads = k;
}

static int leader_read(raft *r, uint64_t ctx, raft_id from, int lease)
{
    pending_read p;
    if (r->n_preads >= RAFT_MAX_PENDING_READS) {
        if (from != r->o.id)
            read_reply(r, from, ctx, 0, RAFT_EBUSY);
        return RAFT_EBUSY;
    }
    p.ctx = ctx;
    p.from = from;
    p.index = 0;
    p.seq = 0;
    p.lease = lease;
    if (r->commit >= r->term_start && read_start(r, &p))
        return RAFT_OK;
    if (grow((void **)&r->preads, &r->cap_preads, r->n_preads + 1, sizeof p) != 0)
        return RAFT_ENOMEM;
    r->preads[r->n_preads++] = p;
    return RAFT_OK;
}

/* ------------------------------------------------------------------ */
/* Snapshot install (follower)                                         */

static void install_snapshot(raft *r, const raft_snap_meta *meta)
{
    size_t i;
    if (match_term(r, meta->index, meta->term)) {
        log_drop_prefix(r, meta->index);
    } else {
        for (i = 0; i < r->n; i++)
            grave_push(r, r->ents[i].data);
        r->n = 0;
        r->n_confs = 1;
    }
    r->snap = *meta;
    confs_rebase(r, meta->index, &meta->conf);
    if (r->commit < meta->index)
        r->commit = meta->index;
    r->applied = meta->index;
    if (r->unstable <= meta->index)
        r->unstable = meta->index + 1;
    if (r->unstable > last_index(r) + 1)
        r->unstable = last_index(r) + 1;
    r->install = 1;
}

/* ------------------------------------------------------------------ */
/* Message handlers                                                    */

static void handle_vote_req(raft *r, const raft_msg *m)
{
    int pre = m->type == RAFT_MSG_PREVOTE;
    int can = r->vote == m->from || (r->vote == 0 && r->lead == 0) || (pre && m->term > r->term);
    int up = m->log_term > last_term(r) ||
             (m->log_term == last_term(r) && m->index >= last_index(r));
    raft_msg *resp;
    if (can && up) {
        resp = msg_new(r, pre ? RAFT_MSG_PREVOTE_RESP : RAFT_MSG_VOTE_RESP, m->from);
        if (resp == NULL)
            return;
        resp->term = m->term;
        if (!pre) {
            r->vote = m->from;
            r->elect_start = r->now;
        }
    } else {
        respond(r, m, pre ? RAFT_MSG_PREVOTE_RESP : RAFT_MSG_VOTE_RESP, r->term, 1);
    }
}

static void handle_vote_resp(raft *r, const raft_msg *m)
{
    int pre = m->type == RAFT_MSG_PREVOTE_RESP;
    int granted = !(m->flags & RAFT_F_REJECT);
    int res;
    if (pre) {
        if (r->role != RAFT_PRECANDIDATE || (granted && m->term != r->term + 1))
            return;
    } else {
        if (r->role != RAFT_CANDIDATE || m->term != r->term)
            return;
    }
    res = vote_tally(r, m->from, granted);
    if (res == 1) {
        if (pre)
            campaign(r, 0, 0);
        else
            become_leader(r);
    } else if (res == -1) {
        become_follower(r, r->term, 0);
    }
}

static void follower_commit_to(raft *r, uint64_t c)
{
    if (c > last_index(r))
        c = last_index(r);
    if (c > r->commit)
        r->commit = c;
}

static void note_floor(raft *r, uint64_t f)
{
    if (f > r->commit)
        f = r->commit;
    if (f > r->floor)
        r->floor = f;
}

static void handle_append(raft *r, const raft_msg *m)
{
    raft_msg *resp;
    uint32_t k;
    uint64_t new_last;
    note_floor(r, m->floor);
    if (m->index < r->commit) {
        resp = msg_new(r, RAFT_MSG_APPEND_RESP, m->from);
        if (resp) {
            resp->index = r->commit;
            resp->ts = m->ts;
        }
        return;
    }
    if (!match_term(r, m->index, m->log_term)) {
        resp = msg_new(r, RAFT_MSG_APPEND_RESP, m->from);
        if (resp == NULL)
            return;
        resp->flags |= RAFT_F_REJECT;
        resp->index = m->index;
        resp->ts = m->ts;
        if (m->index > last_index(r)) {
            resp->hint_index = last_index(r) + 1;
            resp->hint_term = 0;
        } else {
            uint64_t t = 0, j = m->index, tj;
            term_at(r, j, &t);
            while (j - 1 > r->commit && term_at(r, j - 1, &tj) && tj == t)
                j--;
            resp->hint_index = j > r->commit ? j : r->commit + 1;
            resp->hint_term = t;
        }
        return;
    }
    /* Entries must be consecutive and follow the prev index. */
    for (k = 0; k < m->n_entries; k++)
        if (m->entries[k].index != m->index + 1 + k || m->entries[k].len > RAFT_MAX_ENTRY)
            return;
    for (k = 0; k < m->n_entries; k++) {
        const raft_entry *e = &m->entries[k];
        uint64_t t = 0;
        if (e->index > last_index(r))
            break;
        if (e->index <= r->snap.index)
            continue;
        term_at(r, e->index, &t);
        if (t == e->term)
            continue;
        if (e->index <= r->commit)
            return; /* would overwrite a committed entry: refuse */
        log_truncate(r, e->index);
        break;
    }
    for (; k < m->n_entries; k++) {
        const raft_entry *e = &m->entries[k];
        if (log_append(r, e->term, e->type, e->data, e->len) != RAFT_OK)
            return; /* out of memory: no ack; the leader will retry */
    }
    new_last = m->index + m->n_entries;
    follower_commit_to(r, m->commit < new_last ? m->commit : new_last);
    resp = msg_new(r, RAFT_MSG_APPEND_RESP, m->from);
    if (resp) {
        resp->index = new_last;
        resp->ts = m->ts;
    }
}

static void handle_heartbeat(raft *r, const raft_msg *m)
{
    raft_msg *resp;
    note_floor(r, m->floor);
    follower_commit_to(r, m->commit);
    resp = msg_new(r, RAFT_MSG_HEARTBEAT_RESP, m->from);
    if (resp) {
        resp->ctx = m->ctx;
        resp->ts = m->ts;
    }
}

static void snap_resp(raft *r, const raft_msg *m, uint64_t offset, uint64_t index, int flags)
{
    raft_msg *resp = msg_new(r, RAFT_MSG_SNAPSHOT_RESP, m->from);
    if (resp == NULL)
        return;
    resp->snap.index = m->snap.index;
    resp->snap.term = m->snap.term;
    resp->offset = offset;
    resp->index = index;
    resp->ts = m->ts;
    resp->flags = (uint8_t)flags;
}

static void handle_snapshot(raft *r, const raft_msg *m)
{
    int same;
    if (m->snap.index <= r->commit) {
        snap_resp(r, m, 0, r->commit, RAFT_F_DONE);
        return;
    }
    if (r->has_chunk || r->install)
        return; /* one chunk per ready; the leader resends */
    if (m->chunk_len > RAFT_MAX_CHUNK || !raft_conf_valid(&m->snap.conf))
        return;
    same = r->recv_active && r->recv_meta.index == m->snap.index && r->recv_meta.term == m->snap.term;
    if (m->offset == 0 && !same) {
        r->recv_active = 1;
        r->recv_meta = m->snap;
        r->recv_offset = 0;
        same = 1;
    }
    if (!same || m->offset != r->recv_offset) {
        snap_resp(r, m, same ? r->recv_offset : 0, 0, RAFT_F_REJECT);
        return;
    }
    if (m->chunk_len) {
        unsigned char *c = realloc(r->chunk, m->chunk_len);
        if (c == NULL)
            return;
        r->chunk = c;
        memcpy(c, m->chunk, m->chunk_len);
    }
    r->has_chunk = 1;
    r->chunk_meta = m->snap;
    r->chunk_off = m->offset;
    r->chunk_len = m->chunk_len;
    r->recv_offset += m->chunk_len;
    if (m->flags & RAFT_F_LAST) {
        r->recv_active = 0;
        install_snapshot(r, &m->snap);
        snap_resp(r, m, r->recv_offset, m->snap.index, RAFT_F_DONE);
    } else {
        snap_resp(r, m, r->recv_offset, 0, 0);
    }
}

static void maybe_send_timeout_now(raft *r, progress *p)
{
    if (r->transferee == p->id && p->match == last_index(r))
        send_timeout_now(r, p);
}

static void handle_append_resp(raft *r, const raft_msg *m)
{
    progress *p = pr_find(r, m->from);
    if (p == NULL)
        return;
    pr_ack(r, p, m->ts);
    if (m->flags & RAFT_F_REJECT) {
        uint64_t nx, j, t;
        if (p->state == RAFT_PR_SNAPSHOT)
            return;
        if (p->state == RAFT_PR_REPLICATE) {
            if (m->index <= p->match)
                return; /* stale */
        } else if (m->index != p->next - 1) {
            return; /* stale */
        }
        if (m->hint_term == 0) {
            nx = m->hint_index;
        } else {
            j = m->index < last_index(r) ? m->index : last_index(r);
            while (j > r->snap.index && term_at(r, j, &t) && t > m->hint_term)
                j--;
            if (term_at(r, j, &t) && t == m->hint_term)
                nx = j + 1;
            else
                nx = m->hint_index;
        }
        if (nx > m->index)
            nx = m->index;
        if (nx < p->match + 1)
            nx = p->match + 1;
        if (nx < 1)
            nx = 1;
        p->next = nx;
        pr_become_probe(p);
        send_append(r, p, 1);
        return;
    }
    if (m->index > last_index(r))
        return;
    p->probe_sent = 0;
    if (m->index > p->match) {
        p->match = m->index;
        if (p->next < p->match + 1)
            p->next = p->match + 1;
        if (p->state == RAFT_PR_PROBE)
            pr_become_replicate(p);
        else if (p->state == RAFT_PR_REPLICATE)
            infl_free_le(r, p, m->index);
        if (!maybe_commit(r))
            send_append(r, p, 0);
    } else if (p->state == RAFT_PR_REPLICATE) {
        infl_free_le(r, p, m->index);
    }
    if (r->role == RAFT_LEADER)
        maybe_send_timeout_now(r, p);
}

static void handle_heartbeat_resp(raft *r, const raft_msg *m)
{
    progress *p = pr_find(r, m->from);
    if (p == NULL)
        return;
    pr_ack(r, p, m->ts);
    if (m->ctx > p->acked_seq)
        p->acked_seq = m->ctx;
    p->probe_sent = 0;
    if (p->state == RAFT_PR_REPLICATE && infl_full(r, p))
        infl_free_first(r, p);
    if (p->match < last_index(r))
        send_append(r, p, 1);
    release_reads(r);
}

static void handle_snapshot_resp(raft *r, const raft_msg *m)
{
    progress *p = pr_find(r, m->from);
    if (p == NULL)
        return;
    pr_ack(r, p, m->ts);
    if (m->flags & RAFT_F_DONE) {
        if (m->index > p->match && m->index <= last_index(r))
            p->match = m->index;
        p->next = p->match + 1;
        pr_become_probe(p);
        if (!maybe_commit(r))
            send_append(r, p, 1);
        if (r->role == RAFT_LEADER)
            maybe_send_timeout_now(r, p);
        return;
    }
    if (p->state != RAFT_PR_SNAPSHOT || m->snap.index != p->snap_index)
        return;
    p->snap_offset = m->offset;
    send_chunk(r, p);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */

void raft_options_default(raft_options *o, raft_id id, uint64_t seed)
{
    memset(o, 0, sizeof *o);
    o->id = id;
    o->heartbeat_ms = 250;
    o->election_ms = 1000;
    o->drift_pct = 5;
    o->max_inflight = 64;
    o->max_msg_bytes = 1u << 20;
    o->max_apply_bytes = 4u << 20;
    o->seed = seed;
}

raft *raft_new(const raft_options *o, const raft_init_state *st, const raft_conf *bootstrap,
               uint64_t now_ms)
{
    raft *r;
    size_t i;
    raft_conf empty;
    if (o->id == 0 || o->election_ms == 0 || o->heartbeat_ms == 0 || o->max_inflight == 0 ||
        o->heartbeat_ms >= o->election_ms)
        return NULL;
    if (st->snap.index && !raft_conf_valid(&st->snap.conf))
        return NULL;
    for (i = 0; i < st->n_entries; i++)
        if (st->entries[i].index != st->snap.index + 1 + i || st->entries[i].term == 0 ||
            (i && st->entries[i].term < st->entries[i - 1].term))
            return NULL;
    r = calloc(1, sizeof *r);
    if (r == NULL)
        return NULL;
    r->o = *o;
    if (r->o.max_msg_bytes == 0)
        r->o.max_msg_bytes = 1u << 20;
    if (r->o.max_apply_bytes == 0)
        r->o.max_apply_bytes = 4u << 20;
    r->now = now_ms;
    r->rng = o->seed ^ (o->id * 0x2545f4914f6cdd1dull);
    if (r->o.max_inflight > RAFT_MAX_INFLIGHT)
        r->o.max_inflight = RAFT_MAX_INFLIGHT;
    memset(&empty, 0, sizeof empty);
    r->snap = st->snap;
    if (r->snap.index == 0)
        r->snap.conf = empty;
    conf_push(r, r->snap.index, &r->snap.conf);
    if (r->n_confs != 1)
        goto fail;
    for (i = 0; i < st->n_entries; i++) {
        const raft_entry *e = &st->entries[i];
        if (log_append(r, e->term, e->type, e->data, e->len) != RAFT_OK)
            goto fail;
    }
    r->term = st->hs.term;
    r->vote = st->hs.vote;
    r->hs_saved = st->hs;
    if (r->term < last_term(r)) {
        /* A crash tore off the hard-state record written after these
         * entries. A vote in that term would have been synced (and sent)
         * in an earlier ready, so there was none to forget. */
        r->term = last_term(r);
        r->vote = 0;
    }
    r->commit = st->hs.commit;
    if (r->commit > last_index(r))
        r->commit = last_index(r);
    if (r->commit < r->snap.index)
        r->commit = r->snap.index;
    r->applied = r->snap.index;
    r->stable = last_index(r);
    r->unstable = last_index(r) + 1;
    if (bootstrap && last_index(r) == 0 && r->term == 0) {
        buf b;
        if (!raft_conf_valid(bootstrap) || n_voters(bootstrap) == 0)
            goto fail;
        buf_init(&b, 4096);
        if (raft_conf_encode(bootstrap, &b) != RAFT_OK ||
            log_append(r, 1, RAFT_ENTRY_CONF, b.p, (uint32_t)b.len) != RAFT_OK) {
            buf_free(&b);
            goto fail;
        }
        buf_free(&b);
        r->term = 1;
    }
    r->role = RAFT_FOLLOWER;
    /* A restarted node may have acked a leader just before it crashed: it
     * honours that leader's lease by not voting for a full timeout. */
    r->leader_contact = now_ms;
    reset_election_timer(r);
    return r;
fail:
    raft_free(r);
    return NULL;
}

void raft_free(raft *r)
{
    size_t i;
    if (r == NULL)
        return;
    msgs_clear(r);
    grave_free(r);
    for (i = 0; i < r->n; i++)
        free_const(r->ents[i].data);
    free(r->ents);
    free(r->confs);
    free(r->msgs);
    free(r->reads);
    free(r->preads);
    free(r->chunk);
    free(r->grave);
    free(r);
}

static int in_lease(const raft *r)
{
    if (r->role == RAFT_LEADER)
        return 1;
    return r->now < r->leader_contact + election_base(r);
}

int raft_tick(raft *r, uint64_t now_ms)
{
    uint32_t i;
    if (r->in_ready)
        return RAFT_EBUSY;
    if (now_ms > r->now)
        r->now = now_ms;
    if (r->role == RAFT_LEADER) {
        if (r->now - r->cq_last >= election_base(r)) {
            /* CheckQuorum (thesis 6.2): step down without a live majority. */
            const raft_conf *c = conf_cur(r);
            uint32_t act = 0;
            r->cq_last = r->now;
            for (i = 0; i < c->n; i++) {
                progress *p;
                if (!is_voter_kind(c->m[i].kind))
                    continue;
                if (c->m[i].id == r->o.id) {
                    act++;
                    continue;
                }
                p = pr_find(r, c->m[i].id);
                if (p && p->recent_active)
                    act++;
            }
            for (i = 0; i < r->n_prs; i++)
                r->prs[i].recent_active = 0;
            if (act < quorum(r)) {
                become_follower(r, r->term, 0);
                return RAFT_OK;
            }
        }
        if (r->transferee && r->now >= r->transfer_deadline) {
            /* Once TimeoutNow is out, the transferee may still campaign with
             * the transfer flag, which voters let past their leases: this
             * term's lease is gone for good. Step down so a new term (where
             * that TimeoutNow is stale) can have one. */
            if (r->lease_forfeit == r->term) {
                become_follower(r, r->term, 0);
                return RAFT_OK;
            }
            r->transferee = 0;
        }
        if (r->now - r->hb_last >= r->o.heartbeat_ms) {
            uint64_t retry = election_base(r) / 2;
            r->hb_last = r->now;
            bcast_heartbeat(r);
            for (i = 0; i < r->n_prs; i++) {
                progress *p = &r->prs[i];
                if (p->state == RAFT_PR_SNAPSHOT && r->now - p->snap_sent_ms >= retry)
                    send_chunk(r, p);
            }
        }
        /* A leader that cannot take writes leads only to bring a full voter
         * up to date, then hands over (raft_transfer waits for the target
         * to catch up). It does not wait for its own term to commit: that
         * may need a snapshot it cannot send. */
        if (!full_leader(r) && r->transferee == 0) {
            const raft_conf *c = conf_cur(r);
            progress *best = NULL, *alt = NULL;
            int fed = 0;
            for (i = 0; i < c->n; i++) {
                progress *p;
                if (c->m[i].kind != RAFT_VOTER || c->m[i].id == r->o.id)
                    continue;
                p = pr_find(r, c->m[i].id);
                if (p && (best == NULL || p->match > best->match))
                    best = p;
                if (p && pr_live(r, p) && pr_feedable(r, p))
                    fed = 1;
            }
            /* No live full voter can be brought up to date from this log
             * (each needs a snapshot) and this leader has no state to send:
             * hand over to an up-to-date learner, which can send one. */
            if (!fed && !can_snapshot(r)) {
                for (i = 0; i < c->n && alt == NULL; i++) {
                    progress *p;
                    if (c->m[i].kind != RAFT_LEARNER || c->m[i].id == r->o.id)
                        continue;
                    p = pr_find(r, c->m[i].id);
                    if (p && pr_live(r, p) && p->match == last_index(r))
                        alt = p;
                }
            }
            if (alt)
                transfer_to(r, alt);
            else if (best)
                raft_transfer(r, best->id);
        }
        return RAFT_OK;
    }
    if (promotable(r) && r->now - r->elect_start >= election_timeout(r))
        campaign(r, 1, 0);
    return RAFT_OK;
}

int raft_step(raft *r, const raft_msg *m)
{
    int t = m->type;
    int from_leader = t == RAFT_MSG_APPEND || t == RAFT_MSG_HEARTBEAT || t == RAFT_MSG_SNAPSHOT;
    if (r->in_ready)
        return RAFT_EBUSY;
    if (m->to != r->o.id || m->from == 0 || m->from == r->o.id || t < RAFT_MSG_APPEND ||
        t > RAFT_MSG_TYPE_MAX)
        return RAFT_EINVAL;

    if (m->term > r->term) {
        int vreq = t == RAFT_MSG_VOTE || t == RAFT_MSG_PREVOTE;
        if (vreq && !(m->flags & RAFT_F_TRANSFER) && in_lease(r))
            return RAFT_OK; /* a leader is alive: ignore a disruptive campaign (thesis 4.2.3) */
        if (t == RAFT_MSG_PREVOTE) {
            /* a pre-vote does not change our term */
        } else if (t == RAFT_MSG_PREVOTE_RESP && !(m->flags & RAFT_F_REJECT)) {
            /* granted pre-votes carry the term we would campaign in */
        } else {
            become_follower(r, m->term, from_leader ? m->from : 0);
        }
    } else if (m->term < r->term) {
        if (from_leader)
            respond(r, m, RAFT_MSG_APPEND_RESP, r->term, 1); /* tell a stale leader */
        else if (t == RAFT_MSG_PREVOTE || t == RAFT_MSG_VOTE)
            respond(r, m, t == RAFT_MSG_VOTE ? RAFT_MSG_VOTE_RESP : RAFT_MSG_PREVOTE_RESP, r->term,
                    1);
        else if (t == RAFT_MSG_READ_INDEX)
            read_reply(r, m->from, m->ctx, 0, RAFT_ENOTLEADER);
        return RAFT_OK;
    }

    switch (t) {
    case RAFT_MSG_PREVOTE:
    case RAFT_MSG_VOTE:
        handle_vote_req(r, m);
        break;
    case RAFT_MSG_PREVOTE_RESP:
    case RAFT_MSG_VOTE_RESP:
        handle_vote_resp(r, m);
        break;
    case RAFT_MSG_APPEND:
    case RAFT_MSG_HEARTBEAT:
    case RAFT_MSG_SNAPSHOT:
        if (r->role == RAFT_LEADER)
            break; /* two leaders in one term cannot happen; ignore */
        if (r->role != RAFT_FOLLOWER)
            become_follower(r, r->term, m->from);
        r->lead = m->from;
        r->leader_contact = r->now;
        r->elect_start = r->now;
        if (t == RAFT_MSG_APPEND)
            handle_append(r, m);
        else if (t == RAFT_MSG_HEARTBEAT)
            handle_heartbeat(r, m);
        else
            handle_snapshot(r, m);
        break;
    case RAFT_MSG_APPEND_RESP:
        if (r->role == RAFT_LEADER)
            handle_append_resp(r, m);
        break;
    case RAFT_MSG_HEARTBEAT_RESP:
        if (r->role == RAFT_LEADER)
            handle_heartbeat_resp(r, m);
        break;
    case RAFT_MSG_SNAPSHOT_RESP:
        if (r->role == RAFT_LEADER)
            handle_snapshot_resp(r, m);
        break;
    case RAFT_MSG_TIMEOUT_NOW:
        /* a learner gets one only from a leader that has no state to send */
        if (r->role != RAFT_LEADER && (self_kind(r) == RAFT_VOTER || self_kind(r) == RAFT_LEARNER))
            campaign(r, 0, 1);
        break;
    case RAFT_MSG_READ_INDEX:
        if (r->role == RAFT_LEADER)
            leader_read(r, m->ctx, m->from, (m->flags & RAFT_F_LEASE) != 0);
        else
            read_reply(r, m->from, m->ctx, 0, RAFT_ENOTLEADER);
        break;
    case RAFT_MSG_READ_INDEX_RESP:
        read_state_push(r, m->ctx, m->index,
                        (m->flags & RAFT_F_REJECT) ? RAFT_ENOTLEADER : RAFT_OK);
        break;
    default:
        break;
    }
    return RAFT_OK;
}

static int leader_can_write(const raft *r)
{
    if (r->role != RAFT_LEADER || !full_leader(r))
        return RAFT_ENOTLEADER;
    if (r->transferee)
        return RAFT_EBUSY;
    return RAFT_OK;
}

int raft_propose(raft *r, const void *data, size_t n, uint64_t *index, uint64_t *term)
{
    int rc;
    if (r->in_ready)
        return RAFT_EBUSY;
    if ((rc = leader_can_write(r)) != RAFT_OK)
        return rc;
    if (n > RAFT_MAX_ENTRY)
        return RAFT_ETOOBIG;
    rc = log_append(r, r->term, RAFT_ENTRY_NORMAL, data, (uint32_t)n);
    if (rc != RAFT_OK)
        return rc;
    if (index)
        *index = last_index(r);
    if (term)
        *term = r->term;
    r->bcast = 1;
    return RAFT_OK;
}

int raft_propose_conf(raft *r, int op, raft_id id, uint64_t *index, uint64_t *term)
{
    raft_conf c;
    int i, rc;
    uint32_t k, full = 0, wit = 0;
    buf b;
    if (r->in_ready)
        return RAFT_EBUSY;
    if ((rc = leader_can_write(r)) != RAFT_OK)
        return rc;
    if (id == 0)
        return RAFT_EINVAL;
    /* Single-server changes (thesis 4.1) need the previous change committed
     * and, for safety across leader changes, an entry of this term
     * committed first (Ongaro, raft-dev 2015). */
    if (r->commit < r->term_start)
        return RAFT_ENOTREADY;
    if (r->confs[r->n_confs - 1].index > r->commit)
        return RAFT_EBUSY;
    c = *conf_cur(r);
    i = raft_conf_find(&c, id);
    switch (op) {
    case RAFT_CONF_ADD_LEARNER:
        if (i >= 0)
            return RAFT_EINVAL;
        if (c.n >= RAFT_MAX_MEMBERS)
            return RAFT_ETOOBIG;
        c.m[c.n].id = id;
        c.m[c.n].kind = RAFT_LEARNER;
        c.n++;
        break;
    case RAFT_CONF_PROMOTE:
    case RAFT_CONF_PROMOTE_WITNESS: {
        progress *p;
        if (i < 0 || c.m[i].kind != RAFT_LEARNER)
            return RAFT_EINVAL;
        p = pr_find(r, id);
        if (p == NULL || p->match < r->commit)
            return RAFT_ENOTREADY; /* catch up first, or the group stalls */
        c.m[i].kind = op == RAFT_CONF_PROMOTE ? RAFT_VOTER : RAFT_WITNESS;
        break;
    }
    case RAFT_CONF_DEMOTE:
        if (i < 0 || !is_voter_kind(c.m[i].kind))
            return RAFT_EINVAL;
        c.m[i].kind = RAFT_LEARNER;
        break;
    case RAFT_CONF_REMOVE:
        if (i < 0)
            return RAFT_EINVAL;
        for (k = (uint32_t)i; k + 1 < c.n; k++)
            c.m[k] = c.m[k + 1];
        c.n--;
        break;
    default:
        return RAFT_EINVAL;
    }
    for (k = 0; k < c.n; k++) {
        if (c.m[k].kind == RAFT_VOTER)
            full++;
        else if (c.m[k].kind == RAFT_WITNESS)
            wit++;
    }
    /* At least one full voter, and witnesses never outnumber them. */
    if (full == 0 || wit > full)
        return RAFT_EINVAL;
    buf_init(&b, 4096);
    rc = raft_conf_encode(&c, &b);
    if (rc == RAFT_OK)
        rc = log_append(r, r->term, RAFT_ENTRY_CONF, b.p, (uint32_t)b.len);
    buf_free(&b);
    if (rc != RAFT_OK)
        return rc;
    if (index)
        *index = last_index(r);
    if (term)
        *term = r->term;
    r->bcast = 1;
    return RAFT_OK;
}

int raft_read(raft *r, uint64_t ctx, int lease_ok)
{
    raft_msg *m;
    if (r->in_ready)
        return RAFT_EBUSY;
    if (r->role == RAFT_LEADER)
        return leader_read(r, ctx, r->o.id, lease_ok);
    if (r->lead == 0)
        return RAFT_ENOTLEADER;
    m = msg_new(r, RAFT_MSG_READ_INDEX, r->lead);
    if (m == NULL)
        return RAFT_ENOMEM;
    m->ctx = ctx;
    if (lease_ok)
        m->flags |= RAFT_F_LEASE;
    return RAFT_OK;
}

int raft_transfer(raft *r, raft_id to)
{
    progress *p;
    if (r->in_ready)
        return RAFT_EBUSY;
    if (r->role != RAFT_LEADER)
        return RAFT_ENOTLEADER;
    if (to == r->o.id || kind_of(r, to) != RAFT_VOTER)
        return RAFT_EINVAL;
    p = pr_find(r, to);
    if (p == NULL)
        return RAFT_EINVAL;
    if (r->transferee == to)
        return RAFT_OK;
    transfer_to(r, p);
    return RAFT_OK;
}

int raft_compact(raft *r, uint64_t index)
{
    uint64_t t;
    raft_conf c;
    if (r->in_ready)
        return RAFT_EBUSY;
    if (index > r->applied || index <= r->snap.index || !term_at(r, index, &t))
        return RAFT_EINVAL;
    c = *conf_at(r, index);
    log_drop_prefix(r, index);
    r->snap.index = index;
    r->snap.term = t;
    r->snap.conf = c;
    confs_rebase(r, index, &c);
    return RAFT_OK;
}

static uint64_t apply_limit(const raft *r)
{
    uint64_t lim = r->commit;
    if (lim > last_index(r))
        lim = last_index(r);
    return lim;
}

int raft_has_ready(raft *r)
{
    if (r->in_ready)
        return 0;
    return r->bcast || r->n_msgs || r->n_reads || r->has_chunk || r->install ||
           r->unstable <= last_index(r) || r->term != r->hs_saved.term ||
           r->vote != r->hs_saved.vote || r->commit != r->hs_saved.commit ||
           r->applied < apply_limit(r);
}

void raft_ready_get(raft *r, raft_ready *rd)
{
    uint64_t lim, i, bytes = 0;
    memset(rd, 0, sizeof *rd);
    if (r->in_ready)
        return;
    if (r->bcast && r->role == RAFT_LEADER)
        bcast_append(r);
    r->bcast = 0;
    rd->hs.term = r->term;
    rd->hs.vote = r->vote;
    rd->hs.commit = r->commit;
    rd->hs_changed = rd->hs.term != r->hs_saved.term || rd->hs.vote != r->hs_saved.vote ||
                     rd->hs.commit != r->hs_saved.commit;
    if (r->install) {
        rd->snap_install = 1;
        rd->snap = r->snap;
    }
    if (r->has_chunk) {
        rd->has_chunk = 1;
        rd->chunk_meta = r->chunk_meta;
        rd->chunk_offset = r->chunk_off;
        rd->chunk = r->chunk;
        rd->chunk_len = r->chunk_len;
    }
    if (r->unstable <= last_index(r)) {
        rd->entries = ent(r, r->unstable);
        rd->n_entries = (size_t)(last_index(r) - r->unstable + 1);
    }
    lim = apply_limit(r);
    if (r->applied < lim) {
        for (i = r->applied + 1; i <= lim; i++) {
            const raft_entry *e = ent(r, i);
            if (rd->n_committed && bytes + e->len > r->o.max_apply_bytes)
                break;
            bytes += e->len;
            rd->n_committed++;
        }
        rd->committed = ent(r, r->applied + 1);
    }
    rd->msgs = r->msgs;
    rd->n_msgs = r->n_msgs;
    rd->reads = r->reads;
    rd->n_reads = r->n_reads;
    r->in_ready = 1;
}

void raft_advance(raft *r, const raft_ready *rd)
{
    if (!r->in_ready)
        return;
    r->in_ready = 0;
    if (rd->snap_install) {
        r->install = 0;
        if (r->stable < rd->snap.index)
            r->stable = rd->snap.index;
    }
    if (rd->n_entries) {
        r->stable = rd->entries[rd->n_entries - 1].index;
        r->unstable = r->stable + 1;
    }
    if (rd->hs_changed)
        r->hs_saved = rd->hs;
    if (rd->n_committed)
        r->applied = rd->committed[rd->n_committed - 1].index;
    r->has_chunk = 0;
    r->n_reads = 0;
    msgs_clear(r);
    grave_free(r);
    if (r->role == RAFT_LEADER)
        maybe_commit(r);
}

void raft_status_get(const raft *r, raft_status *s)
{
    memset(s, 0, sizeof *s);
    s->role = r->role;
    s->id = r->o.id;
    s->leader = r->lead;
    s->term = r->term;
    s->vote = r->vote;
    s->commit = r->commit;
    s->applied = r->applied;
    s->stable = r->stable;
    s->first_index = r->snap.index + 1;
    s->last_index = last_index(r);
    s->last_term = last_term(r);
    s->snap_index = r->snap.index;
    s->snap_term = r->snap.term;
    s->conf = *conf_cur(r);
    s->conf_index = r->confs[r->n_confs - 1].index;
    s->self_kind = self_kind(r);
    s->transferee = r->transferee;
}

int raft_peer(const raft *r, raft_id id, raft_peer_info *out)
{
    const progress *p;
    if (r->role != RAFT_LEADER)
        return RAFT_ENOTLEADER;
    p = pr_find((raft *)(uintptr_t)r, id);
    if (p == NULL)
        return RAFT_EINVAL;
    out->match = id == r->o.id ? r->stable : p->match;
    out->next = p->next;
    out->state = p->state;
    out->last_ack_ms = id == r->o.id ? r->now : p->last_ack_ms;
    return RAFT_OK;
}

const raft_entry *raft_entry_at(const raft *r, uint64_t index)
{
    return ent(r, index);
}

const raft_snap_meta *raft_snapshot(const raft *r)
{
    return &r->snap;
}

uint64_t raft_lease_term(const raft *r, uint64_t now_ms)
{
    if (now_ms < r->now)
        now_ms = r->now;
    return lease_valid_at(r, now_ms) ? r->term : 0;
}

uint64_t raft_lease_until(const raft *r)
{
    uint64_t s;
    if (!lease_valid_at(r, r->now))
        return 0;
    s = lease_start_at(r, r->now);
    return s - 1 + lease_ms(r);
}

uint64_t raft_witness_floor(const raft *r)
{
    uint64_t f = r->role == RAFT_LEADER ? leader_floor(r) : r->floor;
    return f < r->applied ? f : r->applied;
}
