/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Environment variables of the older (Go) openfsd servers.
 *
 * An operator who moves a customised compose file, unit or script to this
 * release leaves these set. The ones with an equivalent here are used when
 * the setting itself (OPENFSD_*, or its flag) is not given, and the server
 * logs each one it uses and what it is called now. Pure: the environment
 * comes from the caller.
 */
#ifndef OPENFSD_APP_OLDENV_H
#define OPENFSD_APP_OLDENV_H

typedef struct {
    const char *fsd_listen; /* FSD_LISTEN_ADDRS: ":6809" or a comma-separated list */
    const char *http_addr;  /* LISTEN_ADDR of the old web server */
    const char *idle_s;     /* CONNECTION_TIMEOUT_SECONDS */
    char db[1024];          /* the SQLite file DATABASE_SOURCE_NAME names; "" if none */
    int other_db;           /* 1: DATABASE_DRIVER names PostgreSQL */
    char unused[256];       /* names of the ones set that nothing needs any more, ", " between them */
} oldenv;

typedef const char *(*oldenv_get)(void *ctx, const char *name);

/* Unset (or empty) variables leave NULL or "". Returns 1 if any variable
 * of an older server is set. */
int oldenv_read(oldenv *e, oldenv_get get, void *ctx);

#endif
