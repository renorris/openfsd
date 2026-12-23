/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The SQLite storage backend (see store/store.h for the interface).
 *
 * One connection guarded by a mutex; every op is thread-safe. The database
 * file is created owner-only (see SQLITE_FLAGS in the Makefile), runs in WAL
 * mode with foreign keys and secure_delete on, and is migrated forward on
 * open. A database written by an earlier openfsd release (no user_version)
 * is refused untouched with a pointer to `openfsd migrate`.
 */
#ifndef OPENFSD_DB_DB_H
#define OPENFSD_DB_DB_H

#include "store/store.h"

/* PRAGMA user_version this binary migrates to. */
#define DB_SCHEMA_VERSION 7

/* o->spec is the file path (":memory:" works). NULL on failure (logged). */
store *sqlite_store_open(const store_options *o);

/* The schema version that goes with a compatibility level (core/compat.h):
 * the schema a replicated group's databases have while the group runs at
 * that level. -1 for a level this binary does not know. */
int db_schema_for_level(int level);

#endif
