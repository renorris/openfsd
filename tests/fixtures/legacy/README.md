# Legacy data fixtures

Data written by earlier openfsd releases, for `openfsd migrate`. The SQLite
databases are kept as `.dump` text; tests rebuild them.

| File | Written by | Accounts (CID: password) |
|---|---|---|
| `v1.0-sqlite.sql` | v1.0-beta.9 (`fsd` + `web`, SQLite), users and settings made through its own API | 1: `3936c2ea7ccc06c1`, 2: `pilot-pass-1`, 3: `ctrl-pass-2`, 4: `sup-pass-3` |
| `v1.0-postgres.jsonl` | `tools/legacy-export.sh postgres` against PostgreSQL 17 holding the v1.0 schema; hashes from golang.org/x/crypto/bcrypt | 1: `pg-admin`, 1000002: `pg-pilot`, 1000003: invalid hash, 1000004: `pg-pilot` (rating 99) |
| `v0.1-mysql.jsonl` | `tools/legacy-export.sh mysql` against MySQL 8.4 after v0.1-alpha created its administrator; CID 100001 inserted with v0.1's cost-4 hashing | 100000: web `553e615c047894588c92036579932f39`, FSD `1e83462ae0b266f4a0a38c15d588d1ea`; 100001: web `v01-web`, FSD `v01-fsd` |
| `dev-rqlite.sql` | `tools/legacy-export.sh rqlite` against rqlite holding the Go dev line's schema | 1, 2: `rq-pass` |

v1.0 stores password hashes as BLOBs. Its PostgreSQL support never worked
as released (its migration and its user insert are both invalid SQL), so
that schema was created by hand. Secrets in these files are test values.
