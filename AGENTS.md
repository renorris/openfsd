# openfsd — rules for agents and contributors

openfsd is **one C99 binary** (FSD server + HTTP API + web UI + SQLite). The plan of
record is `docs/design/c99-rewrite.md`; read it before structural changes when you have it.

`docs/design/`, `docs/research/` and `docs/security/` are local working notes: they are gitignored and
must never be committed (`make hygiene` fails if they are). Don't link to them from tracked files.

## Build and test

```bash
make            # ./openfsd
make test       # unit tests
make asan       # unit tests under AddressSanitizer + UBSan
make windows    # mingw-w64 cross build → openfsd.exe
make crash-test # SIGKILL mid-write, restart, check data and time to ready
make hygiene    # no binaries or .research/ tracked
make PG=1 test  # also build the PostgreSQL backend (libpq); OPENFSD_TEST_PG=conninfo tests it
```

A change is done when `make test`, `make asan` and `make windows` all pass with `-Werror`.

## Layout and dependency direction

| Path | Owns | May include |
|---|---|---|
| `src/core/` | slices, buffers, JSON, logging, threads (POSIX/Win32) | libc only |
| `src/proto/` | FSD wire format: parse, serialize, validate. **Pure**: no I/O, no globals, no allocation | `core/` |
| `src/v2/` | v2 wire format (`docs/protocol-v2*.md`): application message catalog, FSD ↔ v2 translation. **Pure** like `proto/` | `core/ proto/` |
| `src/crypto/` | md5, sha256, hmac, bcrypt, base64, CSPRNG; ChaCha20-Poly1305, X25519, Ed25519, BLAKE2b (`aead.h`), Noise IK (`noise.h`), key text and join links (`keytext.h`). See `docs/crypto.md` | `core/`; `third_party/monocypher` from `aead.c` only |
| `src/net/` | event loop backends, sockets, timers, worker pool, fork-join write pool, service-manager notify (`svc.c`), file helpers for backups (`fs.c`) | `core/` |
| `src/fsd/` | sessions, login, registry, routing, handlers | `core/ proto/ crypto/ net/ db/` |
| `src/store/` | the storage interface (`store.h`) every caller uses; the PostgreSQL-wire backend (`pg.c`, `make PG=1` only) | `core/ crypto/ db/`, libpq (`pg.c` only) |
| `src/db/` | the SQLite backend of `store/backend.h`: schema, migrations, legacy import | `core/ crypto/ store/`, `third_party/sqlite` |
| `src/http/` | HTTP/1.1 server, router, forms, cookies, JSON | `core/ net/` |
| `src/app/` | settings cache, accounts and credentials (JWT, passwords, API tokens), FSD auth callback, key files (`keys.c`) | `core/ crypto/ store/`, `db/legacy.h` (migrate), `fsd/server.h` |
| `src/ops/` | health monitor (readiness, load shedding), backup schedule and retention | `core/ net/ store/`, `db/backup.h` (SQLite backups) |
| `src/web/` | pages, API v1, datafeed, live stream | everything above **except** `fsd/` internals (use `fsd/control.h` only) |
| `src/web/static/` | the stylesheet and browser script, embedded at build time and served by content hash | — |
| `tools/` | build-time host tools (`embed.c`), `legacy-export.sh` for `openfsd migrate` | libc only |
| `third_party/sqlite/` | vendored SQLite amalgamation (see its README) | — |
| `third_party/monocypher/` | vendored Monocypher 4.0.3 + its Ed25519 option (see its README); own flags, no `-Werror` | — |
| `tests/unit/` | unit tests (`suites.h` registers suites) | anything |
| `tests/store/` | storage drills: failover write loop, migration round trip | anything |

## C rules

- C99, `-std=c99 -Wpedantic`. No VLAs, no GNU extensions outside `#if` guards, no C11 headers.
- Platform code (Win32 vs POSIX) only in `src/core/thread.c`, `src/crypto/encode.c` (CSPRNG), `src/app/keys.c`
  (owner-only key files) and `src/net/`. Everything else is portable.
- Crypto goes through `src/crypto/aead.h` and `noise.h`; never include Monocypher elsewhere. Compare secrets with
  `crypto_ct_equal`, wipe them with `crypto_wipe_mem`, and never branch on or index by secret bytes.
- Every buffer that holds network input has a size limit. Use `buf` (sticky `err`) and `slice`; never
  `strcpy`/`sprintf`/`strcat`/`gets`. `snprintf` only for logs.
- Parse numbers with `slice_to_*`, not `atoi`/`strtod` (locale and error handling).
- No `abort()`/`assert()` on input-dependent paths; return an error. `assert` is fine for internal invariants.
- One event-loop thread owns all session and registry state and the event loop. Worker threads touch
  only their job struct and hand results back through the loop's wakeup queue. No locks around the
  registry.
- The one exception is socket writes (`src/net/sendpool.c`), and it is fork-join: inside a flush the
  loop thread hands write threads disjoint `send_item`s (socket, pointer, length), sends its own share,
  and waits for all of them before it touches any session again. Nothing else runs while they are out.
  Write threads read only the queued bytes and write only the item's result; the loop thread books the
  results, then closes or re-arms sessions (a close broadcasts, which grows other queues). Each session
  is in a batch at most once, so its bytes keep their order. Never give write threads anything else.
- A slow client must never block the loop: sends append to a bounded per-client output buffer, and
  overflow disconnects that client.
- Log with `log_*`; no `printf` outside `main.c` and tests.

## Storage

- Everything persistent goes through `store/store.h`; `app/` and `web/` never run SQL.
  docs/storage.md has the rules; in short: a write never reads the clock or the CSPRNG
  in SQL (the caller passes values in), IDs come from `AUTOINCREMENT`/`id_counters`
  (no sequences), and a new table is added to both backends' migrations and to
  `store_tables[]`.
- The default build must not need libpq: PostgreSQL code stays in `src/store/pg.c` or
  behind `#ifdef OPENFSD_PG`.

## Wire-format changes

- Golden fixture under `tests/fixtures/packets/` plus a unit test in `tests/unit/test_proto*.c`.
- v2 application messages: fixtures in `tests/fixtures/v2/messages/` come from `tests/fixtures/v2/gen.py`
  (an independent encoder), which also writes the catalog in `docs/protocol-v2.md`; run it after a
  catalog change, and `gen.py --check` must pass. Unit tests in `tests/unit/test_v2_*.c`.
- Update the matching page under `docs/` with field table, server behavior, and evidence (record the
  evidence in the local `docs/research/evidence.md`). Examples in docs must be copied from fixtures.
- Never reorder or silently change bytes the server forwards; the server relays lines verbatim
  unless the docs say it rewrites them.

## HTTP API changes

- `docs/api/openapi.yaml` is the contract. Change it in the same commit as the handler, and keep
  `make contract` (validates a running binary's responses against it) passing.
- Endpoints that existed in v1.0 keep their request/response shapes.

## Research inputs

Client binaries (vPilot, VRC, vatSys) live in the gitignored `.research/clients/`. xPilot is open
source, so read its source rather than a binary. Never commit binaries, decompiled output, or
`.research/`. Describe what decompiled code does in our own words; don't paste it. Never run client
binaries or installers.

## Commits

Conventional prefixes (`feat(proto):`, `fix(fsd):`, `docs:`, `build:`, `test:`). One logical change per commit.
