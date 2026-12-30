/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The storage interface: everything openfsd keeps on disk.
 *
 * Accounts, credentials (web sessions, API tokens), settings (including the
 * JWT secret), flight plans, sector ownership and bookings, bans and the
 * audit log. No real-time traffic touches it: positions, FSD sessions and
 * subscriptions live in memory.
 *
 * Backends:
 *   - SQLite (src/db/), the default: a file path, or ":memory:".
 *   - Replicated SQLite (src/cluster/rstore.c): a cluster group's store,
 *     from group_store() (cluster/group.h), not from a spec.
 *   - PostgreSQL wire protocol (src/store/pg.c, built with `make PG=1`):
 *     "postgres://..." or "postgresql://..." URLs, or "pg:" followed by a
 *     libpq key=value conninfo. Works with PostgreSQL and YugabyteDB.
 *
 * Threading: every function blocks on I/O. Call from worker jobs or at
 * startup, never from the event loop while it serves. All functions are
 * thread-safe except store_begin/commit/rollback (see there).
 *
 * Return values: 0 = ok, STORE_NOT_FOUND, STORE_CONFLICT (a unique key or a
 * rule such as an overlapping booking), or -1 = error (logged).
 *
 * Determinism rule (for a later Raft-replicated SQLite backend, which turns
 * each write into row changes and applies them on every voter):
 *   - Backend write operations are deterministic functions of their
 *     arguments and the current rows. They never read the clock or the
 *     CSPRNG, in C or in SQL (no CURRENT_TIMESTAMP, now(), random(),
 *     gen_random_uuid() and the like in a write).
 *   - Times, random values and anything else that varies are computed by
 *     the caller (or by this front end, store.c, for the account functions
 *     that historically stamped their own times) and passed in.
 *   - IDs a backend assigns (CIDs, token, flight plan, booking, ban and
 *     audit IDs) are the next value after the highest ever used for that
 *     table, never reused, so replaying the same writes in the same order
 *     yields the same IDs.
 */
#ifndef OPENFSD_STORE_STORE_H
#define OPENFSD_STORE_STORE_H

#include <stddef.h>

#define STORE_NOT_FOUND 1
#define STORE_CONFLICT 2
#define STORE_TOO_OLD 3 /* store_language_set only */

#define STORE_NAME_MAX 64
#define STORE_EMAIL_MAX 128
#define STORE_HASH_MAX 64
#define STORE_CALLSIGN_MAX 16
#define STORE_PLAN_MAX 1024
#define STORE_SECTOR_MAX 32
#define STORE_BAN_KIND_MAX 8
#define STORE_BAN_TARGET_MAX 64
#define STORE_REASON_MAX 256
#define STORE_ACTION_MAX 32
#define STORE_TARGET_MAX 64
#define STORE_DETAIL_MAX 512
#define STORE_LANGUAGE_MAX 36 /* a language tag (RFC 5646) of at most 35 characters */

typedef struct store store;

/* ---- opening ---- */

typedef struct {
    const char *spec;      /* SQLite path, or a PostgreSQL URL / "pg:" conninfo */
    int readonly;          /* no schema changes, no writes (openfsd migrate's source) */
    int pool;              /* PostgreSQL: most connections held open (0 = 8) */
    const char *pg_schema; /* PostgreSQL: use this schema, created if missing (NULL = the default) */
    int schema;            /* SQLite: migrate only up to this schema version (0 = this binary's newest);
                              a group's replica stays at the schema of the group's level */
} store_options;

/* Open (creating if needed) and bring the schema up to date. NULL on
 * failure (logged). A PostgreSQL spec in a build without PG=1 fails with a
 * message saying so. */
store *store_open(const char *spec);
store *store_open_ex(const store_options *o);
void store_close(store *s);
/* "sqlite" or "postgres". */
const char *store_backend(const store *s);
/* 1 if spec names a PostgreSQL database rather than a SQLite file. */
int store_spec_is_pg(const char *spec);
/* 1 if this binary was built with the PostgreSQL backend. */
int store_have_pg(void);

/* A trivial query, for the readiness probe: its time is the store's
 * latency as callers see it. 0 if the store answered. */
int store_ping(store *s);
/* Why writes (and authority reads) fail right now, or NULL if they do not:
 * a replicated store without a majority is read-only. A caller that got -1
 * shows this text instead of a generic error. */
const char *store_unavailable(store *s);

/* Handing the store over to another server (src/handoff/). prepare: before
 * other threads use s, by whoever means to freeze it later (0 ok). freeze:
 * writes wait from now on, and none is under way when it returns; reads go
 * on. 0, or -1 (not prepared, or frozen already). Whoever froze it must soon
 * call one of the others, also when the program ends: thaw, and the writes go
 * on; moved_away, and they fail, those that waited too, for good.
 *
 * hold: this server is not the one that serves yet. Every write that begins
 * now fails at once, until unhold, and it cannot be frozen. 0, or -1 as for
 * freeze. */
int store_hold(store *s);
void store_unhold(store *s);
int store_freeze_prepare(store *s);
int store_freeze(store *s);
void store_thaw(store *s);
void store_moved_away(store *s);

/* An explicit transaction around several calls, for tools that own the
 * store (openfsd migrate). Single-threaded use only: while it is open, no
 * other thread may use the store. Not retried: on error, roll back. */
int store_begin(store *s);
int store_commit(store *s);
int store_rollback(store *s);

/* ---- accounts ---- */

typedef struct {
    int cid;
    char password_hash[STORE_HASH_MAX];
    char first_name[STORE_NAME_MAX];
    char last_name[STORE_NAME_MAX];
    char email[STORE_EMAIL_MAX];
    int network_rating;
    int pilot_rating;
    int token_epoch;     /* bump to invalidate every JWT issued for this user */
    long long created_at, updated_at;
} store_user;

int store_user_get(store *s, int cid, store_user *out);
/* Inserts; if u->cid == 0 a new CID is assigned and written back. If
 * u->token_epoch == 0 a random nonzero epoch is chosen and written back.
 * created_at and updated_at are set to now and written back. */
int store_user_create(store *s, store_user *u);
/* Inserts a user exactly as given: cid (required), timestamps and token
 * epoch. For migrating accounts. */
int store_user_import(store *s, const store_user *u);
/* Updates every column except cid and created_at; updated_at = now. */
int store_user_update(store *s, const store_user *u);
int store_user_delete(store *s, int cid); /* also its sessions, tokens and flight plans */
int store_user_count(store *s, int *out);
/* Search by CID prefix or name/email substring (empty query = all), ordered
 * by CID. Fills up to `cap` users; *total is the full match count. */
int store_user_list(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total);

/* ---- settings (key/value; main's key names) ---- */

int store_config_get(store *s, const char *key, char *out, size_t cap);
int store_config_set(store *s, const char *key, const char *value);
/* Call fn for every row, ordered by key. */
int store_config_each(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx);
/* Call fn for every row whose key starts with prefix (bytewise), ordered by
 * key; an index range, not a scan. */
int store_config_prefix(store *s, const char *prefix, void (*fn)(void *ctx, const char *key, const char *value),
                        void *ctx);

/* ---- web sessions (id and csrf are random; only the id's hash is stored) ---- */

int store_session_create(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                         long long expires_at);
int store_session_get(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                      long long *expires_at);
int store_session_delete(store *s, const unsigned char id_hash[32]);
int store_session_delete_cid(store *s, int cid);
/* Delete a user's sessions except `keep` (may be NULL). */
int store_session_delete_cid_except(store *s, int cid, const unsigned char keep[32]);
int store_session_purge(store *s, long long now); /* expired before now */
/* Keep a user's `keep` sessions that expire last and delete the others, at most
 * STORE_SESSION_TRIM in one call. Another server that signs the same user in
 * at the same time may leave one too many until the next call. */
#define STORE_SESSION_TRIM 32
int store_session_trim(store *s, int cid, int keep);

/* ---- API tokens (only the SHA-256 of the token is stored) ---- */

typedef struct {
    long long id;
    int cid;
    char name[STORE_NAME_MAX];
    long long created_at, expires_at, last_used_at; /* 0 = none */
} store_token;

/* created_at = now. expires_at 0 = never. */
int store_token_create(store *s, int cid, const char *name, const unsigned char hash[32], long long expires_at,
                       long long *id);
/* Finds an unexpired token by hash and stamps last_used_at = now. */
int store_token_find(store *s, const unsigned char hash[32], long long now, store_token *out);
int store_token_list(store *s, int cid, store_token *out, int cap, int *n); /* by id */
int store_token_delete(store *s, long long id, int cid);
int store_token_delete_cid(store *s, int cid);
int store_token_purge(store *s, long long now); /* expired (expires_at 0 = never) */
int store_token_count(store *s, int cid, int *out);

/* ---- flight plans, by account and label ---- */

/* A pilot's plan is kept under its account and label (the FSD callsign):
 * one current plan per (cid, callsign). The server attaches it to a session
 * of that account that goes online with that label within the relink
 * window, which counts from active_at. Callsigns are compared upper-cased
 * (the front end upper-cases them before any backend sees them). */
typedef struct {
    long long id;          /* assigned by the store */
    int cid;               /* the account it belongs to */
    long long session_id;  /* the session it was last attached to (0: prefiled, never attached) */
    char callsign[STORE_CALLSIGN_MAX]; /* the label: with cid, the key */
    int revision;          /* 1 when first filed; each later put adds 1 */
    char plan[STORE_PLAN_MAX]; /* the $FP fields after the recipient, as the client sent them */
    long long filed_at, updated_at;
    long long active_at;   /* last activity: filed, amended, attached, refreshed, or its session ended */
    long long changed_ms;  /* when its fields were last changed, in unix ms on the server that took the
                              change (the filing or amendment, not the write): orders the writes */
} store_flightplan;

/* File or amend the plan of (fp->cid, fp->callsign). A new plan gets an id,
 * revision 1 and filed_at = updated_at = active_at = now; an amendment keeps
 * id and filed_at, bumps the revision and sets session_id, plan, updated_at,
 * active_at and changed_ms. Writes are ordered by fp->changed_ms (0: now):
 * one older than the stored plan's is refused with STORE_CONFLICT, so a
 * change delivered late (queued on a server cut off from the store, or by a
 * copy of the session it has since left) never replaces a newer one; equal
 * times are the same change again and are taken. The stored row (written or
 * refused) is written back to *fp. */
int store_fp_put(store *s, store_flightplan *fp, long long now);
int store_fp_get(store *s, int cid, const char *callsign, store_flightplan *out);
/* The plan of (cid, callsign) if it was active at or after `since` (the
 * relink window's start); STORE_NOT_FOUND otherwise. A read only. */
int store_fp_find(store *s, int cid, const char *callsign, long long since, store_flightplan *out);
/* An account's plans, most recently active first. */
int store_fp_list_cid(store *s, int cid, int offset, store_flightplan *out, int cap, int *n);
/* Activity without a change: active_at = now, and session_id = session
 * unless it is 0 (attached to a session, still attached, its session
 * ended). STORE_NOT_FOUND if there is no such plan. */
int store_fp_touch(store *s, int cid, const char *callsign, long long session, long long now);
int store_fp_delete(store *s, int cid, const char *callsign);
int store_fp_purge(store *s, long long before); /* not active since `before` */

/* ---- sector ownership ---- */

typedef struct {
    char name[STORE_SECTOR_MAX];
    int owner_cid;         /* 0 = nobody */
    long long owner_session;
    char callsign[STORE_CALLSIGN_MAX];
    long long claimed_at;
    long long lease_until; /* the claim lapses at this time unless renewed */
    long long term;        /* +1 on every change of owner: a fencing token */
} store_sector;

/* Claim sector `c->name` for c->owner_cid/owner_session/callsign until
 * c->lease_until. Succeeds if the sector is free, its lease ended at or
 * before `now`, or this session already holds it (a renewal keeps the
 * term). On STORE_CONFLICT *out holds the current owner; on success, the
 * stored row. */
int store_sector_claim(store *s, const store_sector *c, long long now, store_sector *out);
/* Give up a sector held by `session`: STORE_NOT_FOUND if it does not. */
int store_sector_release(store *s, const char *name, long long session);
int store_sector_get(store *s, const char *name, store_sector *out);
int store_sector_list(store *s, store_sector *out, int cap, int *n); /* by name */

/* ---- bookings ---- */

typedef struct {
    long long id;
    int cid;
    char callsign[STORE_CALLSIGN_MAX]; /* the position booked */
    long long starts_at, ends_at;      /* [starts_at, ends_at) */
    long long created_at;
} store_booking;

/* id assigned and written back. STORE_CONFLICT if another booking for the
 * callsign overlaps; -1 if ends_at <= starts_at. */
int store_booking_create(store *s, store_booking *b);
/* cid 0 deletes anyone's booking (administrators). */
int store_booking_delete(store *s, long long id, int cid);
/* Bookings overlapping [from, to), by start time. */
int store_booking_list(store *s, long long from, long long to, store_booking *out, int cap, int *n);

/* ---- bans ---- */

typedef struct {
    long long id;
    char kind[STORE_BAN_KIND_MAX];       /* "cid" or "ip" */
    char target[STORE_BAN_TARGET_MAX];   /* the CID as text, or an address or prefix */
    char reason[STORE_REASON_MAX];
    int by_cid;                          /* who banned (0 = the system) */
    long long created_at, expires_at;    /* expires_at 0 = never */
} store_ban;

int store_ban_add(store *s, store_ban *b); /* id assigned and written back */
int store_ban_lift(store *s, long long id);
/* The ban on (kind, target) in force at `now` that ends last; STORE_NOT_FOUND
 * if none. */
int store_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out);
/* Newest first. */
int store_ban_list(store *s, int offset, store_ban *out, int cap, int *n, int *total);

/* ---- user blocks (peer to peer: no ticket between the two accounts) ---- */

/* cid blocks blocked_cid (on = 1, created_at = now; already blocked is not an
 * error) or lifts the block (on = 0; none is not an error). */
int store_block_set(store *s, int cid, int blocked_cid, int on, long long now);
/* The accounts cid blocked, by CID. */
int store_block_list(store *s, int cid, int *out, int cap, int *n);

/* ---- the language a person reads openfsd in ---- */

/* tag: letters, digits and hyphens, as in "de" or "pt-BR"; "" = none chosen.
 * It need not be one this server offers. STORE_NOT_FOUND: no such account.
 * STORE_TOO_OLD: a server of the group runs a release that cannot keep
 * languages (docs/upgrades.md); possible once all are updated. */
int store_language_set(store *s, int cid, const char *tag);
/* out = "" if none was chosen. */
int store_language_get(store *s, int cid, char *out, size_t cap);

/* ---- audit log (append-only) ---- */

typedef struct {
    long long id;
    long long at;
    int actor_cid;                    /* 0 = the system */
    char action[STORE_ACTION_MAX];    /* e.g. "user.delete" */
    char target[STORE_TARGET_MAX];
    char detail[STORE_DETAIL_MAX];
} store_audit;

int store_audit_append(store *s, store_audit *a); /* id assigned and written back */
/* Newest first, entries with id < before_id (0 = from the newest). */
int store_audit_list(store *s, long long before_id, store_audit *out, int cap, int *n);

/* ---- whole tables (openfsd migrate, verification, replication) ---- */

typedef enum { STORE_INT, STORE_TEXT, STORE_BLOB } store_type;

typedef struct {
    const char *name;
    store_type type;
    int nullable;
} store_column;

typedef struct {
    const char *name;
    const store_column *cols;
    size_t n_cols;
    const char *counter; /* name of the ID counter the first column feeds, or NULL */
} store_table;

/* One value of a row. Text is not NUL-terminated. */
typedef struct {
    int null;
    long long i;          /* STORE_INT */
    const char *p;        /* STORE_TEXT, STORE_BLOB */
    size_t n;
} store_value;

/* Every table, parents before children. */
extern const store_table store_tables[];
extern const size_t store_n_tables;

/* Call fn with every row of t, ordered by its first column (the key).
 * Values are valid during the call only. fn returns nonzero to stop (the
 * dump then returns -1). A table the database does not have yet (an older
 * schema opened read-only) has no rows. */
int store_dump(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx);
/* Insert one row exactly as given (cols in t's order). ID counters move
 * past any ID inserted this way. */
int store_load(store *s, const store_table *t, const store_value *row);
/* Row count and SHA-256 over every row of t in key order (a canonical,
 * backend-independent encoding of each value): two stores hold the same
 * rows exactly when counts and digests match. */
int store_digest(store *s, const store_table *t, unsigned char out[32], long long *rows);
/* Find a table by name; NULL if unknown. */
const store_table *store_table_named(const char *name);
/* Copy every table of src into dst, inside one read snapshot of src
 * (store_begin) and one transaction on dst, so a server may keep writing to
 * src. rows (may be NULL) gets each table's row count, in store_tables
 * order. dst should be empty. Same rules as store_begin for both stores. */
int store_copy(store *src, store *dst, long long *rows);
/* 0 if a and b hold exactly the same rows in every table, 1 if not (*which,
 * if not NULL, = index of the first table that differs), -1 on error. */
int store_compare(store *a, store *b, size_t *which);

#endif
