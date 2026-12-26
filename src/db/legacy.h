/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Read-only access to SQLite databases written by earlier openfsd releases:
 * the Go v1.0 betas, the unreleased Go dev line, and rqlite backups of it.
 * Rows are handed over raw; app/migrate.c validates and converts them.
 */
#ifndef OPENFSD_DB_LEGACY_H
#define OPENFSD_DB_LEGACY_H

#include <stddef.h>

#include "core/text.h"

/* Text fields longer than their buffer are cut, and `cut` is set. */
typedef struct {
    long long cid;
    char password[128];     /* bcrypt; v0.1 used it for the web only */
    char fsd_password[128]; /* v0.1 only: bcrypt for FSD logins; "" elsewhere */
    char first_name[512];
    char last_name[512];
    char email[512];
    long long network_rating;
    long long pilot_rating;
    long long created_at, updated_at; /* unix seconds; 0 = unknown */
    int cut;
} legacy_user;

typedef struct {
    void *ctx;
    /* Return nonzero to stop reading (the reader then returns -1). */
    int (*user)(void *ctx, const legacy_user *u);
    int (*config)(void *ctx, const char *key, const char *value);
} legacy_sink;

#define LEGACY_NOT_LEGACY 1 /* readable SQLite, but not an earlier openfsd */

/* Read every user and config row of the legacy database at `path`, opened
 * read-only. The name of the release it came from goes to `kind`. Returns 0,
 * LEGACY_NOT_LEGACY, or -1 (logged).
 *
 * The old server is often stopped hard and leaves recent changes in the
 * -wal file, which SQLite cannot read on a read-only mount. `scratch` (may be
 * NULL: refuse then) names a file that may be written: the database and its
 * -wal are copied there, read, and the copy removed. */
int legacy_read_sqlite(const char *path, const char *scratch, const legacy_sink *sink, text_ref *kind);

/* 1 if the file at `path` is a legacy openfsd database, also a damaged one
 * (legacy_read_sqlite says so), 0 if it is anything else or missing. Reads
 * only; quiet. */
int legacy_detect(const char *path);

/* 1 if another process has the WAL-mode database at `path` open (the old
 * server is running), 0 if not or if it cannot be told. Changes nothing in
 * the files. */
int legacy_in_use(const char *path);

/* A lock file, for work on a database's files that two processes must not do
 * at once (two servers started together on the same old database). It is
 * free again when the holder ends, however it ends. NULL when it cannot be
 * had within wait_ms: *busy is 1 if another process holds it, 0 if the file
 * cannot be made there. */
typedef struct legacy_lock legacy_lock;
legacy_lock *legacy_lock_take(const char *path, int wait_ms, int *busy);
void legacy_lock_drop(legacy_lock *l); /* removes the file; NULL is fine */

#endif
