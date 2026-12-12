# openfsd

[![license](https://img.shields.io/github/license/renorris/openfsd)](LICENSE)

An open-source FSD server: the protocol that connects flight simulators and air traffic
control clients in one shared world, as on VATSIM.

One C99 binary runs the FSD server, the web interface, the HTTP API and an embedded SQLite
database. It builds with `make` on Linux, macOS and Windows.

- **Compatible** with the modern VATSIM protocol spoken by vPilot, xPilot, VRC and vatSys.
- **Encrypted v2 protocol** over UDP beside it: pilots and controllers join with a link that pins
  the server's key; plaintext FSD clients and v2 clients share one world ([v2 server](docs/v2-server.md)).
- **Live** web overview: a traffic map and tables streamed as clients move.
- **API** for users, settings, tokens and online clients, specified in OpenAPI.
- **Datafeed** in VATSIM's formats (`status.txt`, `status.json`, `openfsd-data.json`).
- **Single file** state: users, settings and sessions in one SQLite database (or PostgreSQL /
  YugabyteDB with a `PG=1` build).

## Run

```sh
docker compose up -d
docker compose logs openfsd     # first start: administrator CID and password
```

Or build and run it directly:

```sh
make
./openfsd
```

The v2 server listens on UDP `:6810`, the web interface on `:8000`, and plaintext FSD on
`127.0.0.1:6809` (local link adapters only). On first start the server creates an
administrator and prints its password once, creates its v2 key beside the database, and
prints the **join link** v2 clients connect with (it is also on the web overview).

Plaintext FSD sends passwords and traffic unencrypted. To let FSD clients connect from other
machines anyway, set `--fsd-legacy 0.0.0.0:6809`; the server then warns at startup and on the
staff web pages. See [the v2 server](docs/v2-server.md).

## Options

| Flag | Environment | Default |  |
|---|---|---|---|
| `--v2-listen ADDR` | `OPENFSD_V2_LISTEN` | `0.0.0.0:6810` | v2 (encrypted UDP) listen address; `off` disables |
| `--v2-key PATH` | `OPENFSD_V2_KEY` | `openfsd-v2.key` beside the database (on a cluster member: in `--cluster-dir`) | the server's static key, created on first run; clients pin it, so back it up |
| `--v2-public-host HOST` | `OPENFSD_V2_PUBLIC_HOST` | the listen address, else this machine's address | host named in the join link |
| `--edge-id N` | `OPENFSD_EDGE_ID` | `1` (in a cluster: the node id) | this server's edge number (top 16 bits of session ids), `1`–`65535` |
| `--v2-handshakes-per-s N` | `OPENFSD_V2_HANDSHAKES_PER_S` | `500` | new v2 connections per second from everyone together; the rest retry, so a reconnect storm cannot starve the sessions already up |
| `--v2-logins-per-min N` | `OPENFSD_V2_LOGINS_PER_MIN` | `10` | v2 logins per address per minute (also the burst); `0` lifts every per-address limit, for load tests only |
| `--fsd-legacy ADDR` | `OPENFSD_FSD_LEGACY` | `127.0.0.1:6809` | plaintext FSD listen address; `off` disables. Any non-loopback address warns |
| `--fsd ADDR` | `OPENFSD_FSD_ADDR` |  | the same as `--fsd-legacy` (kept for compatibility) |
| `--http ADDR` | `OPENFSD_HTTP_ADDR` | `:8000` | web and API listen address; empty disables |
| `--db PATH\|URL` | `OPENFSD_DB` | `openfsd.db` | SQLite database file, or with a `PG=1` build a `postgres://` URL ([storage](docs/storage.md)) |
| `--store URL` | `OPENFSD_STORE` |  | the same as `--db`; the environment variable wins over `OPENFSD_DB` |
| `--trusted-proxy IP` | `OPENFSD_TRUSTED_PROXY` |  | reverse proxy whose `X-Forwarded-For` is trusted |
| `--fsd-max-clients N` | `OPENFSD_FSD_MAX_CLIENTS` | `1024` | FSD connections in total |
| `--fsd-max-per-ip N` | `OPENFSD_FSD_MAX_PER_IP` | `16` | FSD connections per address (IPv6 per /64) |
| `--fsd-logins-per-min N` | `OPENFSD_FSD_LOGINS_PER_MIN` | `10` | FSD login attempts per address per minute |
| `--fsd-flush-ms N` | `OPENFSD_FSD_FLUSH_MS` | `25` | relayed positions and broadcasts wait up to N ms to share one write per client; `0` writes at once |
| `--fsd-flush-leading 0\|1` | `OPENFSD_FSD_FLUSH_LEADING` | `1` | `1`: a client that has been written nothing for N ms gets its next relayed line at once; only the lines that follow it within N ms wait |
| `--fsd-tiers SPEC` | `OPENFSD_FSD_TIERS` | `default` | fast positions (`^`) to pilots by 3D distance: `default` is `2:0,5:400,15:1200,*:2400` (every line within 2 nm, at most one per 400 ms to 5 nm, per 1.2 s to 15 nm, per 2.4 s beyond); `off` relays every line to everyone in range; or your own `NM:MS,…,*:MS` list. Controllers always get every line |
| `--fsd-write-threads N` | `OPENFSD_FSD_WRITE_THREADS` | one per CPU beyond the first, at most 7 | threads that share each flush's socket writes with the event loop; `0` keeps every write on the loop thread |
| `--workers N` |  | `4` | threads for password hashing and database work |
| `--log-level LVL` |  | `info` | `debug`, `info`, `warn` or `error` |
| `--log-file PATH` | `OPENFSD_LOG_FILE` |  | append the log to a file instead of stderr |
| `--metrics-token T` | `OPENFSD_METRICS_TOKEN` |  | bearer token for `/metrics`; without it, loopback only |
| `--backup-dir DIR` | `OPENFSD_BACKUP_DIR` |  | scheduled online backups into DIR |
| `--backup-interval D` | `OPENFSD_BACKUP_INTERVAL` | `6h` | how often (`30m`, `6h`, `1d`; `off`) |
| `--backup-keep N` | `OPENFSD_BACKUP_KEEP` | `12` | newest backups kept |
| `--shutdown-grace-ms N` | `OPENFSD_SHUTDOWN_GRACE_MS` | `5000` | on `SIGTERM`, how long to drain clients |
| `--overload-*` | `OPENFSD_OVERLOAD_*` |  | readiness and login-shedding thresholds (see [operations](docs/operations.md)) |
| `--cluster-id ID` | `OPENFSD_CLUSTER_ID` |  | run as a member of replicated group ID; the store is replicated and `--db` is not used ([clustering](docs/clustering.md#operating-a-group)) |
| `--node-id N` | `OPENFSD_CLUSTER_NODE_ID` |  | this member's id (1 or more, never reused) |
| `--peers LIST` | `OPENFSD_CLUSTER_PEERS` |  | `id@ip:port#key[/voter\|/witness\|/spare],…`: the members this node knows, itself included |
| `--cluster-listen ADDR` | `OPENFSD_CLUSTER_LISTEN` | own `--peers` entry | `ip:port` for cluster traffic (UDP) |
| `--cluster-dir DIR` | `OPENFSD_CLUSTER_DIR` | `cluster` | Raft log, snapshots, the local store copy and the node key |
| `--cluster-key PATH` | `OPENFSD_CLUSTER_KEY` | `DIR/node.key` | this member's private key (created if missing; `openfsd cluster key` prints the public key) |
| `--cluster-bootstrap` |  |  | found a new group from `--peers` (first start of each founder only) |
| `--cluster-spare-after D` | `OPENFSD_CLUSTER_SPARE_AFTER` | `5m` | give a silent voter's vote to a spare after this long; `off` never |
| `--role R` | `OPENFSD_ROLE` | `all` | `core`, `edge` or `relay` for a network of several servers ([deployment](docs/deployment.md)) |
| `--core LINK` | `OPENFSD_CORE` |  | edge, relay: the core's join link (repeat for each core node) |
| `--edge-keys KEYS` | `OPENFSD_EDGE_KEYS` |  | core: the key texts of the edges and relays that may register |

Limits accept `0` to disable. Raise `--fsd-max-per-ip` for events where many pilots share
one address. Server settings such as its name, public URL and welcome message live in the
web interface under **Settings**.

TLS belongs to a reverse proxy in front of port 8000; set `--trusted-proxy` to its address.

`GET /healthz` and `GET /readyz` are health checks for supervisors and load balancers, and
`GET /metrics` serves Prometheus metrics. `deploy/` has a systemd unit (with watchdog) and a
launchd job; on Windows, `openfsd.exe --service` runs as a service. `openfsd backup FILE`
copies the database safely while the server runs. See [operations](docs/operations.md).

Several servers can share one replicated store (accounts, settings, sector ownership): three
members, or two and a small witness, keep working when one fails. `openfsd cluster
status|add|remove|transfer|rotate-key` manages the group, and `openfsd cluster seed` founds one from
an existing server's database. See [clustering](docs/clustering.md#operating-a-group).

A server grows into a network by adding **edges** near the users: `./openfsd serve --role edge
--core LINK` on each new box. The existing server becomes the core without a migration, positions
flow between edges directly, and clients fail over between edges with their session. See
[deployment](docs/deployment.md).

## Build

Any C99 compiler and make.

```sh
make            # ./openfsd
make test       # unit tests
make asan       # unit tests under AddressSanitizer and UBSan
make windows    # openfsd.exe, cross-compiled with mingw-w64
make PG=1       # adds the PostgreSQL/YugabyteDB backend (needs libpq)
make XDP=1      # Linux: adds the AF_XDP path for v2 UDP sockets (needs libxdp, libbpf)
```

On Windows, `run-windows.bat` starts `openfsd.exe` with its database alongside.

## Documentation

- [Protocol](docs/protocol.md): the FSD wire format, packet by packet, with server behavior.
- [Authentication](docs/authentication-token.md) and [VATSIM auth](docs/vatsim-auth.md): how clients log in.
- [Enumerations](docs/enumerations.md): ratings, facilities and error codes.
- [HTTP API](docs/api/openapi.yaml): the OpenAPI 3 contract.
- [Operations](docs/operations.md): health checks, metrics, supervision, backups and restore.
- [openfsd link](docs/link.md): connect vPilot, xPilot, VRC or vatSys to a v2 network
  (`openfsd link openfsd://host:port#key`, then point the client at 127.0.0.1), and liblink
  (`make liblink`), the same as a library.
- [openfsd client](docs/client.md): a desktop observer client for v2 networks (`make client`): live
  traffic map, chat, flight plans and callsign search, in a native window.
- [Peer to peer](docs/p2p.md): server-vetted direct links between nearby pilots who both opt in.
- [Deployment](docs/deployment.md): from one server to edges in several regions, a core group and
  relays (`--role edge|core|relay`), failure behaviour and measured recovery times.
- [Clustering](docs/clustering.md): redundant groups of three or more nodes.
- [Storage](docs/storage.md): SQLite and PostgreSQL backends, moving between them, rules for contributors.

`mkdocs serve` renders the documentation as a site.

## Upgrading

`openfsd migrate` moves an earlier release's data into a new database. Accounts keep their
CID, password, names and ratings; settings carry over with the JWT secret, so existing
sessions and tokens stay valid. The old database is only read.

```sh
./openfsd migrate --db openfsd.db /path/to/old/openfsd.db       # v1.0 or the Go dev line, SQLite
```

With Docker, mount the old volume read-only:

```sh
docker compose run --rm -v openfsd_sqlite:/old:ro openfsd migrate /old/openfsd.db
```

PostgreSQL, MySQL and rqlite deployments export first:

```sh
tools/legacy-export.sh postgres -h HOST -U USER openfsd > export.jsonl   # v1.0
tools/legacy-export.sh mysql -h HOST -u USER -p openfsd > export.jsonl   # v0.1-alpha
tools/legacy-export.sh rqlite http://HOST:4001 > export.db               # Go dev line
./openfsd migrate --db openfsd.db export.jsonl                         # or export.db
```

The target can also be a PostgreSQL database (`--db postgres://…`, with a `PG=1` build), and
`openfsd migrate` copies this release's databases between SQLite and PostgreSQL in both
directions, verified row for row; see [storage](docs/storage.md).

`--dry-run` reports without writing. v0.1 kept separate web and FSD passwords; the FSD
one is kept unless `--password web` is given.

## History

FSD was written in the late 1990s by [Marty Bochane](https://github.com/kuroneko/fsd) for
SATCO, then forked closed-source by VATSIM, where it still runs the network. openfsd is an
independent implementation, written from public sources and study of the clients.

## License

[MIT](LICENSE)
