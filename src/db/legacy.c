/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reader for SQLite databases from earlier openfsd releases (see legacy.h).
 *
 * The schemas differ by release, so the query is built from the columns the
 * users table actually has:
 *   v1.0 betas  users(cid, password, first_name, last_name, network_rating), config
 *   dev line    the same plus users.pilot_rating and cluster_nodes
 *   v0.1-alpha  MySQL only; its columns are handled here too in case a copy
 *               was converted to SQLite
 */
#include "db/legacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "sqlite3.h"

enum { C_PASSWORD_HASH, C_PASSWORD, C_FSD_PASSWORD, C_FIRST, C_LAST, C_EMAIL, C_RATING, C_PILOT, C_CREATED,
       C_UPDATED, N_COLS };
static const char *const col_names[N_COLS] = {"password_hash", "password",   "fsd_password",
                                              "first_name",    "last_name",  "email",
                                              "network_rating", "pilot_rating", "created_at",
                                              "updated_at"};

static void put_kind(char *out, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

static int has_table(sqlite3 *h, const char *name)
{
    sqlite3_stmt *st;
    int found = 0;
    if (sqlite3_prepare_v2(h, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?", -1, &st, NULL) !=
        SQLITE_OK)
        return 0;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return found;
}

static int user_columns(sqlite3 *h, int have[N_COLS])
{
    sqlite3_stmt *st;
    int i, rc;
    memset(have, 0, N_COLS * sizeof have[0]);
    if (sqlite3_prepare_v2(h, "SELECT name FROM pragma_table_info('users')", -1, &st, NULL) != SQLITE_OK)
        return -1;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(st, 0);
        for (i = 0; name && i < N_COLS; i++)
            if (strcmp(name, col_names[i]) == 0)
                have[i] = 1;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

/* A text column: as-is if present (NULL as ''), else the given literal. */
static void sel_text(buf *q, const int have[N_COLS], int c, const char *missing)
{
    buf_puts(q, ", ");
    if (have[c]) {
        buf_puts(q, "COALESCE(CAST(");
        buf_puts(q, col_names[c]);
        buf_puts(q, " AS TEXT), '')");
    } else {
        buf_puts(q, missing);
    }
}

/* A timestamp column, stored as unix seconds or as SQL datetime text. */
static void sel_time(buf *q, const int have[N_COLS], int c)
{
    buf_puts(q, ", ");
    if (!have[c]) {
        buf_puts(q, "0");
        return;
    }
    buf_puts(q, "COALESCE(CASE typeof(");
    buf_puts(q, col_names[c]);
    buf_puts(q, ") WHEN 'integer' THEN ");
    buf_puts(q, col_names[c]);
    buf_puts(q, " ELSE CAST(strftime('%s', ");
    buf_puts(q, col_names[c]);
    buf_puts(q, ") AS INTEGER) END, 0)");
}

static void col_copy(sqlite3_stmt *st, int i, char *out, size_t cap, int *cut)
{
    const unsigned char *t = sqlite3_column_text(st, i);
    size_t n = (size_t)sqlite3_column_bytes(st, i);
    if (t == NULL)
        n = 0;
    if (n >= cap) {
        n = cap - 1;
        *cut = 1;
    }
    if (n)
        memcpy(out, t, n);
    out[n] = '\0';
}

static int read_users(sqlite3 *h, const int have[N_COLS], const legacy_sink *sink)
{
    sqlite3_stmt *st;
    legacy_user u;
    buf q;
    int rc;
    buf_init(&q, 4096);
    buf_puts(&q, "SELECT cid");
    sel_text(&q, have, C_PASSWORD, "''");
    sel_text(&q, have, C_FSD_PASSWORD, "''");
    sel_text(&q, have, C_FIRST, "''");
    sel_text(&q, have, C_LAST, "''");
    sel_text(&q, have, C_EMAIL, "''");
    buf_puts(&q, have[C_RATING] ? ", COALESCE(network_rating, 1)" : ", 1");
    buf_puts(&q, have[C_PILOT] ? ", COALESCE(pilot_rating, 0)" : ", 0");
    sel_time(&q, have, C_CREATED);
    sel_time(&q, have, C_UPDATED);
    buf_puts(&q, " FROM users ORDER BY cid");
    buf_putc(&q, '\0');
    if (q.err || sqlite3_prepare_v2(h, q.p, -1, &st, NULL) != SQLITE_OK) {
        log_error("migrate: reading users: %s", sqlite3_errmsg(h));
        buf_free(&q);
        return -1;
    }
    buf_free(&q);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        memset(&u, 0, sizeof u);
        u.cid = sqlite3_column_int64(st, 0);
        col_copy(st, 1, u.password, sizeof u.password, &u.cut);
        col_copy(st, 2, u.fsd_password, sizeof u.fsd_password, &u.cut);
        col_copy(st, 3, u.first_name, sizeof u.first_name, &u.cut);
        col_copy(st, 4, u.last_name, sizeof u.last_name, &u.cut);
        col_copy(st, 5, u.email, sizeof u.email, &u.cut);
        u.network_rating = sqlite3_column_int64(st, 6);
        u.pilot_rating = sqlite3_column_int64(st, 7);
        u.created_at = sqlite3_column_int64(st, 8);
        u.updated_at = sqlite3_column_int64(st, 9);
        if (sink->user(sink->ctx, &u) != 0) {
            sqlite3_finalize(st);
            return -1;
        }
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        log_error("migrate: reading users: %s", sqlite3_errmsg(h));
        return -1;
    }
    return 0;
}

static int read_config(sqlite3 *h, const legacy_sink *sink)
{
    sqlite3_stmt *st;
    int rc;
    if (!has_table(h, "config"))
        return 0;
    if (sqlite3_prepare_v2(h, "SELECT COALESCE(key, ''), COALESCE(value, '') FROM config ORDER BY key", -1, &st,
                           NULL) != SQLITE_OK) {
        log_error("migrate: reading config: %s", sqlite3_errmsg(h));
        return -1;
    }
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (sink->config(sink->ctx, (const char *)sqlite3_column_text(st, 0),
                         (const char *)sqlite3_column_text(st, 1)) != 0) {
            sqlite3_finalize(st);
            return -1;
        }
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        log_error("migrate: reading config: %s", sqlite3_errmsg(h));
        return -1;
    }
    return 0;
}

static int nonempty_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    int c;
    if (f == NULL)
        return 0;
    c = getc(f);
    fclose(f);
    return c != EOF;
}

/* path + suffix. 0, or -1 if it does not fit. */
static int with_suffix(const char *path, const char *suffix, char *out, size_t cap)
{
    size_t a = strlen(path), b = strlen(suffix);
    if (a + b + 1u > cap)
        return -1;
    memcpy(out, path, a);
    memcpy(out + a, suffix, b + 1u);
    return 0;
}

static int copy_file(const char *from, const char *to)
{
    char block[16384];
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    size_t n;
    int rc = -1;
    if (out != NULL) {
        while ((n = fread(block, 1, sizeof block, in)) > 0)
            if (fwrite(block, 1, n, out) != n)
                break;
        rc = n == 0 && !ferror(in) ? 0 : -1;
        if (fclose(out) != 0)
            rc = -1;
    }
    if (in)
        fclose(in);
    return rc;
}

static void scratch_remove(const char *scratch)
{
    char p[4096];
    if (scratch == NULL)
        return;
    remove(scratch);
    if (with_suffix(scratch, "-wal", p, sizeof p) == 0)
        remove(p);
    if (with_suffix(scratch, "-shm", p, sizeof p) == 0)
        remove(p);
}

static void log_damaged(const char *path)
{
    log_error("migrate: %s is damaged. Use a copy from before the damage, or save what is readable with "
              "sqlite3 OLD.db .recover | sqlite3 SAVED.db and bring over SAVED.db", path);
}

/* A damaged file must not lose accounts quietly. */
static int intact(sqlite3 *h)
{
    sqlite3_stmt *st = NULL;
    const char *r = NULL;
    int ok = sqlite3_prepare_v2(h, "PRAGMA quick_check(1)", -1, &st, NULL) == SQLITE_OK &&
             sqlite3_step(st) == SQLITE_ROW && (r = (const char *)sqlite3_column_text(st, 0)) != NULL &&
             strcmp(r, "ok") == 0;
    sqlite3_finalize(st);
    return ok;
}

/* The database and its -wal copied to scratch, where SQLite can replay the
 * -wal. */
static sqlite3 *open_copy(const char *path, const char *scratch)
{
    char from[4096], to[4096];
    sqlite3 *h = NULL;
    scratch_remove(scratch);
    if (with_suffix(path, "-wal", from, sizeof from) != 0 || with_suffix(scratch, "-wal", to, sizeof to) != 0 ||
        copy_file(path, scratch) != 0 || copy_file(from, to) != 0) {
        log_error("migrate: cannot copy %s to %s (is the disk full, or its directory not writable?)", path, scratch);
        return NULL;
    }
    if (sqlite3_open_v2(scratch, &h, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        log_error("migrate: open a copy of %s: %s", path, h ? sqlite3_errmsg(h) : "out of memory");
        sqlite3_close(h);
        return NULL;
    }
    return h;
}

/* Open read-only. A WAL-mode database (as v1.0 wrote) needs a writable
 * directory for its -shm index, which a read-only mount of the old volume
 * lacks. With no -wal file there is nothing outside the main file, so it can
 * then be opened as immutable instead; with one, a copy is read. */
static sqlite3 *open_ro(const char *path, const char *scratch, int quiet)
{
    sqlite3 *h = NULL;
    buf uri;
    const char *c;
    int have_wal;
    if (sqlite3_open_v2(path, &h, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_exec(h, "SELECT count(*) FROM sqlite_master", NULL, NULL, NULL) == SQLITE_OK)
        return h;
    sqlite3_close(h);
    h = NULL;

    buf_init(&uri, 8192);
    buf_puts(&uri, path);
    buf_puts(&uri, "-wal");
    buf_putc(&uri, '\0');
    have_wal = uri.err || nonempty_file(uri.p);
    if (have_wal && !quiet) {
        buf_free(&uri);
        if (scratch != NULL)
            return open_copy(path, scratch);
        log_error("migrate: %s cannot be read where it is, and its -wal file holds recent changes; stop the "
                  "old server and run the migration with the database in a writable directory",
                  path);
        return NULL;
    }

    /* file: URI with the characters URIs reserve percent-encoded */
    buf_reset(&uri);
    buf_puts(&uri, "file:");
    for (c = path; *c; c++) {
        if (*c == '%' || *c == '?' || *c == '#') {
            static const char hex[] = "0123456789ABCDEF";
            buf_putc(&uri, '%');
            buf_putc(&uri, hex[(unsigned char)*c >> 4]);
            buf_putc(&uri, hex[(unsigned char)*c & 15]);
        } else {
            buf_putc(&uri, *c == '\\' ? '/' : *c);
        }
    }
    buf_puts(&uri, "?immutable=1");
    buf_putc(&uri, '\0');
    if (uri.err || sqlite3_open_v2(uri.p, &h, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) != SQLITE_OK ||
        sqlite3_exec(h, "SELECT count(*) FROM sqlite_master", NULL, NULL, NULL) != SQLITE_OK) {
        int rc = h ? sqlite3_errcode(h) & 0xff : SQLITE_NOMEM;
        if (!quiet && (rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB))
            log_damaged(path);
        else if (!quiet)
            log_error("migrate: open %s: %s", path, h ? sqlite3_errmsg(h) : "out of memory");
        sqlite3_close(h);
        h = NULL;
    }
    buf_free(&uri);
    return h;
}

/* This release's databases carry a schema version in the file's header and
 * the older servers' never did, so most files are told apart without opening
 * them as databases. */
int legacy_detect(const char *path)
{
    unsigned char head[64];
    FILE *f = fopen(path, "rb");
    sqlite3 *h;
    int have[N_COLS], found;
    if (f == NULL)
        return 0;
    found = fread(head, 1, sizeof head, f) == sizeof head && memcmp(head, "SQLite format 3", 16) == 0 &&
            (head[60] | head[61] | head[62] | head[63]) == 0;
    fclose(f);
    if (!found)
        return 0;
    /* Not readable: an old one that is damaged. Reading it for real says so,
     * and what can be done. */
    h = open_ro(path, NULL, 1);
    if (h == NULL)
        return 1;
    sqlite3_busy_timeout(h, 5000);
    found = user_columns(h, have) != 0 || (have[C_PASSWORD] && !have[C_PASSWORD_HASH]);
    sqlite3_close(h);
    return found;
}

int legacy_in_use(const char *path)
{
    sqlite3 *h = NULL;
    int rc, one = 0;
    /* A connection that asks for exclusive locking before it reads a WAL
     * database needs the whole file for itself, and every other connection
     * to one holds a shared lock for as long as it is open. The checkpoint
     * at close is off, so nothing is written. */
    if (sqlite3_open_v2(path, &h, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        sqlite3_close(h);
        return 0;
    }
    sqlite3_db_config(h, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, &one);
    sqlite3_busy_timeout(h, 1000);
    rc = sqlite3_exec(h, "PRAGMA locking_mode = EXCLUSIVE", NULL, NULL, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(h, "SELECT count(*) FROM sqlite_master", NULL, NULL, NULL);
    sqlite3_close(h);
    return (rc & 0xff) == SQLITE_BUSY;
}

struct legacy_lock {
    sqlite3 *h;
    char path[4096];
};

legacy_lock *legacy_lock_take(const char *path, int wait_ms, int *busy)
{
    legacy_lock *l = calloc(1, sizeof *l);
    int tries;
    *busy = 0;
    if (l == NULL || strlen(path) >= sizeof l->path) {
        free(l);
        return NULL;
    }
    memcpy(l->path, path, strlen(path) + 1u);
    /* The holder before us removes the file. Whatever we then have open is not
     * the file others find under that name, and SQLite may refuse to lock it,
     * so begin again with a new one. Nobody can win that race for long. */
    for (tries = 0; tries < 1000; tries++) {
        int rc, moved = 0;
        rc = sqlite3_open_v2(path, &l->h, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
        if (rc == SQLITE_OK) {
            sqlite3_busy_timeout(l->h, wait_ms);
            rc = sqlite3_exec(l->h, "BEGIN EXCLUSIVE", NULL, NULL, NULL);
            if (sqlite3_file_control(l->h, "main", SQLITE_FCNTL_HAS_MOVED, &moved) != SQLITE_OK)
                moved = 0;
        }
        if (rc == SQLITE_OK && !moved)
            return l;
        sqlite3_close(l->h);
        if (!moved) {
            *busy = (rc & 0xff) == SQLITE_BUSY;
            break;
        }
    }
    free(l);
    return NULL;
}

void legacy_lock_drop(legacy_lock *l)
{
    int gone;
    if (l == NULL)
        return;
    /* Removed while it is still held, so that nobody takes a lock on a file
     * about to go. Windows cannot remove an open file; there, a file somebody
     * else has opened since stays, for them to remove. */
    gone = remove(l->path) == 0;
    sqlite3_close(l->h);
    if (!gone)
        remove(l->path);
    free(l);
}

int legacy_read_sqlite(const char *path, const char *scratch, const legacy_sink *sink, char *kind, size_t kind_cap)
{
    sqlite3 *h;
    int have[N_COLS], rc;
    put_kind(kind, kind_cap, "");
    h = open_ro(path, scratch, 0);
    if (h == NULL) {
        scratch_remove(scratch);
        return -1;
    }
    sqlite3_busy_timeout(h, 5000);
    if (user_columns(h, have) != 0) {
        rc = sqlite3_errcode(h) & 0xff;
        if (rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB)
            log_damaged(path);
        else
            log_error("migrate: %s: %s", path, sqlite3_errmsg(h));
        rc = -1;
    } else if (have[C_PASSWORD_HASH] || !have[C_PASSWORD]) {
        rc = LEGACY_NOT_LEGACY;
    } else if (!intact(h)) {
        log_damaged(path);
        rc = -1;
    } else {
        if (have[C_FSD_PASSWORD])
            put_kind(kind, kind_cap, "openfsd v0.1 (SQLite)");
        else if (have[C_PILOT] || has_table(h, "cluster_nodes"))
            put_kind(kind, kind_cap, "openfsd Go dev line (SQLite or rqlite)");
        else
            put_kind(kind, kind_cap, "openfsd v1.0 (SQLite)");
        /* One read transaction, so users and config come from the same moment
         * even if the old server is still writing. */
        rc = sqlite3_exec(h, "BEGIN", NULL, NULL, NULL) == SQLITE_OK && read_users(h, have, sink) == 0 &&
                     read_config(h, sink) == 0
                 ? 0
                 : -1;
        sqlite3_exec(h, "COMMIT", NULL, NULL, NULL);
    }
    sqlite3_close(h);
    scratch_remove(scratch);
    return rc;
}
