/* Online backups, integrity checks and the health probe for the SQLite
 * store. Every call may block: run them on worker threads or from the
 * command line, never on the event loop.
 */
#ifndef OPENFSD_DB_BACKUP_H
#define OPENFSD_DB_BACKUP_H

#include <stddef.h>

#include "db/db.h"

#define DB_BACKUP_CANCELLED 3

/* Copy the live database to `dest` with SQLite's online backup API while
 * the server keeps writing. The copy is written to dest + ".tmp", switched
 * to rollback-journal mode (one self-contained file), checked with PRAGMA
 * quick_check and only then renamed to dest, so dest is either absent or a
 * complete, consistent database. `cancel` (may be NULL) is polled between
 * steps; when it returns nonzero the copy is abandoned and
 * DB_BACKUP_CANCELLED returned. On success *bytes (may be NULL) is the
 * size of the copy. 0, DB_BACKUP_CANCELLED or -1 (message in err). */
int db_backup(db *d, const char *dest, int (*cancel)(void *ctx), void *ctx, long long *bytes, char *err,
              size_t err_cap);
/* The same from a database file that another process (a running server)
 * may be writing. The source is opened read-only and never migrated. */
int db_backup_file(const char *src, const char *dest, long long *bytes, char *err, size_t err_cap);
/* PRAGMA integrity_check on a file, opened read-only. 0 if it reports
 * "ok"; otherwise -1 and the first problem in msg. */
int db_check_file(const char *path, char *msg, size_t cap);
/* A trivial query under the connection lock: its time is the store's
 * latency as callers see it. 0 if the store answered. */
int db_ping(db *d);

#endif
