/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Raft consensus core: a pure, deterministic state machine.
 *
 * No I/O, no clock reads, no threads, no globals. The caller feeds it
 * received messages (raft_step), the passage of time (raft_tick, in
 * milliseconds of a monotonic clock it owns) and client requests
 * (raft_propose, raft_propose_conf, raft_read, raft_transfer). Randomness
 * (election timeouts) comes from a PRNG seeded by the caller, so a run is a
 * pure function of its inputs.
 *
 * Output is pulled in batches ("ready"), the classic Raft contract:
 *
 *     while (raft_has_ready(r)) {
 *         raft_ready rd;
 *         raft_ready_get(r, &rd);
 *         1. store the incoming snapshot chunk, install a finished snapshot
 *         2. append rd.entries (truncating the stored log at entries[0].index)
 *            and write rd.hs; fsync              <- the "persisted up to" point
 *         3. send rd.msgs (only now: votes and acks promise durable state)
 *         4. apply rd.committed in order; serve rd.reads once applied
 *         5. raft_advance(r, &rd)                <- acknowledges 2 and 4
 *     }
 *
 * Nothing but read-only queries may be called between raft_ready_get and
 * raft_advance; pointers in the ready stay valid until raft_advance.
 *
 * Features: leader election with randomized timeouts, PreVote, CheckQuorum,
 * log replication with flow control and fast backtracking, the
 * current-term commit rule, ReadIndex and lease reads, single-server
 * membership changes, non-voting learners and their promotion, witnesses,
 * leadership transfer, chunked InstallSnapshot and log compaction, and a
 * fencing term. See docs/clustering.md.
 */
#ifndef OPENFSD_CLUSTER_RAFT_H
#define OPENFSD_CLUSTER_RAFT_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"

typedef uint64_t raft_id; /* 0 means "nobody" */

/* Limits. Everything decoded from the network is checked against these. */
#define RAFT_MAX_MEMBERS 16u          /* voters + witnesses + learners in a configuration */
#define RAFT_MAX_ENTRY (4u << 20)     /* bytes of one entry's data */
#define RAFT_MAX_MSG_ENTRIES 4096u    /* entries in one append message */
#define RAFT_MAX_CHUNK (1u << 20)     /* bytes of one snapshot chunk */
#define RAFT_MAX_MSG (16u << 20)      /* encoded message */
#define RAFT_MAX_PENDING_READS 4096u  /* reads a leader waits on at once */
#define RAFT_MAX_INFLIGHT 256u        /* append messages in flight per follower */
#define RAFT_WIRE_VERSION 1u

/* Return codes. */
enum {
    RAFT_OK = 0,
    RAFT_ENOTLEADER = -1, /* not the leader (or a witness, which never serves clients) */
    RAFT_EBUSY = -2,      /* transfer or configuration change in progress, too many reads */
    RAFT_EINVAL = -3,     /* bad argument or message */
    RAFT_ETOOBIG = -4,
    RAFT_ENOMEM = -5,
    RAFT_ENOTREADY = -6,  /* leader has not committed in its term yet, learner not caught up */
    RAFT_ECORRUPT = -7,   /* storage contents are inconsistent */
    RAFT_ELOST = -8,      /* (node layer) the proposal was overwritten: it never commits */
    RAFT_EUNKNOWN = -9,   /* (node layer) the outcome is unknown (timeout, snapshot skipped it) */
    RAFT_EIO = -10        /* (node layer) storage failed: the node stopped */
};

/* Member kinds. A witness is a voter that runs no state machine. */
enum { RAFT_LEARNER = 0, RAFT_VOTER = 1, RAFT_WITNESS = 2 };

typedef struct {
    raft_id id;
    uint8_t kind;
} raft_member;

typedef struct {
    uint32_t n;
    raft_member m[RAFT_MAX_MEMBERS];
} raft_conf;

/* Entry types. NOOP is the empty entry each new leader appends. */
enum { RAFT_ENTRY_NORMAL = 0, RAFT_ENTRY_CONF = 1, RAFT_ENTRY_NOOP = 2 };

typedef struct {
    uint64_t term;
    uint64_t index;
    const unsigned char *data;
    uint32_t len;
    uint8_t type;
} raft_entry;

typedef struct {
    uint64_t term;
    raft_id vote;
    uint64_t commit;
} raft_hard_state;

typedef struct {
    uint64_t index; /* last index the snapshot covers (0: none) */
    uint64_t term;  /* term of that entry */
    raft_conf conf; /* configuration as of that entry */
} raft_snap_meta;

/* Message types. */
enum {
    RAFT_MSG_APPEND = 1,
    RAFT_MSG_APPEND_RESP,
    RAFT_MSG_VOTE,
    RAFT_MSG_VOTE_RESP,
    RAFT_MSG_PREVOTE,
    RAFT_MSG_PREVOTE_RESP,
    RAFT_MSG_HEARTBEAT,
    RAFT_MSG_HEARTBEAT_RESP,
    RAFT_MSG_SNAPSHOT,
    RAFT_MSG_SNAPSHOT_RESP,
    RAFT_MSG_TIMEOUT_NOW,
    RAFT_MSG_READ_INDEX,
    RAFT_MSG_READ_INDEX_RESP,
    RAFT_MSG_TYPE_MAX = RAFT_MSG_READ_INDEX_RESP
};

/* Message flags. */
#define RAFT_F_REJECT 0x01u   /* response: refused */
#define RAFT_F_TRANSFER 0x02u /* vote: campaign started by a leadership transfer */
#define RAFT_F_LAST 0x04u     /* snapshot: this chunk ends the snapshot */
#define RAFT_F_DONE 0x08u     /* snapshot response: installed (or not needed) */
#define RAFT_F_LEASE 0x10u    /* read index: a lease read is acceptable */
#define RAFT_F_ALL 0x1fu

/* One message. Field use by type is documented in docs/clustering.md. */
typedef struct {
    uint8_t type;
    uint8_t flags;
    raft_id from, to;
    uint64_t term;
    uint64_t index;      /* append: prev index; vote: last index; responses: matched/rejected index */
    uint64_t log_term;   /* append: prev term; vote: last term */
    uint64_t commit;
    uint64_t hint_index; /* append reject: first index of the conflicting term (or last+1) */
    uint64_t hint_term;  /* append reject: the conflicting term (0: log too short) */
    uint64_t ctx;        /* heartbeat round, read request id */
    uint64_t ts;         /* leader clock at send, echoed in responses (lease) */
    uint64_t floor;      /* leader: every full voter holds the log up to here (witness compaction) */
    uint32_t n_entries;
    const raft_entry *entries;
    /* snapshot and snapshot response */
    raft_snap_meta snap;
    uint64_t offset;     /* chunk offset; in responses, the next offset wanted */
    uint64_t total;      /* snapshot size in bytes */
    uint32_t chunk_len;
    const unsigned char *chunk;
} raft_msg;

/* A read the caller may serve once its state machine has applied `index`. */
typedef struct {
    uint64_t ctx;
    uint64_t index;
    int status; /* RAFT_OK or an error: the read failed and must be retried */
} raft_read_state;

/* Roles. */
enum { RAFT_FOLLOWER = 0, RAFT_PRECANDIDATE, RAFT_CANDIDATE, RAFT_LEADER };

typedef struct {
    /* 1: persist hs. */
    int hs_changed;
    raft_hard_state hs;

    /* Append to the stored log; the store drops any entries at or after
     * entries[0].index first. */
    const raft_entry *entries;
    size_t n_entries;

    /* A received snapshot chunk to stage (offset 0 starts a new snapshot). */
    int has_chunk;
    raft_snap_meta chunk_meta;
    uint64_t chunk_offset;
    const unsigned char *chunk;
    uint32_t chunk_len;

    /* The staged snapshot is complete: persist it as the node's snapshot
     * (compacting the stored log the way the core did: keep entries after
     * snap.index only if the entry at snap.index has snap.term) and restore
     * the state machine from it. Done before entries and committed. */
    int snap_install;
    raft_snap_meta snap;

    const raft_msg *msgs;
    size_t n_msgs;

    /* Apply in order (all types; NOOP and CONF are for bookkeeping). */
    const raft_entry *committed;
    size_t n_committed;

    const raft_read_state *reads;
    size_t n_reads;
} raft_ready;

typedef struct {
    raft_id id;
    uint32_t heartbeat_ms;   /* default 250 */
    uint32_t election_ms;    /* base election timeout E; timeouts are random in [E, 2E). default 1000 */
    uint32_t drift_pct;      /* max deviation of any node's clock rate from real time, percent. default 5 */
    uint32_t max_inflight;   /* append messages in flight per follower (<= 256). default 64 */
    uint32_t max_msg_bytes;  /* entry bytes per append message. default 1 MiB */
    uint32_t max_apply_bytes;/* committed bytes per ready. default 4 MiB */
    uint64_t seed;           /* PRNG seed: different per node and per process start (CSPRNG) */
    int stateless;           /* 1: this node runs no state machine (a witness host): it never
                                sends snapshots or takes writes, and hands leadership over */
} raft_options;

/* State loaded from storage at start. */
typedef struct {
    raft_hard_state hs;
    raft_snap_meta snap;
    const raft_entry *entries; /* consecutive, starting at snap.index + 1 */
    size_t n_entries;
} raft_init_state;

typedef struct {
    int role;
    raft_id id, leader;
    uint64_t term;
    raft_id vote;
    uint64_t commit, applied, stable;
    uint64_t first_index, last_index, last_term;
    uint64_t snap_index, snap_term;
    raft_conf conf;      /* latest configuration in the log (in use) */
    uint64_t conf_index;
    int self_kind;       /* RAFT_VOTER/WITNESS/LEARNER, or -1 if not a member */
    raft_id transferee;
} raft_status;

/* Progress the leader keeps for one peer. */
enum { RAFT_PR_PROBE = 0, RAFT_PR_REPLICATE, RAFT_PR_SNAPSHOT };

typedef struct {
    uint64_t match, next;
    int state;
    uint64_t last_ack_ms; /* leader clock when it last heard from the peer (this term) */
} raft_peer_info;

/* Membership operations, one server at a time. */
enum {
    RAFT_CONF_ADD_LEARNER = 1, /* new member, receives the log, no vote */
    RAFT_CONF_PROMOTE,         /* learner -> voter (must be caught up) */
    RAFT_CONF_PROMOTE_WITNESS, /* learner -> witness (must be caught up) */
    RAFT_CONF_DEMOTE,          /* voter or witness -> learner */
    RAFT_CONF_REMOVE           /* any member -> gone */
};

typedef struct raft raft;

void raft_options_default(raft_options *o, raft_id id, uint64_t seed);

/* Create a node from stored state. If storage was empty and `bootstrap` is
 * non-NULL, the node writes the initial configuration as entry 1 (term 1);
 * every founding member must use the same configuration. A node joining an
 * existing group starts empty with bootstrap NULL and waits to be added as a
 * learner. Returns NULL on bad input or out of memory. */
raft *raft_new(const raft_options *o, const raft_init_state *st, const raft_conf *bootstrap,
               uint64_t now_ms);
void raft_free(raft *r);

/* Inputs. All return RAFT_OK or an error code. raft_tick advances the
 * node's clock and fires timers; the other inputs use the time of the last
 * raft_tick, so call it with the current time before them (lease reads
 * depend on it). */
int raft_tick(raft *r, uint64_t now_ms);
int raft_step(raft *r, const raft_msg *m);
/* Leader only. *index and *term identify the entry: it committed iff the
 * entry applied at *index has *term. */
int raft_propose(raft *r, const void *data, size_t n, uint64_t *index, uint64_t *term);
int raft_propose_conf(raft *r, int op, raft_id id, uint64_t *index, uint64_t *term);
/* Linearizable read: a read state with `ctx` comes out in a later ready.
 * lease_ok lets a leader holding a valid lease answer without a round of
 * heartbeats. Followers forward to the leader. */
int raft_read(raft *r, uint64_t ctx, int lease_ok);
int raft_transfer(raft *r, raft_id to);
/* The caller has durably saved a snapshot of its state machine at `index`
 * (<= applied): drop the log up to it. */
int raft_compact(raft *r, uint64_t index);

/* Output. */
int raft_has_ready(raft *r);
void raft_ready_get(raft *r, raft_ready *rd);
void raft_advance(raft *r, const raft_ready *rd);

/* Queries. */
void raft_status_get(const raft *r, raft_status *s);
int raft_peer(const raft *r, raft_id id, raft_peer_info *out);
/* Entry at index if it is in the in-memory log, else NULL. */
const raft_entry *raft_entry_at(const raft *r, uint64_t index);
/* Current snapshot (index 0: none). */
const raft_snap_meta *raft_snapshot(const raft *r);
/* Fencing term: the current term while this node is leader, has committed
 * in its term and holds a valid lease at now_ms; 0 otherwise. Anything
 * granted under a lease (reads, sector claims) carries this term; a node
 * without it must not act. */
uint64_t raft_lease_term(const raft *r, uint64_t now_ms);
/* Leader clock time the lease runs until (0 if none). */
uint64_t raft_lease_until(const raft *r);
/* Witness compaction floor: the highest index every full voter is known to
 * hold (as reported by the leader), capped at applied. */
uint64_t raft_witness_floor(const raft *r);

/* Wire format (raft_wire.c): pure, bounded, versioned. Decoded entries and
 * chunks point into `p`. */
int raft_msg_encode(const raft_msg *m, buf *out);
int raft_msg_decode(const unsigned char *p, size_t n, raft_msg *m, raft_entry *ents,
                    size_t ents_cap);
int raft_conf_encode(const raft_conf *c, buf *out);
int raft_conf_decode(const unsigned char *p, size_t n, raft_conf *c);
int raft_conf_valid(const raft_conf *c);
/* Index of id in c, or -1. */
int raft_conf_find(const raft_conf *c, raft_id id);
const char *raft_strerror(int rc);

#endif
