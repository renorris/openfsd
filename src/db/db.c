#include "db/db.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/buf.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "db/internal.h"

/* Migrations: index i upgrades user_version i -> i+1. Append only. */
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
};

static long long now_unix(void) { return (long long)time(NULL); }

static int exec(db *d, const char *sql)
{
    char *err = NULL;
    if (sqlite3_exec(d->h, sql, NULL, NULL, &err) != SQLITE_OK) {
        log_error("db: %s", err ? err : sqlite3_errmsg(d->h));
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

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

static int migrate(db *d)
{
    int v = user_version(d), n = (int)(sizeof migrations / sizeof migrations[0]);
    if (v < 0)
        return -1;
    if (v > n) {
        log_error("db: schema version %d is newer than this binary (%d)", v, n);
        return -1;
    }
    for (; v < n; v++) {
        buf pragma;
        int bad;
        if (exec(d, "BEGIN IMMEDIATE") != 0)
            return -1;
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
        log_info("db: migrated schema to version %d", v + 1);
    }
    return 0;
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
        log_error("db: open %s: %s", path, sqlite3_errmsg(d->h));
        return -1;
    }
    found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    if (!found)
        return 0;
    log_error("db: %s was written by an earlier openfsd release and was left unchanged; convert it with "
              "\"openfsd migrate --db NEW.db %s\"",
              path, path);
    return -1;
}

db *db_open(const char *path)
{
    db *d = calloc(1, sizeof *d);
    if (d == NULL)
        return NULL;
    if (sqlite3_open_v2(path, &d->h, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL) !=
        SQLITE_OK) {
        log_error("db: open %s: %s", path, d->h ? sqlite3_errmsg(d->h) : "out of memory");
        sqlite3_close(d->h);
        free(d);
        return NULL;
    }
    mutex_init(&d->mu);
    sqlite3_busy_timeout(d->h, 5000);
    if (refuse_legacy(d, path) != 0) {
        db_close(d);
        return NULL;
    }
    /* WAL with synchronous=FULL: every commit (account, password, token
     * changes) is on disk before the call returns, so a crash or power loss
     * never loses an acknowledged write. All of this runs on workers; the
     * cost is one WAL fsync per write transaction. */
    if (exec(d, "PRAGMA journal_mode = WAL") != 0 || exec(d, "PRAGMA synchronous = FULL") != 0 ||
        exec(d, "PRAGMA foreign_keys = ON") != 0 || exec(d, "PRAGMA secure_delete = ON") != 0 || migrate(d) != 0) {
        db_close(d);
        return NULL;
    }
    return d;
}

void db_close(db *d)
{
    if (d == NULL)
        return;
    sqlite3_close(d->h);
    mutex_destroy(&d->mu);
    free(d);
}

/* ---- helpers ---- */

static sqlite3_stmt *prep(db *d, const char *sql)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(d->h, sql, -1, &st, NULL) != SQLITE_OK) {
        log_error("db: prepare: %s", sqlite3_errmsg(d->h));
        return NULL;
    }
    return st;
}

static void col_text(sqlite3_stmt *st, int i, char *out, size_t cap)
{
    const unsigned char *t = sqlite3_column_text(st, i);
    size_t n = t ? (size_t)sqlite3_column_bytes(st, i) : 0;
    if (n >= cap)
        n = cap - 1;
    if (n)
        memcpy(out, t, n);
    out[n] = '\0';
}

static int step_done(db *d, sqlite3_stmt *st)
{
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc == SQLITE_DONE)
        return 0;
    if (rc == SQLITE_CONSTRAINT)
        return DB_CONFLICT;
    log_error("db: %s", sqlite3_errmsg(d->h));
    return -1;
}

#define LOCK(d) mutex_lock(&(d)->mu)
#define UNLOCK(d) mutex_unlock(&(d)->mu)

/* ---- users ---- */

#define USER_COLS                                                                                         \
    "cid, password_hash, first_name, last_name, email, network_rating, pilot_rating, created_at, updated_at, " \
    "token_epoch"

static void read_user(sqlite3_stmt *st, db_user *u)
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

int db_user_get(db *d, int cid, db_user *out)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT " USER_COLS " FROM users WHERE cid = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        read_user(st, out);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : rc == SQLITE_DONE ? DB_NOT_FOUND : -1;
}

static int user_insert(db *d, db_user *u, int keep);

int db_user_create(db *d, db_user *u) { return user_insert(d, u, 0); }

int db_user_import(db *d, const db_user *u)
{
    db_user copy = *u;
    if (u->cid <= 0)
        return -1;
    return user_insert(d, &copy, 1);
}

int db_begin(db *d) { return exec(d, "BEGIN IMMEDIATE"); }
int db_commit(db *d) { return exec(d, "COMMIT"); }
int db_rollback(db *d) { return exec(d, "ROLLBACK"); }

/* keep: insert cid, timestamps and token epoch exactly as given (import);
 * otherwise stamp the times and pick a random epoch. */
static int user_insert(db *d, db_user *u, int keep)
{
    sqlite3_stmt *st;
    int rc;
    if (!keep && u->token_epoch == 0) {
        /* Start at a random nonzero epoch: 0 is what Go-issued tokens carry,
         * and a CID recreated after deletion (first-boot admin, migration)
         * must not accept the old account's unexpired tokens. */
        unsigned char r[4];
        if (crypto_random(r, sizeof r) != 0)
            return -1;
        u->token_epoch = (int)(((uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3]) &
                               0x3fffffffu) + 1;
    }
    LOCK(d);
    st = prep(d, "INSERT INTO users (cid, password_hash, first_name, last_name, email, network_rating, "
                 "pilot_rating, created_at, updated_at, token_epoch) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    if (!keep)
        u->created_at = u->updated_at = now_unix();
    if (u->cid > 0)
        sqlite3_bind_int(st, 1, u->cid);
    else
        sqlite3_bind_null(st, 1);
    sqlite3_bind_text(st, 2, u->password_hash, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, u->first_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, u->last_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 5, u->email, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 6, u->network_rating);
    sqlite3_bind_int(st, 7, u->pilot_rating);
    sqlite3_bind_int64(st, 8, u->created_at);
    sqlite3_bind_int64(st, 9, u->updated_at);
    sqlite3_bind_int(st, 10, u->token_epoch);
    rc = step_done(d, st);
    if (rc == 0)
        u->cid = (int)sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

int db_user_update(db *d, const db_user *u)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "UPDATE users SET password_hash = ?, first_name = ?, last_name = ?, email = ?, "
                 "network_rating = ?, pilot_rating = ?, updated_at = ?, token_epoch = ? WHERE cid = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_text(st, 1, u->password_hash, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, u->first_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, u->last_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, u->email, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 5, u->network_rating);
    sqlite3_bind_int(st, 6, u->pilot_rating);
    sqlite3_bind_int64(st, 7, now_unix());
    sqlite3_bind_int(st, 8, u->token_epoch);
    sqlite3_bind_int(st, 9, u->cid);
    rc = step_done(d, st);
    if (rc == 0 && sqlite3_changes(d->h) == 0)
        rc = DB_NOT_FOUND;
    UNLOCK(d);
    return rc;
}

int db_user_delete(db *d, int cid)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "DELETE FROM users WHERE cid = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    rc = step_done(d, st);
    if (rc == 0 && sqlite3_changes(d->h) == 0)
        rc = DB_NOT_FOUND;
    UNLOCK(d);
    return rc;
}

int db_user_count(db *d, int *out)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT count(*) FROM users");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *out = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : -1;
}

/* CID prefix by substr, not LIKE: '%' and '_' in a query are literal. */
#define USER_FILTER                                                                                            \
    " WHERE ?1 = '' OR substr(CAST(cid AS TEXT), 1, length(?1)) = ?1 "                                        \
    "OR instr(lower(first_name || ' ' || last_name), lower(?1)) OR instr(lower(email), lower(?1))"

int db_user_list(db *d, const char *query, int offset, db_user *out, int cap, int *n, int *total)
{
    sqlite3_stmt *st;
    int rc;
    *n = 0;
    *total = 0;
    LOCK(d);
    st = prep(d, "SELECT count(*) FROM users" USER_FILTER);
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_text(st, 1, query, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW)
        *total = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    st = prep(d, "SELECT " USER_COLS " FROM users" USER_FILTER " ORDER BY cid LIMIT ?2 OFFSET ?3");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_text(st, 1, query, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, cap);
    sqlite3_bind_int(st, 3, offset);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
        read_user(st, &out[(*n)++]);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_DONE || rc == SQLITE_ROW ? 0 : -1;
}

/* ---- config ---- */

int db_config_get(db *d, const char *key, char *out, size_t cap)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT value FROM config WHERE key = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        col_text(st, 0, out, cap);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : rc == SQLITE_DONE ? DB_NOT_FOUND : -1;
}

int db_config_set(db *d, const char *key, const char *value)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "INSERT INTO config (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, value, -1, SQLITE_STATIC);
    rc = step_done(d, st);
    UNLOCK(d);
    return rc;
}

int db_config_each(db *d, void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT key, value FROM config ORDER BY key");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        fn(ctx, (const char *)sqlite3_column_text(st, 0), (const char *)sqlite3_column_text(st, 1));
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_DONE ? 0 : -1;
}

/* ---- web sessions ---- */

int db_session_create(db *d, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                      long long expires_at)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "INSERT INTO web_sessions (id_hash, cid, csrf, expires_at) VALUES (?, ?, ?, ?)");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_blob(st, 1, id_hash, 32, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, cid);
    sqlite3_bind_blob(st, 3, csrf, 32, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, expires_at);
    rc = step_done(d, st);
    UNLOCK(d);
    return rc;
}

int db_session_get(db *d, const unsigned char id_hash[32], int *cid, unsigned char csrf[32], long long *expires_at)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT cid, csrf, expires_at FROM web_sessions WHERE id_hash = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_blob(st, 1, id_hash, 32, SQLITE_STATIC);
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *cid = sqlite3_column_int(st, 0);
        if (sqlite3_column_bytes(st, 1) == 32)
            memcpy(csrf, sqlite3_column_blob(st, 1), 32);
        else
            memset(csrf, 0, 32);
        *expires_at = sqlite3_column_int64(st, 2);
    }
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : rc == SQLITE_DONE ? DB_NOT_FOUND : -1;
}

static int delete_where(db *d, const char *sql, const void *blob, long long v)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, sql);
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    if (blob)
        sqlite3_bind_blob(st, 1, blob, 32, SQLITE_STATIC);
    else
        sqlite3_bind_int64(st, 1, v);
    rc = step_done(d, st);
    UNLOCK(d);
    return rc;
}

int db_session_delete(db *d, const unsigned char id_hash[32])
{
    return delete_where(d, "DELETE FROM web_sessions WHERE id_hash = ?", id_hash, 0);
}

int db_session_delete_cid(db *d, int cid) { return delete_where(d, "DELETE FROM web_sessions WHERE cid = ?", NULL, cid); }

int db_session_purge(db *d, long long now)
{
    return delete_where(d, "DELETE FROM web_sessions WHERE expires_at < ?", NULL, now);
}

/* ---- API tokens ---- */

int db_token_create(db *d, int cid, const char *name, const unsigned char hash[32], long long expires_at,
                    long long *id)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "INSERT INTO api_tokens (cid, name, token_hash, created_at, expires_at) VALUES (?, ?, ?, ?, ?)");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_blob(st, 3, hash, 32, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, now_unix());
    if (expires_at > 0)
        sqlite3_bind_int64(st, 5, expires_at);
    else
        sqlite3_bind_null(st, 5);
    rc = step_done(d, st);
    if (rc == 0 && id)
        *id = sqlite3_last_insert_rowid(d->h);
    UNLOCK(d);
    return rc;
}

static void read_token(sqlite3_stmt *st, db_token *t)
{
    memset(t, 0, sizeof *t);
    t->id = sqlite3_column_int64(st, 0);
    t->cid = sqlite3_column_int(st, 1);
    col_text(st, 2, t->name, sizeof t->name);
    t->created_at = sqlite3_column_int64(st, 3);
    t->expires_at = sqlite3_column_int64(st, 4);
    t->last_used_at = sqlite3_column_int64(st, 5);
}

int db_token_find(db *d, const unsigned char hash[32], long long now, db_token *out)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "UPDATE api_tokens SET last_used_at = ?2 WHERE token_hash = ?1 AND "
                 "(expires_at IS NULL OR expires_at > ?2) "
                 "RETURNING id, cid, name, created_at, expires_at, last_used_at");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_blob(st, 1, hash, 32, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, now);
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        read_token(st, out);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : rc == SQLITE_DONE ? DB_NOT_FOUND : -1;
}

int db_token_list(db *d, int cid, db_token *out, int cap, int *n)
{
    sqlite3_stmt *st;
    int rc;
    *n = 0;
    LOCK(d);
    st = prep(d, "SELECT id, cid, name, created_at, expires_at, last_used_at FROM api_tokens "
                 "WHERE cid = ? ORDER BY id");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW && *n < cap)
        read_token(st, &out[(*n)++]);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_DONE || rc == SQLITE_ROW ? 0 : -1;
}

int db_token_delete(db *d, long long id, int cid)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "DELETE FROM api_tokens WHERE id = ? AND cid = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int(st, 2, cid);
    rc = step_done(d, st);
    if (rc == 0 && sqlite3_changes(d->h) == 0)
        rc = DB_NOT_FOUND;
    UNLOCK(d);
    return rc;
}

int db_token_purge(db *d, long long now)
{
    return delete_where(d, "DELETE FROM api_tokens WHERE expires_at > 0 AND expires_at < ?", NULL, now);
}

int db_token_delete_cid(db *d, int cid) { return delete_where(d, "DELETE FROM api_tokens WHERE cid = ?", NULL, cid); }

int db_token_count(db *d, int cid, int *out)
{
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "SELECT count(*) FROM api_tokens WHERE cid = ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *out = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    UNLOCK(d);
    return rc == SQLITE_ROW ? 0 : -1;
}

int db_session_delete_cid_except(db *d, int cid, const unsigned char keep[32])
{
    static const unsigned char none[32];
    sqlite3_stmt *st;
    int rc;
    LOCK(d);
    st = prep(d, "DELETE FROM web_sessions WHERE cid = ? AND id_hash != ?");
    if (st == NULL) {
        UNLOCK(d);
        return -1;
    }
    sqlite3_bind_int(st, 1, cid);
    sqlite3_bind_blob(st, 2, keep ? keep : none, 32, SQLITE_STATIC);
    rc = step_done(d, st);
    UNLOCK(d);
    return rc;
}
