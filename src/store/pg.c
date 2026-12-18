/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The PostgreSQL-wire storage backend (make PG=1): PostgreSQL and
 * YugabyteDB through libpq, which brings TLS and SCRAM.
 *
 * Connections: a pool of at most `pool` libpq connections, opened on
 * demand; a worker takes one for the length of an op. A connection that
 * breaks is dropped and a fresh one is opened on the next attempt, so a
 * multi-host conninfo (host=a,b,c) fails over to the next host.
 *
 * Every write runs in its own transaction (BEGIN ... COMMIT), so a failure
 * before COMMIT is known not to have applied and is retried. Serialization
 * failures and deadlocks (SQLSTATE 40001, 40P01; YugabyteDB reports restart
 * reads and transaction conflicts as 40001) and lost connections are retried
 * with backoff, a bounded number of times. A connection lost during COMMIT
 * is reported as an error: the write may or may not have applied.
 *
 * IDs: the id_counters table plays the part of SQLite's AUTOINCREMENT, so
 * IDs are dense, monotonic and deterministic (sequences on YugabyteDB are
 * cached per connection and would hand out IDs out of order).
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <libpq-fe.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "store/backend.h"

#define PG_SCHEMA_VERSION 5
/* pg_advisory_xact_lock key every openfsd server takes to migrate ("ofsd") */
#define PG_MIGRATE_LOCK 0x6f667364
#define MAX_ATTEMPTS 12
#define MAX_PARAMS 16

/* Migrations: index i upgrades store_schema.version i -> i+1. Append only.
 * Statements are idempotent (IF NOT EXISTS), so a migration that stopped
 * half-way (YugabyteDB DDL is not always transactional) can simply run
 * again. The tables and columns match src/db/db.c's. */
static const char *const migrations[] = {
    "CREATE TABLE IF NOT EXISTS users ("
    "  cid            INTEGER PRIMARY KEY CHECK (cid BETWEEN 1 AND 2147483647),"
    "  password_hash  TEXT    NOT NULL,"
    "  first_name     TEXT    NOT NULL DEFAULT '',"
    "  last_name      TEXT    NOT NULL DEFAULT '',"
    "  email          TEXT    NOT NULL DEFAULT '',"
    "  network_rating INTEGER NOT NULL,"
    "  pilot_rating   INTEGER NOT NULL DEFAULT 0,"
    "  created_at     BIGINT  NOT NULL,"
    "  updated_at     BIGINT  NOT NULL,"
    "  token_epoch    INTEGER NOT NULL DEFAULT 0);"
    "CREATE TABLE IF NOT EXISTS config (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS web_sessions ("
    "  id_hash    BYTEA   PRIMARY KEY,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  csrf       BYTEA   NOT NULL,"
    "  expires_at BIGINT  NOT NULL);"
    "CREATE INDEX IF NOT EXISTS web_sessions_cid ON web_sessions(cid);"
    "CREATE TABLE IF NOT EXISTS api_tokens ("
    "  id           BIGINT  PRIMARY KEY,"
    "  cid          INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  name         TEXT    NOT NULL,"
    "  token_hash   BYTEA   NOT NULL UNIQUE,"
    "  created_at   BIGINT  NOT NULL,"
    "  expires_at   BIGINT,"
    "  last_used_at BIGINT);"
    "CREATE INDEX IF NOT EXISTS api_tokens_cid ON api_tokens(cid);"
    "CREATE TABLE IF NOT EXISTS flight_plans ("
    "  id         BIGINT  PRIMARY KEY,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  session_id BIGINT  NOT NULL UNIQUE,"
    "  callsign   TEXT    NOT NULL,"
    "  revision   INTEGER NOT NULL,"
    "  plan       TEXT    NOT NULL,"
    "  filed_at   BIGINT  NOT NULL,"
    "  updated_at BIGINT  NOT NULL);"
    "CREATE INDEX IF NOT EXISTS flight_plans_cid ON flight_plans(cid, updated_at);"
    "CREATE INDEX IF NOT EXISTS flight_plans_updated ON flight_plans(updated_at);"
    "CREATE TABLE IF NOT EXISTS sectors ("
    "  name          TEXT    PRIMARY KEY,"
    "  owner_cid     INTEGER NOT NULL,"
    "  owner_session BIGINT  NOT NULL,"
    "  callsign      TEXT    NOT NULL,"
    "  claimed_at    BIGINT  NOT NULL,"
    "  lease_until   BIGINT  NOT NULL,"
    "  term          BIGINT  NOT NULL);"
    "CREATE TABLE IF NOT EXISTS bookings ("
    "  id         BIGINT  PRIMARY KEY,"
    "  cid        INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  callsign   TEXT    NOT NULL,"
    "  starts_at  BIGINT  NOT NULL,"
    "  ends_at    BIGINT  NOT NULL,"
    "  created_at BIGINT  NOT NULL,"
    "  CHECK (ends_at > starts_at));"
    "CREATE INDEX IF NOT EXISTS bookings_callsign ON bookings(callsign, starts_at);"
    "CREATE INDEX IF NOT EXISTS bookings_starts ON bookings(starts_at);"
    "CREATE TABLE IF NOT EXISTS bans ("
    "  id         BIGINT  PRIMARY KEY,"
    "  kind       TEXT    NOT NULL,"
    "  target     TEXT    NOT NULL,"
    "  reason     TEXT    NOT NULL,"
    "  by_cid     INTEGER NOT NULL,"
    "  created_at BIGINT  NOT NULL,"
    "  expires_at BIGINT  NOT NULL);"
    "CREATE INDEX IF NOT EXISTS bans_target ON bans(kind, target);"
    "CREATE TABLE IF NOT EXISTS audit_log ("
    "  id        BIGINT  PRIMARY KEY,"
    "  at        BIGINT  NOT NULL,"
    "  actor_cid INTEGER NOT NULL,"
    "  action    TEXT    NOT NULL,"
    "  target    TEXT    NOT NULL,"
    "  detail    TEXT    NOT NULL);"
    "CREATE TABLE IF NOT EXISTS id_counters (name TEXT PRIMARY KEY, last BIGINT NOT NULL);"
    "INSERT INTO id_counters (name, last) VALUES ('users', 0), ('api_tokens', 0), ('flight_plans', 0), "
    "  ('bookings', 0), ('bans', 0), ('audit_log', 0) ON CONFLICT (name) DO NOTHING;",
    /* 2: peer to peer: user blocks (docs/p2p.md) */
    "CREATE TABLE IF NOT EXISTS user_blocks ("
    "  id          BIGINT  PRIMARY KEY,"
    "  cid         INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE,"
    "  blocked_cid INTEGER NOT NULL,"
    "  created_at  BIGINT  NOT NULL);"
    "CREATE INDEX IF NOT EXISTS user_blocks_cid ON user_blocks(cid);",
    /* 3: flight plans by account and label (src/db/db.c migration 6): one
     * row per (cid, callsign), keeping the most recently updated; active_at
     * starts the relink window. */
    "ALTER TABLE flight_plans ADD COLUMN IF NOT EXISTS active_at BIGINT NOT NULL DEFAULT 0;"
    "UPDATE flight_plans SET active_at = updated_at WHERE active_at = 0;"
    "UPDATE flight_plans SET callsign = upper(callsign) WHERE callsign <> upper(callsign);"
    "DELETE FROM flight_plans f WHERE EXISTS (SELECT 1 FROM flight_plans g WHERE g.cid = f.cid AND "
    "  g.callsign = f.callsign AND (g.updated_at > f.updated_at OR (g.updated_at = f.updated_at AND g.id > f.id)));"
    "ALTER TABLE flight_plans DROP CONSTRAINT IF EXISTS flight_plans_session_id_key;"
    "CREATE UNIQUE INDEX IF NOT EXISTS flight_plans_label ON flight_plans(cid, callsign);"
    "DROP INDEX IF EXISTS flight_plans_cid;"
    "DROP INDEX IF EXISTS flight_plans_updated;"
    "CREATE INDEX IF NOT EXISTS flight_plans_cid_active ON flight_plans(cid, active_at);"
    "CREATE INDEX IF NOT EXISTS flight_plans_active ON flight_plans(active_at);",
    /* 4: plan writes ordered by when the plan was changed (src/db/db.c
     * migration 7). */
    ("ALTER TABLE flight_plans ADD COLUMN IF NOT EXISTS changed_ms BIGINT NOT NULL DEFAULT 0;"
     "UPDATE flight_plans SET changed_ms = updated_at * 1000 WHERE changed_ms = 0;"),
    /* Plans for absent aircraft, keyed by their network subject. */
    "CREATE TABLE IF NOT EXISTS kept_plans ("
    " subject BIGINT PRIMARY KEY NOT NULL, revision BIGINT NOT NULL, writer_key BIGINT NOT NULL,"
    " changed_ms BIGINT NOT NULL, payload BYTEA NOT NULL);"
    "CREATE INDEX IF NOT EXISTS kept_plans_changed ON kept_plans(changed_ms);",
};

typedef char migrations_match_version[(sizeof migrations / sizeof migrations[0]) == PG_SCHEMA_VERSION ? 1 : -1];

typedef struct {
    PGconn *c;
    int busy;
} slot;

typedef struct {
    store base; /* first: a store * is a pgs * */
    char *spec;
    char setup[160]; /* run on every new connection: "SET search_path ...; SET default_transaction_read_only ..." */
    int readonly;
    mutex_t mu;
    cond_t cv;
    slot *slots;
    int n_slots;
    PGconn *tx; /* pinned by store_begin */
    int tx_slot;
} pgs;

#define P(s) ((pgs *)(void *)(s))

static const store_ops pg_ops;

/* ---- connections ---- */

static void quiet_notice(void *arg, const char *msg)
{
    (void)arg;
    (void)msg; /* "relation already exists, skipping" and the like */
}

/* libpq messages end in a newline (and may hold more): the first line. */
static void log_pq(log_level lvl, const char *what, const char *msg)
{
    char line[512];
    size_t n = msg ? strcspn(msg, "\n") : 0;
    store_copy_text(line, sizeof line, msg, n);
    log_msg(lvl, "store: postgres: %s: %s", what, line);
}

static PGconn *connect_one(const char *spec, const char *setup)
{
    /* Later keywords override earlier ones, and dbname expands to the
     * whole URL or conninfo: our defaults go first so the operator's
     * settings (options= included) win. The schema and read-only mode are
     * set afterwards with SET, so they never replace the operator's. */
    const char *keys[8], *vals[8];
    int n = 0;
    PGconn *c;
    keys[n] = "connect_timeout";
    vals[n++] = "10";
    keys[n] = "application_name";
    vals[n++] = "openfsd";
    keys[n] = "dbname";
    vals[n++] = spec;
    keys[n] = "client_encoding";
    vals[n++] = "UTF8";
    keys[n] = NULL;
    vals[n] = NULL;
    c = PQconnectdbParams(keys, vals, 1);
    if (c == NULL) {
        log_error("store: postgres: out of memory");
        return NULL;
    }
    if (PQstatus(c) != CONNECTION_OK) {
        /* libpq's message names the host, never the password */
        log_pq(LOG_WARN, "connect", PQerrorMessage(c));
        PQfinish(c);
        return NULL;
    }
    PQsetNoticeProcessor(c, quiet_notice, NULL);
    if (setup[0]) {
        PGresult *r = PQexec(c, setup);
        int ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
        if (!ok)
            log_pq(LOG_WARN, "connect", r ? PQresultErrorMessage(r) : PQerrorMessage(c));
        PQclear(r);
        if (!ok) {
            PQfinish(c);
            return NULL;
        }
    }
    return c;
}

/* Take a pooled connection, opening one if a slot is free. The slot index,
 * or -1 if no connection could be opened. */
static int acquire(pgs *p, PGconn **out)
{
    int i, pick;
    mutex_lock(&p->mu);
    for (;;) {
        pick = -1;
        for (i = 0; i < p->n_slots; i++) {
            if (!p->slots[i].busy && p->slots[i].c) {
                pick = i;
                break;
            }
            if (!p->slots[i].busy && pick < 0)
                pick = i;
        }
        if (pick >= 0)
            break;
        cond_wait(&p->cv, &p->mu);
    }
    p->slots[pick].busy = 1;
    mutex_unlock(&p->mu);
    if (p->slots[pick].c == NULL) {
        PGconn *c = connect_one(p->spec, p->setup);
        if (c == NULL) {
            mutex_lock(&p->mu);
            p->slots[pick].busy = 0;
            cond_signal(&p->cv);
            mutex_unlock(&p->mu);
            return -1;
        }
        p->slots[pick].c = c;
    }
    *out = p->slots[pick].c;
    return pick;
}

static void release(pgs *p, int i, int broken)
{
    PGconn *drop = NULL;
    mutex_lock(&p->mu);
    if (broken || PQstatus(p->slots[i].c) != CONNECTION_OK || PQtransactionStatus(p->slots[i].c) != PQTRANS_IDLE) {
        drop = p->slots[i].c;
        p->slots[i].c = NULL;
    }
    p->slots[i].busy = 0;
    cond_signal(&p->cv);
    mutex_unlock(&p->mu);
    if (drop)
        PQfinish(drop);
}

/* ---- ops: one attempt loop per call ---- */

enum { F_NONE, F_RETRY, F_CONN, F_CONFLICT, F_OTHER };

typedef struct {
    pgs *p;
    PGconn *c;
    int slot;      /* -1: none, or the transaction store_begin pinned */
    int write;
    int serializable;
    int attempt;
    int fail;      /* the first failure of this attempt */
    int errored;   /* a statement failed: the transaction must roll back */
    int no_retry;  /* report the first failure (probes, dumps) */
    long long changed;
} op;

static void op_init(op *o, pgs *p, int write)
{
    memset(o, 0, sizeof *o);
    o->p = p;
    o->write = write;
    o->slot = -1;
}

static int classify(PGconn *c, const PGresult *r)
{
    const char *state = r ? PQresultErrorField(r, PG_DIAG_SQLSTATE) : NULL;
    const char *msg = r ? PQresultErrorMessage(r) : PQerrorMessage(c);
    if (PQstatus(c) != CONNECTION_OK)
        return F_CONN;
    if (state == NULL)
        return F_CONN; /* no server error: the connection failed mid-call */
    if (strncmp(state, "23", 2) == 0)
        return F_CONFLICT; /* integrity: unique, foreign key, check */
    if (strcmp(state, "40001") == 0 || strcmp(state, "40P01") == 0)
        return F_RETRY;
    if (strncmp(state, "08", 2) == 0 || strcmp(state, "57P01") == 0 || strcmp(state, "57P02") == 0 ||
        strcmp(state, "57P03") == 0)
        return F_CONN;
    /* YugabyteDB: tablet leader changes and RPC timeouts can surface as
     * internal errors while the cluster recovers from a lost node. */
    if (strcmp(state, "XX000") == 0 && msg &&
        (strstr(msg, "Restart read") || strstr(msg, "Try again") || strstr(msg, "try again") ||
         strstr(msg, "Leader not ready") || strstr(msg, "Not the leader") || strstr(msg, "Timed out") ||
         strstr(msg, "timed out") || strstr(msg, "Network error") || strstr(msg, "Service unavailable") ||
         strstr(msg, "expired or aborted") || strstr(msg, "conflicts with")))
        return F_RETRY;
    return F_OTHER;
}

static void note_fail(op *o, const PGresult *r, const char *what)
{
    int f = classify(o->c, r);
    const char *msg = r ? PQresultErrorMessage(r) : PQerrorMessage(o->c);
    o->errored = 1;
    if (o->fail == F_NONE)
        o->fail = f;
    if (f == F_OTHER)
        log_pq(LOG_ERROR, what, msg);
    else if (f != F_CONFLICT)
        log_pq(LOG_DEBUG, what, msg); /* retried */
}

static int simple(op *o, const char *sql)
{
    PGresult *r = PQexec(o->c, sql);
    int ok = r && PQresultStatus(r) == PGRES_COMMAND_OK;
    if (!ok)
        note_fail(o, r, "statement");
    PQclear(r);
    return ok ? 0 : -1;
}

/* Start an attempt: a connection, and BEGIN for a write. */
static int op_start(op *o)
{
    pgs *p = o->p;
    o->fail = F_NONE;
    o->errored = 0;
    o->changed = 0;
    if (p->tx) {
        o->c = p->tx;
        o->slot = -1;
        return 0;
    }
    o->slot = acquire(p, &o->c);
    if (o->slot < 0) {
        o->c = NULL;
        o->fail = F_CONN;
        return -1;
    }
    if (o->write &&
        simple(o, o->serializable ? "BEGIN ISOLATION LEVEL SERIALIZABLE" : "BEGIN ISOLATION LEVEL READ COMMITTED") !=
            0)
        return -1;
    return 0;
}

/* End an attempt: commit or roll back, give the connection back, and say
 * whether to run the op again (1). *rc is the op's result. */
static int op_finish(op *o, int *rc)
{
    pgs *p = o->p;
    int retry = 0;
    if (o->slot < 0 && o->c != NULL && o->c == p->tx)
        return 0; /* inside store_begin: the caller owns the transaction */
    if (o->c != NULL && o->write && PQstatus(o->c) == CONNECTION_OK && PQtransactionStatus(o->c) != PQTRANS_IDLE) {
        if (*rc == 0 && !o->errored) {
            PGresult *r = PQexec(o->c, "COMMIT");
            if (r == NULL || PQresultStatus(r) != PGRES_COMMAND_OK) {
                if (classify(o->c, r) == F_RETRY) {
                    o->fail = F_RETRY; /* the server refused the commit: nothing applied */
                } else {
                    log_pq(LOG_ERROR, "commit failed; the write may or may not have applied",
                           r ? PQresultErrorMessage(r) : PQerrorMessage(o->c));
                    o->fail = F_OTHER;
                }
                *rc = -1;
            }
            PQclear(r);
        } else {
            PQclear(PQexec(o->c, "ROLLBACK"));
        }
    }
    if (*rc < 0 && (o->fail == F_RETRY || o->fail == F_CONN) && !o->no_retry && o->attempt + 1 < MAX_ATTEMPTS)
        retry = 1;
    if (o->slot >= 0)
        release(p, o->slot, o->fail == F_CONN);
    o->slot = -1;
    o->c = NULL;
    if (retry) {
        unsigned ms = 25u << (o->attempt < 7 ? o->attempt : 7);
        o->attempt++;
        thread_sleep_ms(ms > 2000 ? 2000 : ms);
        return 1;
    }
    if (*rc < 0 && (o->fail == F_RETRY || o->fail == F_CONN) && !o->no_retry)
        log_error("store: postgres: gave up after %d attempts", o->attempt + 1);
    return 0;
}

/* The body of an op runs between OP_BEGIN and OP_END; `continue` inside it
 * ends the attempt with whatever rc holds (rc starts at -1 each attempt). */
#define OP_BEGIN(st, write_)                                                                                    \
    op o;                                                                                                       \
    int rc;                                                                                                     \
    op_init(&o, P(st), (write_));                                                                               \
    do {                                                                                                        \
        rc = -1;                                                                                                \
        if (op_start(&o) != 0)                                                                                  \
            continue;
/* The same for a write that reads, then decides (bookings): SERIALIZABLE,
 * so of two conflicting writes one fails with 40001 and runs again. */
#define OP_BEGIN_SERIALIZABLE(st)                                                                               \
    op o;                                                                                                       \
    int rc;                                                                                                     \
    op_init(&o, P(st), 1);                                                                                      \
    o.serializable = 1;                                                                                         \
    do {                                                                                                        \
        rc = -1;                                                                                                \
        if (op_start(&o) != 0)                                                                                  \
            continue;
#define OP_END                                                                                                  \
    }                                                                                                           \
    while (op_finish(&o, &rc))                                                                                  \
        ;                                                                                                       \
    return rc;

/* ---- statements ---- */

typedef struct {
    const char *v[MAX_PARAMS];
    int len[MAX_PARAMS];
    int fmt[MAX_PARAMS];
    char num[MAX_PARAMS][24];
    int n;
} params;

static void put_num(char out[24], long long v)
{
    buf b;
    buf_init(&b, 23);
    buf_put_i64(&b, v);
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    buf_free(&b);
}

/* Parameters by type letter, as in src/db/db.c:
 *   i int   I long long   t text   h 32-byte blob   z long long, NULL if 0 */
static int bind(params *pa, const char *types, va_list ap)
{
    int k;
    memset(pa, 0, sizeof *pa);
    for (k = 0; types[k]; k++) {
        long long v;
        if (k >= MAX_PARAMS)
            return -1;
        switch (types[k]) {
        case 'i':
            put_num(pa->num[k], va_arg(ap, int));
            pa->v[k] = pa->num[k];
            break;
        case 'I':
            put_num(pa->num[k], va_arg(ap, long long));
            pa->v[k] = pa->num[k];
            break;
        case 'z':
            v = va_arg(ap, long long);
            if (v) {
                put_num(pa->num[k], v);
                pa->v[k] = pa->num[k];
            }
            break;
        case 't':
            pa->v[k] = va_arg(ap, const char *);
            break;
        case 'b': /* byte string, then length */
            pa->v[k] = (const char *)va_arg(ap, const unsigned char *);
            pa->len[k] = va_arg(ap, int);
            pa->fmt[k] = 1;
            break;
        case 'h':
            pa->v[k] = (const char *)va_arg(ap, const unsigned char *);
            pa->len[k] = 32;
            pa->fmt[k] = 1;
            break;
        default:
            return -1;
        }
    }
    pa->n = k;
    return 0;
}

/* Run a statement; NULL on failure (noted in o). Text results. */
static PGresult *q(op *o, const char *sql, const char *types, ...)
{
    params pa;
    va_list ap;
    PGresult *r;
    int st;
    va_start(ap, types);
    if (bind(&pa, types, ap) != 0) {
        va_end(ap);
        o->errored = 1;
        if (o->fail == F_NONE)
            o->fail = F_OTHER;
        return NULL;
    }
    va_end(ap);
    r = PQexecParams(o->c, sql, pa.n, NULL, pa.v, pa.len, pa.fmt, 0);
    st = r ? (int)PQresultStatus(r) : -1;
    if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
        note_fail(o, r, "query");
        PQclear(r);
        return NULL;
    }
    o->changed = 0;
    if (PQcmdTuples(r)[0]) {
        int64_t v;
        if (slice_to_i64(slice_cstr(PQcmdTuples(r)), &v) == 0)
            o->changed = v;
    }
    return r;
}

/* A write without rows back: 0, STORE_CONFLICT, or -1. */
static int run_r(op *o, PGresult *r)
{
    if (r == NULL)
        return o->fail == F_CONFLICT ? STORE_CONFLICT : -1;
    PQclear(r);
    return 0;
}

/* After run_r: STORE_NOT_FOUND if nothing changed. */
static int changed(op *o, int rc) { return rc == 0 && o->changed == 0 ? STORE_NOT_FOUND : rc; }

static long long gi(const PGresult *r, int row, int col)
{
    int64_t v = 0;
    if (PQgetisnull(r, row, col))
        return 0;
    slice_to_i64(slice_cstr(PQgetvalue(r, row, col)), &v);
    return (long long)v;
}

static void gt(const PGresult *r, int row, int col, char *out, size_t cap)
{
    store_copy_text(out, cap, PQgetvalue(r, row, col), (size_t)PQgetlength(r, row, col));
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* bytea in text form ("\x" + hex) into out[cap]; its length or -1. */
static long unhex(const char *in, size_t n, unsigned char *out, size_t cap)
{
    size_t i;
    if (n < 2 || in[0] != '\\' || in[1] != 'x' || (n - 2) % 2 != 0 || (n - 2) / 2 > cap)
        return -1;
    for (i = 0; i < (n - 2) / 2; i++) {
        int hi = hexval(in[2 + 2 * i]), lo = hexval(in[3 + 2 * i]);
        if (hi < 0 || lo < 0)
            return -1;
        out[i] = (unsigned char)(hi << 4 | lo);
    }
    return (long)i;
}

static void gh32(const PGresult *r, int row, int col, unsigned char out[32])
{
    if (unhex(PQgetvalue(r, row, col), (size_t)PQgetlength(r, row, col), out, 32) != 32)
        memset(out, 0, 32);
}

static int count_q(PGresult *r, int *out)
{
    if (r == NULL)
        return -1;
    *out = PQntuples(r) == 1 ? (int)gi(r, 0, 0) : 0;
    PQclear(r);
    return 0;
}

/* The next ID for a table, as SQLite's AUTOINCREMENT gives it. */
static int next_id(op *o, const char *counter, long long *id)
{
    PGresult *r = q(o, "UPDATE id_counters SET last = last + 1 WHERE name = $1 RETURNING last", "t", counter);
    if (r == NULL)
        return -1;
    if (PQntuples(r) != 1) {
        log_error("store: postgres: id counter %s is missing", counter);
        PQclear(r);
        o->errored = 1;
        o->fail = F_OTHER;
        return -1;
    }
    *id = gi(r, 0, 0);
    PQclear(r);
    return 0;
}

/* An ID inserted as given: keep the counter past it. */
static int bump_id(op *o, const char *counter, long long id)
{
    return run_r(o, q(o, "UPDATE id_counters SET last = GREATEST(last, $2) WHERE name = $1", "tI", counter, id)) == 0
               ? 0
               : -1;
}

/* ---- open, schema ---- */

static void pg_close(store *s)
{
    pgs *p = P(s);
    int i;
    if (p == NULL)
        return;
    for (i = 0; i < p->n_slots; i++)
        if (p->slots[i].c)
            PQfinish(p->slots[i].c);
    free(p->slots);
    free(p->spec);
    mutex_destroy(&p->mu);
    cond_destroy(&p->cv);
    free(p);
}

static int valid_schema_name(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n > 48 || (s[0] >= '0' && s[0] <= '9'))
        return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return 0;
    return 1;
}

/* 1 if the relation exists in the search path, 0 if not, -1 on error. */
static int rel_exists(op *o, const char *name)
{
    PGresult *r = q(o, "SELECT to_regclass($1) IS NOT NULL", "t", name);
    int yes;
    if (r == NULL)
        return -1;
    yes = PQntuples(r) == 1 && PQgetvalue(r, 0, 0)[0] == 't';
    PQclear(r);
    return yes;
}

static int schema_version(op *o, int *v)
{
    PGresult *r = q(o, "SELECT version FROM store_schema WHERE id = 1", "");
    if (r == NULL)
        return -1;
    *v = PQntuples(r) == 1 ? (int)gi(r, 0, 0) : 0;
    PQclear(r);
    return 0;
}

/* Create and migrate the schema; o is an attempt's connection. -1 on
 * failure (o->fail says whether to try again). */
static int migrate_steps(op *o, pgs *p, const char *schema)
{
    int v = 0, ex;
    if (schema && !p->readonly) {
        /* the name was checked: [a-z0-9_] only */
        buf sql;
        int bad;
        buf_init(&sql, 256);
        buf_puts(&sql, "CREATE SCHEMA IF NOT EXISTS ");
        buf_puts(&sql, schema);
        buf_putc(&sql, '\0');
        bad = sql.err || simple(o, sql.p) != 0;
        buf_free(&sql);
        if (bad)
            return -1;
    }
    ex = rel_exists(o, "store_schema");
    if (ex < 0)
        return -1;
    if (!ex) {
        int legacy = rel_exists(o, "users");
        if (legacy != 0) {
            if (legacy > 0)
                log_error("store: postgres: this database holds tables from an earlier openfsd release; export "
                          "it with tools/legacy-export.sh and import that with \"openfsd migrate\" into a new "
                          "database");
            return -1;
        }
        if (p->readonly) {
            log_error("store: postgres: no openfsd data in this database");
            return -1;
        }
        if (simple(o, "CREATE TABLE IF NOT EXISTS store_schema (id INTEGER PRIMARY KEY CHECK (id = 1), "
                      "version INTEGER NOT NULL)") != 0 ||
            simple(o, "INSERT INTO store_schema (id, version) VALUES (1, 0) ON CONFLICT (id) DO NOTHING") != 0)
            return -1;
    }
    if (schema_version(o, &v) != 0)
        return -1;
    if (v > PG_SCHEMA_VERSION) {
        log_error("store: postgres: schema version %d is newer than this binary (%d)", v, PG_SCHEMA_VERSION);
        o->fail = F_OTHER; /* not worth retrying */
        return -1;
    }
    if (p->readonly)
        return 0;
    /* One transaction per step. The schema is the same for every server of
     * the network, so migrations only add (tables, columns with defaults,
     * indexes): servers of the previous release keep running on the
     * migrated schema while a rolling update goes on (docs/upgrades.md). */
    for (; v < PG_SCHEMA_VERSION; v++) {
        PGresult *r;
        if (simple(o, "BEGIN") != 0)
            return -1;
        if (simple(o, migrations[v]) != 0 ||
            (r = q(o, "UPDATE store_schema SET version = $1 WHERE id = 1 AND version = $2", "ii", v + 1, v)) == NULL) {
            PQclear(PQexec(o->c, "ROLLBACK"));
            return -1;
        }
        PQclear(r);
        if (simple(o, "COMMIT") != 0)
            return -1;
        log_info("store: postgres: migrated schema to version %d", v + 1);
    }
    return 0;
}

static int migrate(pgs *p, const char *schema)
{
    OP_BEGIN(&p->base, 0)
    {
        /* Under a lock every openfsd server of this database takes: when
         * several start at once (a new database, a new release), one
         * creates and migrates and the others find it done. */
        PGresult *r = NULL;
        if (!p->readonly) {
            r = q(&o, "SELECT pg_advisory_lock($1)", "i", PG_MIGRATE_LOCK);
            if (r == NULL)
                continue;
            PQclear(r);
        }
        rc = migrate_steps(&o, p, schema);
        if (!p->readonly) {
            r = q(&o, "SELECT pg_advisory_unlock($1)", "i", PG_MIGRATE_LOCK);
            PQclear(r); /* the connection ends the lock anyway if this failed */
        }
    }
    OP_END
}

store *pg_store_open(const store_options *o)
{
    const char *spec = o->spec;
    pgs *p;
    buf b;
    int n = o->pool > 0 ? o->pool : 8;
    if (!PQisthreadsafe()) {
        log_error("store: postgres: this libpq is not thread-safe");
        return NULL;
    }
    if (o->pg_schema && !valid_schema_name(o->pg_schema)) {
        log_error("store: postgres: schema names are lowercase letters, digits and _");
        return NULL;
    }
    if (strncmp(spec, "pg:", 3) == 0)
        spec += 3; /* key=value conninfo */
    p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->base.ops = &pg_ops;
    p->readonly = o->readonly;
    p->n_slots = n;
    p->slots = calloc((size_t)n, sizeof *p->slots);
    p->spec = malloc(strlen(spec) + 1);
    mutex_init(&p->mu);
    cond_init(&p->cv);
    if (p->slots == NULL || p->spec == NULL) {
        pg_close(&p->base);
        return NULL;
    }
    memcpy(p->spec, spec, strlen(spec) + 1);
    /* The schema is created (if missing) by migrate, on the first
     * connection, before search_path names it: harmless either way. */
    buf_init(&b, sizeof p->setup - 1);
    if (o->pg_schema) {
        buf_puts(&b, "SET search_path TO ");
        buf_puts(&b, o->pg_schema); /* checked: [a-z0-9_] */
    }
    if (o->readonly)
        buf_puts(&b, b.len ? "; SET default_transaction_read_only = on" : "SET default_transaction_read_only = on");
    if (b.err) {
        buf_free(&b);
        pg_close(&p->base);
        return NULL;
    }
    if (b.len)
        memcpy(p->setup, b.p, b.len);
    p->setup[b.len] = '\0';
    buf_free(&b);
    if (migrate(p, o->pg_schema) != 0) {
        pg_close(&p->base);
        return NULL;
    }
    return &p->base;
}

/* ---- probe, store_begin ---- */

/* The readiness probe: one round trip on a pooled connection (which opens
 * one if none is open, so a database that went away shows up here). */
static int pg_ping(store *s)
{
    op o;
    PGresult *r;
    int rc = -1;
    op_init(&o, P(s), 0);
    o.no_retry = 1; /* report now; the next probe tries again */
    if (op_start(&o) == 0 && (r = q(&o, "SELECT 1", "")) != NULL) {
        PQclear(r);
        rc = 0;
    }
    op_finish(&o, &rc);
    if (rc != 0)
        log_warn("store: postgres: health probe failed");
    return rc;
}

static int pg_begin(store *s)
{
    pgs *p = P(s);
    op o;
    PGconn *c;
    int i;
    if (p->tx)
        return -1;
    i = acquire(p, &c);
    if (i < 0)
        return -1;
    op_init(&o, p, 1);
    o.c = c;
    /* One snapshot for everything inside (openfsd migrate reads a source
     * that a server may still be writing to). */
    if (simple(&o, "BEGIN ISOLATION LEVEL REPEATABLE READ") != 0) {
        release(p, i, 1);
        return -1;
    }
    p->tx = c;
    p->tx_slot = i;
    return 0;
}

static int pg_end(store *s, const char *sql)
{
    pgs *p = P(s);
    op o;
    int rc;
    if (p->tx == NULL)
        return -1;
    op_init(&o, p, 1);
    o.c = p->tx;
    rc = simple(&o, sql);
    if (rc != 0 && PQstatus(p->tx) == CONNECTION_OK && PQtransactionStatus(p->tx) != PQTRANS_IDLE)
        PQclear(PQexec(p->tx, "ROLLBACK"));
    release(p, p->tx_slot, rc != 0);
    p->tx = NULL;
    return rc;
}

static int pg_commit(store *s) { return pg_end(s, "COMMIT"); }
static int pg_rollback(store *s) { return pg_end(s, "ROLLBACK"); }

/* ---- users ---- */

#define USER_COLS                                                                                         \
    "cid, password_hash, first_name, last_name, email, network_rating, pilot_rating, created_at, updated_at, " \
    "token_epoch"

static void read_user(const PGresult *r, int i, store_user *u)
{
    memset(u, 0, sizeof *u);
    u->cid = (int)gi(r, i, 0);
    gt(r, i, 1, u->password_hash, sizeof u->password_hash);
    gt(r, i, 2, u->first_name, sizeof u->first_name);
    gt(r, i, 3, u->last_name, sizeof u->last_name);
    gt(r, i, 4, u->email, sizeof u->email);
    u->network_rating = (int)gi(r, i, 5);
    u->pilot_rating = (int)gi(r, i, 6);
    u->created_at = gi(r, i, 7);
    u->updated_at = gi(r, i, 8);
    u->token_epoch = (int)gi(r, i, 9);
}

static int pg_user_get(store *s, int cid, store_user *out)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT " USER_COLS " FROM users WHERE cid = $1", "i", cid);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        read_user(r, 0, out);
    PQclear(r);
    OP_END
}

static int pg_user_insert(store *s, store_user *u)
{
    long long cid;
    OP_BEGIN(s, 1)
    cid = u->cid;
    if (cid == 0 ? next_id(&o, "users", &cid) != 0 : bump_id(&o, "users", cid) != 0)
        continue;
    if (cid > 2147483647LL) {
        rc = STORE_CONFLICT; /* as SQLite's range trigger: CIDs are C ints */
        continue;
    }
    rc = run_r(&o, q(&o, "INSERT INTO users (" USER_COLS ") VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10)",
                     "IttttiiIIi", cid, u->password_hash, u->first_name, u->last_name, u->email, u->network_rating,
                     u->pilot_rating, u->created_at, u->updated_at, u->token_epoch));
    if (rc == 0)
        u->cid = (int)cid;
    OP_END
}

static int pg_user_update(store *s, const store_user *u)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o,
                                 "UPDATE users SET password_hash = $1, first_name = $2, last_name = $3, email = $4, "
                                 "network_rating = $5, pilot_rating = $6, updated_at = $7, token_epoch = $8 "
                                 "WHERE cid = $9",
                                 "ttttiiIii", u->password_hash, u->first_name, u->last_name, u->email,
                                 u->network_rating, u->pilot_rating, u->updated_at, u->token_epoch, u->cid)));
    OP_END
}

static int pg_user_delete(store *s, int cid)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o, "DELETE FROM users WHERE cid = $1", "i", cid)));
    OP_END
}

static int pg_user_count(store *s, int *out)
{
    OP_BEGIN(s, 0)
    rc = count_q(q(&o, "SELECT count(*) FROM users", ""), out);
    OP_END
}

/* CID prefix by substr, not LIKE: '%' and '_' in a query are literal. */
#define USER_FILTER                                                                                            \
    " WHERE $1::text = '' OR substr(CAST(cid AS TEXT), 1, length($1::text)) = $1::text "                       \
    "OR strpos(lower(first_name || ' ' || last_name), lower($1::text)) > 0 "                                   \
    "OR strpos(lower(email), lower($1::text)) > 0"

static int pg_user_list(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    if (count_q(q(&o, "SELECT count(*) FROM users" USER_FILTER, "t", query), total) != 0)
        continue;
    r = q(&o, "SELECT " USER_COLS " FROM users" USER_FILTER " ORDER BY cid LIMIT $2 OFFSET $3", "tii", query, cap,
          offset);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_user(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- config ---- */

static int pg_config_get(store *s, const char *key, char *out, size_t cap)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT value FROM config WHERE key = $1", "t", key);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        gt(r, 0, 0, out, cap);
    PQclear(r);
    OP_END
}

static int pg_config_set(store *s, const char *key, const char *value)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o,
                     "INSERT INTO config (key, value) VALUES ($1, $2) ON CONFLICT (key) DO UPDATE SET value = "
                     "EXCLUDED.value",
                     "tt", key, value));
    OP_END
}

static int pg_config_each(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT key, value FROM config ORDER BY key COLLATE \"C\"", "");
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r); i++)
        fn(ctx, PQgetvalue(r, i, 0), PQgetvalue(r, i, 1));
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_config_range(store *s, const char *lo, const char *hi,
                           void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    r = q(&o,
          "SELECT key, value FROM config WHERE key COLLATE \"C\" >= $1 AND key COLLATE \"C\" < $2 "
          "ORDER BY key COLLATE \"C\"",
          "tt", lo, hi);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r); i++)
        fn(ctx, PQgetvalue(r, i, 0), PQgetvalue(r, i, 1));
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- web sessions ---- */

static int pg_session_create(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                             long long expires_at)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "INSERT INTO web_sessions (id_hash, cid, csrf, expires_at) VALUES ($1, $2, $3, $4)", "hihI",
                     id_hash, cid, csrf, expires_at));
    OP_END
}

static int pg_session_get(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                          long long *expires_at)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT cid, csrf, expires_at FROM web_sessions WHERE id_hash = $1", "h", id_hash);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0) {
        *cid = (int)gi(r, 0, 0);
        gh32(r, 0, 1, csrf);
        *expires_at = gi(r, 0, 2);
    }
    PQclear(r);
    OP_END
}

static int pg_session_delete(store *s, const unsigned char id_hash[32])
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM web_sessions WHERE id_hash = $1", "h", id_hash));
    OP_END
}

static int pg_session_delete_cid(store *s, int cid)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM web_sessions WHERE cid = $1", "i", cid));
    OP_END
}

static int pg_session_delete_cid_except(store *s, int cid, const unsigned char keep[32])
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM web_sessions WHERE cid = $1 AND id_hash <> $2", "ih", cid, keep));
    OP_END
}

static int pg_session_purge(store *s, long long now)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM web_sessions WHERE expires_at < $1", "I", now));
    OP_END
}

/* ---- API tokens ---- */

#define TOKEN_COLS "id, cid, name, created_at, expires_at, last_used_at"

static void read_token(const PGresult *r, int i, store_token *t)
{
    memset(t, 0, sizeof *t);
    t->id = gi(r, i, 0);
    t->cid = (int)gi(r, i, 1);
    gt(r, i, 2, t->name, sizeof t->name);
    t->created_at = gi(r, i, 3);
    t->expires_at = gi(r, i, 4);
    t->last_used_at = gi(r, i, 5);
}

static int pg_token_create(store *s, int cid, const char *name, const unsigned char hash[32], long long created_at,
                           long long expires_at, long long *id)
{
    long long nid;
    OP_BEGIN(s, 1)
    if (next_id(&o, "api_tokens", &nid) != 0)
        continue;
    rc = run_r(&o, q(&o,
                     "INSERT INTO api_tokens (id, cid, name, token_hash, created_at, expires_at) "
                     "VALUES ($1, $2, $3, $4, $5, $6)",
                     "IithIz", nid, cid, name, hash, created_at, expires_at));
    if (rc == 0)
        *id = nid;
    OP_END
}

static int pg_token_find(store *s, const unsigned char hash[32], long long now, store_token *out)
{
    PGresult *r;
    OP_BEGIN(s, 1)
    r = q(&o,
          "UPDATE api_tokens SET last_used_at = $2 WHERE token_hash = $1 AND "
          "(expires_at IS NULL OR expires_at > $2) RETURNING " TOKEN_COLS,
          "hI", hash, now);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        read_token(r, 0, out);
    PQclear(r);
    OP_END
}

static int pg_token_list(store *s, int cid, store_token *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o, "SELECT " TOKEN_COLS " FROM api_tokens WHERE cid = $1 ORDER BY id", "i", cid);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_token(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_token_delete(store *s, long long id, int cid)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o, "DELETE FROM api_tokens WHERE id = $1 AND cid = $2", "Ii", id, cid)));
    OP_END
}

static int pg_token_delete_cid(store *s, int cid)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM api_tokens WHERE cid = $1", "i", cid));
    OP_END
}

static int pg_token_purge(store *s, long long now)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM api_tokens WHERE expires_at > 0 AND expires_at < $1", "I", now));
    OP_END
}

static int pg_token_count(store *s, int cid, int *out)
{
    OP_BEGIN(s, 0)
    rc = count_q(q(&o, "SELECT count(*) FROM api_tokens WHERE cid = $1", "i", cid), out);
    OP_END
}

/* ---- flight plans ---- */

#define FP_COLS "id, cid, session_id, callsign, revision, plan, filed_at, updated_at, active_at, changed_ms"

static void read_fp(const PGresult *r, int i, store_flightplan *fp)
{
    memset(fp, 0, sizeof *fp);
    fp->id = gi(r, i, 0);
    fp->cid = (int)gi(r, i, 1);
    fp->session_id = gi(r, i, 2);
    gt(r, i, 3, fp->callsign, sizeof fp->callsign);
    fp->revision = (int)gi(r, i, 4);
    gt(r, i, 5, fp->plan, sizeof fp->plan);
    fp->filed_at = gi(r, i, 6);
    fp->updated_at = gi(r, i, 7);
    fp->active_at = gi(r, i, 8);
    fp->changed_ms = gi(r, i, 9);
}

/* Update unless a newer change is stored, else insert: two first filings
 * of one (cid, callsign) at once conflict on the unique index, and the
 * loser runs again as an update. */
static int pg_fp_put(store *s, store_flightplan *fp, long long now)
{
    PGresult *r;
    long long id;
    OP_BEGIN(s, 1)
    r = q(&o,
          "UPDATE flight_plans SET session_id = $1, plan = $2, revision = revision + 1, updated_at = $3, "
          "active_at = $3, changed_ms = $4 WHERE cid = $5 AND callsign = $6 AND changed_ms <= $4 RETURNING " FP_COLS,
          "ItIIit", fp->session_id, fp->plan, now, fp->changed_ms, fp->cid, fp->callsign);
    if (r == NULL)
        continue;
    if (PQntuples(r) == 0) {
        PQclear(r);
        r = q(&o, "SELECT " FP_COLS " FROM flight_plans WHERE cid = $1 AND callsign = $2", "it", fp->cid,
              fp->callsign);
        if (r == NULL)
            continue;
        if (PQntuples(r) > 0) {
            read_fp(r, 0, fp); /* a newer change is stored */
            PQclear(r);
            rc = STORE_CONFLICT;
            continue;
        }
        PQclear(r);
        if (next_id(&o, "flight_plans", &id) != 0)
            continue;
        r = q(&o,
              "INSERT INTO flight_plans (" FP_COLS ") VALUES ($1, $2, $3, $4, 1, $5, $6, $6, $6, $7) "
              "ON CONFLICT (cid, callsign) DO NOTHING RETURNING " FP_COLS,
              "IiIttII", id, fp->cid, fp->session_id, fp->callsign, fp->plan, now, fp->changed_ms);
        if (r == NULL)
            continue;
        if (PQntuples(r) == 0) {
            /* Filed by someone else meanwhile: once more, as an update. */
            PQclear(r);
            o.fail = F_RETRY;
            continue;
        }
    }
    read_fp(r, 0, fp);
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_fp_get(store *s, int cid, const char *callsign, store_flightplan *out)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT " FP_COLS " FROM flight_plans WHERE cid = $1 AND callsign = $2", "it", cid, callsign);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        read_fp(r, 0, out);
    PQclear(r);
    OP_END
}

static int pg_fp_list_cid(store *s, int cid, int offset, store_flightplan *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o,
          "SELECT " FP_COLS " FROM flight_plans WHERE cid = $1 ORDER BY active_at DESC, id DESC LIMIT $2 OFFSET $3",
          "iii", cid, cap, offset);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_fp(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_fp_touch(store *s, int cid, const char *callsign, long long session, long long now)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o,
                                 "UPDATE flight_plans SET active_at = $1, session_id = CASE WHEN $2::BIGINT = 0 "
                                 "THEN session_id ELSE $2::BIGINT END WHERE cid = $3 AND callsign = $4",
                                 "IIit", now, session, cid, callsign)));
    OP_END
}

static int pg_fp_delete(store *s, int cid, const char *callsign)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o, "DELETE FROM flight_plans WHERE cid = $1 AND callsign = $2", "it", cid,
                                 callsign)));
    OP_END
}

static int pg_fp_purge(store *s, long long before)
{
    OP_BEGIN(s, 1)
    rc = run_r(&o, q(&o, "DELETE FROM flight_plans WHERE active_at < $1", "I", before));
    OP_END
}

static int pg_kept_put(store *s, const store_kept *k)
{
    OP_BEGIN(s, 1)
    if (k->subject == 0)
        rc = run_r(&o, q(&o, "DELETE FROM kept_plans WHERE changed_ms < $1", "I", k->changed_ms));
    else
        rc = run_r(&o, q(&o,
                       "INSERT INTO kept_plans (subject,revision,writer_key,changed_ms,payload) VALUES ($1,$2,$3,$4,$5) "
                       "ON CONFLICT(subject) DO UPDATE SET revision=excluded.revision,writer_key=excluded.writer_key,"
                       "changed_ms=excluded.changed_ms,payload=excluded.payload WHERE length(kept_plans.payload)>0 AND "
                       "(length(excluded.payload)=0 OR excluded.revision>kept_plans.revision OR "
                       "(excluded.revision=kept_plans.revision AND excluded.writer_key>kept_plans.writer_key))",
                       "IIIIb", k->subject, k->revision, k->writer_key, k->changed_ms, k->data, (int)k->len));
    OP_END
}

static int pg_kept_list(store *s, long long since, long long after, store_kept *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o, "SELECT subject,revision,writer_key,changed_ms,payload FROM kept_plans "
              "WHERE changed_ms>=$1 AND length(payload)>0 AND ($2::bigint=0 OR subject>$2) ORDER BY subject LIMIT $3",
          "IIi", since, after, cap);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r); i++) {
        store_kept *k = &out[*n];
        long len = unhex(PQgetvalue(r, i, 4), (size_t)PQgetlength(r, i, 4), k->data, sizeof k->data);
        if (len <= 0)
            continue;
        k->subject = gi(r, i, 0);
        k->revision = gi(r, i, 1);
        k->writer_key = gi(r, i, 2);
        k->changed_ms = gi(r, i, 3);
        k->len = (size_t)len;
        (*n)++;
    }
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- sectors ---- */

#define SECTOR_COLS "name, owner_cid, owner_session, callsign, claimed_at, lease_until, term"

static void read_sector(const PGresult *r, int i, store_sector *x)
{
    memset(x, 0, sizeof *x);
    gt(r, i, 0, x->name, sizeof x->name);
    x->owner_cid = (int)gi(r, i, 1);
    x->owner_session = gi(r, i, 2);
    gt(r, i, 3, x->callsign, sizeof x->callsign);
    x->claimed_at = gi(r, i, 4);
    x->lease_until = gi(r, i, 5);
    x->term = gi(r, i, 6);
}

static int pg_sector_claim(store *s, const store_sector *c, long long now, store_sector *out)
{
    store_sector cur;
    PGresult *r;
    OP_BEGIN(s, 1)
    /* Make sure the row exists, then lock it: concurrent claims of a new
     * sector queue on the row instead of racing to insert it. */
    if (run_r(&o, q(&o,
                    "INSERT INTO sectors (" SECTOR_COLS ") VALUES ($1, 0, 0, '', 0, 0, 0) "
                    "ON CONFLICT (name) DO NOTHING",
                    "t", c->name)) != 0)
        continue;
    r = q(&o, "SELECT " SECTOR_COLS " FROM sectors WHERE name = $1 FOR UPDATE", "t", c->name);
    if (r == NULL)
        continue;
    if (PQntuples(r) != 1) {
        PQclear(r);
        continue;
    }
    read_sector(r, 0, &cur);
    PQclear(r);
    if (cur.owner_cid != 0 && cur.owner_cid == c->owner_cid && cur.owner_session == c->owner_session) {
        r = q(&o, "UPDATE sectors SET callsign = $1, lease_until = $2 WHERE name = $3 RETURNING " SECTOR_COLS, "tIt",
              c->callsign, c->lease_until, c->name);
    } else if (cur.owner_cid == 0 || cur.lease_until <= now) {
        r = q(&o,
              "UPDATE sectors SET owner_cid = $1, owner_session = $2, callsign = $3, claimed_at = $4, "
              "lease_until = $5, term = term + 1 WHERE name = $6 RETURNING " SECTOR_COLS,
              "iItIIt", c->owner_cid, c->owner_session, c->callsign, now, c->lease_until, c->name);
    } else {
        *out = cur;
        rc = STORE_CONFLICT;
        continue;
    }
    if (r == NULL)
        continue;
    read_sector(r, 0, out);
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_sector_release(store *s, const char *name, long long session)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o,
                                 "UPDATE sectors SET owner_cid = 0, owner_session = 0, callsign = '', lease_until = 0 "
                                 "WHERE name = $1 AND owner_session = $2 AND owner_cid <> 0",
                                 "tI", name, session)));
    OP_END
}

static int pg_sector_get(store *s, const char *name, store_sector *out)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o, "SELECT " SECTOR_COLS " FROM sectors WHERE name = $1", "t", name);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        read_sector(r, 0, out);
    PQclear(r);
    OP_END
}

static int pg_sector_list(store *s, store_sector *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o, "SELECT " SECTOR_COLS " FROM sectors ORDER BY name COLLATE \"C\" LIMIT $1", "i", cap);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_sector(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- bookings ---- */

#define BOOKING_COLS "id, cid, callsign, starts_at, ends_at, created_at"

static void read_booking(const PGresult *r, int i, store_booking *b)
{
    memset(b, 0, sizeof *b);
    b->id = gi(r, i, 0);
    b->cid = (int)gi(r, i, 1);
    gt(r, i, 2, b->callsign, sizeof b->callsign);
    b->starts_at = gi(r, i, 3);
    b->ends_at = gi(r, i, 4);
    b->created_at = gi(r, i, 5);
}

static int pg_booking_create(store *s, store_booking *b)
{
    int clash = 0;
    long long id;
    OP_BEGIN_SERIALIZABLE(s)
    if (count_q(q(&o, "SELECT count(*) FROM bookings WHERE callsign = $1 AND starts_at < $2 AND ends_at > $3", "tII",
                  b->callsign, b->ends_at, b->starts_at),
                &clash) != 0)
        continue;
    if (clash) {
        rc = STORE_CONFLICT;
        continue;
    }
    if (next_id(&o, "bookings", &id) != 0)
        continue;
    rc = run_r(&o, q(&o, "INSERT INTO bookings (" BOOKING_COLS ") VALUES ($1, $2, $3, $4, $5, $6)", "IitIII", id,
                     b->cid, b->callsign, b->starts_at, b->ends_at, b->created_at));
    if (rc == 0)
        b->id = id;
    OP_END
}

static int pg_booking_delete(store *s, long long id, int cid)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o, "DELETE FROM bookings WHERE id = $1 AND ($2 = 0 OR cid = $2)", "Ii", id, cid)));
    OP_END
}

static int pg_booking_list(store *s, long long from, long long to, store_booking *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o,
          "SELECT " BOOKING_COLS " FROM bookings WHERE starts_at < $1 AND ends_at > $2 ORDER BY starts_at, id LIMIT $3",
          "IIi", to, from, cap);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_booking(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- bans ---- */

#define BAN_COLS "id, kind, target, reason, by_cid, created_at, expires_at"

static void read_ban(const PGresult *r, int i, store_ban *b)
{
    memset(b, 0, sizeof *b);
    b->id = gi(r, i, 0);
    gt(r, i, 1, b->kind, sizeof b->kind);
    gt(r, i, 2, b->target, sizeof b->target);
    gt(r, i, 3, b->reason, sizeof b->reason);
    b->by_cid = (int)gi(r, i, 4);
    b->created_at = gi(r, i, 5);
    b->expires_at = gi(r, i, 6);
}

static int pg_ban_add(store *s, store_ban *b)
{
    long long id;
    OP_BEGIN(s, 1)
    if (next_id(&o, "bans", &id) != 0)
        continue;
    rc = run_r(&o, q(&o, "INSERT INTO bans (" BAN_COLS ") VALUES ($1, $2, $3, $4, $5, $6, $7)", "ItttiII", id,
                     b->kind, b->target, b->reason, b->by_cid, b->created_at, b->expires_at));
    if (rc == 0)
        b->id = id;
    OP_END
}

static int pg_ban_lift(store *s, long long id)
{
    OP_BEGIN(s, 1)
    rc = changed(&o, run_r(&o, q(&o, "DELETE FROM bans WHERE id = $1", "I", id)));
    OP_END
}

static int pg_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    PGresult *r;
    OP_BEGIN(s, 0)
    r = q(&o,
          "SELECT " BAN_COLS " FROM bans WHERE kind = $1 AND target = $2 AND (expires_at = 0 OR expires_at > $3) "
          "ORDER BY CASE WHEN expires_at = 0 THEN 1 ELSE 0 END DESC, expires_at DESC, id DESC LIMIT 1",
          "ttI", kind, target, now);
    if (r == NULL)
        continue;
    rc = PQntuples(r) ? 0 : STORE_NOT_FOUND;
    if (rc == 0)
        read_ban(r, 0, out);
    PQclear(r);
    OP_END
}

static int pg_ban_list(store *s, int offset, store_ban *out, int cap, int *n, int *total)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    if (count_q(q(&o, "SELECT count(*) FROM bans", ""), total) != 0)
        continue;
    r = q(&o, "SELECT " BAN_COLS " FROM bans ORDER BY id DESC LIMIT $1 OFFSET $2", "ii", cap, offset);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        read_ban(r, i, &out[(*n)++]);
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- audit log ---- */

#define AUDIT_COLS "id, at, actor_cid, action, target, detail"

/* ---- user blocks ---- */

static int pg_block_set(store *s, int cid, int blocked_cid, int on, long long now)
{
    long long id = ((long long)cid << 32) + blocked_cid;
    OP_BEGIN(s, 1)
    if (on)
        rc = run_r(&o, q(&o,
                         "INSERT INTO user_blocks (id, cid, blocked_cid, created_at) VALUES ($1, $2, $3, $4) "
                         "ON CONFLICT (id) DO NOTHING",
                         "IiiI", id, cid, blocked_cid, now));
    else
        rc = run_r(&o, q(&o, "DELETE FROM user_blocks WHERE id = $1", "I", id));
    OP_END
}

static int pg_block_list(store *s, int cid, int *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o, "SELECT blocked_cid FROM user_blocks WHERE cid = $1 ORDER BY blocked_cid LIMIT $2", "ii", cid, cap);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++)
        out[(*n)++] = (int)gi(r, i, 0);
    PQclear(r);
    rc = 0;
    OP_END
}

static int pg_audit_append(store *s, store_audit *a)
{
    long long id;
    OP_BEGIN(s, 1)
    if (next_id(&o, "audit_log", &id) != 0)
        continue;
    rc = run_r(&o, q(&o, "INSERT INTO audit_log (" AUDIT_COLS ") VALUES ($1, $2, $3, $4, $5, $6)", "IIittt", id, a->at,
                     a->actor_cid, a->action, a->target, a->detail));
    if (rc == 0)
        a->id = id;
    OP_END
}

static int pg_audit_list(store *s, long long before_id, store_audit *out, int cap, int *n)
{
    PGresult *r;
    int i;
    OP_BEGIN(s, 0)
    *n = 0;
    r = q(&o, "SELECT " AUDIT_COLS " FROM audit_log WHERE $1 = 0 OR id < $1 ORDER BY id DESC LIMIT $2", "Ii",
          before_id, cap);
    if (r == NULL)
        continue;
    for (i = 0; i < PQntuples(r) && *n < cap; i++) {
        store_audit *a = &out[(*n)++];
        memset(a, 0, sizeof *a);
        a->id = gi(r, i, 0);
        a->at = gi(r, i, 1);
        a->actor_cid = (int)gi(r, i, 2);
        gt(r, i, 3, a->action, sizeof a->action);
        gt(r, i, 4, a->target, sizeof a->target);
        gt(r, i, 5, a->detail, sizeof a->detail);
    }
    PQclear(r);
    rc = 0;
    OP_END
}

/* ---- whole tables ---- */

static void put_cols(buf *b, const store_table *t)
{
    size_t i;
    for (i = 0; i < t->n_cols; i++) {
        if (i)
            buf_puts(b, ", ");
        buf_puts(b, t->cols[i].name);
    }
}

/* Rows one at a time (single-row mode), so a large table is never held in
 * memory whole. Not retried: a dump is part of a migration or a check,
 * which starts over on failure. */
static int pg_dump(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx)
{
    store_value v[MAX_PARAMS];
    unsigned char *blob[MAX_PARAMS];
    op o;
    buf sql;
    PGresult *r;
    int rc = -1, ex, stop = 0;
    size_t i;
    if (t->n_cols > MAX_PARAMS)
        return -1;
    memset(blob, 0, sizeof blob);
    op_init(&o, P(s), 0);
    o.no_retry = 1;
    if (op_start(&o) != 0) {
        op_finish(&o, &rc);
        return -1;
    }
    buf_init(&sql, 1024);
    ex = rel_exists(&o, t->name);
    if (ex <= 0) {
        rc = ex == 0 ? 0 : -1;
        goto out;
    }
    buf_puts(&sql, "SELECT ");
    put_cols(&sql, t);
    buf_puts(&sql, " FROM ");
    buf_puts(&sql, t->name);
    buf_puts(&sql, " ORDER BY ");
    buf_puts(&sql, t->cols[0].name);
    if (t->cols[0].type == STORE_TEXT)
        buf_puts(&sql, " COLLATE \"C\"");
    buf_putc(&sql, '\0');
    if (sql.err || !PQsendQuery(o.c, sql.p) || !PQsetSingleRowMode(o.c)) {
        note_fail(&o, NULL, "dump");
        goto out;
    }
    rc = 0;
    while ((r = PQgetResult(o.c)) != NULL) {
        ExecStatusType es = PQresultStatus(r);
        if (es == PGRES_SINGLE_TUPLE && !stop && rc == 0) {
            for (i = 0; i < t->n_cols && rc == 0; i++) {
                int c = (int)i;
                memset(&v[i], 0, sizeof v[i]);
                v[i].null = PQgetisnull(r, 0, c);
                if (v[i].null)
                    continue;
                if (t->cols[i].type == STORE_INT) {
                    v[i].i = gi(r, 0, c);
                } else if (t->cols[i].type == STORE_TEXT) {
                    v[i].p = PQgetvalue(r, 0, c);
                    v[i].n = (size_t)PQgetlength(r, 0, c);
                } else {
                    size_t len = (size_t)PQgetlength(r, 0, c);
                    long got;
                    free(blob[i]);
                    blob[i] = malloc(len / 2 + 1);
                    got = blob[i] ? unhex(PQgetvalue(r, 0, c), len, blob[i], len / 2 + 1) : -1;
                    if (got < 0) {
                        rc = -1;
                        break;
                    }
                    v[i].p = (const char *)blob[i];
                    v[i].n = (size_t)got;
                }
            }
            if (rc == 0 && fn(ctx, v) != 0) {
                stop = 1;
                rc = -1;
            }
        } else if (es != PGRES_SINGLE_TUPLE && es != PGRES_TUPLES_OK) {
            note_fail(&o, r, "dump");
            rc = -1;
        }
        PQclear(r);
    }
out:
    buf_free(&sql);
    for (i = 0; i < MAX_PARAMS; i++)
        free(blob[i]);
    op_finish(&o, &rc);
    return rc;
}

static int load_exec(store *s, const store_table *t, const char *sql, const char *const *vals, const int *lens,
                     const int *fmts, long long id)
{
    PGresult *r;
    OP_BEGIN(s, 1)
    if (sql == NULL)
        continue;
    r = PQexecParams(o.c, sql, (int)t->n_cols, NULL, vals, lens, fmts, 0);
    if (r == NULL || PQresultStatus(r) != PGRES_COMMAND_OK) {
        note_fail(&o, r, "load");
        PQclear(r);
        rc = o.fail == F_CONFLICT ? STORE_CONFLICT : -1;
        continue;
    }
    PQclear(r);
    if (t->counter && bump_id(&o, t->counter, id) != 0)
        continue;
    rc = 0;
    OP_END
}

static int pg_load(store *s, const store_table *t, const store_value *row)
{
    const char *vals[MAX_PARAMS];
    int lens[MAX_PARAMS], fmts[MAX_PARAMS], rc;
    char num[MAX_PARAMS][24];
    buf sql;
    size_t i;
    if (t->n_cols > MAX_PARAMS)
        return -1;
    buf_init(&sql, 1024);
    buf_puts(&sql, "INSERT INTO ");
    buf_puts(&sql, t->name);
    buf_puts(&sql, " (");
    put_cols(&sql, t);
    buf_puts(&sql, ") VALUES (");
    for (i = 0; i < t->n_cols; i++) {
        buf_puts(&sql, i ? ", $" : "$");
        buf_put_u64(&sql, i + 1);
    }
    buf_puts(&sql, ")");
    buf_putc(&sql, '\0');
    for (i = 0; i < t->n_cols; i++) {
        lens[i] = 0;
        fmts[i] = 0;
        if (row[i].null) {
            vals[i] = NULL;
        } else if (t->cols[i].type == STORE_INT) {
            put_num(num[i], row[i].i);
            vals[i] = num[i];
        } else {
            /* text and bytea both go binary: exact bytes, no terminator needed */
            vals[i] = row[i].p ? row[i].p : "";
            lens[i] = (int)row[i].n;
            fmts[i] = 1;
        }
    }
    rc = load_exec(s, t, sql.err ? NULL : sql.p, vals, lens, fmts, row[0].i);
    buf_free(&sql);
    return rc;
}

static const store_ops pg_ops = {
    .name = "postgres",
    .close = pg_close,
    .ping = pg_ping,
    .begin = pg_begin,
    .commit = pg_commit,
    .rollback = pg_rollback,
    .user_get = pg_user_get,
    .user_insert = pg_user_insert,
    .user_update = pg_user_update,
    .user_delete = pg_user_delete,
    .user_count = pg_user_count,
    .user_list = pg_user_list,
    .config_get = pg_config_get,
    .config_set = pg_config_set,
    .config_each = pg_config_each,
    .config_range = pg_config_range,
    .session_create = pg_session_create,
    .session_get = pg_session_get,
    .session_delete = pg_session_delete,
    .session_delete_cid = pg_session_delete_cid,
    .session_delete_cid_except = pg_session_delete_cid_except,
    .session_purge = pg_session_purge,
    .token_create = pg_token_create,
    .token_find = pg_token_find,
    .token_list = pg_token_list,
    .token_delete = pg_token_delete,
    .token_delete_cid = pg_token_delete_cid,
    .token_purge = pg_token_purge,
    .token_count = pg_token_count,
    .fp_put = pg_fp_put,
    .fp_get = pg_fp_get,
    .fp_list_cid = pg_fp_list_cid,
    .fp_touch = pg_fp_touch,
    .fp_delete = pg_fp_delete,
    .fp_purge = pg_fp_purge,
    .kept_put = pg_kept_put,
    .kept_list = pg_kept_list,
    .sector_claim = pg_sector_claim,
    .sector_release = pg_sector_release,
    .sector_get = pg_sector_get,
    .sector_list = pg_sector_list,
    .booking_create = pg_booking_create,
    .booking_delete = pg_booking_delete,
    .booking_list = pg_booking_list,
    .ban_add = pg_ban_add,
    .ban_lift = pg_ban_lift,
    .ban_find = pg_ban_find,
    .ban_list = pg_ban_list,
    .block_set = pg_block_set,
    .block_list = pg_block_list,
    .audit_append = pg_audit_append,
    .audit_list = pg_audit_list,
    .dump = pg_dump,
    .load = pg_load,
};

/* ---- tests ---- */

int pg_store_drop_schema(const char *spec, const char *schema)
{
    pgs tmp;
    op o;
    buf sql;
    int rc;
    if (!valid_schema_name(schema))
        return -1;
    if (strncmp(spec, "pg:", 3) == 0)
        spec += 3;
    memset(&tmp, 0, sizeof tmp);
    op_init(&o, &tmp, 0);
    o.c = connect_one(spec, "");
    if (o.c == NULL)
        return -1;
    buf_init(&sql, 256);
    buf_puts(&sql, "DROP SCHEMA IF EXISTS ");
    buf_puts(&sql, schema);
    buf_puts(&sql, " CASCADE");
    buf_putc(&sql, '\0');
    rc = sql.err ? -1 : simple(&o, sql.p);
    buf_free(&sql);
    PQfinish(o.c);
    return rc;
}
