/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A cluster group: one node of a Raft group that replicates the store and
 * the group's authority (leadership with a fencing term, sector ownership,
 * the token-signing keys, membership), talking to the other members over
 * the v2 transport (Noise IK with keys pinned by the operator).
 *
 * The group runs on a thread of its own with its own event loop: the Raft
 * node (raft_node.h), the replicated state machine (rsm.h) and one
 * transport endpoint on a UDP socket. Every function here may be called
 * from any thread. The ones that wait (writes, linearizable reads, the
 * sector calls) block until the write committed on a majority and applied
 * locally, or until a timeout; call them from worker threads, never from an
 * event loop that serves clients.
 *
 * Writes from a follower are forwarded to the leader; a write whose
 * outcome is unknown after a leader change is retried, and the state
 * machine applies it once (each proposer's recent results are
 * remembered). Without a majority the group is read-only: writes and
 * linearizable reads return GROUP_EUNAVAILABLE (at once when no leader is
 * known, else after the timeout), local reads keep working.
 *
 * See docs/clustering.md ("Operating a group").
 */
#ifndef OPENFSD_CLUSTER_GROUP_H
#define OPENFSD_CLUSTER_GROUP_H

#include <stddef.h>
#include <stdint.h>

#include "cluster/cnet.h"
#include "cluster/rsm.h"
#include "core/buf.h"
#include "core/text.h"
#include "crypto/noise.h"
#include "store/store.h"
#include "text/server.h"

/* Return codes beyond the store's (0, STORE_NOT_FOUND, STORE_CONFLICT, -1). */
#define GROUP_ENOTLEADER (-2)  /* admin operation on a follower: ask the leader */
#define GROUP_EUNAVAILABLE (-3) /* no majority reachable (read-only), or timed out */
#define GROUP_EBUSY (-4)        /* a membership change is in progress */

#define GROUP_MAX_PEERS 32u
/* In English, for the log and for store_unavailable; a person gets
 * TL(their language, server_cluster_read_only). */
#define GROUP_READONLY_TEXT TE(server_cluster_read_only)

typedef struct {
    const char *cluster_id;      /* any text up to 64 bytes; members of other groups are refused */
    uint64_t node_id;            /* this node; must appear in peers */
    const char *dir;             /* data directory: raft.log, raft.snap, store.db */
    noise_keypair key;           /* this node's static key (its public key is in everyone's peers) */
    const char *listen;          /* "ip:port" for the cluster transport (default: own peers entry) */
    const cnet_peer *peers;      /* the operator's peer list, this node included */
    size_t n_peers;
    int bootstrap;               /* empty storage: found the group with the peers as its configuration
                                    (0: wait to be added by `openfsd cluster add`) */
    uint32_t heartbeat_ms;       /* default 250 */
    uint32_t election_ms;        /* default 1000 (timeouts random in [E, 2E)) */
    uint64_t spare_after_ms;     /* promote a spare once a voter has been dead this long; default 5 min,
                                    UINT64_MAX never */
    uint32_t write_timeout_ms;   /* default 8000 */
    uint32_t read_timeout_ms;    /* default 5000 */
    uint64_t snapshot_every;     /* applied entries between snapshots; default 1024 */
    int compat, compat_min;      /* this node's compatibility levels (core/compat.h); 0 = this binary's.
                                    Tests run members of other levels. */
    uint64_t level_after_ms;     /* the leader raises the group's level once every member has supported
                                    the next one this long; default 10 min */
    const uint8_t (*admin_keys)[32]; /* extra keys allowed to run admin commands */
    size_t n_admin_keys;
    /* A replicated config row changed (key; NULL = anything may have).
     * Runs on the group thread: keep it short (reload a cache). */
    void (*on_config)(void *ctx, const char *key);
    void *hook_ctx;
} group_config;

typedef struct group group;

void group_config_defaults(group_config *c);
/* Open storage, start the thread and the transport. NULL on failure (logged). */
group *group_start(const group_config *c);
/* Stop the thread and close everything (the stores too). */
void group_stop(group *g);

/* Seed a new group from an existing database (openfsd cluster seed), with
 * the node stopped: c->dir must hold no Raft log yet. Copies every table of
 * the source (rsm_seed: a SQLite file or a PostgreSQL URL of this release,
 * an older schema migrated, a newer one refused) and writes it as the
 * group's first snapshot, with c->node_id (a voter in c->peers) as its only
 * voter and every member of c->peers in the directory. Started, the node
 * leads alone, then adds the other members (started without bootstrap) as
 * learners, sends them the snapshot and promotes them. rows (may be NULL)
 * gets each table's row count (store_tables order), bytes the snapshot's
 * size. 0, or -1 (logged) with c->dir left as it was. */
int group_seed(const group_config *c, const char *source, long long *rows, uint64_t *bytes);

/* The replicated store (NULL on a witness): every write goes through the
 * log; authority reads (accounts by CID, bans, sectors) are linearizable,
 * display reads are served from the local copy. Owned by the group: do not
 * store_close it. store_unavailable() explains a -1 while read-only. */
store *group_store(group *g);
/* The local SQLite copy (backups, verification). NULL on a witness. */
store *group_local_store(group *g);

/* ---- state ---- */

typedef struct {
    uint64_t id;
    int role;                    /* CNET_ROLE_* from the directory (or config) */
    int kind;                    /* RAFT_VOTER/WITNESS/LEARNER in the configuration, -1 not a member */
    char addr[RSM_ADDR_MAX];
    int connected;               /* a transport connection is established (alive within 10 s) */
    int compat, compat_min;      /* levels its hello said (0: not heard from since this node started) */
    char version[CNET_VERSION_MAX + 1]; /* its release ("" not heard, or a release before it was sent) */
    uint64_t match;              /* leader only: highest index known replicated */
    long long last_ack_ms;       /* leader only: ms since it last answered (-1 never in this term) */
} group_member;

typedef struct {
    uint64_t id;
    int role;                    /* this node's role */
    int raft_role;               /* RAFT_FOLLOWER/PRECANDIDATE/CANDIDATE/LEADER */
    uint64_t term, leader, commit, applied, last_index, snap_index;
    uint64_t lease_term;         /* fencing term while this node leads with a valid lease, else 0 */
    int writable;                /* a leader is known (writes can commit) */
    int failed;                  /* storage failed, or the group moved past this binary (halted):
                                    the node stopped taking part */
    char halted[200];            /* why it stopped applying ("" if it did not): update this server */
    int level;                   /* the group's compatibility level (0 on a witness: it keeps no state) */
    int compat, compat_min;      /* this node's */
    int level_target;            /* leader only: the level every member supports (0 if one is unknown) */
    long long level_wait_ms;     /* leader only: ms until it raises the level to level_target (-1: not due) */
    long long leaderless_ms;     /* how long no leader has been known (0 if one is) */
    uint64_t elections, leader_changes, term_changes;
    uint64_t snapshots_saved, snapshots_restored, snapshot_chunks_sent;
    uint64_t writes_ok, writes_failed, writes_retried, forwards_served, reads_ok, reads_failed;
    size_t n_members;
    group_member members[GROUP_MAX_PEERS];
} group_status;

void group_status_get(group *g, group_status *st);
/* The leader's id (0 if unknown) and term. */
uint64_t group_leader(group *g, uint64_t *term);
/* Fencing term: the current term while this node is the leader holding a
 * valid lease, 0 otherwise. Whatever acts on behalf of the group (a core
 * deciding for its shard) checks it before acting. */
uint64_t group_lease_term(group *g);
int group_writable(group *g);
/* Readiness: 1 ready; 0 not, with the reason in why. */
int group_ready(group *g, char *why, size_t cap);
/* Prometheus text: elections, term, commit and apply lag, replication lag
 * per follower, snapshots. */
void group_metrics(group *g, buf *out);

/* ---- replicated operations ---- */

/* Propose an operation record (rsm.h; the id is filled in) and wait until it
 * committed and applied locally. result gets the state machine's result.
 * 0, GROUP_EUNAVAILABLE, or -1. */
int group_propose(group *g, const void *op, size_t n, buf *result);
/* Linearizable read barrier: on 0, the local store holds every write
 * acknowledged before the call. GROUP_EUNAVAILABLE without a majority. */
int group_barrier(group *g);
/* The group's compatibility level (core/compat.h) as this member has applied
 * it; 0 without a state machine. */
int group_level(group *g);

/* Sector ownership. The fencing token is the sector's `term` (raised on
 * every change of owner), so at most one owner holds any term; an owner
 * acts only while its lease runs and stops on seeing a higher term. A claim
 * succeeds if the sector is free, its lease ended, or `session` holds it
 * already (a renewal keeps the term). STORE_CONFLICT: *out is the owner. */
int group_sector_claim(group *g, const char *name, int cid, long long session, const char *callsign,
                       unsigned lease_s, store_sector *out);
/* Keep a sector for its owner for grace_s after the owner disconnected (the
 * claim's lease becomes now + grace_s, the term stays). STORE_NOT_FOUND if
 * session does not hold it. */
int group_sector_hold(group *g, const char *name, long long session, unsigned grace_s, store_sector *out);
int group_sector_release(group *g, const char *name, long long session);
/* Linearizable. */
int group_sector_get(group *g, const char *name, store_sector *out);

/* Token-signing keys (resume tokens, peering tickets): sign with out[0],
 * accept any. The leader creates the first key; every member holds the same
 * keys, so tokens stay valid across leader changes. A new key is accepted at
 * once and signs a minute later (rsm_keys_order). Local. */
size_t group_token_keys(group *g, rsm_key *out, size_t cap);
/* Add a new random key (the oldest beyond RSM_MAX_KEYS is dropped). */
int group_token_key_rotate(group *g);

/* ---- membership (any node; forwarded through the log) ---- */

/* Add a member (role CNET_ROLE_*): it is recorded in the directory, then
 * the leader adds it as a learner, and promotes it once it caught up unless
 * it is a spare. The new node starts with bootstrap 0. */
int group_member_add(group *g, const cnet_peer *p);
/* Remove a member (a node whose disk was lost rejoins under a new id). */
int group_member_remove(group *g, uint64_t id);
/* Hand leadership to `to` (this node must lead: GROUP_ENOTLEADER). */
int group_transfer(group *g, uint64_t to);

/* JSON object with the group's state (the `openfsd cluster status` output). */
void group_status_json(const group_status *st, buf *out);
/* The short form /readyz carries: {"node","role","leader","term","writable"}. */
void group_ready_json(group *g, buf *out);

#endif
