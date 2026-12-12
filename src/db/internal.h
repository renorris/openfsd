/* The SQLite store's connection, shared by db.c and backup.c. */
#ifndef OPENFSD_DB_INTERNAL_H
#define OPENFSD_DB_INTERNAL_H

#include "core/thread.h"
#include "db/db.h"
#include "sqlite3.h"
#include "store/backend.h"

typedef struct db {
    store base; /* first: a store * of the SQLite backend is a db * */
    sqlite3 *h;
    mutex_t mu; /* one statement at a time on h */
    int readonly;
} db;

/* Bring the schema up to date (also after a snapshot image of an older
 * schema replaced the database). Lock held or no other user yet. 0 ok. */
int db_migrate(db *d);

#endif
