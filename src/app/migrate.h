/* Convert data from an earlier openfsd release into a new database.
 *
 * Sources:
 *   - a SQLite database from the Go v1.0 betas or the Go dev line (an rqlite
 *     backup is one), read directly and never modified;
 *   - a JSON-lines export from tools/legacy-export.sh, for PostgreSQL (v1.0)
 *     and MySQL (v0.1-alpha) deployments.
 *
 * Accounts keep their CID, bcrypt hash, names and ratings. Server settings
 * with an equivalent here are kept, including the JWT secret, so sessions
 * and tokens issued by the old server stay valid. Everything is written in
 * one transaction into a database that must not exist yet.
 */
#ifndef OPENFSD_APP_MIGRATE_H
#define OPENFSD_APP_MIGRATE_H

#include "core/buf.h"

typedef enum {
    MIGRATE_PW_FSD, /* v0.1 kept a web and an FSD hash: import the FSD one (default) */
    MIGRATE_PW_WEB
} migrate_pw;

typedef struct {
    const char *source; /* legacy SQLite file or JSON-lines export; "-" reads an export from stdin */
    const char *target; /* the new database; refused if it exists */
    int dry_run;        /* validate and report, write nothing */
    migrate_pw password;
} migrate_opts;

/* Returns 0 and appends a human-readable report to `report`, or -1 (logged)
 * with nothing written. */
int migrate_run(const migrate_opts *o, buf *report);

#endif
