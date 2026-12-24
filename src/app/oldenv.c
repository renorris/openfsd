/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The older servers' environment variables (see oldenv.h). */
#include "app/oldenv.h"

#include <stddef.h>
#include <string.h>

static const char *var(oldenv_get get, void *ctx, const char *name)
{
    const char *v = get(ctx, name);
    return v != NULL && v[0] != '\0' ? v : NULL;
}

/* The file in a Go SQLite source name: "/db/openfsd.db?_pragma=...",
 * "file:openfsd.db?mode=rw". An in-memory database has none. */
static void sqlite_path(const char *dsn, char *out, size_t cap)
{
    size_t n;
    out[0] = '\0';
    if (strncmp(dsn, "file:", 5) == 0) {
        dsn += 5;
        if (strncmp(dsn, "///", 3) == 0)
            dsn += 2;
    }
    n = strcspn(dsn, "?");
    if (n == 0 || n >= cap || strncmp(dsn, ":memory:", 8) == 0)
        return;
    memcpy(out, dsn, n);
    out[n] = '\0';
}

int oldenv_read(oldenv *e, oldenv_get get, void *ctx)
{
    static const char *const unused[] = {"DATABASE_AUTO_MIGRATE",    "DATABASE_MAX_CONNS",
                                         "NUM_METAR_WORKERS",        "SERVICE_HTTP_LISTEN_ADDR",
                                         "FSD_HTTP_SERVICE_ADDRESS", "LOG_DEBUG"};
    const char *driver = var(get, ctx, "DATABASE_DRIVER"), *dsn = var(get, ctx, "DATABASE_SOURCE_NAME");
    int web = var(get, ctx, "FSD_HTTP_SERVICE_ADDRESS") != NULL;
    size_t i, used = 0;
    memset(e, 0, sizeof *e);
    e->fsd_listen = var(get, ctx, "FSD_LISTEN_ADDRS");
    e->idle_s = var(get, ctx, "CONNECTION_TIMEOUT_SECONDS");
    /* A name anything might use: the old web server's only when one of the
     * variables that server could not run without is there too. */
    if (web || dsn != NULL)
        e->http_addr = var(get, ctx, "LISTEN_ADDR");
    if (driver != NULL && strcmp(driver, "sqlite") != 0)
        e->other_db = 1;
    else if (dsn != NULL)
        sqlite_path(dsn, e->db, sizeof e->db);
    if (dsn == NULL && !web && e->fsd_listen == NULL && e->idle_s == NULL && !e->other_db)
        return 0;
    for (i = 0; i < sizeof unused / sizeof unused[0]; i++) {
        size_t n = strlen(unused[i]);
        if (var(get, ctx, unused[i]) == NULL || used + n + 3u > sizeof e->unused)
            continue;
        if (used) {
            memcpy(e->unused + used, ", ", 2);
            used += 2;
        }
        memcpy(e->unused + used, unused[i], n + 1u);
        used += n;
    }
    return 1;
}
