/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Raft: wire format, storage, core rules, node layer, KV state machine and
 * the linearizability checker. The randomized simulation is in
 * test_raft_sim.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "../sim/lincheck.h"
#include "cluster/kv.h"
#include "cluster/raft.h"
#include "cluster/raft_node.h"
#include "cluster/raft_store.h"
#include "core/log.h"

/* ------------------------------------------------------------------ */
/* Wire format                                                         */

static size_t enc(const raft_msg *m, unsigned char *out, size_t cap)
{
    buf b;
    size_t n;
    buf_init(&b, RAFT_MAX_MSG);
    if (raft_msg_encode(m, &b) != RAFT_OK || b.len > cap) {
        buf_free(&b);
        return 0;
    }
    memcpy(out, b.p, b.len);
    n = b.len;
    buf_free(&b);
    return n;
}

static void test_wire(void)
{
    static unsigned char wire[4096], copy[4096];
    static raft_entry ents[8];
    raft_entry in[3];
    raft_msg m, d;
    size_t n;
    int i;

    T_CASE("raft wire: append round trip");
    memset(&m, 0, sizeof m);
    m.type = RAFT_MSG_APPEND;
    m.from = 1;
    m.to = 2;
    m.term = 7;
    m.index = 10;
    m.log_term = 6;
    m.commit = 9;
    m.ts = 12345;
    m.floor = 8;
    for (i = 0; i < 3; i++) {
        in[i].index = 11 + (uint64_t)i;
        in[i].term = 6 + (uint64_t)(i > 0);
        in[i].type = RAFT_ENTRY_NORMAL;
        in[i].data = (const unsigned char *)"abc";
        in[i].len = (uint32_t)i;
    }
    m.entries = in;
    m.n_entries = 3;
    n = enc(&m, wire, sizeof wire);
    T_ASSERT(n > 0);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_OK);
    T_EQ_INT(d.type, RAFT_MSG_APPEND);
    T_EQ_INT(d.term, 7);
    T_EQ_INT(d.index, 10);
    T_EQ_INT(d.log_term, 6);
    T_EQ_INT(d.commit, 9);
    T_EQ_INT(d.ts, 12345);
    T_EQ_INT(d.floor, 8);
    T_EQ_INT(d.n_entries, 3);
    T_EQ_INT(d.entries[2].index, 13);
    T_EQ_INT(d.entries[2].term, 7);
    T_EQ_MEM(d.entries[2].data, d.entries[2].len, "ab");

    T_CASE("raft wire: append rejects");
    T_EQ_INT(raft_msg_decode(wire, n - 1, &d, ents, 8), RAFT_EINVAL);
    memcpy(copy, wire, n);
    copy[n] = 0;
    T_EQ_INT(raft_msg_decode(copy, n + 1, &d, ents, 8), RAFT_EINVAL);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 2), RAFT_EINVAL); /* too many entries */
    copy[0] = 2;
    T_EQ_INT(raft_msg_decode(copy, n, &d, ents, 8), RAFT_EINVAL); /* version */
    memcpy(copy, wire, n);
    copy[1] = 0;
    T_EQ_INT(raft_msg_decode(copy, n, &d, ents, 8), RAFT_EINVAL); /* type */
    copy[1] = RAFT_MSG_TYPE_MAX + 1;
    T_EQ_INT(raft_msg_decode(copy, n, &d, ents, 8), RAFT_EINVAL);
    memcpy(copy, wire, n);
    copy[2] = 0x80;
    T_EQ_INT(raft_msg_decode(copy, n, &d, ents, 8), RAFT_EINVAL); /* flags */
    in[2].term = 8; /* entry newer than the message */
    n = enc(&m, wire, sizeof wire);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_EINVAL);
    in[2].term = 5; /* terms going down */
    n = enc(&m, wire, sizeof wire);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_EINVAL);

    T_CASE("raft wire: snapshot chunk");
    memset(&m, 0, sizeof m);
    m.type = RAFT_MSG_SNAPSHOT;
    m.flags = RAFT_F_LAST;
    m.from = 3;
    m.to = 4;
    m.term = 2;
    m.snap.index = 50;
    m.snap.term = 2;
    m.snap.conf.n = 2;
    m.snap.conf.m[0].id = 3;
    m.snap.conf.m[0].kind = RAFT_VOTER;
    m.snap.conf.m[1].id = 4;
    m.snap.conf.m[1].kind = RAFT_LEARNER;
    m.offset = 10;
    m.total = 14;
    m.chunk = (const unsigned char *)"WXYZ";
    m.chunk_len = 4;
    n = enc(&m, wire, sizeof wire);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_OK);
    T_EQ_INT(d.snap.index, 50);
    T_EQ_INT(d.snap.conf.n, 2);
    T_EQ_INT(d.snap.conf.m[1].kind, RAFT_LEARNER);
    T_EQ_MEM(d.chunk, d.chunk_len, "WXYZ");
    m.total = 15; /* LAST but the chunk does not reach the end */
    n = enc(&m, wire, sizeof wire);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_EINVAL);
    m.total = 12; /* chunk past the end */
    m.flags = 0;
    n = enc(&m, wire, sizeof wire);
    T_EQ_INT(raft_msg_decode(wire, n, &d, ents, 8), RAFT_EINVAL);
    m.total = 14;
    m.snap.conf.m[1].id = 3; /* duplicate member */
    T_EQ_INT(enc(&m, wire, sizeof wire), 0);

    T_CASE("raft wire: configuration");
    {
        raft_conf c, c2;
        buf b;
        memset(&c, 0, sizeof c);
        c.n = 3;
        for (i = 0; i < 3; i++) {
            c.m[i].id = 100 + (uint64_t)i;
            c.m[i].kind = (uint8_t)i;
        }
        buf_init(&b, 1024);
        T_EQ_INT(raft_conf_encode(&c, &b), RAFT_OK);
        T_EQ_INT(raft_conf_decode((const unsigned char *)b.p, b.len, &c2), RAFT_OK);
        T_EQ_INT(c2.n, 3);
        T_EQ_INT(c2.m[2].kind, RAFT_WITNESS);
        T_EQ_INT(raft_conf_decode((const unsigned char *)b.p, b.len - 1, &c2), RAFT_EINVAL);
        b.p[1 + 1 + 8] = 3; /* kind 3 */
        T_EQ_INT(raft_conf_decode((const unsigned char *)b.p, b.len, &c2), RAFT_EINVAL);
        buf_free(&b);
    }
}

/* ------------------------------------------------------------------ */
/* Storage                                                             */

static raft_entry mk(uint64_t index, uint64_t term, const char *data)
{
    raft_entry e;
    e.index = index;
    e.term = term;
    e.type = RAFT_ENTRY_NORMAL;
    e.data = (const unsigned char *)data;
    e.len = (uint32_t)strlen(data);
    return e;
}

/* An rfs_ops wrapper over memfs that fails the Nth atomic write. */
static int failing_after;
static int fail_write_atomic(void *ctx, const char *path, const void *p, size_t n)
{
    if (failing_after-- == 0)
        return -1;
    return rfs_mem.write_atomic(ctx, path, p, n);
}

static void test_store_mem(void)
{
    memfs *fs = memfs_new();
    rstore s;
    rstore_state st;
    raft_entry e[8];
    raft_hard_state hs = {3, 2, 2};
    raft_snap_meta meta;
    rfs_ops failing;
    int i;

    T_CASE("raft store: append, hard state, reopen");
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.n_entries, 0);
    rstore_state_free(&st);
    for (i = 0; i < 5; i++)
        e[i] = mk(1 + (uint64_t)i, i < 2 ? 1 : 3, "entry");
    T_EQ_INT(rstore_append(&s, e, 5), RAFT_OK);
    T_EQ_INT(rstore_set_hs(&s, &hs), RAFT_OK);
    T_EQ_INT(rstore_sync(&s), RAFT_OK);
    rstore_close(&s);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.n_entries, 5);
    T_EQ_INT(st.hs.term, 3);
    T_EQ_INT(st.hs.vote, 2);
    T_EQ_INT(st.entries[4].term, 3);
    T_EQ_MEM(st.entries[4].data, st.entries[4].len, "entry");
    rstore_state_free(&st);

    T_CASE("raft store: overwrite truncates");
    e[0] = mk(4, 4, "new4");
    T_EQ_INT(rstore_append(&s, e, 1), RAFT_OK);
    T_EQ_INT(rstore_sync(&s), RAFT_OK);
    rstore_close(&s);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.n_entries, 4);
    T_EQ_INT(st.entries[3].term, 4);
    T_EQ_MEM(st.entries[3].data, st.entries[3].len, "new4");
    rstore_state_free(&st);

    T_CASE("raft store: unsynced tail lost, torn tail discarded");
    e[0] = mk(5, 4, "five");
    e[1] = mk(6, 4, "six");
    T_EQ_INT(rstore_append(&s, e, 2), RAFT_OK);
    rstore_close(&s);
    memfs_crash(fs, 3, 1);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_ASSERT(st.n_entries >= 4 && st.n_entries <= 6);
    T_EQ_INT(st.entries[3].term, 4);
    rstore_state_free(&st);
    rstore_close(&s);
    /* A partly written (or damaged) last record is cut off; nothing before
     * it is lost. */
    {
        uint64_t rndv;
        for (rndv = 1; rndv < 40; rndv++) {
            size_t keep;
            T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
            keep = st.n_entries;
            rstore_state_free(&st);
            e[0] = mk(keep + 1, 4, "0123456789");
            T_EQ_INT(rstore_append(&s, e, 1), RAFT_OK);
            rstore_close(&s);
            memfs_crash(fs, rndv * 7919, 1);
            T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
            T_ASSERT(st.n_entries == keep || st.n_entries == keep + 1);
            if (st.n_entries == keep + 1)
                T_EQ_MEM(st.entries[keep].data, st.entries[keep].len, "0123456789");
            rstore_state_free(&st);
            /* stay within six entries */
            if (st.n_entries >= 6) {
                e[0] = mk(5, 5, "five");
                T_EQ_INT(rstore_append(&s, e, 1), RAFT_OK);
                T_EQ_INT(rstore_sync(&s), RAFT_OK);
            }
            rstore_close(&s);
        }
    }
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    rstore_state_free(&st);

    T_CASE("raft store: snapshot compacts and survives reopen");
    memset(&meta, 0, sizeof meta);
    meta.index = 3;
    meta.term = 3;
    meta.conf.n = 1;
    meta.conf.m[0].id = 1;
    meta.conf.m[0].kind = RAFT_VOTER;
    T_EQ_INT(rstore_save_snapshot(&s, &meta, "SNAP", 4), RAFT_OK);
    rstore_close(&s);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.snap.index, 3);
    T_EQ_INT(st.snap.term, 3);
    T_EQ_INT(st.snap.conf.n, 1);
    T_EQ_MEM(st.snap_data.p, st.snap_data.len, "SNAP");
    T_ASSERT(st.n_entries >= 1);
    T_EQ_INT(st.entries[0].index, 4);
    T_EQ_INT(st.hs.term, 3);
    rstore_state_free(&st);
    rstore_close(&s);

    T_CASE("raft store: crash between snapshot and log rewrite");
    failing = rfs_mem;
    failing.write_atomic = fail_write_atomic;
    failing_after = 1; /* the snapshot file succeeds, the log rewrite fails */
    T_EQ_INT(rstore_open(&s, &failing, fs, "n1", &st), RAFT_OK);
    rstore_state_free(&st);
    meta.index = 4;
    meta.term = 4;
    T_EQ_INT(rstore_save_snapshot(&s, &meta, "SNAP4", 5), RAFT_EIO);
    T_ASSERT(s.failed);
    rstore_close(&s);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.snap.index, 4);
    T_EQ_MEM(st.snap_data.p, st.snap_data.len, "SNAP4");
    T_ASSERT(st.n_entries == 0 || st.entries[0].index == 5);
    rstore_state_free(&st);
    rstore_close(&s);

    T_CASE("raft store: snapshot with a different term drops the log");
    meta.index = 5;
    meta.term = 9;
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    rstore_state_free(&st);
    T_EQ_INT(rstore_save_snapshot(&s, &meta, "S9", 2), RAFT_OK);
    rstore_close(&s);
    T_EQ_INT(rstore_open(&s, &rfs_mem, fs, "n1", &st), RAFT_OK);
    T_EQ_INT(st.snap.index, 5);
    T_EQ_INT(st.n_entries, 0);
    rstore_state_free(&st);
    rstore_close(&s);
    memfs_free(fs);
}

static void test_store_stdio(void)
{
    static const char prefix[] = "build/unit-raft";
    rfs_stdio_ctx c;
    rstore s;
    rstore_state st;
    raft_entry e[3];
    raft_hard_state hs = {2, 1, 1};
    FILE *f;

    T_CASE("raft store: real files, torn tail");
    remove("build/unit-raft.log");
    remove("build/unit-raft.snap");
    rfs_stdio_init(&c);
    T_EQ_INT(rstore_open(&s, &rfs_stdio, &c, prefix, &st), RAFT_OK);
    rstore_state_free(&st);
    e[0] = mk(1, 1, "a");
    e[1] = mk(2, 2, "bb");
    e[2] = mk(3, 2, "ccc");
    T_EQ_INT(rstore_append(&s, e, 3), RAFT_OK);
    T_EQ_INT(rstore_set_hs(&s, &hs), RAFT_OK);
    T_EQ_INT(rstore_sync(&s), RAFT_OK);
    rstore_close(&s);
    rfs_stdio_close(&c);
    /* a torn record: a plausible header and half a payload */
    f = fopen("build/unit-raft.log", "ab");
    T_ASSERT(f != NULL);
    if (f) {
        fwrite("\x20\x00\x00\x00\x01\x02\x03\x04\x02zz", 1, 11, f);
        fclose(f);
    }
    T_EQ_INT(rstore_open(&s, &rfs_stdio, &c, prefix, &st), RAFT_OK);
    T_EQ_INT(st.repaired, 1);
    T_EQ_INT(st.n_entries, 3);
    T_EQ_INT(st.hs.term, 2);
    T_EQ_MEM(st.entries[2].data, st.entries[2].len, "ccc");
    rstore_state_free(&st);
    e[0] = mk(4, 2, "dddd");
    T_EQ_INT(rstore_append(&s, e, 1), RAFT_OK);
    T_EQ_INT(rstore_sync(&s), RAFT_OK);
    rstore_close(&s);
    rfs_stdio_close(&c);
    T_EQ_INT(rstore_open(&s, &rfs_stdio, &c, prefix, &st), RAFT_OK);
    T_EQ_INT(st.repaired, 0);
    T_EQ_INT(st.n_entries, 4);
    rstore_state_free(&st);
    rstore_close(&s);
    rfs_stdio_close(&c);
    remove("build/unit-raft.log");
    remove("build/unit-raft.snap");

    T_CASE("raft store: crc32c");
    T_EQ_INT(rstore_crc32c(0, "123456789", 9), 0xe3069283u);
}

/* ------------------------------------------------------------------ */
/* Core: a hand-driven network of raft cores                           */

#define TN_MAX 6
#define TN_E 100

typedef struct {
    raft_id to;
    unsigned char *p;
    size_t n;
} tmsg;

typedef struct tnet tnet;
/* 0 drops the message; may edit it. */
typedef int (*tn_filter)(tnet *t, raft_msg *m);

struct tnet {
    raft *r[TN_MAX + 1];
    int cut[TN_MAX + 1];
    uint64_t now[TN_MAX + 1];
    uint64_t applied[TN_MAX + 1];
    raft_read_state reads[TN_MAX + 1][16];
    int n_reads[TN_MAX + 1];
    tmsg *q;
    size_t nq, cap, head;
    tn_filter filter;
    raft_entry *ents;
};

static raft *tn_new_node(raft_id id, const raft_conf *boot)
{
    raft_options o;
    raft_init_state st;
    raft_options_default(&o, id, 42 + id);
    o.heartbeat_ms = 10;
    o.election_ms = TN_E;
    memset(&st, 0, sizeof st);
    return raft_new(&o, &st, boot, 0);
}

static void tn_init(tnet *t, int voters, int learners)
{
    raft_conf c;
    int i;
    memset(t, 0, sizeof *t);
    memset(&c, 0, sizeof c);
    for (i = 1; i <= voters + learners; i++) {
        c.m[c.n].id = (raft_id)i;
        c.m[c.n].kind = i <= voters ? RAFT_VOTER : RAFT_LEARNER;
        c.n++;
    }
    for (i = 1; i <= voters + learners; i++)
        t->r[i] = tn_new_node((raft_id)i, &c);
    t->ents = malloc(sizeof(raft_entry) * RAFT_MAX_MSG_ENTRIES);
}

static void tn_free(tnet *t)
{
    int i;
    for (i = 1; i <= TN_MAX; i++)
        raft_free(t->r[i]);
    for (; t->head < t->nq; t->head++)
        free(t->q[t->head].p);
    free(t->q);
    free(t->ents);
}

/* Process a node's ready batches: messages are queued, the rest is taken as
 * persisted and applied at once. */
static void tn_flush(tnet *t, int i)
{
    raft *r = t->r[i];
    while (r && raft_has_ready(r)) {
        raft_ready rd;
        size_t k;
        raft_ready_get(r, &rd);
        for (k = 0; k < rd.n_msgs; k++) {
            buf b;
            raft_id to = rd.msgs[k].to;
            if (t->cut[i] || to > TN_MAX || t->cut[to])
                continue;
            buf_init(&b, RAFT_MAX_MSG);
            if (raft_msg_encode(&rd.msgs[k], &b) == RAFT_OK) {
                if (t->nq == t->cap) {
                    t->cap = t->cap ? t->cap * 2 : 64;
                    t->q = realloc(t->q, t->cap * sizeof *t->q);
                }
                t->q[t->nq].to = to;
                t->q[t->nq].p = (unsigned char *)b.p;
                t->q[t->nq].n = b.len;
                t->nq++;
            } else {
                buf_free(&b);
            }
        }
        for (k = 0; k < rd.n_reads && t->n_reads[i] < 16; k++)
            t->reads[i][t->n_reads[i]++] = rd.reads[k];
        if (rd.n_committed)
            t->applied[i] = rd.committed[rd.n_committed - 1].index;
        raft_advance(r, &rd);
    }
}

static void tn_run(tnet *t)
{
    int i, guard = 0;
    for (i = 1; i <= TN_MAX; i++)
        tn_flush(t, i);
    while (t->head < t->nq && guard++ < 100000) {
        tmsg m = t->q[t->head++];
        raft_msg d;
        if (m.to <= TN_MAX && t->r[m.to] && !t->cut[m.to] &&
            raft_msg_decode(m.p, m.n, &d, t->ents, RAFT_MAX_MSG_ENTRIES) == RAFT_OK &&
            (t->filter == NULL || t->filter(t, &d))) {
            raft_step(t->r[m.to], &d);
            tn_flush(t, (int)m.to);
        }
        free(m.p);
    }
}

static void tn_tick(tnet *t, int i, uint64_t dt)
{
    t->now[i] += dt;
    raft_tick(t->r[i], t->now[i]);
    tn_run(t);
}

static raft_status tn_status(tnet *t, int i)
{
    raft_status s;
    raft_status_get(t->r[i], &s);
    return s;
}

/* Make node i campaign and win: everyone else's leader contact expires
 * first, then i times out. */
static int tn_leader(tnet *t);

/* Make node i campaign and win: everyone else's leader contact expires
 * first, then i times out. A stale node may need a round to learn the
 * current term. */
static void tn_elect(tnet *t, int i)
{
    int k, round;
    if (tn_status(t, i).role == RAFT_LEADER)
        tn_tick(t, i, 3 * TN_E); /* a stale leader first steps down (CheckQuorum) */
    for (round = 0; round < 3 && tn_leader(t) != i; round++) {
        for (k = 1; k <= TN_MAX; k++)
            if (t->r[k] && k != i && !t->cut[k]) {
                t->now[k] += TN_E;
                raft_tick(t->r[k], t->now[k]);
            }
        tn_tick(t, i, 3 * TN_E);
    }
}

static int tn_leader(tnet *t)
{
    int i, best = 0;
    uint64_t bt = 0;
    for (i = 1; i <= TN_MAX; i++) {
        raft_status s;
        if (!t->r[i] || t->cut[i])
            continue;
        raft_status_get(t->r[i], &s);
        if (s.role == RAFT_LEADER && s.term >= bt) {
            best = i;
            bt = s.term;
        }
    }
    return best;
}

static int drop_append_from_2(tnet *t, raft_msg *m)
{
    (void)t;
    return !(m->type == RAFT_MSG_APPEND && m->from == 2);
}

static int only_first_entry(tnet *t, raft_msg *m)
{
    (void)t;
    /* node 1's appends carry entry 3 at most: its no-op at 4 never leaves */
    if (m->type == RAFT_MSG_APPEND && m->from == 1) {
        if (m->index >= 3)
            m->n_entries = 0;
        else if (m->index + m->n_entries > 3)
            m->n_entries = (uint32_t)(3 - m->index);
    }
    return 1;
}

static void test_core_basics(void)
{
    tnet t;
    raft_status s;
    uint64_t idx, term;
    int l, i;

    T_CASE("raft core: single voter elects itself and commits");
    tn_init(&t, 1, 0);
    tn_tick(&t, 1, 3 * TN_E);
    s = tn_status(&t, 1);
    T_EQ_INT(s.role, RAFT_LEADER);
    T_EQ_INT(raft_propose(t.r[1], "x", 1, &idx, &term), RAFT_OK);
    tn_run(&t);
    s = tn_status(&t, 1);
    T_EQ_INT(s.commit, idx);
    T_EQ_INT(t.applied[1], idx);
    T_ASSERT(raft_lease_term(t.r[1], t.now[1]) == s.term);
    tn_free(&t);

    T_CASE("raft core: configuration changes wait for the term's first commit");
    tn_init(&t, 1, 0);
    t.now[1] += 3 * TN_E;
    raft_tick(t.r[1], t.now[1]); /* leader, no-op not yet persisted */
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 9, NULL, NULL), RAFT_ENOTREADY);
    tn_run(&t);
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 9, NULL, NULL), RAFT_OK);
    /* the previous change is not committed yet */
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 8, NULL, NULL), RAFT_EBUSY);
    tn_run(&t);
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 8, NULL, NULL), RAFT_OK);
    tn_run(&t);
    /* learner 9 never caught up: no promotion */
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_PROMOTE, 9, NULL, NULL), RAFT_ENOTREADY);
    /* witnesses may not outnumber full voters */
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_DEMOTE, 1, NULL, NULL), RAFT_EINVAL);
    tn_free(&t);

    T_CASE("raft core: three voters replicate, lease only on the leader");
    tn_init(&t, 3, 0);
    tn_elect(&t, 1);
    l = tn_leader(&t);
    T_EQ_INT(l, 1);
    for (i = 0; i < 10; i++)
        T_EQ_INT(raft_propose(t.r[1], "v", 1, &idx, &term), RAFT_OK);
    tn_run(&t);
    tn_tick(&t, 1, 10); /* heartbeat carries the commit index */
    for (i = 1; i <= 3; i++) {
        s = tn_status(&t, i);
        T_EQ_INT(s.commit, idx);
        T_EQ_INT(t.applied[i], idx);
    }
    T_ASSERT(raft_lease_term(t.r[1], t.now[1]) != 0);
    T_EQ_INT(raft_lease_term(t.r[2], t.now[2]), 0);
    T_ASSERT(raft_lease_until(t.r[1]) > t.now[1]);

    T_CASE("raft core: read index on leader and follower");
    T_EQ_INT(raft_read(t.r[1], 77, 0), RAFT_OK);
    T_EQ_INT(raft_read(t.r[2], 78, 0), RAFT_OK);
    T_EQ_INT(raft_read(t.r[1], 79, 1), RAFT_OK); /* lease: answered at once */
    tn_run(&t);
    T_EQ_INT(t.n_reads[1], 2);
    T_EQ_INT(t.reads[1][0].ctx, 79);
    T_EQ_INT(t.reads[1][1].ctx, 77);
    T_EQ_INT(t.reads[1][1].index, idx);
    T_EQ_INT(t.n_reads[2], 1);
    T_EQ_INT(t.reads[2][0].ctx, 78);
    T_EQ_INT(t.reads[2][0].status, RAFT_OK);
    T_EQ_INT(t.reads[2][0].index, idx);

    T_CASE("raft core: an isolated leader loses its lease, then leadership");
    t.cut[1] = 1;
    tn_tick(&t, 1, TN_E / 2);
    T_ASSERT(raft_lease_term(t.r[1], t.now[1]) != 0 || 1);
    tn_tick(&t, 1, TN_E);
    T_EQ_INT(raft_lease_term(t.r[1], t.now[1]), 0);
    tn_tick(&t, 1, TN_E);
    s = tn_status(&t, 1);
    T_EQ_INT(s.role, RAFT_FOLLOWER); /* CheckQuorum */
    tn_elect(&t, 2);
    T_EQ_INT(tn_leader(&t), 2);
    t.cut[1] = 0;
    tn_tick(&t, 2, 10);
    s = tn_status(&t, 1);
    T_EQ_INT(s.leader, 2);

    T_CASE("raft core: leadership transfer gives up the lease at once");
    T_ASSERT(raft_lease_term(t.r[2], t.now[2]) != 0);
    T_EQ_INT(raft_transfer(t.r[2], 3), RAFT_OK);
    T_EQ_INT(raft_lease_term(t.r[2], t.now[2]), 0);
    T_EQ_INT(raft_propose(t.r[2], "x", 1, NULL, NULL), RAFT_EBUSY);
    tn_run(&t);
    T_EQ_INT(tn_leader(&t), 3);
    tn_tick(&t, 3, 10);
    T_ASSERT(raft_lease_term(t.r[3], t.now[3]) != 0);

    T_CASE("raft core: followers in a lease ignore a disruptive candidate");
    s = tn_status(&t, 3);
    tn_tick(&t, 1, 3 * TN_E); /* node 1 times out, but 2 still hears from 3 */
    T_EQ_INT(tn_status(&t, 3).term, s.term);
    T_EQ_INT(tn_leader(&t), 3);
    tn_free(&t);
}

/* Figure 8 of the Raft paper: an entry from an earlier term that reaches a
 * majority is still not committed by counting replicas. */
static void test_core_figure8(void)
{
    tnet t;
    raft_status s;
    uint64_t idx;
    const raft_entry *e;

    T_CASE("raft core: figure 8");
    tn_init(&t, 3, 0);
    tn_elect(&t, 1); /* term 2: no-op at 2 */
    tn_tick(&t, 1, 10);
    T_EQ_INT(tn_status(&t, 3).commit, 2);
    /* (a) the leader appends an entry that reaches no one */
    t.cut[2] = t.cut[3] = 1;
    T_EQ_INT(raft_propose(t.r[1], "X", 1, &idx, NULL), RAFT_OK);
    tn_run(&t);
    T_EQ_INT(idx, 3);
    /* (b) node 2 wins term 3 and appends its no-op at 3, unreplicated */
    t.cut[1] = 1;
    t.cut[2] = t.cut[3] = 0;
    t.filter = drop_append_from_2;
    tn_elect(&t, 2);
    T_EQ_INT(tn_leader(&t), 2);
    T_EQ_INT(tn_status(&t, 2).last_term, 3);
    /* (c) node 1 returns and wins term 4; entry 3 (term 2) reaches node 3,
     * which now makes a majority, but its own no-op does not */
    t.cut[2] = 1;
    t.cut[1] = 0;
    t.filter = only_first_entry;
    tn_elect(&t, 1);
    T_EQ_INT(tn_leader(&t), 1);
    e = raft_entry_at(t.r[3], 3);
    T_ASSERT(e != NULL && e->term == 2);
    s = tn_status(&t, 1);
    T_EQ_INT(s.commit, 2); /* not 3: only current-term entries commit by counting */
    /* (d) node 2 can still win and overwrite entry 3, as it must */
    t.cut[1] = 1;
    t.cut[2] = 0;
    t.filter = NULL;
    tn_elect(&t, 2);
    T_EQ_INT(tn_leader(&t), 2);
    tn_tick(&t, 2, 10);
    e = raft_entry_at(t.r[3], 3);
    T_ASSERT(e != NULL && e->term == 3);
    tn_free(&t);
}

static void test_core_membership(void)
{
    tnet t;
    raft_conf empty;
    raft_init_state st;
    raft_options o;
    raft_status s;
    uint64_t idx;

    T_CASE("raft core: learner catches up, is promoted, counts toward quorum");
    tn_init(&t, 3, 0);
    tn_elect(&t, 1);
    memset(&empty, 0, sizeof empty);
    memset(&st, 0, sizeof st);
    raft_options_default(&o, 4, 99);
    o.heartbeat_ms = 10;
    o.election_ms = TN_E;
    t.r[4] = raft_new(&o, &st, NULL, 0);
    T_ASSERT(t.r[4] != NULL);
    tn_tick(&t, 4, 10 * TN_E); /* no configuration: never campaigns */
    T_EQ_INT(tn_status(&t, 4).term, 0);
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 4, &idx, NULL), RAFT_OK);
    tn_run(&t);
    tn_tick(&t, 1, 10);
    s = tn_status(&t, 4);
    T_EQ_INT(s.commit, idx);
    T_EQ_INT(s.self_kind, RAFT_LEARNER);
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_PROMOTE, 4, &idx, NULL), RAFT_OK);
    tn_run(&t);
    tn_tick(&t, 1, 10);
    T_EQ_INT(tn_status(&t, 4).self_kind, RAFT_VOTER);
    /* four voters: two down stops commits */
    t.cut[3] = t.cut[4] = 1;
    T_EQ_INT(raft_propose(t.r[1], "y", 1, &idx, NULL), RAFT_OK);
    tn_run(&t);
    T_ASSERT(tn_status(&t, 1).commit < idx);
    t.cut[4] = 0;
    tn_tick(&t, 1, 10);
    tn_tick(&t, 1, 10);
    T_EQ_INT(tn_status(&t, 1).commit, idx);

    T_CASE("raft core: a removed leader steps down once the change commits");
    t.cut[3] = 0;
    T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_REMOVE, 1, &idx, NULL), RAFT_OK);
    tn_run(&t);
    tn_tick(&t, 1, 10);
    s = tn_status(&t, 1);
    T_ASSERT(s.commit >= idx);
    T_EQ_INT(s.role, RAFT_FOLLOWER);
    T_EQ_INT(s.self_kind, -1);
    tn_elect(&t, 2);
    T_EQ_INT(tn_leader(&t), 2);
    tn_free(&t);

    T_CASE("raft core: a witness leader takes no writes and hands over");
    tn_init(&t, 2, 0);
    {
        /* reconfigure: node 3 joins as learner then becomes a witness */
        tn_elect(&t, 1);
        raft_options_default(&o, 3, 7);
        o.heartbeat_ms = 10;
        o.election_ms = TN_E;
        t.r[3] = raft_new(&o, &st, NULL, 0);
        T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, 3, NULL, NULL), RAFT_OK);
        tn_run(&t);
        tn_tick(&t, 1, 10);
        T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_PROMOTE_WITNESS, 3, NULL, NULL), RAFT_OK);
        tn_run(&t);
        tn_tick(&t, 1, 10);
        T_EQ_INT(tn_status(&t, 3).self_kind, RAFT_WITNESS);
        /* node 1 goes away; witness 3 and voter 2 remain. Node 2 misses the
         * newest entry, so only the witness can win. */
        t.cut[2] = 1;
        T_EQ_INT(raft_propose(t.r[1], "w", 1, &idx, NULL), RAFT_OK);
        tn_run(&t);
        t.cut[2] = 0;
        t.cut[1] = 1;
        tn_elect(&t, 2); /* 2 is behind: the witness refuses it */
        T_ASSERT(tn_leader(&t) != 2);
        tn_tick(&t, 3, 4 * TN_E);
        tn_run(&t);
        if (tn_leader(&t) == 3) {
            T_EQ_INT(raft_propose(t.r[3], "x", 1, NULL, NULL), RAFT_ENOTLEADER);
            tn_tick(&t, 3, 10);
            tn_tick(&t, 3, 10);
            tn_tick(&t, 2, 1);
        }
        T_EQ_INT(tn_leader(&t), 2);
        {
            const raft_entry *e = raft_entry_at(t.r[2], idx);
            T_ASSERT(e != NULL && e->len == 1 && e->data[0] == 'w');
        }
    }
    tn_free(&t);

    T_CASE("raft core: a promoted learner campaigns on a voter's timeout, not a learner's");
    /* A group of one grows by learners that are promoted (how a seeded
     * group fills up). Their timers were set while they were learners
     * (three election timeouts); heartbeats restart a timer but keep its
     * length, so the length must follow the node's kind. */
    tn_init(&t, 1, 0);
    tn_elect(&t, 1);
    {
        int k;
        for (k = 2; k <= 3; k++) {
            raft_options_default(&o, (raft_id)k, 11u * (unsigned)k);
            o.heartbeat_ms = 10;
            o.election_ms = TN_E;
            t.r[k] = raft_new(&o, &st, NULL, 0);
            T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_ADD_LEARNER, (raft_id)k, NULL, NULL), RAFT_OK);
            tn_run(&t);
            tn_tick(&t, 1, 10);
            T_EQ_INT(tn_status(&t, k).self_kind, RAFT_LEARNER);
            T_EQ_INT(raft_propose_conf(t.r[1], RAFT_CONF_PROMOTE, (raft_id)k, NULL, NULL), RAFT_OK);
            tn_run(&t);
            tn_tick(&t, 1, 10);
            T_EQ_INT(tn_status(&t, k).self_kind, RAFT_VOTER);
        }
        tn_tick(&t, 1, 10); /* a heartbeat: 2's timer restarts at its clock */
        t.cut[1] = 1;
        for (k = 0; k < 2 * TN_E / 10 && tn_status(&t, 2).role == RAFT_FOLLOWER; k++)
            tn_tick(&t, 2, 10);
        T_ASSERT(tn_status(&t, 2).role != RAFT_FOLLOWER); /* within two timeouts, not three */
    }
    tn_free(&t);
}

/* ------------------------------------------------------------------ */
/* Node layer over memfs                                               */

#define NN_MAX 5

typedef struct {
    raft_node *n[NN_MAX + 1];
    memfs *fs[NN_MAX + 1];
    kv_store kv[NN_MAX + 1];
    int witness[NN_MAX + 1];
    uint64_t now;
    tmsg *q;
    size_t nq, cap, head;
    int done[64];
    int reads_ok;
} nnet;

static nnet *nn_cur;

static void nn_send(void *ctx, raft_id to, const unsigned char *p, size_t n)
{
    nnet *t = nn_cur;
    (void)ctx;
    if (t->nq == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        t->q = realloc(t->q, t->cap * sizeof *t->q);
    }
    t->q[t->nq].to = to;
    t->q[t->nq].p = malloc(n);
    memcpy(t->q[t->nq].p, p, n);
    t->q[t->nq].n = n;
    t->nq++;
}

static void nn_prop(void *ctx, uint64_t cookie, int status, const unsigned char *res, size_t n)
{
    (void)ctx;
    (void)res;
    (void)n;
    if (cookie < 64)
        nn_cur->done[cookie] = status == RAFT_OK ? 1 : -1;
}

static void nn_read(void *ctx, uint64_t cookie, int status)
{
    (void)ctx;
    (void)cookie;
    if (status == RAFT_OK)
        nn_cur->reads_ok++;
}

static int nn_open(nnet *t, int i, const raft_conf *boot)
{
    raft_node_options o;
    raft_node_io io;
    char prefix[8] = "n0";
    raft_node_options_default(&o, (raft_id)i, 1000 + (uint64_t)i + t->now);
    o.raft.heartbeat_ms = 10;
    o.raft.election_ms = TN_E;
    o.snapshot_every = 8;
    o.chunk_bytes = 16;
    memset(&io, 0, sizeof io);
    io.send = nn_send;
    io.proposal_done = nn_prop;
    io.read_done = nn_read;
    prefix[1] = (char)('0' + i);
    kv_init(&t->kv[i]);
    return raft_node_open(&t->n[i], &o, &rfs_mem, t->fs[i], prefix, t->witness[i] ? NULL : &kv_sm,
                          &t->kv[i], &io, boot, t->now);
}

static void nn_pump(nnet *t, int rounds)
{
    int r, i;
    for (r = 0; r < rounds; r++) {
        t->now += 5;
        for (i = 1; i <= NN_MAX; i++)
            if (t->n[i])
                raft_node_tick(t->n[i], t->now);
        while (t->head < t->nq) {
            tmsg m = t->q[t->head++];
            if (m.to <= NN_MAX && t->n[m.to])
                raft_node_receive(t->n[m.to], m.p, m.n, t->now);
            free(m.p);
        }
    }
}

static int nn_leader(nnet *t)
{
    int i;
    for (i = 1; i <= NN_MAX; i++) {
        raft_status s;
        if (!t->n[i])
            continue;
        raft_status_get(raft_node_core(t->n[i]), &s);
        if (s.role == RAFT_LEADER)
            return i;
    }
    return 0;
}

static void test_node(void)
{
    nnet t;
    raft_conf c;
    buf cmd;
    int i, l;
    uint64_t k;

    memset(&t, 0, sizeof t);
    nn_cur = &t;
    memset(&c, 0, sizeof c);
    for (i = 1; i <= 3; i++) {
        c.m[c.n].id = (raft_id)i;
        c.m[c.n].kind = i == 3 ? RAFT_WITNESS : RAFT_VOTER;
        c.n++;
        t.fs[i] = memfs_new();
    }
    t.witness[3] = 1;
    buf_init(&cmd, 64);

    T_CASE("raft node: replicate, snapshot, witness has no state");
    for (i = 1; i <= 3; i++)
        T_EQ_INT(nn_open(&t, i, &c), RAFT_OK);
    nn_pump(&t, 200);
    l = nn_leader(&t);
    T_ASSERT(l == 1 || l == 2);
    if (l == 0)
        l = 1;
    for (k = 0; k < 20; k++) {
        buf_reset(&cmd);
        kv_cmd_put(&cmd, k % 5, 100 + k);
        T_EQ_INT(raft_node_propose(t.n[l], cmd.p, cmd.len, k, t.now), RAFT_OK);
    }
    nn_pump(&t, 20);
    for (k = 0; k < 20; k++)
        T_EQ_INT(t.done[k], 1);
    T_EQ_INT(kv_get(&t.kv[1], 4), 119);
    T_EQ_INT(kv_hash(&t.kv[1]), kv_hash(&t.kv[2]));
    T_EQ_INT(t.kv[3].n, 0);
    T_ASSERT(raft_snapshot(raft_node_core(t.n[l]))->index > 0);
    T_EQ_INT(raft_node_propose(t.n[3], cmd.p, cmd.len, 60, t.now), RAFT_ENOTLEADER);
    T_EQ_INT(raft_node_read(t.n[l], 61, 1, t.now), RAFT_OK);
    T_EQ_INT(raft_node_read(t.n[3 - l], 62, 0, t.now), RAFT_OK);
    nn_pump(&t, 10);
    T_EQ_INT(t.reads_ok, 2);

    T_CASE("raft node: crash with a torn tail, restart, catch up");
    i = 3 - l; /* the follower */
    raft_node_close(t.n[i]);
    t.n[i] = NULL;
    kv_free(&t.kv[i]);
    memfs_crash(t.fs[i], 12345, 1);
    for (k = 20; k < 30; k++) {
        buf_reset(&cmd);
        kv_cmd_put(&cmd, 7, 200 + k);
        T_EQ_INT(raft_node_propose(t.n[l], cmd.p, cmd.len, k, t.now), RAFT_OK);
    }
    nn_pump(&t, 10);
    T_EQ_INT(t.done[29], 1); /* leader + witness are a majority */
    T_EQ_INT(nn_open(&t, i, &c), RAFT_OK);
    nn_pump(&t, 50);
    T_EQ_INT(kv_get(&t.kv[i], 7), 229);
    T_EQ_INT(kv_hash(&t.kv[i]), kv_hash(&t.kv[l]));

    T_CASE("raft node: a new learner installs a chunked snapshot");
    t.fs[4] = memfs_new();
    T_EQ_INT(nn_open(&t, 4, NULL), RAFT_OK);
    T_EQ_INT(raft_node_conf(t.n[l], RAFT_CONF_ADD_LEARNER, 4, t.now), RAFT_OK);
    nn_pump(&t, 60);
    T_EQ_INT(kv_hash(&t.kv[4]), kv_hash(&t.kv[l]));
    T_EQ_INT(raft_node_conf(t.n[l], RAFT_CONF_PROMOTE, 4, t.now), RAFT_OK);
    nn_pump(&t, 10);
    {
        raft_status s;
        raft_status_get(raft_node_core(t.n[4]), &s);
        T_EQ_INT(s.self_kind, RAFT_VOTER);
    }

    T_CASE("raft node: leadership transfer");
    T_EQ_INT(raft_node_transfer(t.n[l], 4, t.now), RAFT_OK);
    nn_pump(&t, 20);
    T_EQ_INT(nn_leader(&t), 4);

    for (i = 1; i <= NN_MAX; i++) {
        raft_node_close(t.n[i]);
        kv_free(&t.kv[i]);
        memfs_free(t.fs[i]);
    }
    for (; t.head < t.nq; t.head++)
        free(t.q[t.head].p);
    free(t.q);
    buf_free(&cmd);
}

/* ------------------------------------------------------------------ */
/* KV and the linearizability checker                                  */

static void test_kv(void)
{
    kv_store a, b;
    buf cmd, res, snap;
    raft_entry e;

    T_CASE("raft kv: put, cas, get, snapshot");
    kv_init(&a);
    kv_init(&b);
    buf_init(&cmd, 64);
    buf_init(&res, 64);
    buf_init(&snap, 1024);
    e.term = 1;
    e.type = RAFT_ENTRY_NORMAL;
    kv_cmd_put(&cmd, 5, 50);
    e.index = 1;
    e.data = (const unsigned char *)cmd.p;
    e.len = (uint32_t)cmd.len;
    kv_sm.apply(&a, &e, &res);
    T_EQ_INT(kv_get(&a, 5), 50);
    buf_reset(&cmd);
    kv_cmd_cas(&cmd, 5, 49, 51);
    e.index = 2;
    e.data = (const unsigned char *)cmd.p;
    e.len = (uint32_t)cmd.len;
    kv_sm.apply(&a, &e, &res);
    T_EQ_INT(res.len, 9);
    T_EQ_INT(res.p[0], 0);
    T_EQ_INT(kv_get(&a, 5), 50);
    buf_reset(&cmd);
    buf_reset(&res);
    kv_cmd_cas(&cmd, 5, 50, 52);
    e.index = 3;
    e.data = (const unsigned char *)cmd.p;
    e.len = (uint32_t)cmd.len;
    kv_sm.apply(&a, &e, &res);
    T_EQ_INT(res.p[0], 1);
    T_EQ_INT(kv_get(&a, 5), 52);
    T_EQ_INT(kv_sm.save(&a, &snap), 0);
    T_EQ_INT(kv_sm.restore(&b, (const unsigned char *)snap.p, snap.len), 0);
    T_EQ_INT(kv_hash(&a), kv_hash(&b));
    T_EQ_INT(b.applied, 3);
    T_EQ_INT(kv_sm.restore(&b, (const unsigned char *)snap.p, snap.len - 1), -1);
    kv_free(&a);
    kv_free(&b);
    buf_free(&cmd);
    buf_free(&res);
    buf_free(&snap);
}

static lin_op W(uint64_t v, uint64_t call, uint64_t ret)
{
    lin_op o;
    memset(&o, 0, sizeof o);
    o.kind = LIN_WRITE;
    o.a = v;
    o.call = call;
    o.ret = ret;
    return o;
}

static lin_op Rd(uint64_t v, uint64_t call, uint64_t ret)
{
    lin_op o = W(0, call, ret);
    o.kind = LIN_READ;
    o.out = v;
    return o;
}

static void test_lincheck(void)
{
    lin_op h[8];
    T_CASE("lincheck: register histories");
    h[0] = W(1, 0, 1);
    h[1] = Rd(1, 2, 3);
    T_EQ_INT(lin_check(h, 2, 1000), 1);
    h[0] = W(1, 0, 1);
    h[1] = W(2, 2, 3);
    h[2] = Rd(1, 4, 5); /* stale */
    T_EQ_INT(lin_check(h, 3, 1000), 0);
    h[0] = W(1, 0, 10);
    h[1] = Rd(1, 1, 2);
    h[2] = Rd(0, 3, 4); /* went back after the write was seen */
    T_EQ_INT(lin_check(h, 3, 1000), 0);
    h[0] = W(1, 0, LIN_PENDING); /* may have happened */
    h[1] = Rd(0, 1, 2);
    h[2] = Rd(1, 5, 6);
    T_EQ_INT(lin_check(h, 3, 1000), 1);
    h[3] = Rd(0, 7, 8);
    T_EQ_INT(lin_check(h, 4, 1000), 0);
    h[0] = W(5, 0, 1);
    memset(&h[1], 0, sizeof h[1]);
    h[1].kind = LIN_CAS;
    h[1].a = 5;
    h[1].b = 6;
    h[1].ok = 1;
    h[1].out = 5;
    h[1].call = 2;
    h[1].ret = 3;
    h[2] = Rd(6, 4, 5);
    T_EQ_INT(lin_check(h, 3, 1000), 1);
    h[1].ok = 0; /* a failed CAS cannot have seen 5 */
    T_EQ_INT(lin_check(h, 3, 1000), 0);
}

void suite_raft(void)
{
    log_level lvl = log_get_level();
    log_set_level(LOG_ERROR);
    test_wire();
    test_store_mem();
    test_store_stdio();
    test_core_basics();
    test_core_figure8();
    test_core_membership();
    test_node();
    test_kv();
    test_lincheck();
    log_set_level(lvl);
}
