/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A Raft node: the pure core (raft.h) driven against durable storage
 * (raft_store.h) and a replicated state machine.
 *
 * The node runs the ready loop after every input: stage snapshot chunks,
 * persist entries and hard state, fsync, then send, apply committed entries
 * in log order, serve reads, and take snapshots to keep the log short. It
 * owns no thread and no socket: the caller passes time, received bytes and
 * requests in, and gets bytes to send and completions out through callbacks.
 *
 * Replicated state machine contract: committed entries are opaque bytes
 * applied in log order with their index; save/restore turn the whole state
 * into bytes and back (the SQLite backend will implement these with the
 * online backup API). A node without a state machine (sm == NULL) is a
 * witness: it votes and keeps the log, but serves no clients.
 */
#ifndef OPENFSD_CLUSTER_RAFT_NODE_H
#define OPENFSD_CLUSTER_RAFT_NODE_H

#include <stddef.h>
#include <stdint.h>

#include "cluster/raft.h"
#include "cluster/raft_store.h"
#include "core/buf.h"

typedef struct {
    /* Apply one committed entry; called for every entry in order (NOOP and
     * CONF too, so the state machine may track its applied index). For a
     * NORMAL entry it may write a result for the proposer into `result`. */
    void (*apply)(void *ctx, const raft_entry *e, buf *result);
    /* Serialize the whole state (as of the last applied entry). 0 ok. */
    int (*save)(void *ctx, buf *out);
    /* Replace the whole state with a snapshot. 0 ok. */
    int (*restore)(void *ctx, const unsigned char *p, size_t n);
} raft_sm;

/* Places where a test may crash the node (raft_node_io.crash_point). */
enum {
    RAFT_CRASH_BEFORE_SYNC = 1, /* records written, not synced */
    RAFT_CRASH_AFTER_SYNC = 2,  /* synced, nothing sent yet */
    RAFT_CRASH_AFTER_SEND = 3   /* sent, not applied */
};

typedef struct {
    void *ctx;
    void (*send)(void *ctx, raft_id to, const unsigned char *p, size_t n);
    /* A proposal finished: RAFT_OK (committed and applied; result bytes from
     * the state machine), RAFT_ELOST (never commits) or RAFT_EUNKNOWN. */
    void (*proposal_done)(void *ctx, uint64_t cookie, int status, const unsigned char *res,
                          size_t n);
    /* A read may now be served from the local state machine (RAFT_OK), or
     * failed. */
    void (*read_done)(void *ctx, uint64_t cookie, int status);
    /* Optional test hook: nonzero crashes the node at that point. */
    int (*crash_point)(void *ctx, int where);
} raft_node_io;

typedef struct {
    raft_options raft;
    uint64_t snapshot_every;  /* applied entries between snapshots. default 1024 */
    uint32_t chunk_bytes;     /* snapshot chunk size. default 256 KiB */
    size_t max_snapshot;      /* largest snapshot accepted. default 256 MiB */
    uint64_t request_ms;      /* pending proposals and reads expire. default 10 election timeouts */
} raft_node_options;

typedef struct raft_node raft_node;

void raft_node_options_default(raft_node_options *o, raft_id id, uint64_t seed);

/* Open storage at `prefix` and start. `sm` NULL makes a witness. If storage
 * is empty, `bootstrap` (may be NULL) seeds the initial configuration. */
int raft_node_open(raft_node **out, const raft_node_options *o, const rfs_ops *fs, void *fsc,
                   const char *prefix, const raft_sm *sm, void *sm_ctx, const raft_node_io *io,
                   const raft_conf *bootstrap, uint64_t now_ms);
void raft_node_close(raft_node *n);

/* Every input carries the current time of the caller's monotonic clock:
 * timers fire and lease checks are made against it. */
int raft_node_tick(raft_node *n, uint64_t now_ms);
int raft_node_receive(raft_node *n, const unsigned char *p, size_t len, uint64_t now_ms);
int raft_node_propose(raft_node *n, const void *data, size_t len, uint64_t cookie, uint64_t now_ms);
int raft_node_read(raft_node *n, uint64_t cookie, int lease_ok, uint64_t now_ms);
int raft_node_conf(raft_node *n, int op, raft_id id, uint64_t now_ms);
int raft_node_transfer(raft_node *n, raft_id to, uint64_t now_ms);

/* 1 if a crash_point fired (the node must be closed and reopened). */
int raft_node_crashed(const raft_node *n);
/* 1 if storage failed (the node stopped). */
int raft_node_failed(const raft_node *n);
const raft *raft_node_core(const raft_node *n);

#endif
