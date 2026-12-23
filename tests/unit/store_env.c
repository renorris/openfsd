/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "store_env.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto/crypto.h"
#include "store/backend.h"

static const char *pg_env(void)
{
#ifdef OPENFSD_PG
    const char *v = getenv("OPENFSD_TEST_PG");
    return v && v[0] ? v : NULL;
#else
    return NULL;
#endif
}

int tstore_backends(void) { return pg_env() ? 2 : 1; }

const char *tstore_name(int backend) { return backend == 0 ? "sqlite" : "postgres"; }

store *tstore_open(tstore *t, int backend)
{
    memset(t, 0, sizeof *t);
    t->backend = backend;
    if (backend == 0) {
        t->s = store_open(":memory:");
        return t->s;
    }
#ifdef OPENFSD_PG
    {
        static unsigned counter;
        const char *env = pg_env();
        unsigned char r[4];
        char hex[9];
        store_options o;
        if (env == NULL || crypto_random(r, sizeof r) != 0)
            return NULL;
        hex_encode(r, sizeof r, hex);
        hex[8] = '\0';
        snprintf(t->schema, sizeof t->schema, "ofsd_test_%s_%u", hex, counter++);
        if (strncmp(env, "postgres://", 11) == 0 || strncmp(env, "postgresql://", 13) == 0)
            snprintf(t->spec, sizeof t->spec, "%s", env);
        else
            snprintf(t->spec, sizeof t->spec, "pg:%s", env);
        memset(&o, 0, sizeof o);
        o.spec = t->spec;
        o.pg_schema = t->schema;
        o.pool = 8;
        t->s = store_open_ex(&o);
        return t->s;
    }
#else
    return NULL;
#endif
}

void tstore_close(tstore *t)
{
    store_close(t->s);
    t->s = NULL;
#ifdef OPENFSD_PG
    if (t->backend == 1 && t->schema[0])
        pg_store_drop_schema(t->spec, t->schema);
#endif
}
