# Configuration

Every server setting, as a command-line flag or an environment variable. A server installed with
`install.sh` keeps them in `/etc/openfsd/openfsd.env`: change them with `sudo openfsdctl`
(**Server settings**) or `sudo openfsdctl set NAME=VALUE`, which restarts the server and puts the
old value back if it does not come up healthy ([install guide](install.md)). Settings that
describe a network of servers (roles, cluster members, edge keys) are managed by the **Network**
screens so they stay consistent across servers.

The server's name, public URL and welcome message are stored in the database instead: on the website
under **Settings**, or **Name and welcome message** in `sudo openfsdctl`.

| Flag | Environment | Default |  |
|---|---|---|---|
| `--v2-listen ADDR` | `OPENFSD_V2_LISTEN` | `:6810` | v2 (encrypted UDP) listen address, by default every IPv4 and IPv6 address; `off` disables |
| `--v2-key PATH` | `OPENFSD_V2_KEY` | `openfsd-v2.key` beside the database (on a cluster member: in `--cluster-dir`) | the server's static key, created on first run; clients pin it, so back it up |
| `--v2-public-host HOST` | `OPENFSD_V2_PUBLIC_HOST` | the listen address, else this machine's address | host named in the join link |
| `--v2-link-port on\|off` | `OPENFSD_V2_LINK_PORT` | `on` | `off`: the join link has no port ([v2-server.md](v2-server.md#a-join-link-without-a-port)) |
| `--dns PROGRAM` | `OPENFSD_DNS` | `off` | makes the name of the join link lead to this server, also when its address changes: `route53` for Amazon's DNS service ([aws.md](aws.md)), or the full path of a program of your own ([v2-server.md](v2-server.md#a-name-that-follows-the-server)). Needs a name in `--v2-public-host` |
| `--dns-ttl D` | `OPENFSD_DNS_TTL` | `30s` | how long others may remember the address that `--dns` has set, `1s`–`1d` |
|  | `OPENFSD_ROUTE53_ZONE` | found by the name | with `--dns route53`: the ID of the hosted zone ([aws.md](aws.md#what-the-server-may-do)) |
| `--v2-hidden on\|off` | `OPENFSD_V2_HIDDEN` | `on`; `off` in a network of several servers | `on`: only programs that have the server's public key get an answer ([v2-server.md](v2-server.md#a-port-that-nobody-sees)) |
| `--update-notice PATH` | `OPENFSD_UPDATE_NOTICE` | `update-available` beside the database | a file naming a newer release, one line (openfsdctl writes it); administrators get a notice of it when they log in; `off` disables |
| `--edge-id N` | `OPENFSD_EDGE_ID` | `1` (in a cluster: the node id) | this server's edge number (top 16 bits of session ids), `1`–`65535` |
| `--v2-handshakes-per-s N` | `OPENFSD_V2_HANDSHAKES_PER_S` | `500` | new v2 connections per second from everyone together; the rest retry, so a reconnect storm cannot starve the sessions already up |
| `--v2-logins-per-min N` | `OPENFSD_V2_LOGINS_PER_MIN` | `10` | wrong v2 passwords per address per minute (also at once); `0` lifts every per-address limit, for load tests only |
| `--voice on\|off` | `OPENFSD_VOICE` | `on` | [voice](v2-server.md#voice) over the radios of v2 clients |
| `--terrain FILE` | `OPENFSD_TERRAIN` | `terrain.bin` beside the program, else beside the database | the [terrain file](install.md#terrain), so that hills block radio; `off` for a smooth earth, and openfsdctl fetches none. A file that comes or changes while the server runs is taken within about a minute. [Several servers on one machine](install.md#several-servers-on-one-machine) can share one file |
| `--voice-sunspots N` | `OPENFSD_VOICE_SUNSPOTS` | `100` | the smoothed sunspot number, `0`–`200`: how far shortwave (HF) radio carries at which hour |
| `--sweatbox on\|off\|auto` | `OPENFSD_SWEATBOX` | `auto` | the [sweatbox](sweatbox.md): aircraft the server flies for controllers in training. `auto`: as an administrator switched it with the command `sweatbox on` or `sweatbox off`, off at first. All-in-one servers only |
| `--sweatbox-min-rating N` | `OPENFSD_SWEATBOX_MIN_RATING` | as set with `sweatbox rating`, at first `8` (I1) | the account rating it takes to steer them, `1`–`12` |
| `--sweatbox-sessions N` | `OPENFSD_SWEATBOX_SESSIONS` | `16` | training sessions at once, `1`–`64` |
| `--sweatbox-aircraft N` | `OPENFSD_SWEATBOX_AIRCRAFT` | `200` | aircraft in one training session, `1`–`500` |
| `--sweatbox-total N` | `OPENFSD_SWEATBOX_TOTAL` | `500` | aircraft in all training sessions, `1`–`2000` |
| `--sweatbox-library-mb N` | `OPENFSD_SWEATBOX_LIBRARY_MB` | `64` | airports, scenarios and saved sessions kept in the database, in all, `1`–`1024`; an account may use an eighth of it |
| `--handoff on\|off` | `OPENFSD_HANDOFF` | `off` | another machine with this server's key may [take its place](handoff.md) while people are online |
| `--take-over HOST:PORT` | `OPENFSD_TAKE_OVER` |  | start by [taking the place](handoff.md) of the server at this v2 address |
| `--take-over-as IP:PORT[,IP:PORT]` | `OPENFSD_TAKE_OVER_AS` | `--v2-public-host`, if it is an IP address | with `--take-over`: where clients reach this server; IPv4, IPv6 or one of each. `auto`: the program of `--dns` says it |
| `--fsd-legacy ADDR[,ADDR...]` | `OPENFSD_FSD_LEGACY` | `127.0.0.1:6809`; `:6809` when the accounts came from an older openfsd | plaintext FSD listen addresses; `off` disables. **[Officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)**: any non-loopback address warns |
| `--fsd ADDR` | `OPENFSD_FSD_ADDR` |  | the same as `--fsd-legacy` (kept for compatibility) |
| `--http ADDR` | `OPENFSD_HTTP_ADDR` | `:8000` | web and API listen address; empty disables |
| `--db PATH\|URL` | `OPENFSD_DB` | `openfsd.db` | SQLite database file (one of an older openfsd is converted, and [kept](install.md#an-old-server-on-windows)), or with a `PG=1` build a `postgres://` URL ([storage](storage.md)) |
| `--store URL` | `OPENFSD_STORE` |  | the same as `--db`; the environment variable wins over `OPENFSD_DB` |
| `--trusted-proxy IP` | `OPENFSD_TRUSTED_PROXY` |  | reverse proxy whose `X-Forwarded-For` is trusted |
| `--fsd-max-clients N` | `OPENFSD_FSD_MAX_CLIENTS` | `1024` | FSD connections in total |
| `--fsd-max-per-ip N` | `OPENFSD_FSD_MAX_PER_IP` | `512` | FSD connections per address (IPv6 per /64; a /48 may have four times as many, but at most half of all) |
| `--fsd-logins-per-min N` | `OPENFSD_FSD_LOGINS_PER_MIN` | `10` | wrong FSD logins per address per minute |
| `--fsd-flush-ms N` | `OPENFSD_FSD_FLUSH_MS` | `25` | relayed positions and broadcasts wait up to N ms to share one write per client; `0` writes at once |
| `--fsd-flush-leading 0\|1` | `OPENFSD_FSD_FLUSH_LEADING` | `1` | `1`: a client that has been written nothing for N ms gets its next relayed line at once; only the lines that follow it within N ms wait |
| `--fsd-tiers SPEC` | `OPENFSD_FSD_TIERS` | `default` | fast positions (`^`) to pilots by 3D distance: `default` is `2:0,5:400,15:1200,*:2400` (every line within 2 nm, at most one per 400 ms to 5 nm, per 1.2 s to 15 nm, per 2.4 s beyond); `off` relays every line to everyone in range; or your own `NM:MS,…,*:MS` list. Controllers always get every line |
| `--fsd-write-threads N` | `OPENFSD_FSD_WRITE_THREADS` | one per CPU beyond the first, at most 7 | at most this many [threads](operations.md#threads) share each flush's socket writes with the event loop; `0` keeps every write on the loop thread |
| `--workers N` |  | `4` | at most this many [threads](operations.md#threads) for password checks and database work |
| `--log-level LVL` |  | `info` | `debug`, `info`, `warn` or `error` |
| `--log-file PATH` | `OPENFSD_LOG_FILE` |  | append the log to a file instead of stderr |
| `--metrics-token T` | `OPENFSD_METRICS_TOKEN` |  | bearer token for `/metrics` and `/metrics/live`; without it, loopback only |
| `--backup-dir DIR` | `OPENFSD_BACKUP_DIR` |  | scheduled online backups into DIR |
| `--backup-interval D` | `OPENFSD_BACKUP_INTERVAL` | `6h` | how often (`30m`, `6h`, `1d`; `off`) |
| `--backup-keep N` | `OPENFSD_BACKUP_KEEP` | `12` | newest backups kept |
| `--shutdown-grace-ms N` | `OPENFSD_SHUTDOWN_GRACE_MS` | `5000` | on `SIGTERM`, how long to drain clients. Even with `0`, up to 200 ms, so that they [hear of a restart](v2-server.md#restarts) |
| `--restart-quiet S` | `OPENFSD_RESTART_QUIET` | `120` | when the server is restarted, clients show nothing for this many seconds and go on by themselves ([restarts](v2-server.md#restarts)); `0`: they say at once that the connection is lost |
| `--metar-url URL` | `OPENFSD_METAR_URL` | the US National Weather Service | where weather reports (METARs) come from, with `{station}` for the airport's code; `off` for none. Needs `curl` ([weather reports](operations.md#weather-reports)) |
| `--winds-url URL` | `OPENFSD_WINDS_URL` | NOAA's GFS forecast | where the winds aloft for the [sweatbox](sweatbox.md#wind) come from, with `{date}`, `{hour}` and `{step}` for the forecast's; `off`: sessions have no real wind. Needs `curl` ([winds aloft](operations.md#winds-aloft)) |
| `--airports SETTING` | `OPENFSD_AIRPORTS` | `ask` | X-Plane's [airports for the sweatbox](operations.md#airports-for-the-sweatbox): `ask`: an administrator can accept their licence (GPL 2.0) on the website, and the server downloads them; `accept-gpl-2.0`: accepted here; `off`: never. Needs `curl` |
| `--airports-file PATH` | `OPENFSD_AIRPORTS_FILE` |  | read them from this file, which the server never writes or deletes and several servers can share. The licence has to be accepted all the same |
| `--airports-url URL` | `OPENFSD_AIRPORTS_URL` | openfsd's release `airports-1` on GitHub | another place of the same file: `https://`, or `http://` on the same machine |
| `--overload-*` | `OPENFSD_OVERLOAD_*` |  | readiness and login-shedding thresholds (see [operations](operations.md)) |
| `--cluster-id ID` | `OPENFSD_CLUSTER_ID` |  | run as a member of replicated group ID; the store is replicated and `--db` is not used ([clustering](clustering.md#operating-a-group)) |
| `--node-id N` | `OPENFSD_CLUSTER_NODE_ID` |  | this member's id (1 or more, never reused) |
| `--peers LIST` | `OPENFSD_CLUSTER_PEERS` |  | `id@ip:port#key[/voter\|/witness\|/spare],…`: the members this node knows, itself included |
| `--cluster-listen ADDR` | `OPENFSD_CLUSTER_LISTEN` | own `--peers` entry | `ip:port` for cluster traffic (UDP) |
| `--cluster-dir DIR` | `OPENFSD_CLUSTER_DIR` | `cluster` | Raft log, snapshots, the local store copy and the node key |
| `--cluster-key PATH` | `OPENFSD_CLUSTER_KEY` | `DIR/node.key` | this member's private key (created if missing; `openfsd cluster key` prints the public key) |
| `--cluster-bootstrap` |  |  | found a new group from `--peers` (first start of each founder only) |
| `--cluster-spare-after D` | `OPENFSD_CLUSTER_SPARE_AFTER` | `5m` | give a silent voter's vote to a spare after this long; `off` never |
| `--role R` | `OPENFSD_ROLE` | `all` | `core`, `edge` or `relay` for a network of several servers ([deployment](deployment.md)) |
| `--core LINK` | `OPENFSD_CORE` |  | edge, relay: the core's join link (repeat for each core node) |
| `--edge-keys KEYS` | `OPENFSD_EDGE_KEYS` |  | core: the key texts of the edges and relays that may register |

Limits accept `0` to disable. Raise `--fsd-max-per-ip` for events where more than 500 people
share one address.

### Settings of an older openfsd

A server started with the environment of an older one uses these, and says so in its log. The new names win.

| Older name | Used as |
|---|---|
| `FSD_LISTEN_ADDRS` | `OPENFSD_FSD_LEGACY` ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)) |
| `LISTEN_ADDR` | `OPENFSD_HTTP_ADDR` |
| `CONNECTION_TIMEOUT_SECONDS` | `OPENFSD_FSD_IDLE_TIMEOUT` (at least 30 seconds) |
| `DATABASE_SOURCE_NAME`, a SQLite file | the accounts and settings are copied from it at the first start; it is only read |
| `DATABASE_DRIVER=postgres` | the server does not start with an empty database by mistake: [bring the data over](install.md#moving-from-an-older-openfsd) first |

`DATABASE_AUTO_MIGRATE`, `DATABASE_MAX_CONNS`, `NUM_METAR_WORKERS`, `SERVICE_HTTP_LISTEN_ADDR`,
`FSD_HTTP_SERVICE_ADDRESS` and `LOG_DEBUG` are not needed any more.

### Behind a proxy, and health checks

TLS belongs to a reverse proxy in front of port 8000; set `--trusted-proxy` to its address.

`GET /healthz` and `GET /readyz` are health checks for supervisors and load balancers, and
`GET /metrics` serves Prometheus metrics. `deploy/` has a systemd unit (with watchdog) and a
launchd job; on Windows, `openfsd.exe --service` runs as a service. `openfsd backup FILE`
copies the database safely while the server runs. See [operations](operations.md).

Several servers can share one replicated store (accounts, settings, sector ownership): three
members, or two and a small witness, keep working when one fails. `openfsd cluster
status|add|remove|transfer|rotate-key` manages the group, and `openfsd cluster seed` founds one from
an existing server's database. See [clustering](clustering.md#operating-a-group).

A server grows into a network by adding **edges** near the users: `./openfsd serve --role edge
--core LINK` on each new box. The existing server becomes the core without a migration, positions
flow between edges directly, and clients fail over between edges with their session. See
[deployment](deployment.md).
