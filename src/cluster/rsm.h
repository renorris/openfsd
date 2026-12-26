/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The replicated store's state machine: every durable write of a cluster
 * group, applied in log order to each full member's own SQLite database.
 *
 * A write is an operation record: an op code and every argument the SQLite
 * backend's write op takes, with each value that varies (the clock, random
 * epochs, keys) already computed by the proposer. Applying a record calls
 * that backend op on the local database, so every member that applies the
 * same records in the same order holds the same rows (store/store.h states
 * the determinism rule the backend keeps). The result (status, assigned
 * IDs, the stored row) goes back to the proposer.
 *
 * The state machine also holds the group's own replicated metadata:
 *   - the member directory (id, role, address, Noise public key);
 *   - the token-signing keys (newest first, at most RSM_MAX_KEYS);
 *   - the results of recent writes per proposing node, so a write that is
 *     retried after a leader change is applied once (exactly-once within
 *     the last RSM_DEDUP writes of each proposer).
 *
 * The local database is rebuilt at every start: rsm_open starts from an
 * empty file, and raft_node restores the latest snapshot and replays the
 * log. A snapshot is the metadata plus an image of the database
 * (db_image); see docs/clustering.md for the formats.
 *
 * Threads: apply/save/restore run on the group thread. rsm_local's store
 * may be read from any thread (SQLite is locked internally); the metadata
 * queries copy under a mutex.
 */
#ifndef OPENFSD_CLUSTER_RSM_H
#define OPENFSD_CLUSTER_RSM_H

#include <stddef.h>
#include <stdint.h>

#include "cluster/raft_node.h"
#include "core/buf.h"
#include "store/store.h"

#define RSM_VERSION 1u
#define RSM_MAX_MEMBERS 32u
#define RSM_MAX_KEYS 3u
#define RSM_ADDR_MAX 128u
#define RSM_DEDUP 128u        /* remembered results per proposer */
#define RSM_MAX_ORIGINS 64u   /* proposers remembered */
#define RSM_HDR 18u           /* version, op, origin, seq */
#define RSM_MAX_RESULT 4096u

/* Operation codes. Store writes mirror store/backend.h. */
enum {
    RSM_USER_INSERT = 1,
    RSM_USER_UPDATE,
    RSM_USER_DELETE,
    RSM_CONFIG_SET,
    RSM_SESSION_CREATE,
    RSM_SESSION_DELETE,
    RSM_SESSION_DELETE_CID,
    RSM_SESSION_DELETE_CID_EXCEPT,
    RSM_SESSION_PURGE,
    RSM_TOKEN_CREATE,
    RSM_TOKEN_FIND, /* a write: stamps last_used_at */
    RSM_TOKEN_DELETE,
    RSM_TOKEN_DELETE_CID,
    RSM_TOKEN_PURGE,
    RSM_FP_PUT,             /* flight plans by (cid, callsign) since schema 6 */
    RSM_FP_DELETE,          /* by session: plans are no longer kept by session; applied as nothing */
    RSM_FP_PURGE,           /* by active_at since schema 6 */
    RSM_SECTOR_CLAIM,
    RSM_SECTOR_RELEASE,
    RSM_BOOKING_CREATE,
    RSM_BOOKING_DELETE,
    RSM_BAN_ADD,
    RSM_BAN_LIFT,
    RSM_AUDIT_APPEND,
    RSM_LOAD,
    RSM_BLOCK_SET,          /* appended: existing logs keep their codes */
    RSM_FP_TOUCH,           /* i64 cid, str callsign, i64 session, i64 now */
    RSM_FP_DEL,             /* i64 cid, str callsign */
    RSM_LANGUAGE_SET,       /* i64 cid, str tag; from level 2 */
    RSM_OP_STORE_MAX = RSM_LANGUAGE_SET,
    /* group metadata */
    RSM_MEMBER_SET = 64, /* u32 n, then n x (u64 id, u8 role, str addr, 32 bytes key) */
    RSM_MEMBER_DEL,      /* u64 id */
    RSM_KEY_ADD,         /* i64 created (unix s), 32 bytes key: id = newest + 1 */
    RSM_MEMBER_REPLACE,  /* u64 dead, u64 spare: the spare takes the dead member's vote (a witness's
                            becomes a full vote); a dead voter becomes a spare, a dead witness leaves */
    RSM_NOP,             /* nothing (tests, barriers through the log) */
    RSM_LEVEL_SET        /* u32 level: the group's compatibility level rises (core/compat.h); members
                            migrate their schema to the level's. Proposed by the leader only. */
};

/* Roles in the directory. A spare is a learner the leader promotes when a
 * voter has been dead too long; a witness votes and runs no state machine. */
enum { RSM_ROLE_VOTER = 1, RSM_ROLE_WITNESS = 2, RSM_ROLE_SPARE = 3 };

typedef struct {
    uint64_t id;
    uint8_t role;
    char addr[RSM_ADDR_MAX]; /* host:port of its cluster listener */
    uint8_t pub[32];
} rsm_member;

typedef struct {
    uint32_t id;
    long long created; /* unix seconds */
    uint8_t key[32];
} rsm_key;

typedef struct {
    /* A config row changed (key), or everything may have (key NULL, after
     * a snapshot was restored). Group thread. */
    void (*on_config)(void *ctx, const char *key);
    void *ctx;
} rsm_hooks;

typedef struct rsm rsm;

/* Open the local database at path (":memory:" works), discarding what the
 * file held. NULL on failure (logged). hooks may be NULL. */
rsm *rsm_open(const char *path, const rsm_hooks *hooks);
void rsm_close(rsm *m);

/* raft_sm for raft_node_open; its ctx is the rsm. */
extern const raft_sm rsm_sm;

/* This member's compatibility levels (core/compat.h; tests run members of
 * other levels). Before the first apply. */
void rsm_set_compat(rsm *m, int compat, int compat_min);
/* The group's compatibility level: 1 until the log or a snapshot says more. */
int rsm_level(rsm *m);
/* The level that may propose op (a store or meta op code); 0 for an op this
 * binary does not know. A write is proposed only at that level or above. */
int rsm_op_level(int op);
/* 1 once this member met a record or snapshot it cannot apply (a newer
 * release's, or a level outside its range): it applies nothing more and
 * the group stops the node. why[] says what to do. */
int rsm_halted(rsm *m, char *why, size_t cap);

/* The local SQLite store: reads only (writes go through the log). */
store *rsm_local(rsm *m);
uint64_t rsm_applied(rsm *m);
/* Running digest over every applied record and its result: two members at
 * the same applied index have the same digest unless they diverged. */
uint64_t rsm_chain(rsm *m);
/* Incremented whenever the directory or the keys change. */
uint64_t rsm_meta_version(rsm *m);
size_t rsm_members(rsm *m, rsm_member *out, size_t cap);
/* Newest first. */
size_t rsm_keys(rsm *m, rsm_key *out, size_t cap);
/* All keys, newest first, into the order in which servers use them: the first
 * one signs. That is the newest that every server has had time to hear of
 * (RSM_KEY_SETTLE_S), the oldest while there is none. */
#define RSM_KEY_SETTLE_S 60
void rsm_keys_order(rsm_key *k, size_t n, long long now_s);
/* Snapshot counters (saved, restored). */
void rsm_snap_counts(rsm *m, uint64_t *saved, uint64_t *restored);

/* Seed a new group's state (openfsd cluster seed): copy every table of
 * store_tables[] from `source` (a SQLite file or, in a PG=1 build, a
 * PostgreSQL URL of this release) into m's empty database, check the copy
 * row for row, and set the member directory to dir (no token keys: the
 * group's leader creates one) and the applied index to `index`. The source
 * is never written: a SQLite source is copied to `work` (removed again)
 * and an older schema migrated there; a newer schema, a database of an
 * earlier release or one without openfsd data is refused. A PostgreSQL
 * source with an older schema is migrated in place. rows (may be NULL)
 * gets each table's row count in store_tables order. Then rsm_sm.save
 * gives the group's first snapshot. Only on a fresh rsm (nothing applied).
 * 0 or -1 (logged). */
int rsm_seed(rsm *m, const char *source, const char *work, const rsm_member *dir, size_t nd, uint64_t index,
             long long *rows);

/* ---- operation records ---- */

/* Start a record: header with origin and seq 0 (the group fills them in
 * with rsm_op_set_id before proposing). */
void rsm_op_begin(buf *b, int op);
void rsm_op_set_id(buf *b, uint64_t origin, uint64_t seq);
int rsm_op_code(const unsigned char *p, size_t n);
void rsm_put_u8(buf *b, unsigned v);
void rsm_put_u32(buf *b, uint32_t v);
void rsm_put_u64(buf *b, uint64_t v);
void rsm_put_i64(buf *b, long long v);
void rsm_put_str(buf *b, const char *s);
void rsm_put_bytes(buf *b, const void *p, size_t n); /* u32 length + bytes */
void rsm_put_raw(buf *b, const void *p, size_t n);   /* fixed size, no length */

/* Reading records and results: bounds-checked, sticky error. */
typedef struct {
    const unsigned char *p;
    size_t n, off;
    int err;
} rsm_rd;

void rsm_rd_init(rsm_rd *r, const void *p, size_t n);
unsigned rsm_get_u8(rsm_rd *r);
uint32_t rsm_get_u32(rsm_rd *r);
uint64_t rsm_get_u64(rsm_rd *r);
long long rsm_get_i64(rsm_rd *r);
/* Copies into out[cap] (NUL-terminated); a longer string is an error. */
void rsm_get_str(rsm_rd *r, char *out, size_t cap);
/* Points into the input. */
const unsigned char *rsm_get_bytes(rsm_rd *r, size_t *len);
void rsm_get_raw(rsm_rd *r, void *out, size_t n);

/* Results start with the backend's return code (i64); rsm_result_rc reads
 * it and leaves the reader at the payload. A malformed result is -1. */
int rsm_result_rc(rsm_rd *r, const void *p, size_t n);

/* Encoders for the store write ops (shared by the replicated backend and
 * the simulation). Each appends a complete record without its id. */
void rsm_enc_user(buf *b, int op, const store_user *u);
void rsm_enc_sector_claim(buf *b, const store_sector *c, long long now);
void rsm_enc_sector_release(buf *b, const char *name, long long session);
void rsm_enc_config_set(buf *b, const char *key, const char *value);
void rsm_enc_audit(buf *b, const store_audit *a);
void rsm_enc_members(buf *b, const rsm_member *m, size_t n);
/* Decoders for results with a row. */
void rsm_dec_sector(rsm_rd *r, store_sector *out);
void rsm_dec_token(rsm_rd *r, store_token *out);
void rsm_dec_fp(rsm_rd *r, store_flightplan *out);

#endif
