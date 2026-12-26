/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Online backups and integrity checks for the SQLite store (the
 * readiness probe is store_ping, for every backend). Every call may block: run them on worker threads or from the
 * command line, never on the event loop.
 */
#ifndef OPENFSD_DB_BACKUP_H
#define OPENFSD_DB_BACKUP_H

#include <stddef.h>

#include "core/buf.h"
#include "core/text.h"
#include "db/db.h"

#define DB_BACKUP_CANCELLED 3

/* Copy the live database to `dest` with SQLite's online backup API while
 * the server keeps writing. The copy is written to dest + ".tmp", switched
 * to rollback-journal mode (one self-contained file), checked with PRAGMA
 * quick_check and only then renamed to dest, so dest is either absent or a
 * complete, consistent database. `cancel` (may be NULL) is polled between
 * steps; when it returns nonzero the copy is abandoned and
 * DB_BACKUP_CANCELLED returned. A store of another backend is refused (-1).
 * On success *bytes (may be NULL) is the
 * size of the copy. 0, DB_BACKUP_CANCELLED or -1 (message in err, in
 * English: it is for the log). */
int db_backup(store *d, const char *dest, int (*cancel)(void *ctx), void *ctx, long long *bytes, char *err,
              size_t err_cap);
/* The same from a database file that another process (a running server)
 * may be writing. The source is opened read-only and never migrated. The
 * message is in `lang`. */
int db_backup_file(const char *src, const char *dest, long long *bytes, text_lang lang, char *err, size_t err_cap);
/* PRAGMA integrity_check on a file, opened read-only. 0 if it reports
 * "ok"; otherwise -1 and the first problem in msg (our own words in `lang`). */
int db_check_file(const char *path, text_lang lang, char *msg, size_t cap);

/* Replicated SQLite (src/cluster/rsm.c) state machine snapshots. */

/* Append an image of the whole database (one consistent read) to out.
 * 0 ok, -1 on error or if out's limit is too small. */
int db_image(store *s, buf *out);
/* Replace the whole database with an image made by db_image (after a
 * quick_check of the image), then migrate it up to schema version `schema`
 * (an image of an older schema; one at or above it is left as it is).
 * Other threads may keep using the store; they see the old contents or the
 * new. 0 ok, -1 on error. */
int db_replace(store *s, const void *image, size_t n, int schema);
/* From an image's header, without opening it: its schema version
 * (user_version) and the compatibility level its group had recorded
 * (application_id; 0 before any was). 0, or -1 if it is not an image. */
int db_image_info(const void *image, size_t n, int *schema, int *level);
/* A replica's group raised its level: migrate up to schema version
 * `schema` and record the level in the database (application_id), so
 * images made from now on carry it. 0 ok, -1 on error. */
int db_set_level(store *s, int schema, int level);
/* Turn off fsync for a replica whose durability comes from the Raft log
 * (it is rebuilt from a snapshot and the log at every start). 0 ok. */
int db_replica_mode(store *s);

#endif
