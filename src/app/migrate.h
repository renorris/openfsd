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
 * one transaction; a SQLite target is written beside its final name and
 * renamed once complete, so a run cut short leaves no half-filled database.
 */
#ifndef OPENFSD_APP_MIGRATE_H
#define OPENFSD_APP_MIGRATE_H

#include "core/buf.h"
#include "core/text.h"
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
    const char *const *set; /* "KEY=VALUE": server settings to use instead of the source's */
    size_t n_set;
    int json; /* report one JSON object for programs (openfsdctl) */
    text_lang lang;     /* of the report; 0, English, for one that goes to the log */
    int target_unnamed; /* leave out the line that names the target */
} migrate_opts;

/* Returns 0 and appends a report to `report` (for people, or with o->json
 * the object below), or -1 (logged) with nothing written.
 *
 *   {"source":"openfsd v1.0 (SQLite)","older":true,"accounts":4,"skipped":0,
 *    "administrators":[1],"settings":{"FSD_SERVER_IDENT":"...", ...}}
 *
 * The settings never include the token secret. */
int migrate_run(const migrate_opts *o, buf *report);

/* The setting an import from an older release leaves in the new database:
 * the release it came from. The server keeps the classic FSD port open to
 * everyone by default when it is there, since that network's users connect
 * with classic clients. */
#define MIGRATE_KEY_FROM "MIGRATED_FROM"

/* The server's own SQLite database at `path`, written by an older release:
 * convert it where it is. The new database takes the name `path`; the old
 * files are renamed, unchanged, to "<name>-old-server<ext>" (with a number
 * when that is taken), whose path goes to `kept`. Refused while another
 * process has the old database open. A conversion cut short at any point is
 * finished or started over by the next call.
 *
 * migrate_in_place_needed is the check alone. migrate_in_place returns 1
 * converted (the report as migrate_run's, in English, for the log), 0 nothing to convert, -1 (logged)
 * with the old database in place. */
int migrate_in_place_needed(const char *path);
int migrate_in_place(const char *path, char *kept, size_t kept_cap, buf *report);

/* Copy every table of src into dst (which should be empty), then read both
 * back and compare every row. Appends per-table row counts, for someone who
 * reads `lang`. 0 or -1. */
int migrate_copy(store *src, store *dst, text_lang lang, buf *report);
/* 0 if a and b hold exactly the same rows, 1 if not (tables that differ
 * are listed in report, which may be NULL), -1 on error. */
int migrate_verify(store *a, store *b, text_lang lang, buf *report);

#endif
