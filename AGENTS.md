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
make hygiene    # no binaries or .research/ tracked; every source file has its SPDX license header
make hooks      # once per clone: the pre-commit hook adds those headers to staged files
make ctl-check  # install.sh (openfsdctl) against this tree: lint, helpers, what it relies on
make dist       # dist/openfsd-linux-ARCH.tar.gz, the bundle install.sh installs
make sim SIM_SEEDS=N SIM_STEPS=M   # seeded Raft cluster simulation (long sweeps: not on a workstation)
make PG=1 test  # also build the PostgreSQL backend (libpq); OPENFSD_TEST_PG=conninfo tests it
```

A change is done when `make test`, `make asan` and `make windows` all pass with `-Werror`
(and `make ctl-check` when it touches anything `install.sh` relies on).

## Layout and dependency direction

| Path | Owns | May include |
|---|---|---|
| `src/core/` | slices, buffers, JSON, MessagePack, logging, threads (POSIX/Win32) | libc only |
| `src/proto/` | FSD wire format: parse, serialize, validate. **Pure**: no I/O, no globals, no allocation | `core/` |
| `src/v2/` | v2 wire format (`docs/protocol-v2*.md`): application message catalog, FSD ↔ v2 translation, transport packets and frames (`packet.h`); the motion contract (`motion.c` model, `filter.c` sender filter/tiers/validator, `state.c` STATE/DEMAND bodies, `fsdmotion.c` FSD positions, `p2p.c` peer-to-peer pair and STATE rules). **Pure** like `proto/`; the motion files use no floating point | `core/ proto/` |
| `src/crypto/` | md5, sha1 (the WebSocket handshake only), sha256, hmac, bcrypt, base64, CSPRNG; ChaCha20-Poly1305, X25519, Ed25519, BLAKE2b (`aead.h`), Noise IK (`noise.h`), key text and join links (`keytext.h`). See `docs/crypto.md` | `core/`; `third_party/monocypher` from `aead.c` only |
| `src/net/` | event loop backends, sockets, UDP sockets (`udp.h`), timers, worker pool and the bounded gate password checks take to it (`gate.c`), fork-join pool (`fjpool.c`) and the write pool on it (`sendpool.c`), service-manager notify (`svc.c`), file helpers for backups (`fs.c`) | `core/` |
| `src/transport/` | v2 connections: cookies, Noise handshake, packet protection, ACKs and loss recovery, reliable stream, datagrams, network time, migration, failover, congestion control. **Pure and time-injected** (no I/O, no clocks; allocation bounded per connection); `driver.c` alone runs an endpoint on a UDP socket from the loop. See `docs/protocol-v2-transport.md` | `core/ crypto/ v2/`; `driver.c` also `net/` |
| `src/world/` | v2 server world store: latest motion model per aircraft and per-tier forwarded views, spatial grid, tiered interest (demand per sender, visible tables and handles per receiver), latest-state reliability, STATE records of each receiver's snapshot. No I/O; time passed in | `core/ v2/ net/fjpool.h`; `net/loop.h` for step timings only (`world_clock_us`) |
| `src/fsd/` | sessions, login, registry, routing, handlers; peers (`peer.h`): server-side sessions that stand for v2 sessions, so plaintext clients see them | `core/ proto/ crypto/ net/ db/` |
| `src/v2srv/` | the v2 server (all-in-one): UDP listener and sessions, login, message routing, rate limits, sector authority (`v2srv_authority`), shared ATC tracks and code assignment (`track.c`), shared facility records (`facdata.c`), the operator's facility data (`facfiles.c`: read and hashed on a worker, parsed with `atc/`, served to clients by hash over `FILE_REQUEST`) and the facility automation on it (`auto.h`; `atcauto.c`: the pass loop, its inputs, STARS automation per facility; `eramauto.c`: ERAM computer ids, conflict alert, coasts, association, route-line expiry, beacon codes of kept plans; `towauto.c`: ASDE-X/SAID safety logic, hold bars, surface coasts and suspends; `stripsvc.c`: strip printing, facility close, TDLS lists and PDC delivery; written as facility records with writer 0, tracks given by acting for a controller; on edges per ARTCC under a lease from the sector authority), flight plans, resume tokens, snapshot ticks on `world/`, peer-to-peer tickets and rendezvous (`p2p.c`, core and edge halves kept apart), demo traffic the server flies itself (`demo.c`), and the bridge to plaintext FSD through `fsd/peer.h`. See `docs/v2-server.md`, `docs/p2p.md` | `core/ crypto/ net/ transport/ v2/ world/ store/ atc/`, `fsd/peer.h`, `fsd/server.h` |
| `src/link/` | the FSD link (`openfsd link`, liblink): one FSD client on one side, a v2 session on the other; FSD server emulation, callsign aliases, motion derivation and synthesis, device keys. Public C ABI in `link.h` (`olink_*`), engine in `core.h`. See `docs/link.md` | `core/ crypto/ proto/ net/ transport/ v2/ client/`, `app/keys.h` |
| `src/ctl/` | multi-server roles (`ctl.h`): the edge↔core control plane (registration, leases, session registry, logins/plans/sectors forwarded to the core, subscriptions, edge list), the edge↔edge data plane (per-tier STATE forwarding with latest-state reliability, routed messages) and relays. Loop thread only; the core's store calls run on workers. See `docs/deployment.md` | `core/ crypto/ net/ transport/ v2/ world/ store/`, `v2srv/v2srv.h`, `fsd/server.h` |
| `src/atc/` | NAS facility data and automation shared by the server and the nas engine: the facility model (`facility.c`: ARTCC documents, positions, neighbours, TCP consolidation), the NavData.dat reader (`navdata.c`, `magvar.c`), aircraft wake classes (`acdata.c`), the built-in Dublin set (`demo.c`), shared record kinds and layouts (`kinds.h`, `nasrec.c`, `posrec.c`, `towrec.c`, `strips.c`), plan field forms (`fields.c`), the STARS rules (`starsgeo.c`), ERAM geometry and conflict probe (`eramgeo.c`) and the surface safety logic (`surface.c`). **Pure**: no I/O, no clocks, no globals | `core/` |
| `src/nas/` | the nas engine (`nas.h`): a server on 127.0.0.1 for the CRC adapter, on the client's computer, backed by one v2 session through the client core. Facility data comes from `atc/` (the model, NavData, aircraft data, the built-in Dublin set), read from a local directory or copied from the server into a cache directory (`sync.c`: `FILE_REQUEST` before a login, checked by hash); the records it sends (`dto.c`), the HTTP documents and sign-in (`endpoints.c`), the SignalR hub protocol (`signalr.c`: pure) and hub connections over WebSocket (`hub.c`), hub methods and topics (`hubcalls.c`), the session, text, tracks and the UDP side channel (`engine.c`), open positions shared between engines through one `FACILITY_DATA` record per session (`positions.c`: the controller list, secondary positions, position changes and co-workers; the record itself is `atc/posrec.c`), the ARTCC's flight plans (`plans.c`), the STARS display on the shared v2 tracks (`stars.c`: tracks, consolidation, the view; `starscmd.c`: commands as v2 ATC messages, plan amendments and facility records; `starscoord.c`: coordination lists, configuration plans and unsupported data blocks on facility records; `starsgram.c`: the command grammar, pure; `starsrec.c`: its records, pure; `starsauto.c`: what the server's STARS automation publishes (conflict alerts, approach spacing, coasting tracks, line numbers) as every display shows it), the ERAM display on the same tracks (`eram.c`: targets with history, tracks, data blocks, messages as v2 ATC messages, what the server's ERAM automation publishes; `eramrec.c`: its records and message grammar, pure; `eramroute.c`: routes against NavData, pure), the tower displays (`tower.c`: surface targets and tracks of two surface display kinds, the tower cab and ground targets, their tags and temporary data, what the server's tower automation publishes (safety alerts, hold bars, coasts); `towerrec.c`: their records, pure), flight strips (`strips.c`; records in `atc/strips.c`), departure clearances and hold annotations (`tdls.c`), and the facility records the tower displays share through v2 `FACILITY_DATA` (`frec.c`). One loop thread; time passed in, like `link/` | `core/ crypto/ proto/ net/ http/ transport/ v2/ client/ atc/`, `link/alias.h` |
| `src/client/` | the reusable v2 client core (`client.h`): connect, login, own-aircraft sender filter, received view, reliable messages, resume, network time, peer to peer (`peer.c`). No threads | `core/ crypto/ net/ transport/ v2/` |
| `src/gui/` | the GUI client `openfsd-client` (`make client`, `docs/client.md`): view model (`model.c`: no I/O, clock or threads), settings and device key (`settings.c`), PNG writer, session on the client core (`session.c`), Nuklear screens (`ui.c`), the window (`backend_glfw.c`: the only file with OpenGL code), updates (`update.c`: pure; `updater.c` and `platform.c`: `curl` child processes and the swap; the release key in `update_key.h`), client adapters it installs and updates (`adapters.c`: the table; `unzip.c`: pure, stored zips), `main.c`. Never linked into the server | `core/ crypto/ net/ transport/ v2/ client/`, `app/keys.h`; `ui.c`, `backend_glfw.c` also `third_party/nuklear` (through `gui/nk.h`); `backend_glfw.c` also `third_party/glfw` and OpenGL |
| `src/store/` | the storage interface (`store.h`) every caller uses; the PostgreSQL-wire backend (`pg.c`, `make PG=1` only) | `core/ crypto/ db/`, libpq (`pg.c` only) |
| `src/db/` | the SQLite backend of `store/backend.h`: schema, migrations, legacy import | `core/ crypto/ store/`, `third_party/sqlite` |
| `src/cluster/` | Raft consensus: pure core and wire format, durable log store, node driver, replicated state machine interface; the replicated store's state machine (`rsm.c`); a group node on its own thread over the v2 transport (`group.c`, framing in `cnet.c`), the replicated store backend (`replstore.c`), the admin client (`admin.c`) | `core/ crypto/`; `rsm.c` also `store/ db/`; `group.c`, `replstore.c`, `cnet.c`, `admin.c` also `store/ net/ transport/` |
| `src/http/` | HTTP/1.1 server, router, forms, cookies, JSON, protocol upgrades and WebSocket framing (`ws.c`) | `core/ net/`; `ws.c` also `crypto/` |
| `src/app/` | settings cache, accounts and credentials (JWT, passwords, API tokens), FSD auth callback, key files (`keys.c`), cluster flags and `openfsd cluster` (`cluster_cmd.c`), the `--role` flags and their wiring (`roles.c`) | `core/ crypto/ store/`, `db/legacy.h` (migrate), `fsd/server.h`, `cluster/group.h` `cluster/admin.h` `cluster/rsm.h` `net/fs.h` (`cluster_cmd.c`), `ctl/ctl.h` `v2srv/v2srv.h` `cluster/cnet.h` `transport/driver.h` `net/` (`roles.c`) |
| `src/ops/` | health monitor (readiness, load shedding), backup schedule and retention | `core/ net/ store/`, `db/backup.h` (SQLite backups) |
| `src/web/` | pages, API v1, datafeed, live stream | everything above **except** `fsd/` and `v2srv/` internals (use `fsd/control.h` and `v2srv/v2srv.h` only) |
| `src/web/static/` | the stylesheet and browser script, embedded at build time and served by content hash | — |
| `install.sh` | the installer and **openfsdctl** (`docs/install.md`): one bash script that installs the server, asks the setup questions, and manages it and every other server of the network over SSH (console, settings, updates and rolling updates, backups, adding and removing servers). Functions only; `main "$@"` is the last line | bash 4+, curl, jq, ssh, systemd |
| `tools/` | build-time host tools (`embed.c`), `dist.sh` (`make dist`: the Linux bundle `install.sh` installs), `dev-version.sh` (a development build's version), `legacy-export.sh` for `openfsd migrate`, `motion-replay.c` (`make motion-check`: synthetic flight corpus through the motion contract), the GUI client's release packaging (`client-dist.sh`, `client-setup.nsi` for NSIS, `client-verify.sh`) and its signed manifests (`release-sign.c`) | libc only; `motion-replay.c` also `core/` and `v2/`; `release-sign.c` also `core/slice` and `crypto/` |
| `tools/wireshark/` | `openfsd.lua`, a Wireshark dissector for v2 that decrypts with an `OPENFSD_KEYLOG` key log; its message catalog is generated from `tests/fixtures/v2/gen.py` by `gen_catalog.py` (run it after a catalog change; `--check` must pass) | Lua (Wireshark 4.6+), python3 |
| `third_party/sqlite/` | vendored SQLite amalgamation (see its README) | — |
| `third_party/monocypher/` | vendored Monocypher 4.0.3 + its Ed25519 option (see its README); own flags, no `-Werror` | — |
| `third_party/glfw/`, `third_party/nuklear/` | vendored GLFW 3.4 and Nuklear 4.13.4 for the GUI client only (see their READMEs); own flags, no `-Werror` | — |
| `tests/unit/` | unit tests (`suites.h` registers suites; `sim.c` is the simulated network for the transport) | anything |
| `tests/sim/` | deterministic Raft cluster simulation and linearizability checker (`make sim`) | anything |
| `tests/gui/` | `gui-demo`: a loopback v2 server with simulated traffic for the GUI client (`make gui-demo`) | anything |
| `tests/fuzz/`, `tests/bench/` | the mutation fuzzer (`make fuzz`) and benchmarks | anything |
| `tests/store/` | storage drills: failover write loop, migration round trip | anything |
| `tests/cluster/` | cluster drills with real processes (`drill.sh`) and their driver (`make build/cluster-driver`) | anything |
| `tests/roles/` | role drills with real processes, netem and partitions (`drill.sh`) and their client probe (`make roles-probe`) | anything |
| `tests/fixtures/` | golden inputs: FSD packets, v2 messages/state/motion/transport (with their independent encoders `gen.py`), crypto test vectors, JWTs, legacy databases | — |
| `tests/contract/`, `tests/crash/` | `make contract` (`openapi_check.py`: a running binary against `docs/api/openapi.yaml`) and `make crash-test` (`crash_restart.py`) | python3 |
| `tests/ops/` | `check-metrics.sh` (every metric the alert rules and dashboard use is served by a running binary) and `promtool test rules` cases for the alerts | — |
| `deploy/` | systemd unit, launchd plist, Prometheus alert rules, Grafana dashboard, `release.conf` (`min_upgrade_from` for the release workflow) | — |
| `tests/ctl/` | `check.sh` (`make ctl-check`): lints `install.sh`, tests its helpers, and checks every setting, API path and field, log line, CLI command and bundle file it relies on against this tree | bash |
| `adapters/vpilot/` | the vPilot 3.12.1 adapter (`docs/adapters.md`): C# for .NET Framework 4.7.2/x86, hooks that hand vPilot's FSD lines to liblink in-process, and the launcher that loads it; `tests/` has the test-only synthetic simulator, the UI Automation driver and the end-to-end script. Not C99 and outside the C rules below; built by `build.ps1` (Windows, or Linux with the .NET SDK and pwsh: CI builds it in every run and ships it with each client release), never by the default build | liblink (`link.dll`, P/Invoke), Harmony (NuGet, pinned, locked) |

## C rules

- C99, `-std=c99 -Wpedantic`. No VLAs, no GNU extensions outside `#if` guards, no C11 headers.
- Platform code (Win32 vs POSIX) only in `src/core/thread.c` (threads, plus `file_sync`/`file_replace` for
  durable files), `src/crypto/encode.c` (CSPRNG), `src/app/keys.c` (owner-only key files), `src/net/`,
  `src/gui/backend_glfw.c` (the GUI client's window and OpenGL) and `src/gui/platform.c` and `updater.c`
  (the GUI client's child processes, files and how it replaces itself). Everything else is portable.
- Crypto goes through `src/crypto/aead.h` and `noise.h`; never include Monocypher elsewhere. Compare secrets with
  `crypto_ct_equal`, wipe them with `crypto_wipe_mem`, and never branch on or index by secret bytes.
- `src/cluster/raft.c` is pure and deterministic: no I/O, clock reads, threads or global state. Time and
  randomness come from the caller. Changes to it must keep `make sim` passing (a long sweep for anything
  touching elections, leases, membership or snapshots).
- Every buffer that holds network input has a size limit. Use `buf` (sticky `err`) and `slice`; never
  `strcpy`/`sprintf`/`strcat`/`gets`. `snprintf` only for logs.
- Parse numbers with `slice_to_*`, not `atoi`/`strtod` (locale and error handling).
- No `abort()`/`assert()` on input-dependent paths; return an error. `assert` is fine for internal invariants.
- One event-loop thread owns all session and registry state and the event loop. Worker threads touch
  only their job struct and hand results back through the loop's wakeup queue. No locks around the
  registry.
- The one exception is fork-join (`src/net/fjpool.c`): the loop thread hands threads disjoint work,
  does its own share, and waits for all of them before it touches any session again. Nothing else runs
  while they are out. It is used for exactly these:
  - Socket writes (`src/net/sendpool.c`): inside a flush, write threads get disjoint `send_item`s
    (socket, pointer, length), read only the queued bytes and write only the item's result; the loop
    thread books the results, then closes or re-arms sessions (a close broadcasts, which grows other
    queues). Each session is in a batch at most once, so its bytes keep their order.
  - v2 snapshot builders (`src/world/`, `src/v2srv/`): they read the world store and write only their
    own buffers and results (their observers' visible tables and snapshot state, per-entity result
    slots, thread-local packet buffers, per-connection packet builds with `tp_conn_packet_begin_mt`);
    the loop thread still owns all mutable state, applies the results after the join and settles the
    connections.
  - v2 socket reads and writes (`tp_driver_shard_rx` in `src/transport/driver.c`): the server's port
    is a group of `SO_REUSEPORT` sockets, one task per socket. Reading, a task runs `recvmmsg` on its
    socket into that socket's own buffers and writes only its count; after the join the loop thread
    hands every datagram to the endpoint itself (one client's datagrams arrive on one socket, so they
    keep their order). Writing, the loop thread first builds and encrypts the datagrams and gives each
    address to one socket; a task runs `sendmmsg` on its share and writes only how many went. The
    tasks never see the endpoint, its connections or sessions.
  Never give these threads anything else.
- A cluster group (`src/cluster/group.c`) runs on a thread of its own with its own loop, Raft node,
  transport endpoint and state machine; nothing else touches them. Other threads call `group.h`, which
  queues a request under the group's mutex and waits on a condition variable, so its blocking calls
  (writes, linearizable reads, sector claims) belong on worker threads, never on an event loop. Status,
  metrics and the token keys are copies published under that mutex.
- The v2 transport is loop-thread state like sessions: an endpoint and its connections belong to the thread
  that owns the loop, take time as an argument, and never touch sockets; `transport/driver.c` moves the
  datagrams. A server's handshake key work (`tp_hs_job`: copies of the static key and the INITIAL's bytes,
  room for the result; the worker touches nothing else) may run on a worker pool; the result comes back through the
  wakeup queue and the loop thread commits it (`tp_endpoint_handshake_done`).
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
- v2 motion (`docs/protocol-v2-motion.md`): STATE/DEMAND golden bodies in `tests/fixtures/v2/state/bodies.tsv`
  come from `tests/fixtures/v2/state/gen.py` (an independent encoder; `--check` must pass). The model and filter
  conformance vectors in `tests/fixtures/v2/motion/` are written by `make motion-vectors`; regenerate them only
  for a deliberate change to the model or filter, and keep `make motion-check` passing.
- Update the matching page under `docs/` with field table, server behavior, and evidence (record the
  evidence in the local `docs/research/evidence.md`). Examples in docs must be copied from fixtures.
- v2 transport changes: fixture in `tests/fixtures/v2/transport.tsv` (from an encoder independent of the C
  code), a test in `tests/unit/test_v2.c` or `test_transport.c`, and `docs/protocol-v2-transport.md`.
- Never reorder or silently change bytes the server forwards; the server relays lines verbatim
  unless the docs say it rewrites them.

## Server changes and openfsdctl

`install.sh` (openfsdctl) drives the server from outside: its settings (`OPENFSD_*`), CLI
commands (`openfsd cluster`, `migrate`, `backup`), HTTP API paths and fields, `/readyz` and
`cluster status` fields, startup log lines and the systemd unit. A change to any of them is a
change to `install.sh` too, in the same commit, and `make ctl-check` must pass. A new server
setting goes into its catalog (`catalog()`, with a type and help, or group `-` when the Network
screens own it). Bump `CTL_PROTO` when a node command or its output changes incompatibly.

Releases: every green CI build of `dev` publishes a development build (`v2.1.0-dev.N`, the `dev`
update channel). Release candidates (`v2.1.0-rc.1`) and releases (`v2.1.0`) are tags on `main`,
made only when the owner asks for one. Keep a rolling update working (servers of the previous
release run beside the new one; clients never have to update with the servers). A change that
cannot sets `min_upgrade_from` in `deploy/release.conf` and says how to update in the release notes.

Mixed releases (`docs/upgrades.md`): a new replicated op or SQLite migration raises
`OPENFSD_COMPAT` (`src/core/compat.h`): give the op its level in `rsm_op_level`, append the
schema to `level_schema[]` in `src/db/db.c`, and keep the code working on every level's schema
from `OPENFSD_COMPAT_MIN` up. PostgreSQL migrations only add. Messages between servers append
fields; never bump a strict format byte (`RSM_VERSION`, `SNAP_VERSION`, `HELLO_VERSION`,
`RAFT_WIRE_VERSION`, `CTL_VERSION`).

The GUI client updates itself from releases (`docs/client.md`): never change the release key in
`src/gui/update_key.h` (clients built with the old one would stop updating), and keep the asset
names `tools/client-dist.sh` gives (`openfsd-client-PLATFORM.manifest` and the file it names).

## HTTP API changes

- `docs/api/openapi.yaml` is the contract. Change it in the same commit as the handler, and keep
  `make contract` (validates a running binary's responses against it) passing.
- Endpoints that existed in v1.0 keep their request/response shapes.

## Research inputs

Client binaries (vPilot, VRC, vatSys) live in the gitignored `.research/clients/`. xPilot is open
source, so read its source rather than a binary. Never commit binaries, decompiled output, or
`.research/`. Describe what decompiled code does in our own words; don't paste it. Notes on a client's internals
(its classes, hook points, private endpoints, data formats) go only in the gitignored
`docs/research/`, never in tracked docs: those say what openfsd does and how to use it. Never run client
binaries or installers, with one exception the owner approved (2026-12-12): vPilot (its installer
and the injected adapter) may run only inside the dedicated Windows test VM on the test
host, connected only to openfsd test servers, with outbound firewall rules that keep it off VATSIM.
Nothing else runs any client binary, anywhere.

## Commits

Conventional prefixes (`feat(proto):`, `fix(fsd):`, `docs:`, `build:`, `test:`). One logical change per commit.
