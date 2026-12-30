# Storage

openfsd keeps everything it persists (accounts, settings and the JWT secret, web sessions,
API tokens, flight plans, sector ownership, ATC bookings, bans and the audit log) behind
one storage interface, `src/store/store.h`. Three backends implement it:

| Backend | Build | `--db` / `--store` value | Use it when |
|---|---|---|---|
| SQLite | always (vendored) | a file path, default `openfsd.db` | one server; the default, nothing to run beside openfsd |
| PostgreSQL wire | `make PG=1` (links libpq) | `postgres://…` or `postgresql://…` URL, or `pg:` + a key=value conninfo | the database must outlive or be shared beyond one host; you already run PostgreSQL; you want YugabyteDB's replicated storage |
| Replicated SQLite | always | none: `--cluster-id` and the other cluster flags ([clustering](clustering.md#operating-a-group)) | several openfsd servers share accounts, settings and sector ownership and must keep working when one host fails, with nothing to run beside them |

SQLite is the right choice for almost every deployment: it is fast, needs no setup and is
backed up by copying a file (stop the server, or use `sqlite3 openfsd.db ".backup x.db"`).
Choose PostgreSQL when the database itself must survive the loss of the host, or when other
tools need to read it while openfsd runs.

The default build has no dependencies beyond libc. A binary built without `PG=1` refuses a
PostgreSQL URL with:

```
store: this openfsd was built without PostgreSQL support; rebuild it with "make PG=1" or use a SQLite file
```

### Replicated SQLite

A clustered openfsd (`--cluster-id`) keeps a full SQLite copy on every member and keeps the
copies identical through the group's Raft log (`src/cluster/replstore.c`, `rsm.c`):

- **Writes** become operation records with every value already computed (the front end
  fixes the clock and random values before a backend sees a write, so applying a record twice
  gives the same rows). The record is committed on a majority of the voters (each fsyncs its
  log), then every member applies it to its own copy in log order. The call returns once the
  write is committed and applied on the node that made it. A follower forwards its writes to
  the leader. A write whose outcome a leader change hid is proposed again and applied once:
  each record carries its proposer's id and sequence number, and the state machine remembers
  recent results.
- **Reads** that grant authority (an account by CID, for logins and token checks; a ban
  check; a sector's owner) first pass a linearizable barrier: a lease read on the leader,
  ReadIndex elsewhere; so does a flight plan by account and label, which a login may attach.
  Lists, counts, settings and web sessions come from the local copy and may trail the leader
  by the replication delay.
- **Read-only without a majority.** Writes and authority reads fail with -1 and
  `store_unavailable()` gives the reason; local reads keep working. FSD logins are refused
  with "Logins are paused (server cluster read-only)", the API answers `503` with the reason,
  and `/readyz` is not ready.
- **Durability** is the Raft log's. The SQLite copy runs with `synchronous=OFF` and is
  rebuilt at every start from the latest snapshot plus the log, so a crash mid-write never
  leaves it half-applied. A new or lagging member catches up from a snapshot (the whole
  database, serialized, sent in chunks) and then the log.
- Transactions spanning several calls are not atomic across the group: each write is its own
  entry. Nothing in openfsd relies on that except `openfsd migrate`, which loads into a
  single-server database, never into a group. A member's `store.db` is removed and rebuilt
  from the snapshot and the log at every start, so copying a file there does nothing.
- A group is founded from an existing database (SQLite or PostgreSQL) with
  `openfsd cluster seed`, which makes it the group's first snapshot
  ([clustering](clustering.md#founding-a-group-from-an-existing-database)).
- Backups (`--backup-dir`) copy the member's local copy; any voter's copy is the whole
  database, and runs as a single server with `--db`.
- **Schema changes follow the group's compatibility level** ([upgrades](upgrades.md)): a
  member's copy keeps the schema of the group's level even when its binary knows a newer
  one, and every member migrates at the same log entry, the one that raises the level. A
  snapshot records its level (SQLite `application_id`) and schema (`user_version`), and a
  member checks both before it replaces its copy, so a member too old for them stops instead
  of loading what it cannot read. A record of an unknown operation stops the member the same
  way. A single server migrates its database to the newest schema when it opens it.

## Configuration

| Flag | Environment | |
|---|---|---|
| `--db PATH\|URL` | `OPENFSD_DB` | the database: a SQLite file, or with a `PG=1` build a PostgreSQL URL |
| `--store URL` | `OPENFSD_STORE` | the same as `--db`; `OPENFSD_STORE` wins over `OPENFSD_DB` |
| `--workers N` | | at most this many threads check passwords and use the database (default 4); they [start when there is work](operations.md#threads) |

Database work runs on the worker threads, never on the event loop. With PostgreSQL each
worker gets its own connection from a pool of `workers + 2`.

### PostgreSQL

```sh
make PG=1                      # needs libpq; pg_config locates it (or set PG_CONFIG,
                               # PG_CFLAGS, PG_LIBS)
./openfsd --db 'postgresql://openfsd:PASSWORD@db.example.net:5432/openfsd?sslmode=verify-full'
```

- Everything after the scheme is handed to libpq, so every libpq parameter works:
  `sslmode`, `sslrootcert`, `target_session_attrs`, `options=-csearch_path%3Dmyschema`, and
  the `PG*` environment variables and `~/.pgpass`. TLS and SCRAM authentication come from libpq.
- Give several hosts (`postgresql://u:p@a:5432,b:5432,c:5432/db`) and a lost connection is
  re-opened on the next host that answers.
- openfsd creates its tables on first start and records its schema version in
  `store_schema`. The role needs `CREATE` on the schema it writes to. Tables of an older
  openfsd release in the same database are refused: export them with
  `tools/legacy-export.sh` and import with `openfsd migrate`.
- Each write runs in its own transaction. Serialization failures, deadlocks, YugabyteDB
  restart-read and leader-change errors, and connections lost before `COMMIT` are retried
  with backoff, at most 12 times (about 10 seconds in all). A connection lost *during*
  `COMMIT` is reported as an error rather than retried: the write may or may not have
  applied, and the caller (a web form, an API request) reports a failure.
- Logs never contain the URL; libpq's error messages name the host but not the password.

### YugabyteDB

YugabyteDB speaks the PostgreSQL protocol; use the same `PG=1` binary and a YSQL URL
(port 5433 by default). List every node so the pool reconnects to a live one when a node
is lost:

```sh
./openfsd --db 'postgresql://openfsd:PASSWORD@yb1:5433,yb2:5433,yb3:5433/openfsd?target_session_attrs=any'
```

With replication factor 3 the cluster keeps accepting writes with one node down; openfsd
rides through the leader elections that follow with the retries above. The failover drill
below checks that no acknowledged write is lost.

## Moving between backends

`openfsd migrate` copies a database of this release between backends, in either direction.
The target must be new: a SQLite file that does not exist yet, or a PostgreSQL database (or
schema) that holds no openfsd rows yet.

```sh
./openfsd migrate --db 'postgresql://openfsd:PASSWORD@db/openfsd' openfsd.db    # SQLite -> PostgreSQL
./openfsd migrate --db openfsd-copy.db 'postgresql://openfsd:PASSWORD@db/openfsd' # PostgreSQL -> SQLite
./openfsd migrate --dry-run --db unused.db openfsd.db                            # row counts only
```

Every table is copied as is: CIDs and all other IDs, password and token hashes, web
sessions, API tokens and settings including the JWT secret, so users stay logged in and
tokens stay valid. The source is only read, inside one snapshot, so a running server may
keep writing to it (writes after the snapshot are not copied). The target is written in one
transaction, then both databases are read back and every row of every table compared; the
run fails, and a new SQLite target is removed, if anything differs. A report looks like:

```
source: this release's database (sqlite)
  users: 1204 rows
  config: 3 rows
  web_sessions: 12 rows
  api_tokens: 4 rows
  flight_plans: 0 rows
  sectors: 0 rows
  bookings: 0 rows
  bans: 1 row
  audit_log: 310 rows
verified: every table matches the source row for row
wrote the PostgreSQL database
```

Earlier releases' data (v1.0, the Go dev line, legacy exports) is imported into either
backend the same way; see the README's Upgrading section.

To and from the replicated store (a cluster group):

| From | To | How |
|---|---|---|
| SQLite or PostgreSQL | a new group | `openfsd cluster seed SOURCE` on the first member, before its first start ([clustering](clustering.md#founding-a-group-from-an-existing-database)) |
| a group | SQLite | a member's backup (`--backup-dir`, or `openfsd backup --db CLUSTER_DIR/store.db FILE`) is the database: `openfsd --db FILE` |
| a group | PostgreSQL | that backup, then `openfsd migrate --db URL FILE` |

[Deployment](deployment.md#changing-levels) lists every move between levels and backends.

## Flight plans

`flight_plans` holds one row per account and callsign (`UNIQUE (cid, callsign)`, the
callsign upper-cased): the plan's fields as an FSD `$FP` carries them, its revision, the
session it was last attached to (0 for a prefiled plan), three times in seconds: `filed_at`,
`updated_at` and `active_at`, its last activity, and `changed_ms`, when its fields were last
changed (unix ms, on the server that took the filing or amendment). The relink window is
applied by the reader (`store_fp_find` with the oldest `active_at` still current), and
`store_fp_purge` deletes rows older than a time the caller passes in, so neither reads a
clock in SQL.

Writes of a plan are ordered by `changed_ms`, which the writer passes in (0: the write's own
time, as for a prefiling): `store_fp_put` refuses a change older than the stored one with
`STORE_CONFLICT` and returns the stored row, in one transaction. A write that arrives late
(queued on an edge that was cut off from the core, run by a worker after a later one, or sent
by a copy of the session it has since left) therefore never replaces a newer plan; the same
change written again is taken. Upgrading to SQLite schema 7 or PostgreSQL 4 sets `changed_ms`
of existing rows from `updated_at`.

The servers' use of it is in [v2-server.md](v2-server.md#flight-plans). Upgrading to SQLite
schema 6 (PostgreSQL 3) merged the older per-session rows, keeping the newest per account and
callsign.

## Languages

`user_languages` (SQLite schema 8, PostgreSQL 5) has the language an account chose, as a tag such as `de` or
`pt-BR`; an account without a row chose none. `store_language_set` and `store_language_get` are the only ones that
touch it. The tag need not be a language this server has: it stays stored, and counts as none until there is one. In a replicated
group languages can be stored from [compatibility level](upgrades.md) 2; below it `store_language_set` returns
`STORE_TOO_OLD` and nothing is written.

## Rules for contributors

All persistence goes through `store/store.h`. Code in `src/app/` and `src/web/` never
includes a backend header, and never runs SQL itself.

**Writes are deterministic.** A later backend will replicate SQLite with Raft by shipping
each write as a row-change operation and applying it on every replica, so a write must
produce the same rows wherever it runs:

- No clock in SQL: no `now()`, `CURRENT_TIMESTAMP`, `strftime('now')`. Times are passed in
  by the caller (`store.c` stamps `created_at` and `updated_at` before calling the backend).
- No randomness in SQL: no `random()`, `gen_random_uuid()`. Random values (token epochs,
  session IDs, secrets) are made by the caller with the CSPRNG and passed in.
- No sequences or `SERIAL`/`IDENTITY` columns on PostgreSQL. IDs come from the
  `id_counters` table (PostgreSQL) or `AUTOINCREMENT` (SQLite): dense, never reused, the
  same on every replica. Sequences on YugabyteDB are cached per connection and hand out
  IDs out of order.
- A compound write (read, decide, write) runs inside one transaction in the backend:
  a savepoint on SQLite, `SELECT … FOR UPDATE` or `SERIALIZABLE` on PostgreSQL.

**Portable SQL.** Each backend has its own migrations (`src/db/db.c`, `src/store/pg.c`) and
its own statements, but both keep to a common subset so the two schemas stay the same:

- Types: integers (`INTEGER`/`BIGINT`), `TEXT`, blobs (`BLOB`/`BYTEA`). No JSON, arrays,
  enums or timestamps types: times are Unix seconds in `BIGINT`.
- Every table has a primary key. Text keys sort with `COLLATE "C"` on PostgreSQL (byte
  order, as SQLite does).
- `INSERT … ON CONFLICT … DO UPDATE/NOTHING` for upserts; no `INSERT OR REPLACE`.
- Every table is listed in `store_tables[]` (`src/store/store.c`) with the same columns
  on both backends: `openfsd migrate` and the tests copy and compare through it.
- Migrations are append-only. On PostgreSQL they are idempotent (`IF NOT EXISTS`):
  YugabyteDB does not always run DDL transactionally, and a half-applied migration runs
  again.

**Tests.** The store suite (`tests/unit/test_store.c`) runs against SQLite always, and with
a `PG=1` build also against the database in `OPENFSD_TEST_PG`, each run in a new schema it
drops afterwards. The web suite runs on it too, and so does `make contract` with
`CONTRACT_DB`:

```sh
make PG=1 test OPENFSD_TEST_PG='postgresql://openfsd:PASSWORD@localhost/openfsd_test'
CONTRACT_DB='postgresql://openfsd:PASSWORD@localhost/openfsd_test?options=-csearch_path%3Dcontract' \
  make PG=1 contract   # the schema must exist and be empty
```

## Failover drill

`tests/store/failover.sh` checks that no acknowledged write is lost when a database node
dies. It runs `store-writer` (`tests/store/store_writer.c`), which creates accounts and
appends audit entries through the store from several threads and records every write the
store acknowledged. Part-way through, one node is killed with SIGKILL and later restarted;
at the end every acknowledged write must be readable. Failed writes are counted, not
checked.

On a 3-node, replication-factor-3 YugabyteDB cluster started with `yugabyted`:

```sh
make PG=1 build/pg/store-writer
STORE_URL='postgresql://openfsd:PASSWORD@127.0.0.2:5433,127.0.0.3:5433,127.0.0.4:5433/openfsd_test?target_session_attrs=any' \
KILL_CMD='pkill -9 -f "yb-tserver.*127.0.0.3"; pkill -9 -f "yb-master.*127.0.0.3"' \
RESTART_CMD='yugabyted start --base_dir=$HOME/yb/node2' \
sh tests/store/failover.sh
```

`SECONDS_TOTAL`, `KILL_AT`, `DOWN_FOR` and `THREADS` set the timing; the script prints
how many writes were acknowledged before, during and after the outage, and ends with
`failover: PASS: no acknowledged write was lost`.

`tests/store/migrate-roundtrip.sh` runs SQLite → PostgreSQL → SQLite through
`openfsd migrate` and checks the two SQLite files hold identical rows.
