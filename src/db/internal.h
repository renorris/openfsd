/* The SQLite store's connection, shared by db.c and backup.c. */
#ifndef OPENFSD_DB_INTERNAL_H
#define OPENFSD_DB_INTERNAL_H

#include "core/thread.h"
#include "db/db.h"
#include "sqlite3.h"

struct db {
    sqlite3 *h;
    mutex_t mu; /* one statement at a time on h */
};

#endif
