/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The SQLite storage backend: implements store/backend.h. */
#include "db/db.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/compat.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "db/internal.h"
#include "text/server.h"

#define BUSY_MS 5000 /* how long a statement waits for another process's write */

#define D(s) ((db *)(void *)(s))
#define LOCK(d) mutex_lock(&(d)->mu)
#define UNLOCK(d) mutex_unlock(&(d)->mu)

/* Migrations: index i upgrades user_version i -> i+1. Append only. Keep
 * src/store/pg.c's migrations in step (same tables and columns). */
static const char *const migrations[] = {
    "CREATE TABLE users ("
    "  cid            INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  password_hash  TEXT    NOT NULL,"
    "  first_name     TEXT    NOT NULL DEFAULT '',"
    "  last_name      TEXT    NOT NULL DEFAULT '',"
    "  email          TEXT    NOT NULL DEFAULT '',"
    "  network_rating INTEGER NOT NULL,"
    "  pilot_rating   INTEGER NOT NULL DEFAULT 0,"
    "  created_at     INTEGER NOT NULL,"
    "  updated_at     INTEGER NOT NULL);"
    "CREATE TABLE config (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
    "CREATE TABLE web_sessions ("
    "  id_hash    BLOB PRIMARY KEY,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  csrf       BLOB NOT NULL,"
    "  expires_at INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE INDEX web_sessions_cid ON web_sessions(cid);"
    "CREATE TABLE api_tokens ("
    "  id           INTEGER PRIMARY KEY,"
    "  cid          INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  name         TEXT NOT NULL,"
    "  token_hash   BLOB NOT NULL UNIQUE,"
    "  created_at   INTEGER NOT NULL,"
    "  expires_at   INTEGER,"
    "  last_used_at INTEGER);"
    "CREATE INDEX api_tokens_cid ON api_tokens(cid);",
    /* 2: per-user token epoch (JWT revocation on password change/demotion) */
    "ALTER TABLE users ADD COLUMN token_epoch INTEGER NOT NULL DEFAULT 0;",
    /* 3: CIDs are read as C int; refuse any that would not fit (an AFTER
     * trigger, because an AUTOINCREMENT rowid is not known before insert) */
    ("CREATE TRIGGER users_cid_range AFTER INSERT ON users "
     "WHEN NEW.cid < 1 OR NEW.cid > 2147483647 BEGIN SELECT RAISE(ABORT, 'cid out of range'); END;"),
    /* 4: network v2 data: flight plans, sectors, bookings, bans, audit log */
    "CREATE TABLE flight_plans ("
    "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  session_id INTEGER NOT NULL UNIQUE,"
    "  callsign   TEXT    NOT NULL,"
    "  revision   INTEGER NOT NULL,"
    "  plan       TEXT    NOT NULL,"
    "  filed_at   INTEGER NOT NULL,"
    "  updated_at INTEGER NOT NULL);"
    "CREATE INDEX flight_plans_cid ON flight_plans(cid, updated_at);"
    "CREATE INDEX flight_plans_updated ON flight_plans(updated_at);"
    "CREATE TABLE sectors ("
    "  name          TEXT    PRIMARY KEY,"
    "  owner_cid     INTEGER NOT NULL,"
    "  owner_session INTEGER NOT NULL,"
    "  callsign      TEXT    NOT NULL,"
    "  claimed_at    INTEGER NOT NULL,"
    "  lease_until   INTEGER NOT NULL,"
    "  term          INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE TABLE bookings ("
    "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  callsign   TEXT    NOT NULL,"
    "  starts_at  INTEGER NOT NULL,"
    "  ends_at    INTEGER NOT NULL,"
    "  created_at INTEGER NOT NULL,"
    "  CHECK (ends_at > starts_at));"
    "CREATE INDEX bookings_callsign ON bookings(callsign, starts_at);"
    "CREATE INDEX bookings_starts ON bookings(starts_at);"
    "CREATE TABLE bans ("
    "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  kind       TEXT    NOT NULL,"
    "  target     TEXT    NOT NULL,"
    "  reason     TEXT    NOT NULL,"
    "  by_cid     INTEGER NOT NULL,"
    "  created_at INTEGER NOT NULL,"
    "  expires_at INTEGER NOT NULL);"
    "CREATE INDEX bans_target ON bans(kind, target);"
    "CREATE TABLE audit_log ("
    "  id        INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  at        INTEGER NOT NULL,"
    "  actor_cid INTEGER NOT NULL,"
    "  action    TEXT    NOT NULL,"
    "  target    TEXT    NOT NULL,"
    "  detail    TEXT    NOT NULL);",
    /* 5: peer to peer: user blocks (docs/p2p.md) */
    "CREATE TABLE user_blocks ("
    "  id          INTEGER PRIMARY KEY," /* cid * 2^32 + blocked_cid */
    "  cid         INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  blocked_cid INTEGER NOT NULL,"
    "  created_at  INTEGER NOT NULL);"
    "CREATE INDEX user_blocks_cid ON user_blocks(cid);",
    /* 6: flight plans by account and label (relinked to the next session
     * with that label): one row per (cid, callsign), keeping the most
     * recently updated; active_at starts the relink window. The ID counter
     * carries over, so IDs are never reused. */
    "CREATE TABLE flight_plans_new ("
    "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  session_id INTEGER NOT NULL,"
    "  callsign   TEXT    NOT NULL,"
    "  revision   INTEGER NOT NULL,"
    "  plan       TEXT    NOT NULL,"
    "  filed_at   INTEGER NOT NULL,"
    "  updated_at INTEGER NOT NULL,"
    "  active_at  INTEGER NOT NULL,"
    "  UNIQUE (cid, callsign));"
    "INSERT INTO flight_plans_new (id, cid, session_id, callsign, revision, plan, filed_at, updated_at, active_at) "
    "  SELECT id, cid, session_id, upper(callsign), revision, plan, filed_at, updated_at, updated_at "
    "  FROM flight_plans f WHERE NOT EXISTS (SELECT 1 FROM flight_plans g WHERE g.cid = f.cid AND "
    "    upper(g.callsign) = upper(f.callsign) AND (g.updated_at > f.updated_at OR "
    "    (g.updated_at = f.updated_at AND g.id > f.id))) ORDER BY id;"
    "DELETE FROM sqlite_sequence WHERE name = 'flight_plans_new';"
    "INSERT INTO sqlite_sequence (name, seq) SELECT 'flight_plans_new', seq FROM sqlite_sequence "
    "  WHERE name = 'flight_plans';"
    "DROP TABLE flight_plans;"
    "ALTER TABLE flight_plans_new RENAME TO flight_plans;"
    "CREATE INDEX flight_plans_cid ON flight_plans(cid, active_at);"
    "CREATE INDEX flight_plans_active ON flight_plans(active_at);",
    /* 7: plan writes are ordered by when the plan was changed (unix ms):
     * a late write of an older change is refused. Existing rows count from
     * their last update. */
    "ALTER TABLE flight_plans ADD COLUMN changed_ms INTEGER NOT NULL DEFAULT 0;"
    "UPDATE flight_plans SET changed_ms = updated_at * 1000;",
    /* 8: the language an account chose; no row = none chosen. A table of its
     * own, so that writes of accounts stay what they are in a group whose
     * members run different releases. */
    "CREATE TABLE user_languages ("
    "  cid      INTEGER PRIMARY KEY REFERENCES users(cid) ON DELETE CASCADE,"
    "  language TEXT    NOT NULL);",
};

typedef char migrations_match_version[(sizeof migrations / sizeof migrations[0]) == DB_SCHEMA_VERSION ? 1 : -1];

static const store_ops sqlite_ops;

/* ---- helpers ---- */

static int exec(db *d, const char *sql)
{
    char *err = NULL;
    if (sqlite3_exec(d->h, sql, NULL, NULL, &err) != SQLITE_OK) {
        log_error(TE(server_db_log_failed), err ? err : sqlite3_errmsg(d->h));
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

static sqlite3_stmt *prep(db *d, const char *sql)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(d->h, sql, -1, &st, NULL) != SQLITE_OK) {
        log_error(TE(server_db_log_prepare_failed), sqlite3_errmsg(d->h));
        return NULL;
    }
    return st;
}

/* Prepare sql and bind its parameters, one per character of `types`:
 *   i int   I long long   t text (NUL-terminated)   h 32-byte blob
 *   z long long, bound as NULL when 0 */
static sqlite3_stmt *q(db *d, const char *sql, const char *types, ...)
{
    sqlite3_stmt *st = prep(d, sql);
    va_list ap;
    int i;
    if (st == NULL)
        return NULL;
    va_start(ap, types);
    for (i = 0; types[i]; i++) {
        int k = i + 1, rc;
        long long v;
        switch (types[i]) {
        case 'i':
            rc = sqlite3_bind_int(st, k, va_arg(ap, int));
            break;
        case 'I':
            rc = sqlite3_bind_int64(st, k, va_arg(ap, long long));
            break;
        case 't':
            rc = sqlite3_bind_text(st, k, va_arg(ap, const char *), -1, SQLITE_TRANSIENT);
            break;
        case 'h':
            rc = sqlite3_bind_blob(st, k, va_arg(ap, const unsigned char *), 32, SQLITE_TRANSIENT);
            break;
        case 'z':
            v = va_arg(ap, long long);
            rc = v ? sqlite3_bind_int64(st, k, v) : sqlite3_bind_null(st, k);
            break;
        default:
            rc = SQLITE_MISUSE;
        }
        if (rc != SQLITE_OK) {
            va_end(ap);
            log_error(TE(server_db_log_bind_failed), sqlite3_errmsg(d->h));
            sqlite3_finalize(st);
            return NULL;
        }
    }
    va_end(ap);
    return st;
}

/* Step a write to completion and finalize: 0, STORE_CONFLICT, or -1. */
static int done(db *d, sqlite3_stmt *st)
{
    int rc;
    if (st == NULL)
        return -1;
    rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc == SQLITE_DONE)
        return 0;
    if (rc == SQLITE_CONSTRAINT)
        return STORE_CONFLICT;
    log_error(TE(server_db_log_failed), sqlite3_errmsg(d->h));
    return -1;
}

/* done(), then STORE_NOT_FOUND if no row changed. */
static int done_changed(db *d, sqlite3_stmt *st)
{
    int rc = done(d, st);
    return rc == 0 && sqlite3_changes(d->h) == 0 ? STORE_NOT_FOUND : rc;
}

/* A single-value count. */
static int count(db *d, sqlite3_stmt *st, int *out)
{
    int rc;
    if (st == NULL)
        return -1;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *out = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW)
        log_error(TE(server_db_log_failed), sqlite3_errmsg(d->h));
    return rc == SQLITE_ROW ? 0 : -1;
}

/* After stepping a one-row read: 0, STORE_NOT_FOUND or -1; finalizes. */
static int one(db *d, sqlite3_stmt *st, int rc)
{
    sqlite3_finalize(st);
    if (rc == SQLITE_ROW)
        return 0;
    if (rc == SQLITE_DONE)
        return STORE_NOT_FOUND;
    log_error(TE(server_db_log_failed), sqlite3_errmsg(d->h));
    return -1;
}

/* After a multi-row read loop. */
static int rows_end(db *d, sqlite3_stmt *st, int rc)
{
    sqlite3_finalize(st);
    if (rc == SQLITE_DONE || rc == SQLITE_ROW)
        return 0;
    log_error(TE(server_db_log_failed), sqlite3_errmsg(d->h));
    return -1;
}

static void col_text(sqlite3_stmt *st, int i, char *out, size_t cap)
{
    const char *t = (const char *)sqlite3_column_text(st, i);
    store_copy_text(out, cap, t, t ? (size_t)sqlite3_column_bytes(st, i) : 0);
}

/* A compound write: atomic on its own, or nested in store_begin's
 * transaction. Call with the lock held. */
static int sp_begin(db *d) { return exec(d, "SAVEPOINT op"); }

static int sp_end(db *d, int rc)
{
    if (rc < 0 || rc == STORE_CONFLICT) {
        exec(d, "ROLLBACK TO op");
        exec(d, "RELEASE op");
        return rc;
    }
    return exec(d, "RELEASE op") == 0 ? rc : -1;
}

/* ---- open ---- */

static int user_version(db *d)
{
    sqlite3_stmt *st;
    int v = -1;
    if (sqlite3_prepare_v2(d->h, "PRAGMA user_version", -1, &st, NULL) != SQLITE_OK)
        return -1;
    if (sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return v;
}

/* Compatibility level -> schema version (docs/upgrades.md). A release
 * that changes the schema raises OPENFSD_COMPAT and appends a row; the last
 * row is DB_SCHEMA_VERSION (a unit test checks). */
static const int level_schema[] = {
    -1, /* level 0: none */
    7,  /* level 1: the first v2 releases */
    8,  /* level 2: languages of accounts */
};
typedef char level_schema_covers[(int)(sizeof level_schema / sizeof level_schema[0]) == OPENFSD_COMPAT + 1 ? 1 : -1];

int db_schema_for_level(int level)
{
    if (level < 1 || level > OPENFSD_COMPAT)
        return -1;
    return level_schema[level];
}

int db_migrate(db *d)
{
    int v = user_version(d), n = d->target > 0 ? d->target : DB_SCHEMA_VERSION;
    for (;;) {
        buf pragma;
        int bad;
        if (v < 0)
            return -1;
        if (v > DB_SCHEMA_VERSION) {
            log_error(TE(server_db_log_too_new), v, DB_SCHEMA_VERSION);
            return -1;
        }
        if (d->readonly || v >= n)
            return 0;
        if (exec(d, "BEGIN IMMEDIATE") != 0)
            return -1;
        /* Again, now that nobody else can write: another server starting on
         * the same file may have migrated it since. */
        if (user_version(d) != v) {
            v = user_version(d);
            exec(d, "ROLLBACK");
            continue;
        }
        buf_init(&pragma, 64);
        buf_puts(&pragma, "PRAGMA user_version = ");
        buf_put_i64(&pragma, v + 1);
        buf_putc(&pragma, '\0');
        bad = pragma.err || exec(d, migrations[v]) != 0 || exec(d, pragma.p) != 0;
        buf_free(&pragma);
        if (bad) {
            exec(d, "ROLLBACK");
            return -1;
        }
        if (exec(d, "COMMIT") != 0)
            return -1;
        log_info(TE(server_db_log_migrated), ++v);
    }
}

/* A database from an earlier release (Go openfsd) has tables but no
 * user_version. Refuse it before anything writes to the file, even the
 * journal mode, and say how to convert it. */
static int refuse_legacy(db *d, const char *path)
{
    sqlite3_stmt *st;
    int found;
    if (user_version(d) != 0)
        return 0;
    if (sqlite3_prepare_v2(d->h, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name IN "
                                 "('users', 'config', 'schema_migrations')", -1, &st, NULL) != SQLITE_OK) {
        log_error(TE(server_db_log_cannot_open), path, sqlite3_errmsg(d->h));
        return -1;
    }
    found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    /* Tables and version come in one commit: with a version now, they are from
     * another server that has just made this database. */
    if (!found || user_version(d) != 0)
        return 0;
    log_error(TE(server_db_log_older_release), path, path);
    return -1;
}

/* Switching a new file to WAL needs it alone, and SQLite does not wait for
 * that (the busy timeout does not apply): of several servers starting on one
 * file, the others try again for as long as the timeout. */
static int use_wal(db *d)
{
    int left;
    for (left = BUSY_MS / 10; left > 0; left--) {
        int rc = sqlite3_exec(d->h, "PRAGMA journal_mode = WAL", NULL, NULL, NULL);
        if (rc == SQLITE_OK)
            return 0;
        if ((rc & 0xff) != SQLITE_BUSY)
            break;
        thread_sleep_ms(10);
    }
    log_error(TE(server_db_log_no_wal), sqlite3_errmsg(d->h));
    return -1;
}

static void sq_close(store *s)
{
    db *d = D(s);
    if (d == NULL)
        return;
    sqlite3_close(d->h);
    mutex_destroy(&d->mu);
    free(d);
}

store *sqlite_store_open(const store_options *o)
{
    const char *path = o->spec;
    int flags = o->readonly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    db *d = calloc(1, sizeof *d);
    if (d == NULL)
        return NULL;
    d->base.ops = &sqlite_ops;
    d->readonly = o->readonly;
    d->target = o->schema > 0 && o->schema <= DB_SCHEMA_VERSION ? o->schema : DB_SCHEMA_VERSION;
    if (sqlite3_open_v2(path, &d->h, flags | SQLITE_OPEN_FULLMUTEX, NULL) != SQLITE_OK) {
        log_error(TE(server_db_log_cannot_open), path, d->h ? sqlite3_errmsg(d->h) : TE(server_db_log_out_of_memory));
        sqlite3_close(d->h);
        free(d);
        return NULL;
    }
    mutex_init(&d->mu);
    sqlite3_busy_timeout(d->h, BUSY_MS);
    if (refuse_legacy(d, path) != 0) {
        sq_close(&d->base);
        return NULL;
    }
    if (o->readonly) {
        if (user_version(d) == 0) {
            log_error(TE(server_db_log_no_data), path);
            sq_close(&d->base);
            return NULL;
        }
        if (exec(d, "PRAGMA query_only = ON") != 0 || db_migrate(d) != 0) {
            sq_close(&d->base);
            return NULL;
        }
        return &d->base;
    }
    /* WAL with synchronous=FULL: every commit (account, password, token
     * changes) is on disk before the call returns, so a crash or power loss
     * never loses an acknowledged write. All of this runs on workers; the
     * cost is one WAL fsync per write transaction. */
    if (use_wal(d) != 0 || exec(d, "PRAGMA synchronous = FULL") != 0 ||
        exec(d, "PRAGMA foreign_keys = ON") != 0 || exec(d, "PRAGMA secure_delete = ON") != 0 || db_migrate(d) != 0) {
        sq_close(&d->base);
        return NULL;
    }
    return &d->base;
}

/* The readiness probe: a trivial query under the connection lock. */
static int sq_ping(store *s)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    if (sqlite3_prepare_v2(d->h, "SELECT count(*) FROM config", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW)
            rc = 0;
        sqlite3_finalize(st);
    }
    if (rc != 0)
        log_warn(TE(server_db_log_probe_failed), sqlite3_errmsg(d->h));
    UNLOCK(d);
    return rc;
}

/* store_begin: other threads' calls would join it (see store.h). A
 * read-only store takes a read snapshot. */
static int sq_begin(store *s) { return exec(D(s), D(s)->readonly ? "BEGIN" : "BEGIN IMMEDIATE"); }
static int sq_commit(store *s) { return exec(D(s), "COMMIT"); }
static int sq_rollback(store *s) { return exec(D(s), "ROLLBACK"); }

/* ---- users ---- */

#define USER_COLS                                                                                         \
    "cid, password_hash, first_name, last_name, email, network_rating, pilot_rating, created_at, updated_at, " \
    "token_epoch"

static void read_user(sqlite3_stmt *st, store_user *u)
{
    memset(u, 0, sizeof *u);
    u->cid = sqlite3_column_int(st, 0);
    col_text(st, 1, u->password_hash, sizeof u->password_hash);
    col_text(st, 2, u->first_name, sizeof u->first_name);
    col_text(st, 3, u->last_name, sizeof u->last_name);
    col_text(st, 4, u->email, sizeof u->email);
    u->network_rating = sqlite3_column_int(st, 5);
    u->pilot_rating = sqlite3_column_int(st, 6);
    u->created_at = sqlite3_column_int64(st, 7);
    u->updated_at = sqlite3_column_int64(st, 8);
    u->token_epoch = sqlite3_column_int(st, 9);
}

static int sq_user_get(store *s, int cid, store_user *out)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT " USER_COLS " FROM users WHERE cid = ?", "i", cid);
    if (st) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW)
            read_user(st, out);
        rc = one(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_user_insert(store *s, store_user *u)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = q(d,
           "INSERT INTO users (cid, password_hash, first_name, last_name, email, network_rating, pilot_rating, "
           "created_at, updated_at, token_epoch) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
           "zttttiiIIi", (long long)u->cid, u->password_hash, u->first_name, u->last_name, u->email,
           u->network_rating, u->pilot_rating, u->created_at, u->updated_at, u->token_epoch);
    rc = done(d, st);
    if (rc == 0)
        u->cid = (int)sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

static int sq_user_update(store *s, const store_user *u)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d,
                           "UPDATE users SET password_hash = ?, first_name = ?, last_name = ?, email = ?, "
                           "network_rating = ?, pilot_rating = ?, updated_at = ?, token_epoch = ? WHERE cid = ?",
                           "ttttiiIii", u->password_hash, u->first_name, u->last_name, u->email, u->network_rating,
                           u->pilot_rating, u->updated_at, u->token_epoch, u->cid));
    UNLOCK(d);
    return rc;
}

static int sq_user_delete(store *s, int cid)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d, "DELETE FROM users WHERE cid = ?", "i", cid));
    UNLOCK(d);
    return rc;
}

static int sq_user_count(store *s, int *out)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = count(d, q(d, "SELECT count(*) FROM users", ""), out);
    UNLOCK(d);
    return rc;
}

/* CID prefix by substr, not LIKE: '%' and '_' in a query are literal. */
#define USER_FILTER                                                                                            \
    " WHERE ?1 = '' OR substr(CAST(cid AS TEXT), 1, length(?1)) = ?1 "                                        \
    "OR instr(lower(first_name || ' ' || last_name), lower(?1)) OR instr(lower(email), lower(?1))"

static int sq_user_list(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    if (count(d, q(d, "SELECT count(*) FROM users" USER_FILTER, "t", query), total) == 0 &&
        (st = q(d, "SELECT " USER_COLS " FROM users" USER_FILTER " ORDER BY cid LIMIT ?2 OFFSET ?3", "tii", query,
                cap, offset)) != NULL) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_user(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- config ---- */

static int sq_config_get(store *s, const char *key, char *out, size_t cap)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT value FROM config WHERE key = ?", "t", key);
    if (st) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW)
            col_text(st, 0, out, cap);
        rc = one(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_config_set(store *s, const char *key, const char *value)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "INSERT INTO config (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = "
                      "excluded.value",
                   "tt", key, value));
    UNLOCK(d);
    return rc;
}

static int sq_config_each(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT key, value FROM config ORDER BY key", "");
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW)
            fn(ctx, (const char *)sqlite3_column_text(st, 0), (const char *)sqlite3_column_text(st, 1));
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_config_range(store *s, const char *lo, const char *hi,
                           void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT key, value FROM config WHERE key >= ? AND key < ? ORDER BY key", "tt", lo, hi);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW)
            fn(ctx, (const char *)sqlite3_column_text(st, 0), (const char *)sqlite3_column_text(st, 1));
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- web sessions ---- */

static int sq_session_create(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                             long long expires_at)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "INSERT INTO web_sessions (id_hash, cid, csrf, expires_at) VALUES (?, ?, ?, ?)", "hihI",
                   id_hash, cid, csrf, expires_at));
    UNLOCK(d);
    return rc;
}

static int sq_session_get(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                          long long *expires_at)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT cid, csrf, expires_at FROM web_sessions WHERE id_hash = ?", "h", id_hash);
    if (st) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            *cid = sqlite3_column_int(st, 0);
            if (sqlite3_column_bytes(st, 1) == 32)
                memcpy(csrf, sqlite3_column_blob(st, 1), 32);
            else
                memset(csrf, 0, 32);
            *expires_at = sqlite3_column_int64(st, 2);
        }
        rc = one(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_session_delete(store *s, const unsigned char id_hash[32])
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM web_sessions WHERE id_hash = ?", "h", id_hash));
    UNLOCK(d);
    return rc;
}

static int sq_session_delete_cid(store *s, int cid)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM web_sessions WHERE cid = ?", "i", cid));
    UNLOCK(d);
    return rc;
}

static int sq_session_delete_cid_except(store *s, int cid, const unsigned char keep[32])
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM web_sessions WHERE cid = ? AND id_hash != ?", "ih", cid, keep));
    UNLOCK(d);
    return rc;
}

static int sq_session_purge(store *s, long long now)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM web_sessions WHERE expires_at < ?", "I", now));
    UNLOCK(d);
    return rc;
}

static int sq_session_beyond(store *s, int cid, int keep, unsigned char (*out)[32], int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    *n = 0;
    LOCK(d);
    st = q(d, "SELECT id_hash FROM web_sessions WHERE cid = ? ORDER BY expires_at DESC, id_hash LIMIT ? OFFSET ?",
           "iii", cid, cap, keep);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW)
            if (*n < cap && sqlite3_column_bytes(st, 0) == 32)
                memcpy(out[(*n)++], sqlite3_column_blob(st, 0), 32);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- API tokens ---- */

static int sq_token_create(store *s, int cid, const char *name, const unsigned char hash[32], long long created_at,
                           long long expires_at, long long *id)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "INSERT INTO api_tokens (cid, name, token_hash, created_at, expires_at) VALUES (?, ?, ?, ?, ?)",
                   "ithIz", cid, name, hash, created_at, expires_at));
    if (rc == 0)
        *id = sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

#define TOKEN_COLS "id, cid, name, created_at, expires_at, last_used_at"

static void read_token(sqlite3_stmt *st, store_token *t)
{
    memset(t, 0, sizeof *t);
    t->id = sqlite3_column_int64(st, 0);
    t->cid = sqlite3_column_int(st, 1);
    col_text(st, 2, t->name, sizeof t->name);
    t->created_at = sqlite3_column_int64(st, 3);
    t->expires_at = sqlite3_column_int64(st, 4);
    t->last_used_at = sqlite3_column_int64(st, 5);
}

static int sq_token_find(store *s, const unsigned char hash[32], long long now, store_token *out)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d,
           "UPDATE api_tokens SET last_used_at = ?2 WHERE token_hash = ?1 AND "
           "(expires_at IS NULL OR expires_at > ?2) RETURNING " TOKEN_COLS,
           "hI", hash, now);
    if (st) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW)
            read_token(st, out);
        rc = one(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_token_list(store *s, int cid, store_token *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT " TOKEN_COLS " FROM api_tokens WHERE cid = ? ORDER BY id", "i", cid);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_token(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_token_delete(store *s, long long id, int cid)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d, "DELETE FROM api_tokens WHERE id = ? AND cid = ?", "Ii", id, cid));
    UNLOCK(d);
    return rc;
}

static int sq_token_delete_cid(store *s, int cid)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM api_tokens WHERE cid = ?", "i", cid));
    UNLOCK(d);
    return rc;
}

static int sq_token_purge(store *s, long long now)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM api_tokens WHERE expires_at > 0 AND expires_at < ?", "I", now));
    UNLOCK(d);
    return rc;
}

static int sq_token_count(store *s, int cid, int *out)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = count(d, q(d, "SELECT count(*) FROM api_tokens WHERE cid = ?", "i", cid), out);
    UNLOCK(d);
    return rc;
}

/* ---- flight plans ---- */

#define FP_COLS "id, cid, session_id, callsign, revision, plan, filed_at, updated_at, active_at, changed_ms"

static void read_fp(sqlite3_stmt *st, store_flightplan *fp)
{
    memset(fp, 0, sizeof *fp);
    fp->id = sqlite3_column_int64(st, 0);
    fp->cid = sqlite3_column_int(st, 1);
    fp->session_id = sqlite3_column_int64(st, 2);
    col_text(st, 3, fp->callsign, sizeof fp->callsign);
    fp->revision = sqlite3_column_int(st, 4);
    col_text(st, 5, fp->plan, sizeof fp->plan);
    fp->filed_at = sqlite3_column_int64(st, 6);
    fp->updated_at = sqlite3_column_int64(st, 7);
    fp->active_at = sqlite3_column_int64(st, 8);
    fp->changed_ms = sqlite3_column_int64(st, 9);
}

/* Lock held. */
static int fp_get_locked(db *d, int cid, const char *callsign, store_flightplan *out)
{
    sqlite3_stmt *st =
        q(d, "SELECT " FP_COLS " FROM flight_plans WHERE cid = ? AND callsign = ?", "it", cid, callsign);
    int rc;
    if (st == NULL)
        return -1;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        read_fp(st, out);
    return one(d, st, rc);
}

static int sq_fp_put(store *s, store_flightplan *fp, long long now)
{
    db *d = D(s);
    store_flightplan cur;
    int rc;
    LOCK(d);
    if (sp_begin(d) != 0) {
        UNLOCK(d);
        return -1;
    }
    rc = fp_get_locked(d, fp->cid, fp->callsign, &cur);
    if (rc == 0 && cur.changed_ms > fp->changed_ms) {
        *fp = cur; /* a newer change is stored */
        rc = sp_end(d, STORE_CONFLICT);
        UNLOCK(d);
        return rc;
    }
    if (rc == 0)
        rc = done(d, q(d,
                       "UPDATE flight_plans SET session_id = ?, plan = ?, revision = revision + 1, "
                       "updated_at = ?, active_at = ?, changed_ms = ? WHERE cid = ? AND callsign = ?",
                       "ItIIIit", fp->session_id, fp->plan, now, now, fp->changed_ms, fp->cid, fp->callsign));
    else if (rc == STORE_NOT_FOUND)
        rc = done(d, q(d,
                       "INSERT INTO flight_plans (cid, session_id, callsign, revision, plan, filed_at, updated_at, "
                       "active_at, changed_ms) VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?)",
                       "iIttIIII", fp->cid, fp->session_id, fp->callsign, fp->plan, now, now, now, fp->changed_ms));
    if (rc == 0)
        rc = fp_get_locked(d, fp->cid, fp->callsign, fp) == 0 ? 0 : -1;
    rc = sp_end(d, rc);
    UNLOCK(d);
    return rc;
}

static int sq_fp_get(store *s, int cid, const char *callsign, store_flightplan *out)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = fp_get_locked(d, cid, callsign, out);
    UNLOCK(d);
    return rc;
}

static int sq_fp_list_cid(store *s, int cid, int offset, store_flightplan *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT " FP_COLS " FROM flight_plans WHERE cid = ? ORDER BY active_at DESC, id DESC LIMIT ? OFFSET ?",
           "iii", cid, cap, offset);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_fp(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_fp_touch(store *s, int cid, const char *callsign, long long session, long long now)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d,
                           "UPDATE flight_plans SET active_at = ?, session_id = CASE WHEN ? = 0 THEN session_id "
                           "ELSE ? END WHERE cid = ? AND callsign = ?",
                           "IIIit", now, session, session, cid, callsign));
    UNLOCK(d);
    return rc;
}

static int sq_fp_delete(store *s, int cid, const char *callsign)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d, "DELETE FROM flight_plans WHERE cid = ? AND callsign = ?", "it", cid, callsign));
    UNLOCK(d);
    return rc;
}

static int sq_fp_purge(store *s, long long before)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "DELETE FROM flight_plans WHERE active_at < ?", "I", before));
    UNLOCK(d);
    return rc;
}

/* ---- sectors ---- */

#define SECTOR_COLS "name, owner_cid, owner_session, callsign, claimed_at, lease_until, term"

static void read_sector(sqlite3_stmt *st, store_sector *x)
{
    memset(x, 0, sizeof *x);
    col_text(st, 0, x->name, sizeof x->name);
    x->owner_cid = sqlite3_column_int(st, 1);
    x->owner_session = sqlite3_column_int64(st, 2);
    col_text(st, 3, x->callsign, sizeof x->callsign);
    x->claimed_at = sqlite3_column_int64(st, 4);
    x->lease_until = sqlite3_column_int64(st, 5);
    x->term = sqlite3_column_int64(st, 6);
}

static int sector_get_locked(db *d, const char *name, store_sector *out)
{
    sqlite3_stmt *st = q(d, "SELECT " SECTOR_COLS " FROM sectors WHERE name = ?", "t", name);
    int rc;
    if (st == NULL)
        return -1;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        read_sector(st, out);
    return one(d, st, rc);
}

static int sq_sector_claim(store *s, const store_sector *c, long long now, store_sector *out)
{
    db *d = D(s);
    store_sector cur;
    int rc;
    LOCK(d);
    if (sp_begin(d) != 0) {
        UNLOCK(d);
        return -1;
    }
    rc = sector_get_locked(d, c->name, &cur);
    if (rc == STORE_NOT_FOUND) {
        rc = done(d, q(d, "INSERT INTO sectors (" SECTOR_COLS ") VALUES (?, ?, ?, ?, ?, ?, 1)", "tiItII", c->name,
                       c->owner_cid, c->owner_session, c->callsign, now, c->lease_until));
    } else if (rc == 0 && cur.owner_cid == c->owner_cid && cur.owner_session == c->owner_session) {
        rc = done(d, q(d, "UPDATE sectors SET callsign = ?, lease_until = ? WHERE name = ?", "tIt", c->callsign,
                       c->lease_until, c->name));
    } else if (rc == 0 && (cur.owner_cid == 0 || cur.lease_until <= now)) {
        rc = done(d, q(d,
                       "UPDATE sectors SET owner_cid = ?, owner_session = ?, callsign = ?, claimed_at = ?, "
                       "lease_until = ?, term = term + 1 WHERE name = ?",
                       "iItIIt", c->owner_cid, c->owner_session, c->callsign, now, c->lease_until, c->name));
    } else if (rc == 0) {
        *out = cur;
        rc = STORE_CONFLICT;
    }
    if (rc == 0)
        rc = sector_get_locked(d, c->name, out) == 0 ? 0 : -1;
    rc = sp_end(d, rc);
    UNLOCK(d);
    return rc;
}

static int sq_sector_release(store *s, const char *name, long long session)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d,
                           "UPDATE sectors SET owner_cid = 0, owner_session = 0, callsign = '', lease_until = 0 "
                           "WHERE name = ? AND owner_session = ? AND owner_cid != 0",
                           "tI", name, session));
    UNLOCK(d);
    return rc;
}

static int sq_sector_get(store *s, const char *name, store_sector *out)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = sector_get_locked(d, name, out);
    UNLOCK(d);
    return rc;
}

static int sq_sector_list(store *s, store_sector *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT " SECTOR_COLS " FROM sectors ORDER BY name LIMIT ?", "i", cap);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_sector(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- bookings ---- */

#define BOOKING_COLS "id, cid, callsign, starts_at, ends_at, created_at"

static void read_booking(sqlite3_stmt *st, store_booking *b)
{
    memset(b, 0, sizeof *b);
    b->id = sqlite3_column_int64(st, 0);
    b->cid = sqlite3_column_int(st, 1);
    col_text(st, 2, b->callsign, sizeof b->callsign);
    b->starts_at = sqlite3_column_int64(st, 3);
    b->ends_at = sqlite3_column_int64(st, 4);
    b->created_at = sqlite3_column_int64(st, 5);
}

static int sq_booking_create(store *s, store_booking *b)
{
    db *d = D(s);
    int rc, clash = 0;
    LOCK(d);
    if (sp_begin(d) != 0) {
        UNLOCK(d);
        return -1;
    }
    rc = count(d,
               q(d, "SELECT count(*) FROM bookings WHERE callsign = ? AND starts_at < ? AND ends_at > ?", "tII",
                 b->callsign, b->ends_at, b->starts_at),
               &clash);
    if (rc == 0 && clash)
        rc = STORE_CONFLICT;
    if (rc == 0)
        rc = done(d, q(d, "INSERT INTO bookings (cid, callsign, starts_at, ends_at, created_at) VALUES (?, ?, ?, ?, ?)",
                       "itIII", b->cid, b->callsign, b->starts_at, b->ends_at, b->created_at));
    if (rc == 0)
        b->id = sqlite3_last_insert_rowid(d->h);
    rc = sp_end(d, rc);
    UNLOCK(d);
    return rc;
}

static int sq_booking_delete(store *s, long long id, int cid)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d, "DELETE FROM bookings WHERE id = ?1 AND (?2 = 0 OR cid = ?2)", "Ii", id, cid));
    UNLOCK(d);
    return rc;
}

static int sq_booking_list(store *s, long long from, long long to, store_booking *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d,
           "SELECT " BOOKING_COLS " FROM bookings WHERE starts_at < ? AND ends_at > ? ORDER BY starts_at, id LIMIT ?",
           "IIi", to, from, cap);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_booking(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- bans ---- */

#define BAN_COLS "id, kind, target, reason, by_cid, created_at, expires_at"

static void read_ban(sqlite3_stmt *st, store_ban *b)
{
    memset(b, 0, sizeof *b);
    b->id = sqlite3_column_int64(st, 0);
    col_text(st, 1, b->kind, sizeof b->kind);
    col_text(st, 2, b->target, sizeof b->target);
    col_text(st, 3, b->reason, sizeof b->reason);
    b->by_cid = sqlite3_column_int(st, 4);
    b->created_at = sqlite3_column_int64(st, 5);
    b->expires_at = sqlite3_column_int64(st, 6);
}

static int sq_ban_add(store *s, store_ban *b)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d,
                   "INSERT INTO bans (kind, target, reason, by_cid, created_at, expires_at) VALUES (?, ?, ?, ?, ?, ?)",
                   "tttiII", b->kind, b->target, b->reason, b->by_cid, b->created_at, b->expires_at));
    if (rc == 0)
        b->id = sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

static int sq_ban_lift(store *s, long long id)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done_changed(d, q(d, "DELETE FROM bans WHERE id = ?", "I", id));
    UNLOCK(d);
    return rc;
}

static int sq_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d,
           "SELECT " BAN_COLS " FROM bans WHERE kind = ? AND target = ? AND (expires_at = 0 OR expires_at > ?) "
           "ORDER BY CASE WHEN expires_at = 0 THEN 1 ELSE 0 END DESC, expires_at DESC, id DESC LIMIT 1",
           "ttI", kind, target, now);
    if (st) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW)
            read_ban(st, out);
        rc = one(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

static int sq_ban_list(store *s, int offset, store_ban *out, int cap, int *n, int *total)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    if (count(d, q(d, "SELECT count(*) FROM bans", ""), total) == 0 &&
        (st = q(d, "SELECT " BAN_COLS " FROM bans ORDER BY id DESC LIMIT ? OFFSET ?", "ii", cap, offset)) != NULL) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            read_ban(st, &out[(*n)++]);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- user blocks ---- */

static int sq_block_set(store *s, int cid, int blocked_cid, int on, long long now)
{
    db *d = D(s);
    long long id = ((long long)cid << 32) + blocked_cid;
    int rc;
    LOCK(d);
    if (on)
        rc = done(d, q(d,
                       "INSERT INTO user_blocks (id, cid, blocked_cid, created_at) VALUES (?, ?, ?, ?) "
                       "ON CONFLICT(id) DO NOTHING",
                       "IiiI", id, cid, blocked_cid, now));
    else
        rc = done(d, q(d, "DELETE FROM user_blocks WHERE id = ?", "I", id));
    UNLOCK(d);
    return rc;
}

static int sq_block_list(store *s, int cid, int *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT blocked_cid FROM user_blocks WHERE cid = ? ORDER BY blocked_cid LIMIT ?", "ii", cid, cap);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
            out[(*n)++] = sqlite3_column_int(st, 0);
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- languages ---- */

static int sq_language_set(store *s, int cid, const char *tag)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    if (user_version(d) < 8)
        rc = STORE_TOO_OLD;
    else if (tag[0] == '\0')
        rc = done(d, q(d, "DELETE FROM user_languages WHERE cid = ?", "i", cid));
    else
        rc = done_changed(d, q(d,
                               "INSERT INTO user_languages (cid, language) SELECT cid, ? FROM users WHERE cid = ? "
                               "ON CONFLICT(cid) DO UPDATE SET language = excluded.language",
                               "ti", tag, cid));
    UNLOCK(d);
    return rc;
}

static int sq_language_get(store *s, int cid, char *out, size_t cap)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    if (user_version(d) < 8) {
        rc = 0; /* nobody can have chosen one yet */
    } else if ((st = q(d, "SELECT language FROM user_languages WHERE cid = ?", "i", cid)) != NULL) {
        if ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            const char *t = (const char *)sqlite3_column_text(st, 0);
            store_copy_text(out, cap, t, t ? (size_t)sqlite3_column_bytes(st, 0) : 0);
            rc = SQLITE_DONE;
        }
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- audit log ---- */

#define AUDIT_COLS "id, at, actor_cid, action, target, detail"

static int sq_audit_append(store *s, store_audit *a)
{
    db *d = D(s);
    int rc;
    LOCK(d);
    rc = done(d, q(d, "INSERT INTO audit_log (at, actor_cid, action, target, detail) VALUES (?, ?, ?, ?, ?)", "Iittt",
                   a->at, a->actor_cid, a->action, a->target, a->detail));
    if (rc == 0)
        a->id = sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

static int sq_audit_list(store *s, long long before_id, store_audit *out, int cap, int *n)
{
    db *d = D(s);
    sqlite3_stmt *st;
    int rc = -1;
    LOCK(d);
    st = q(d, "SELECT " AUDIT_COLS " FROM audit_log WHERE ?1 = 0 OR id < ?1 ORDER BY id DESC LIMIT ?2", "Ii",
           before_id, cap);
    if (st) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap) {
            store_audit *a = &out[(*n)++];
            memset(a, 0, sizeof *a);
            a->id = sqlite3_column_int64(st, 0);
            a->at = sqlite3_column_int64(st, 1);
            a->actor_cid = sqlite3_column_int(st, 2);
            col_text(st, 3, a->action, sizeof a->action);
            col_text(st, 4, a->target, sizeof a->target);
            col_text(st, 5, a->detail, sizeof a->detail);
        }
        rc = rows_end(d, st, rc);
    }
    UNLOCK(d);
    return rc;
}

/* ---- whole tables ---- */

static void put_cols(buf *b, const store_table *t)
{
    size_t i;
    for (i = 0; i < t->n_cols; i++) {
        if (i)
            buf_puts(b, ", ");
        buf_puts(b, t->cols[i].name);
    }
}

static int table_exists(db *d, const char *name)
{
    int n = 0;
    return count(d, q(d, "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = ?", "t", name), &n) ==
                   0
               ? n > 0
               : -1;
}

static int sq_dump(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx)
{
    db *d = D(s);
    store_value v[16];
    sqlite3_stmt *st = NULL;
    buf sql;
    int rc = -1, ex;
    size_t i;
    if (t->n_cols > 16)
        return -1;
    buf_init(&sql, 1024);
    buf_puts(&sql, "SELECT ");
    put_cols(&sql, t);
    buf_puts(&sql, " FROM ");
    buf_puts(&sql, t->name);
    buf_puts(&sql, " ORDER BY ");
    buf_puts(&sql, t->cols[0].name);
    buf_putc(&sql, '\0');
    LOCK(d);
    ex = table_exists(d, t->name);
    if (ex == 0) {
        rc = 0;
        goto out;
    }
    if (ex < 0 || sql.err || (st = prep(d, sql.p)) == NULL)
        goto out;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        for (i = 0; i < t->n_cols; i++) {
            int c = (int)i;
            memset(&v[i], 0, sizeof v[i]);
            v[i].null = sqlite3_column_type(st, c) == SQLITE_NULL;
            if (t->cols[i].type == STORE_INT) {
                v[i].i = sqlite3_column_int64(st, c);
            } else if (t->cols[i].type == STORE_TEXT) {
                v[i].p = (const char *)sqlite3_column_text(st, c);
                v[i].n = (size_t)sqlite3_column_bytes(st, c);
            } else {
                v[i].p = sqlite3_column_blob(st, c);
                v[i].n = (size_t)sqlite3_column_bytes(st, c);
            }
        }
        if (fn(ctx, v) != 0) {
            sqlite3_finalize(st);
            rc = -1;
            goto out;
        }
    }
    rc = rows_end(d, st, rc);
out:
    UNLOCK(d);
    buf_free(&sql);
    return rc;
}

static int sq_load(store *s, const store_table *t, const store_value *row)
{
    db *d = D(s);
    sqlite3_stmt *st;
    buf sql;
    int rc = -1;
    size_t i;
    buf_init(&sql, 1024);
    buf_puts(&sql, "INSERT INTO ");
    buf_puts(&sql, t->name);
    buf_puts(&sql, " (");
    put_cols(&sql, t);
    buf_puts(&sql, ") VALUES (");
    for (i = 0; i < t->n_cols; i++)
        buf_puts(&sql, i ? ", ?" : "?");
    buf_puts(&sql, ")");
    buf_putc(&sql, '\0');
    LOCK(d);
    if (!sql.err && (st = prep(d, sql.p)) != NULL) {
        for (i = 0; i < t->n_cols; i++) {
            int k = (int)i + 1;
            if (row[i].null)
                sqlite3_bind_null(st, k);
            else if (t->cols[i].type == STORE_INT)
                sqlite3_bind_int64(st, k, row[i].i);
            else if (t->cols[i].type == STORE_TEXT)
                sqlite3_bind_text(st, k, row[i].p ? row[i].p : "", (int)row[i].n, SQLITE_TRANSIENT);
            else
                sqlite3_bind_blob(st, k, row[i].p ? (const void *)row[i].p : (const void *)"", (int)row[i].n,
                                  SQLITE_TRANSIENT);
        }
        rc = done(d, st);
    }
    UNLOCK(d);
    buf_free(&sql);
    return rc;
}

static const store_ops sqlite_ops = {
    .name = "sqlite",
    .close = sq_close,
    .ping = sq_ping,
    .begin = sq_begin,
    .commit = sq_commit,
    .rollback = sq_rollback,
    .user_get = sq_user_get,
    .user_insert = sq_user_insert,
    .user_update = sq_user_update,
    .user_delete = sq_user_delete,
    .user_count = sq_user_count,
    .user_list = sq_user_list,
    .config_get = sq_config_get,
    .config_set = sq_config_set,
    .config_each = sq_config_each,
    .config_range = sq_config_range,
    .session_create = sq_session_create,
    .session_get = sq_session_get,
    .session_delete = sq_session_delete,
    .session_delete_cid = sq_session_delete_cid,
    .session_delete_cid_except = sq_session_delete_cid_except,
    .session_purge = sq_session_purge,
    .session_beyond = sq_session_beyond,
    .token_create = sq_token_create,
    .token_find = sq_token_find,
    .token_list = sq_token_list,
    .token_delete = sq_token_delete,
    .token_delete_cid = sq_token_delete_cid,
    .token_purge = sq_token_purge,
    .token_count = sq_token_count,
    .fp_put = sq_fp_put,
    .fp_get = sq_fp_get,
    .fp_list_cid = sq_fp_list_cid,
    .fp_touch = sq_fp_touch,
    .fp_delete = sq_fp_delete,
    .fp_purge = sq_fp_purge,
    .sector_claim = sq_sector_claim,
    .sector_release = sq_sector_release,
    .sector_get = sq_sector_get,
    .sector_list = sq_sector_list,
    .booking_create = sq_booking_create,
    .booking_delete = sq_booking_delete,
    .booking_list = sq_booking_list,
    .ban_add = sq_ban_add,
    .ban_lift = sq_ban_lift,
    .ban_find = sq_ban_find,
    .ban_list = sq_ban_list,
    .block_set = sq_block_set,
    .block_list = sq_block_list,
    .language_set = sq_language_set,
    .language_get = sq_language_get,
    .audit_append = sq_audit_append,
    .audit_list = sq_audit_list,
    .dump = sq_dump,
    .load = sq_load,
};
