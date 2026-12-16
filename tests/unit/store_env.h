/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The stores the tests run on.
 *
 * Backend 0 is SQLite in memory and always runs. Backend 1 is PostgreSQL:
 * only in a PG=1 build with OPENFSD_TEST_PG set to a libpq URL or key=value
 * conninfo. Each PostgreSQL store lives in a new schema of its own, dropped
 * again by tstore_close, so runs never see each other's rows.
 */
#ifndef OPENFSD_TEST_STORE_ENV_H
#define OPENFSD_TEST_STORE_ENV_H

#include "store/store.h"

typedef struct {
    store *s;
    int backend;
    char schema[48];
    char spec[1024];
} tstore;

/* 1, or 2 when PostgreSQL is configured. */
int tstore_backends(void);
const char *tstore_name(int backend);
/* NULL on failure (the caller records it). */
store *tstore_open(tstore *t, int backend);
/* Close, and drop a PostgreSQL store's schema. */
void tstore_close(tstore *t);

#endif
