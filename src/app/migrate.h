/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Move data into a new database: from an earlier openfsd release, or
 * between this release's storage backends (SQLite <-> PostgreSQL).
 *
 * Sources:
 *   - this release's database, SQLite or PostgreSQL: every table is copied
 *     as is (IDs, hashes, sessions, tokens, settings) inside one read
 *     snapshot, then verified row for row against the source;
 *   - a SQLite database from the Go v1.0 betas or the Go dev line (an rqlite
 *     backup is one), read directly and never modified;
 *   - a JSON-lines export from tools/legacy-export.sh, for PostgreSQL (v1.0)
 *     and MySQL (v0.1-alpha) deployments.
 *
 * Accounts keep their CID, bcrypt hash, names and ratings. Server settings
 * with an equivalent here are kept, including the JWT secret, so sessions
 * and tokens issued by the old server stay valid.
 *
 * Targets: a SQLite file that must not exist yet, or a PostgreSQL database
 * (postgres:// URL) that holds no openfsd rows yet. Everything is written in
 * one transaction.
 */
#ifndef OPENFSD_APP_MIGRATE_H
#define OPENFSD_APP_MIGRATE_H

#include "core/buf.h"
#include "store/store.h"

typedef enum {
    MIGRATE_PW_FSD, /* v0.1 kept a web and an FSD hash: import the FSD one (default) */
    MIGRATE_PW_WEB
} migrate_pw;

typedef struct {
    const char *source; /* a database (file or URL) or JSON-lines export; "-" reads an export from stdin */
    const char *target; /* the new database: a SQLite path or a PostgreSQL URL */
    int dry_run;        /* validate and report, write nothing */
    migrate_pw password;
} migrate_opts;

/* Returns 0 and appends a human-readable report to `report`, or -1 (logged)
 * with nothing written. */
int migrate_run(const migrate_opts *o, buf *report);

/* Copy every table of src into dst (which should be empty), then read both
 * back and compare every row. Appends per-table row counts. 0 or -1. */
int migrate_copy(store *src, store *dst, buf *report);
/* 0 if a and b hold exactly the same rows, 1 if not (tables that differ
 * are listed in report, which may be NULL), -1 on error. */
int migrate_verify(store *a, store *b, buf *report);

#endif
