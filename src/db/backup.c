/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Online backup (sqlite3_backup_*), integrity checks and the health probe. */
#include "db/backup.h"

#include <stdio.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "db/internal.h"
#include "text/server.h"

/* Pages copied per step: with 4 KiB pages, 16 MiB. A typical openfsd
 * database fits in one step, which copies a single consistent snapshot. */
#define STEP_PAGES 4096
/* A write between two steps makes SQLite restart the copy. After this many
 * restarts the rest is copied in one step (one read transaction, which in
 * WAL mode does not block writers). */
#define MAX_RESTARTS 3
#define BUSY_RETRIES 500

/* A message cut at the limit is still worth showing. */
static void set_err(char *err, size_t cap, const char *s)
{
    snprintf(err, cap, "%s", s);
}

/* First row of a PRAGMA that answers "ok" when all is well. */
static int pragma_ok(sqlite3 *h, const char *sql, text_lang lang, char *msg, size_t cap)
{
    sqlite3_stmt *st;
    int ok = 0;
    if (sqlite3_prepare_v2(h, sql, -1, &st, NULL) != SQLITE_OK) {
        set_err(msg, cap, sqlite3_errmsg(h));
        return -1;
    }
    if (sqlite3_step(st) == SQLITE_ROW) {
        const char *t = (const char *)sqlite3_column_text(st, 0);
        ok = t && strcmp(t, "ok") == 0;
        if (!ok)
            set_err(msg, cap, t ? t : TL(lang, server_db_backup_no_result));
    } else {
        set_err(msg, cap, sqlite3_errmsg(h));
    }
    sqlite3_finalize(st);
    return ok ? 0 : -1;
}

static long long db_size(sqlite3 *h)
{
    sqlite3_stmt *st;
    long long n = 0, sz = 0;
    if (sqlite3_prepare_v2(h, "PRAGMA page_count", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW)
            n = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(h, "PRAGMA page_size", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW)
            sz = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return n * sz;
}

/* Copy src into a new file at tmp. mu (may be NULL) is held around each
 * step when src is a connection other threads use. */
static int copy_to(sqlite3 *src, mutex_t *mu, const char *tmp, int (*cancel)(void *), void *ctx, long long *bytes,
                   text_lang lang, char *err, size_t cap)
{
    sqlite3 *dst = NULL;
    sqlite3_backup *b;
    int rc, pages = STEP_PAGES, restarts = 0, busy = 0, result = -1;
    int prev_remaining = -1;
    remove(tmp); /* a leftover from an interrupted run */
    if (sqlite3_open_v2(tmp, &dst, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        text_snprintf(err, cap, TL(lang, server_db_backup_cannot_create),
                      dst ? sqlite3_errmsg(dst) : TL(lang, server_db_backup_out_of_memory));
        sqlite3_close(dst);
        return -1;
    }
    b = sqlite3_backup_init(dst, "main", src, "main");
    if (b == NULL) {
        text_snprintf(err, cap, TL(lang, server_db_backup_cannot_begin), sqlite3_errmsg(dst));
        sqlite3_close(dst);
        remove(tmp);
        return -1;
    }
    for (;;) {
        if (cancel && cancel(ctx)) {
            result = DB_BACKUP_CANCELLED;
            break;
        }
        if (mu)
            mutex_lock(mu);
        rc = sqlite3_backup_step(b, pages);
        if (mu)
            mutex_unlock(mu);
        if (rc == SQLITE_DONE) {
            result = 0;
            break;
        }
        if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
            if (++busy > BUSY_RETRIES) {
                set_err(err, cap, TL(lang, server_db_backup_stayed_busy));
                break;
            }
            sqlite3_sleep(10);
            continue;
        }
        if (rc != SQLITE_OK) {
            text_snprintf(err, cap, TL(lang, server_db_backup_step_failed), sqlite3_errstr(rc));
            break;
        }
        {
            int remaining = sqlite3_backup_remaining(b);
            if (prev_remaining >= 0 && remaining > prev_remaining && ++restarts >= MAX_RESTARTS)
                pages = -1;
            prev_remaining = remaining;
        }
    }
    rc = sqlite3_backup_finish(b);
    if (result == 0 && rc != SQLITE_OK) {
        text_snprintf(err, cap, TL(lang, server_db_backup_finish_failed), sqlite3_errmsg(dst));
        result = -1;
    }
    if (result == 0) {
        char msg[256];
        /* One self-contained file: no -wal next to it to forget. */
        if (sqlite3_exec(dst, "PRAGMA journal_mode = DELETE", NULL, NULL, NULL) != SQLITE_OK) {
            text_snprintf(err, cap, TL(lang, server_db_backup_journal_mode_failed), sqlite3_errmsg(dst));
            result = -1;
        } else if (pragma_ok(dst, "PRAGMA quick_check", lang, msg, sizeof msg) != 0) {
            text_snprintf(err, cap, TL(lang, server_db_backup_check_failed), msg);
            result = -1;
        } else if (bytes) {
            *bytes = db_size(dst);
        }
    }
    if (sqlite3_close(dst) != SQLITE_OK && result == 0) {
        set_err(err, cap, TL(lang, server_db_backup_close_failed));
        result = -1;
    }
    if (result != 0)
        remove(tmp);
    return result;
}

/* tmp -> dest. rename() replaces dest atomically on POSIX; on Windows it
 * refuses an existing dest, so that one is removed first. */
static int put_in_place(const char *tmp, const char *dest, text_lang lang, char *err, size_t cap)
{
    if (rename(tmp, dest) == 0)
        return 0;
    remove(dest);
    if (rename(tmp, dest) == 0)
        return 0;
    text_snprintf(err, cap, TL(lang, server_db_backup_cannot_rename), dest);
    remove(tmp);
    return -1;
}

static int tmp_name(const char *dest, char *out, size_t cap, text_lang lang, char *err, size_t err_cap)
{
    size_t n = strlen(dest);
    if (n == 0 || n + 5 > cap) {
        set_err(err, err_cap, TL(lang, server_db_backup_path_too_long));
        return -1;
    }
    memcpy(out, dest, n);
    memcpy(out + n, ".tmp", 5);
    return 0;
}

static int backup_from(sqlite3 *src, mutex_t *mu, const char *dest, int (*cancel)(void *), void *ctx,
                       long long *bytes, text_lang lang, char *err, size_t cap)
{
    char tmp[4096];
    int rc;
    if (tmp_name(dest, tmp, sizeof tmp, lang, err, cap) != 0)
        return -1;
    rc = copy_to(src, mu, tmp, cancel, ctx, bytes, lang, err, cap);
    if (rc != 0)
        return rc;
    return put_in_place(tmp, dest, lang, err, cap);
}

static sqlite3 *open_ro(const char *path, text_lang lang, char *err, size_t cap)
{
    sqlite3 *h = NULL;
    if (sqlite3_open_v2(path, &h, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        snprintf(err, cap, "%s: %s", path, h ? sqlite3_errmsg(h) : TL(lang, server_db_backup_out_of_memory));
        sqlite3_close(h);
        return NULL;
    }
    sqlite3_busy_timeout(h, 5000);
    return h;
}

int db_backup(store *s, const char *dest, int (*cancel)(void *ctx), void *ctx, long long *bytes, char *err,
              size_t err_cap)
{
    db *d = (db *)(void *)s;
    const char *path;
    sqlite3 *src;
    int rc;
    if (strcmp(store_backend(s), "sqlite") != 0) {
        set_err(err, err_cap, TL(TEXT_ENGLISH, server_db_backup_only_sqlite));
        return -1;
    }
    path = sqlite3_db_filename(d->h, "main");
    if (path == NULL || path[0] == '\0') /* in memory: copy through the shared connection */
        return backup_from(d->h, &d->mu, dest, cancel, ctx, bytes, TEXT_ENGLISH, err, err_cap);
    /* A connection of our own: in WAL mode its reads never block the
     * server's writes, and the server's lock is never held. */
    src = open_ro(path, TEXT_ENGLISH, err, err_cap);
    if (src == NULL)
        return -1;
    rc = backup_from(src, NULL, dest, cancel, ctx, bytes, TEXT_ENGLISH, err, err_cap);
    sqlite3_close(src);
    return rc;
}

int db_backup_file(const char *src_path, const char *dest, long long *bytes, text_lang lang, char *err,
                   size_t err_cap)
{
    sqlite3 *src;
    int rc;
    char msg[256];
    src = open_ro(src_path, lang, err, err_cap);
    if (src == NULL)
        return -1;
    /* Refuse what is not a database before creating anything. */
    if (pragma_ok(src, "PRAGMA quick_check", lang, msg, sizeof msg) != 0) {
        snprintf(err, err_cap, "%s: %s", src_path, msg);
        sqlite3_close(src);
        return -1;
    }
    rc = backup_from(src, NULL, dest, NULL, NULL, bytes, lang, err, err_cap);
    sqlite3_close(src);
    return rc;
}

int db_check_file(const char *path, text_lang lang, char *msg, size_t cap)
{
    sqlite3 *h = open_ro(path, lang, msg, cap);
    int rc;
    if (h == NULL)
        return -1;
    rc = pragma_ok(h, "PRAGMA integrity_check", lang, msg, cap);
    sqlite3_close(h);
    return rc;
}

/* ---- replica snapshots ---- */

static db *as_sqlite(store *s)
{
    if (s == NULL || strcmp(store_backend(s), "sqlite") != 0)
        return NULL;
    return (db *)(void *)s;
}

int db_image(store *s, buf *out)
{
    db *d = as_sqlite(s);
    sqlite3_int64 sz = 0;
    unsigned char *p;
    if (d == NULL)
        return -1;
    mutex_lock(&d->mu);
    p = sqlite3_serialize(d->h, "main", &sz, 0);
    mutex_unlock(&d->mu);
    if (p == NULL || sz <= 0) {
        sqlite3_free(p);
        log_error(TE(server_db_log_no_image));
        return -1;
    }
    buf_put(out, p, (size_t)sz);
    sqlite3_free(p);
    return out->err ? -1 : 0;
}

int db_image_info(const void *image, size_t n, int *schema, int *level)
{
    const unsigned char *p = image;
    if (p == NULL || n < 100 || memcmp(p, "SQLite format 3", 16) != 0)
        return -1;
    *schema = (int)((uint32_t)p[60] << 24 | (uint32_t)p[61] << 16 | (uint32_t)p[62] << 8 | p[63]);
    *level = (int)((uint32_t)p[68] << 24 | (uint32_t)p[69] << 16 | (uint32_t)p[70] << 8 | p[71]);
    return *schema < 0 || *level < 0 ? -1 : 0;
}

int db_set_level(store *s, int schema, int level)
{
    db *d = as_sqlite(s);
    buf q;
    int rc;
    if (d == NULL || schema < 1 || schema > DB_SCHEMA_VERSION || level < 1)
        return -1;
    buf_init(&q, 64);
    buf_puts(&q, "PRAGMA application_id = ");
    buf_put_i64(&q, level);
    buf_putc(&q, '\0');
    mutex_lock(&d->mu);
    if (schema > d->target)
        d->target = schema;
    rc = q.err || db_migrate(d) != 0 || sqlite3_exec(d->h, q.p, NULL, NULL, NULL) != SQLITE_OK ? -1 : 0;
    mutex_unlock(&d->mu);
    buf_free(&q);
    if (rc != 0)
        log_error(TE(server_db_log_level_failed), schema, level);
    return rc;
}

int db_replace(store *s, const void *image, size_t n, int schema)
{
    db *d = as_sqlite(s);
    sqlite3 *mem = NULL;
    sqlite3_backup *b;
    unsigned char *copy;
    char msg[256];
    int rc = -1, step;
    if (d == NULL || n < 100 || n > (size_t)1 << 31)
        return -1;
    copy = sqlite3_malloc64((sqlite3_uint64)n);
    if (copy == NULL)
        return -1;
    memcpy(copy, image, n);
    /* An image of a WAL database: read it as a rollback-journal one. */
    copy[18] = 1;
    copy[19] = 1;
    if (sqlite3_open_v2(":memory:", &mem, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        sqlite3_free(copy);
        sqlite3_close(mem);
        return -1;
    }
    if (sqlite3_deserialize(mem, "main", copy, (sqlite3_int64)n, (sqlite3_int64)n,
                            SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_READONLY) != SQLITE_OK) {
        log_error(TE(server_db_log_image_rejected), sqlite3_errmsg(mem));
        sqlite3_close(mem);
        return -1;
    }
    if (pragma_ok(mem, "PRAGMA quick_check", TEXT_ENGLISH, msg, sizeof msg) != 0) {
        log_error(TE(server_db_log_image_damaged), msg);
        sqlite3_close(mem);
        return -1;
    }
    mutex_lock(&d->mu);
    b = sqlite3_backup_init(d->h, "main", mem, "main");
    if (b) {
        step = sqlite3_backup_step(b, -1);
        if (sqlite3_backup_finish(b) == SQLITE_OK && step == SQLITE_DONE)
            rc = 0;
    }
    if (rc != 0)
        log_error(TE(server_db_log_image_not_restored), sqlite3_errmsg(d->h));
    /* An image of an older schema: bring it up to the group's, the same way
     * on every member (migrations are deterministic). */
    if (schema > 0 && schema <= DB_SCHEMA_VERSION)
        d->target = schema;
    if (rc == 0 && db_migrate(d) != 0) {
        log_error(TE(server_db_log_image_not_migrated));
        rc = -1;
    }
    mutex_unlock(&d->mu);
    sqlite3_close(mem);
    return rc;
}

int db_replica_mode(store *s)
{
    db *d = as_sqlite(s);
    int rc;
    if (d == NULL)
        return -1;
    mutex_lock(&d->mu);
    rc = sqlite3_exec(d->h, "PRAGMA synchronous = OFF", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
    mutex_unlock(&d->mu);
    return rc;
}
