# The v2 server

`./openfsd` runs two protocols side by side in one process:

- **v2**: encrypted UDP on port 6810 ([protocol](protocol-v2.md), [motion](protocol-v2-motion.md),
  [transport](protocol-v2-transport.md), [crypto](crypto.md)). Clients pin the server's key, so
  nobody on the path can read passwords or traffic or pretend to be the server.
- **Plaintext FSD**: the classic TCP protocol ([protocol](protocol.md)) on port 6809. By default
  it listens on `127.0.0.1` only, for a link adapter running on the same machine.

Both kinds of client share one world. A plaintext FSD pilot sees v2 aircraft as ordinary position
lines, and a v2 controller sees FSD aircraft on its scope. Text, flight plans and ATC messages pass
between the two kinds of client.

## Deployment levels

| Level | Who | What to run |
|---|---|---|
| **0. LAN / local** | friends on one network, a training room, tests | `./openfsd`. If clients connect without an adapter, also pass `--fsd-legacy 0.0.0.0:6809`. That sends their passwords unencrypted. |
| **1. Small community** | a group on the internet, on one small VPS or a home PC | `./openfsd` with no options. Users open the join link in the adapter or in a v2 client. |
| **2. One big box** | a large community or an event | The same command. Snapshot and write threads size themselves to the CPU. |
| **3. A few regions** | users on several continents | The existing server becomes the core; `./openfsd serve --role edge --core LINK` near the users. See [deployment](deployment.md). |
| **4. Massive** | very large networks | A core group, edges in every region, relays per continent ([deployment](deployment.md)). |

Every level runs the same binary with the same defaults: the embedded SQLite store, the web
interface and the v2 listener. Level 1 needs no configuration, certificates or DNS name. It runs
on 1 vCPU and 512 MB, and an idle server uses about no CPU. On one CPU the server starts no extra
threads.

## Join links

On first start the server creates its static key (X25519) and stores it beside the database as
`openfsd-v2.key` (on a member of a cluster, in its `--cluster-dir`), readable by its owner only. It loads that key on every later start. The server
logs the **join link** at each start, and the web overview shows it:

```
openfsd://fsd.example.org:6810#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE
```

The link holds the host, the UDP port and the server's public key ([format](crypto.md)). A
client that opens it connects only to a server that proves it holds that key. A wrong key fails
the handshake and the client sees an error; nothing falls back to plaintext.

- **Back up the key file.** If you lose it, every user needs a new link.
- The host in the link comes from `--v2-public-host`. Without it, the server uses the listen
  address, or this machine's own address when it listens on all interfaces. In containers and
  behind NAT, set `--v2-public-host` to the name clients use.

## Options

| Flag | Environment | Default | |
|---|---|---|---|
| `--v2-listen ADDR` | `OPENFSD_V2_LISTEN` | `0.0.0.0:6810` | UDP listen address; `off` disables v2 |
| `--v2-key PATH` | `OPENFSD_V2_KEY` | `openfsd-v2.key` beside the database; on a cluster member in `--cluster-dir` ([clustering](clustering.md)) | the static key, created if missing |
| `--v2-public-host HOST` | `OPENFSD_V2_PUBLIC_HOST` | see above | the host named in the join link |
| `--edge-id N` | `OPENFSD_EDGE_ID` | `1` (in a cluster: the node id) | the edge number, which is the top 16 bits of every session id (1–65535) |
| `--v2-handshakes-per-s N` | `OPENFSD_V2_HANDSHAKES_PER_S` | `500` per handshake thread (`2000` on 8 CPUs), `500` on one CPU | new connections per second from all clients together. Clients over the limit retry, so a reconnect storm cannot starve the sessions already up. `0` means no limit |
| `--p2p on\|off` | `OPENFSD_P2P` | `on` | server-vetted peer to peer between users who both opt in ([p2p.md](p2p.md)) |
| `--p2p-range-nm N` | `OPENFSD_P2P_RANGE_NM` | `5` | close range for a peering ticket, 0.5–50 nm |
| `--p2p-peers N` | `OPENFSD_P2P_PEERS` | `8` | direct peers per session, 1–16 |
| `--flight-plan-relink D` | `OPENFSD_FLIGHT_PLAN_RELINK` | `24h` | how long after its last use a stored flight plan is attached again when its account connects with its label ([flight plans](#flight-plans)); `90m`, `24h`, `2d`, at least `1m`. Give the core and every edge the same value |
| `--demo-pilots N` | `OPENFSD_DEMO_PILOTS` | `0` | [demo traffic](#demo-traffic): N simulated aircraft (1–1000) the server flies itself. All-in-one servers only |
| `--demo-center LAT,LON` | `OPENFSD_DEMO_CENTER` | `32.7336,-117.1897` | where the demo traffic flies (San Diego International, KSAN); latitude within ±80 |
| `--v2-logins-per-min N` | `OPENFSD_V2_LOGINS_PER_MIN` | `10` | logins per address per minute, also the burst. `0` lifts every per-address limit, handshakes and sessions per address included; use it only for load tests |
| `--v2-max-sessions N` | `OPENFSD_V2_MAX_SESSIONS` | `20000` | sessions online at most on this server (each edge counts its own); more logins get `SERVER_FULL`. The default is below what one 8-CPU server held in the [capacity](#capacity) tests (33–57k); raise it on such a machine. `0` means no limit |
| `--v2-max-per-ip N` | `OPENFSD_V2_MAX_PER_IP` | `16` (as `--fsd-max-per-ip`) | sessions online per address (IPv6 per /64); more get `SERVER_FULL` "Too many sessions from your address", and new connections from an address with twice as many sessions (online or logging in) are dropped before any key work. A resume that takes over a session still online is not counted twice. Raise it for shared NAT at events. `0` (or `--v2-logins-per-min 0`) means no limit |
| `--v2-facility-records N` | `OPENFSD_V2_FACILITY_RECORDS` | `65536` | shared facility records ([`FACILITY_DATA`](protocol-v2.md#0x3c-facility_data)) the server keeps in all, `1024..1048576`; a new record beyond it is refused `RATE_LIMITED` "Too many facility records" |
| `--v2-facility-records-per-facility N` | `OPENFSD_V2_FACILITY_RECORDS_PER_FACILITY` | `4096` | of one facility, `64..65536` |
| `--v2-weather-dir DIR` | `OPENFSD_V2_WEATHER_DIR` | none | [weather radar](#weather-radar) pictures for radar displays: `weather.json` and the PNGs it names, read every minute |
| `--v2-facility-dir DIR` | `OPENFSD_V2_FACILITY_DIR` | none | [facility data](#facility-data) for radar and tower displays: the server runs their [automation](#facility-automation) and serves the files to clients, rereading them when they change |
| `--auth-queue N` | `OPENFSD_AUTH_QUEUE` | `256` | password checks waiting for a worker, FSD and v2 logins together (8 run at once); more logins are refused as busy and v2 clients retry later ([login](#login)) |
| `--fsd-legacy ADDR` | `OPENFSD_FSD_LEGACY` | `127.0.0.1:6809` | plaintext FSD listen address; `off` disables it |
| `--fsd ADDR` | `OPENFSD_FSD_ADDR` | | an older name for `--fsd-legacy` |

Why port 6810: it is next to FSD's 6809, so one firewall rule covers both, and no common service
uses it.

### Demo traffic

`--demo-pilots N` makes the server fly N aircraft of its own, so a network with nobody on it
still has something to show. Every client sees them like any other pilot: v2 clients get them
bound with their STATE by tier, and plaintext clients, `/api/v1/online`, the datafeed and the
web map list them through FSD peers, which get a position every 5 s while plaintext clients are
online and every 30 s otherwise.

- They fly circles 3–9 nm across at 160–310 kt and 2,000–14,000 ft, in a square grid 9 nm apart
  around `--demo-center`.
- Callsigns are an airline code and a number (`DLH100`, `BAW107`, `AFR114`, ...), the real name
  is *Demo Pilot*, and the CIDs are 999000 and up.
- They file no flight plans and answer no messages. Nothing about them is written to the
  database.
- A kicked demo aircraft leaves and comes back after a minute.
- Each one is a world entry with no connection, so it costs a few hundred bytes and no
  bandwidth until someone is near it.

The server logs at startup: `v2: demo traffic: N aircraft around LAT,LON`.

### Plaintext FSD

Plaintext FSD sends the password, private messages and every position unencrypted. It is
therefore off the network by default and listens on `127.0.0.1:6809`, where only a link adapter
on the same machine can reach it. Any other address works, `--fsd-legacy 0.0.0.0:6809` for
example, but then:

- the server logs at startup: `plaintext FSD is enabled on ADDR: passwords and traffic are
  readable on the network`
- supervisors and administrators see a notice on every web page: *plaintext FSD is enabled:
  passwords and traffic are readable on the network*

`--fsd` and `OPENFSD_FSD_ADDR` keep working. A deployment that sets them to a public address gets
the same warning.

## Sessions and labels

- Each session has a 64-bit **id**: the 16-bit edge number, then 48 random bits from the CSPRNG.
  The web pages, `/api/v1/online`, the live stream and the datafeed all show it as `id`, 16 hex
  digits. Use the id to tell clients apart.
- A v2 session's **label** (its callsign) is **not unique**. Two v2 sessions may both call
  themselves `DLH123`. v2 clients address each other by session id, so this never causes a
  mix-up.
- Plaintext FSD clients need unique callsigns, so the server gives them **aliases**. The first
  `DLH123` keeps its label, and later ones appear to FSD clients as `DLH123_2`, `DLH123_3` and so
  on. Text an FSD client sends to `DLH123_2` reaches that session. An alias stays fixed for the
  whole session.
- Supervisors can kick or message by id in the web interface (the forms do this) and in the API
  (`{"id": "…"}`).

## Login

A v2 client logs in over the reliable channel with its CID and its password or API token. The
server checks it the same way as an FSD login: the same accounts, ratings, suspensions and bans,
with bcrypt run on worker threads. Failed logins are rate-limited per address. A refused login
gets a catalog error code, such as `AUTH_FAILED` or `SUSPENDED`, and the connection closes.

**Welcome text.** After a login (not a resume) the server sends the welcome message, one
`SERVER_NOTICE` (kind MOTD) per line, or "Connected to openfsd" when none is set. Accounts that
hold the Administrator rating (12), whatever rating they log in with, then get one more line when
a newer release is waiting (`--update-notice`, written by openfsdctl's hourly check;
[install guide](install.md#updates)):

```text
Administrators: openfsd v2.1.0 is available (this server runs v2.0.3). Update with: sudo openfsdctl
```

Plaintext FSD clients get the same lines as `#TMserver:<callsign>:<text>`.

**Busy.** Password checks, FSD and v2 together, go through one gate: 8 run at once and up to
`--auth-queue` (256) wait their turn. A login that finds the queue full, or arrives while the
server sheds load ([operations](operations.md#load-shedding)), is refused at once with
`UNAVAILABLE` ("Server busy; try again shortly") before any password check or per-address login
attempt is spent; `openfsd_v2_logins_busy_total` counts these. Clients retry later: openfsd's
client core (and so `openfsd link`) waits 2 s, then doubles the wait up to 8 s, each wait ±50 %,
and gives up after 8 refusals in a row. Resumes need no password check and are never refused as
busy. On an edge the core checks the passwords: the edge lets at most 8 + 256 logins wait for
the core, and the core answers busy from its own gate the same way
(`openfsd_core_logins_total{result="busy"}`).

**Device keys.** After a password or token login a client may register an Ed25519 device key
(`DEVICE_KEY_REGISTER`); later logins send the key and a signature over the new connection's
handshake hash (`LOGIN` auth 3) instead of a password. The server checks the proof of possession,
stores the key against the account in the configuration table (`v2.devkey.<cid>.<key>`, which
replicates with the rest of the store), and accepts a device login only while the account's
credential epoch is the one the key was registered under: changing the password, or anything else
that invalidates the account's tokens, also retires its device keys, and the client falls back to
its password. Ratings, suspensions and bans are checked as for any login. There is no page to list
or revoke device keys yet (revoking: change the password). An account holds at most 16 keys of
its current epoch; a 17th is refused (`DEVICE_KEY_RESULT` `SERVER_FULL`, logged at info) and the
client keeps using its password. On an edge the core keeps the keys and applies the limit.
`openfsd link` uses this ([link](link.md)).

**Server queries.** `QUERY` to `SERVER` kinds `IP` and `CAPS` are answered by the v2 server itself,
as the FSD server answers `$CQ…:SERVER:IP` and `CAPS`: the session's address, and
`ATCINFO=1:SECPOS=1:MODELDESC=1:ICAOEQ=1`. `ATC` answers `Y` for a controller rated S1 or above
who staffs a facility or has not sent its first position yet, like the FSD server. A `QUERY` of kind
`INF` (client information) is for supervisors, as `$CQ…:INF` is on FSD: anyone else gets `ERROR`
`NOT_AUTHORIZED`.

## How traffic flows

- Each sender's own client filters its aircraft's motion. The server tells each pilot, through
  **Demand**, how close its nearest observer is (tiers A–E, from under 0.5 nm out to 50 nm, plus
  controller scopes). A pilot nobody can see sends almost nothing.
- The server keeps the latest motion model of every aircraft. For each tier it also keeps the
  model it last forwarded, and it forwards only when that tier's view changes beyond the tier's
  budget, on a discrete change (transponder, lights, on-ground), or at the tier's refresh
  interval. A receiver promoted to a closer tier gets the full current state at once.
- Snapshots are built every tick (30 Hz) on several threads and sent as STATE datagrams. Lost
  datagrams are replaced with the newest state rather than resent (latest-state reliability).
- Plaintext FSD clients get v2 aircraft as `@` lines every 5 s, and as `^` fast lines every
  200 ms once they ask for them with `$SF`. Their own positions enter the world through a filter
  on the server, so v2 clients see them like any other aircraft.

## Resume and restarts

When a client connects, the server gives it a **resume token**. The server signs the token with
a key derived from its static key, so tokens stay valid across restarts. A token lasts 2 minutes
after the connection drops. A client that reconnects with it, after a network change or a
server restart, gets back:

- the same session id and label
- its sectors, which the server holds for it for 2 minutes after a drop
- its flight plan, which is stored against its account and label ([flight plans](#flight-plans))

The server leases sectors in the store and renews each lease every 30 s while the owner is
online. A crash therefore keeps a sector for the rest of its grace period, and a controller who
comes back within that time gets it again. Every change of owner raises the sector's **fencing
term**, so an older owner's claim cannot win. Each token works once on a given server, except
for the client that used it: if the answer to its resume (with the next token) was lost, it asks
again with the same token from the same transport key, and gets its session.

### In a cluster

On a node of a cluster (see [clustering](clustering.md)), the v2 server uses the group:

- Resume tokens are signed with the group's replicated token keys, so a token verifies on every
  node. A client whose node fails resumes on another one with the same session id.
- Sectors are claimed through the replicated store, so the sector's term is the group's fencing
  token. When a controller resumes, the node looks up the sectors the session held in the store.
- Each node is an edge. Without `--edge-id`, its edge number is its node id, so session ids are
  unique across the group.

Single-use tokens are tracked per node, so a stolen token could be replayed once on each node
within its 2-minute lifetime.

## Flight plans

A flight plan belongs to an **account and a label** (the callsign), not to a session. The
store keeps one current plan per pair, so a client that crashed, or a pilot who reconnects
later the same day, gets the plan back without filing again.

- **Stored.** Filing (`FLIGHT_PLAN` op 1) and every amendment (a v2 controller's op 2, or a
  plaintext controller's `$AM` of a v2 pilot) replace the plan stored under the pilot's account
  and label, and raise its revision. These writes count against the session's store write limit
  ([operations](#operations)); amendments by a plaintext controller are never refused, the
  latest is stored once the limit allows.
- **Relinked.** When a session goes online (a login or a resume) the server looks up the plan of
  its account and label. If its last activity is within the relink window (`--flight-plan-relink`,
  24 hours by default), the plan is attached to the session and announced to every controller as if
  just filed: v2 controllers get `FLIGHT_PLAN` op 1 to `ALL_ATC`, plaintext FSD controllers an
  `$FP` line, controllers on other edges the same through the core, and the pilot itself the plan
  as `FLIGHT_PLAN` op 3. The log says `flight plan relinked` and
  `openfsd_v2_flight_plans_relinked_total` counts them.
- **Activity** is filing, prefiling, an amendment, and the end of the last session the plan was
  attached to (logoff, a kill, or the 10 s timeout after a crash). While a plan is attached, the
  server writes its activity again every eighth of the window (at least a minute, at most 3 hours),
  so a plan whose server crashed still relinks for most of the window.
- **Label changes.** `LABEL_SET` detaches the plan (it stays stored under the old label, which
  restarts its window) and looks up the plan of the new label. A label with no stored plan leaves
  the session without one; changing back within the window brings the old plan back.
- **Prefiling.** A user can store a plan for a label without being connected: `POST
  /api/v1/flightplans` ([API](api/openapi.yaml)) or the **Flight plans** page of the web
  interface. The fields are checked as a filed plan's are. It is attached when that account
  connects with that label within the window from prefiling. A session already online with the
  label keeps the plan it has.
- **Plaintext FSD pilots** on an all-in-one server get the same: an `$FP` they file and an `$AM`
  of their plan are stored under their CID and callsign (the lines are relayed exactly as before),
  and a login with that callsign within the window attaches the stored plan and sends controllers
  its `$FP` after the `#AP`. Their store writes are limited the same way (1 a second, burst 10)
  but never refused: the latest is written once the limit allows, and at logoff.
- **Ordering.** Each filing and amendment is stamped with the time it was made (unix ms on the
  server that took it), and the store keeps the newest: a write that arrives late, such as one
  queued on an edge that lost the core while the pilot moved on and filed again elsewhere, never
  replaces a newer plan. The newest change wins whoever made it, so an amendment of the plan a
  session still has replaces a plan prefiled for that label meanwhile, and the other way round.
  Servers' clocks must agree to well within the few seconds a session takes to move.
- **Expiry.** Plans whose last activity is older than the window are deleted every hour (by the
  core on an edge-and-core network). Until then they are simply not attached.
- **Plans for aircraft not connected.** A controller may amend a plan for a callsign nobody uses
  yet (a v2 `FLIGHT_PLAN` by label, a plaintext `$AM` to that callsign). The server keeps it
  under an id of its own, shows it to every controller and observer, and attaches it when an
  aircraft with that callsign connects, v2 or plaintext: it becomes that pilot's plan and is stored
  as usual, with what the [automation](#facility-automation) kept for it (its code, departure
  clearance and hold annotations). The store preserves the plan through a restart until the relink
  window from the last amendment ends. At most 4096 are kept per server. On a network of edges
  the core stores it and the edge that took it sends it to the others every minute ([protocol](protocol-v2.md#flight-plans-for-aircraft-not-connected)).
- **Labels.** Every `FLIGHT_PLAN` the server sends names the aircraft's callsign in `label`, so a
  client can show plans of aircraft it has no handle for.

## Shared tracks

The server keeps the ATC state of every aircraft controllers work: who tracks it, a pending
handoff, point-outs, scratchpads, temporary and final altitude, the assigned code, voice type and
global data ([protocol](protocol-v2.md#shared-tracks)). Every controller feeds it, plaintext FSD
ones included: their `$HO`, `$HA`, `#PC` and `$CQ … @94835` lines are relayed exactly as before and
also read into the track.

- **Late joiners.** A v2 controller that sets capability `ATC_TRACKS` gets the whole track of an
  aircraft as it enters view, so it shows the same owner, scratchpad and code as everyone who was
  online when they were set. The FSD link sets it for its controllers and replays the track to the
  client as the FSD lines that built it ([link](link.md#what-each-client-sees)).
- **Leaving.** When a controller leaves for good (a logoff, a kill, or the end of its resume window
  when it dropped), the aircraft it tracked become untracked and its handoffs and point-outs end.
  When an aircraft leaves for good its track ends. A controller that drops and resumes, here or on
  another edge, keeps its tracks.
- **Who set the code.** `TRACK` names the session that last set the code (`beacon_by`), a plaintext
  controller's `BC` included.
- **Codes.** `CODE_REQUEST` assigns a free transponder code from the controller's banks, unique
  among tracks, plans and the codes aircraft squawk; it counts against the store write limit
  ([operations](#operations)). Plaintext controllers see the assignment as `$CQ … BC` from the
  requester; a plaintext controller's plan request (`$CQ…:SERVER:FP:`) is answered with the
  track's code in `#PC … CCP:BC`.
- **Edges.** Each edge keeps a copy of every track; changes go to the other edges as they are
  made, and each edge sends its own tracks again every minute.
- **Metrics.** `openfsd_v2_tracks`, `openfsd_v2_track_changes_total` and
  `openfsd_v2_codes_assigned_total` ([operations](operations.md)).

## Clients of the NAS family

Sessions that set capability `NAS` (the nas engine's) get a few things others do not: a supervisor's
`TEXT` to `NAS` (a broadcast to every such session, on every edge), `FLIGHT_PLAN` `WITHDRAWN` when a
plan ends, and an answer to `FLIGHT_PLAN_QUERY` with subject 0 (every plan the server knows). Any
controller or observer may ask the server for another session's client name and version (`QUERY`
kind `VERSION`); the answer comes from that session's `CLIENT_INFO` (its name and `ver_major.ver_minor`),
or a plaintext client's `$ID`.
Controllers with `ATC_TRACKS` may store 5 changes a second (bursts of 30) instead of 1 (bursts of
10): a radar client amends plans and assigns codes as fast as its controller types.

The NAS engine also sets [`POSITION`](protocol-v2.md#shared-facility-data). It chooses an
available callsign before the server announces it to plaintext clients. Controllers can read the
shared state before activating. The server requires both a configured facility and an active
primary position before it accepts track changes, code requests, sector claims, plan amendments,
radio transmissions or changes to other facility records. Observers stay read-only apart from
their own position. A reconnect republishes the configuration and position.

## Shared facility data

Controllers of one facility can share state the server does not model, such as surface display
annotations, strip bays and departure clearances, as opaque records
([protocol](protocol-v2.md#shared-facility-data)). Observers may read them; they write only records about
themselves (subject their own session), such as who they are; everything else only controllers write. The server numbers each change, keeps the newest
copy, and sends it to every session subscribed to the facility; a late subscriber gets everything so
far. A record about an aircraft ends when that aircraft leaves for good. A session may write 10 records
a second (bursts of 100: a tower controller moves strips in quick runs), and a server keeps up to
`--v2-facility-records-per-facility` records per facility (4096) and `--v2-facility-records` in all
(65536). Edges keep a
copy of every record, send their changes to each other, and send their own again every minute. The
nas engine keeps its tower displays' shared state in them, and one record per session in its ARTCC
saying which positions it works (so engines list controllers out of view, share a position's tracks
between the controllers on it, and know whose display keeps a position's state). Some kinds are
the server's own: its [facility automation](#facility-automation) writes them (writer 0) and a
client's write of one is refused `NOT_AUTHORIZED`.

### Facility data

Radar and tower displays need their facilities' adaptation: positions and sectors, airports and
runways, maps, aircraft performance. Operators place their facility data in a directory, laid out as
the displays' own data is, and point `--v2-facility-dir` at it.

The server reads the directory on a worker thread when it starts and every minute after, hashing
the files that changed (SHA-256), and parses the facility documents again when one of them changed.
A document that does not parse is logged and left out, and the rest carry on. Names are letters,
digits, `_ - .` and spaces; at most 20000 files of up to 64 MiB each. Nothing in the directory is
written to.

Clients that set capability `FACILITY_FILES` fetch the files over v2
([protocol](protocol-v2.md#facility-data-files)): a manifest lists every file by hash, size and path,
and a client asks for the ones it does not have, by hash, in pieces. They may do that before they log
in (a NAS-family client loads its data before its user signs in): such a connection stays open while
it keeps fetching, up to 30 minutes. A session gets about 2 MiB/s and asks for four pieces at a time.
With the data on the server, the nas engine needs no data directory of its own: it keeps a copy in a
cache directory, fetches only what changed, and serves its client from it. When its own files change
(the facility documents, NavData.dat, aircraft data, safety logic geometry) it reads them again while
running: clients are served the new documents with their new dates, and a session carries on with its
position in the new data (if the position is gone, on the old data until the session ends).

On a network of edges, give every edge the same directory (or none: an edge without the data serves
no files and runs no automation).

For handoffs to an adjacent Canadian centre whose positions are missing, add
`openfsdForeignPositions` at the top level of your local ARTCC document. Each entry
names a facility and the neighbouring centre (`acc`) for which the ARTCC has a handoff
letter. Use the callsign prefix and suffix without underscores, the primary frequency in
Hz and the sector identifier. For example, this entry matches `TOR_CTR` or `TOR_N_CTR`
on 123.700 MHz.

```json
{"openfsdForeignPositions":[{"facility":"TEST","acc":"TEST","prefix":"TOR","suffix":"CTR","hz":123700000,"sector":"CE"}]}
```

With handoff letter Y, use YCE for the sector or Y when only one such controller is
active. If several controllers match the same sector, use the full callsign.

### Facility automation

With facility data, the server runs each facility's automation itself (terminal radar, en route
radar, tower surface displays, flight strips and departure clearances), for every controller whatever
client they use, once a second for every facility someone works. Terminal radar:

- **Conflict alerts** between targets in the facility's airspace, one of them tracked there, outside
  the runway approach zones; cleared after two clear passes.
- **Approach spacing** in each approach volume: the required in-trail distance for each trailing
  tracked flight from the two flights' wake categories, and whether it is kept.
- **Line numbers**: every flight on one of the facility's lists (proposed departures, VFR flights with
  a code, flights near a tower list's airport, coordination lists, coasting tracks) or tracked in it
  gets the lowest free number from 1 to 99; it keeps it for five minutes after it leaves them all, and
  no other flight gets it meanwhile.
- **Automatic scratchpads**: once per flight whose code is associated, a matching rule's text goes into
  an empty scratchpad.
- **Coasting tracks**: a tracked aircraft that leaves the network coasts (30 seconds, then five
  minutes on the coast list). When it comes back under its callsign squawking the code it was
  assigned, its track goes back to the controller who had it, with its code, scratchpads, temporary
  altitude and voice type.
- **Departures**: a flight that lifts off near its departure airport has its plan activated; its track
  goes to the position that auto-tracks the airport, else to the controller who assigned its code.
- **Coordination lists**: entries of flights radar has acquired go (not from persistent lists).

En route radar, per ARTCC:

- **Computer ids**: every flight plan the ARTCC works with (departing or arriving at one of its
  airports, within 400 NM of its display centres, made by one of its controllers, or with an en route
  track) gets a three-character id, unique in the ARTCC. A flight keeps its id while its plan lives
  and five minutes after; no other flight gets it meanwhile, and it never changes while shown.
- **Conflict alert** every 5 seconds between tracked flights and the targets near them: a pair
  predicted to come within 5 NM (3 NM below the facility's floor) and the altitude separation within
  four minutes, the intruder's data block shown with it.
- **Coasting tracks**: a tracked aircraft that leaves the network coasts on its last position for
  five minutes. If it comes back squawking the code it was given, its track goes back to the
  controller who had it.
- **Association**: an unassociated track a controller started (a departure message or a quick
  look at a position) associates with its flight when the flight's plan is active and the aircraft is
  within 10 NM of it.
- **Route lines** a sector drew go 30 seconds after the last one was added.
- **Handoffs and scratchpads** of controllers with no NAS-family client: when one accepts a handoff
  the track's fourth line takes the scratchpad's heading or speed, as it does for everyone else.

Tower, for every facility with a surface display:

- **Safety logic** on the facility's runway geometry (from `SafetyLogic/<ARTCC>/<facility>.geojson`,
  else the runways in NavData.dat): arrival, departure and taxi conflicts, runway incursions, closed
  runways and wrong-surface landings, by the runway configuration the controllers set; alerts cleared
  after clear passes, hold bars on the runways they protect, arrival alerts a position inhibited
  coming back after three minutes. Aircraft count within the facility's visibility range and
  ceiling of its tower location (a location of 0,0 counts as unset: the tower cab's is used).
- **Surface tracks**: a track whose aircraft disappears coasts, then drops (45 seconds each);
  suspended tracks end after an hour.

Flight strips and departure clearances, for every facility with strip bays:

- **Printing**: a departure strip prints in the facility's printer when a flight files, and again for
  each amendment (the older printed copy goes); an arrival strip prints when the flight is under 20
  minutes out (arrival facilities).
- **Closing**: five minutes after its last controller leaves, a facility's strips go (separators
  stay); a strip pushed to a facility nobody works goes.
- **Departure clearances** (facilities with a clearance list): a flight filed from one of the
  facility's airports is on the list until a controller sends its clearance, with the SID and
  transition its route selects in each of the facility's lists (the transition whose first route
  point is the route's first waypoint, else the facility's default); the clearance is
  delivered to the pilot as text from the server, at once if the pilot is connected, else when they
  connect, and again if they reconnect before departing. Entries go two hours after they were made,
  or when the flight departs.
- **Beacon codes for plans kept for aircraft not connected** ([flight plans](#flight-plans)): a code
  request for one assigns a code from the ARTCC's banks, as for a connected aircraft, and the plan
  keeps it: the aircraft gets it as its assigned code when it connects. A plan the ARTCC originates
  is given one when it is created, as the controller who made it (everyone learns it from them when
  the aircraft connects, plaintext controllers as their `BC`). On a network of edges, only the
  edge holding the ARTCC lease can reserve a code for an absent aircraft. A request on another
  edge goes to the holder, which excludes the busy codes on both edges when choosing. A missing
  holder, lost lease, exhausted bank or timeout returns 65535 in `CODE_RESULT`.

When a controller leaves a position that others still work (a primary position changed, or a
secondary closed), the tracks they owned there go to the lowest-numbered session still on it, as if
that controller had taken them.

The results are [shared facility records](#shared-facility-data) the server writes (writer 0), which
NAS-family clients show as they are. Where the automation gives a track, sets a scratchpad or restores
a coasting track, the server acts for that controller: the shared track changes as if they had sent
it, everyone who sees the aircraft is told, and so is that controller, plaintext FSD and plain v2
alike. Timing is network time, so every display agrees.

On a network of edges each ARTCC's automation runs on one edge: the one that holds its lease
(`~auto/<ARTCC>` in the core's [sector](#sectors) table; a client cannot claim a name starting with
`~`). The edge renews it every 5 seconds for 20; one that gets no answer stops writing 6 seconds
before its lease would lapse, and another edge takes it once it has, waits 3 seconds for the records
the last one wrote to arrive, and carries on from them (a takeover, the core's term, is fenced like a
sector's). The edges' clocks must agree within a few seconds (NTP). The holder subscribes to the
ARTCC's airspace and asks every other edge for its flight plans, so it sees every aircraft there.

Mixed releases: a server of an older release ignores the automation's records; NAS-family clients of
an older release beside a new server have their own automation refused (`NOT_AUTHORIZED`), so they
show the server's. A new client beside an older server has no automation.

The automation's records survive a takeover: computer ids, coasting tracks, printed strips and
clearance lists are records, so the edge that takes an ARTCC's lease carries on from them; nothing a
controller sees changes.

### Weather radar

Set `OPENFSD_V2_WEATHER_DIR` to a directory of current radar images. To fill it with
`tools/radar.py`, install Python 3, NumPy and Pillow plus `eccodes` for the US or `h5py` for
Ireland. Run one writer at a time, as the user running openfsd. Each invocation refreshes
one facility and keeps any others. Schedule it every five minutes for live weather.

```sh
# San Diego (KSAN), 150 nautical miles each side of centre
python3 tools/radar.py /srv/openfsd/weather

# Dublin
python3 tools/radar.py /srv/openfsd/weather --source ie --facility EISN --center 53.4213 -6.2701
```

The default is ZLA using [NOAA MRMS](https://mrms.ncep.noaa.gov/2D/MergedReflectivityQCComposite/).
The Irish option combines overlapping Dublin and Shannon reflectivity scans from
[Met Éireann](https://data.gov.ie/dataset/radar). The PNG includes source attribution.
Use `--radius` to set the half-width in nautical miles (1–300). A failed update leaves the
last manifest in place. The server ages out stale observations.

Other producers can provide PNGs with a `weather.json` manifest of this form.

```json
{"facilities": [{"id": "EISN", "image": "EISN.png", "top": 56.5, "left": -12.0, "time": 1797500000}]}
```

| Field | |
|---|---|
| `id` | the facility the picture is for (an ARTCC or FIR id, `A-Z0-9`, 2–32 characters); up to 16 facilities |
| `image` | a PNG file in the same directory, up to 512 KiB and 4096 × 4096 pixels |
| `top`, `left` | latitude and longitude of the picture's top-left corner |
| `time` | when the radar data was taken, Unix seconds |

The picture has one pixel per nautical mile east and south of its top-left corner (east-west
distances measured at the picture's bottom latitude). A transparent pixel is no weather; any other
pixel is reflectivity in the usual NWS colour scale (light green for light precipitation through
yellow, red and magenta for the heaviest).

The server reads the directory every minute on a worker thread. A new or changed picture is
published as [shared facility records](#shared-facility-data) of its facility that the server itself
writes (writer 0, kind 40): `head` (version 1, top, left, width, height, length, FNV-1a checksum,
number of chunks) and the PNG's bytes in chunks `c0`, `c1`, … of 6000 bytes (version, checksum,
bytes). A picture older than 30 minutes (or more than 5 minutes in the future), or one the manifest
no longer lists, is withdrawn: no weather is better than old weather. A picture a client overwrote
or deleted is published again at the next read. Set it on one server of a network, or give every
edge the same directory; the records reach every edge like any other.

## Capacity

One process serves every v2 client of a server. Its threads:

| Thread | Count (8 CPUs) | Work |
|---|---|---|
| Loop | 1 | every received datagram (decrypt, acknowledgements, timers, sessions, messages), the interest pass's serial parts, committing handshakes, building the datagrams it sends |
| Snapshot (fork-join) | CPUs − 1, at most 7, besides the loop thread | the interest pass (a step every tick) and the 30 Hz snapshot builds, and the system calls that read and write the UDP sockets; the loop thread waits while they run |
| Handshake | half the CPUs, 1–4 (none on one CPU) | the X25519 work of new connections |

The interest pass (who sees whom, and each sender's Demand) runs in rounds of about a second,
spread over the ticks: a round evaluates every position and builds the grid once, then each tick
does the share of the work its time calls for, weighted by how crowded each aircraft's
surroundings are, so no tick holds the loop for long. Each pair is judged where both aircraft
are at that tick (extrapolated from the round's positions), and a newcomer, a jump or a
reconnect is handled at the next tick, out of turn.

The loop thread is the limit. When it falls behind, the server protects the sessions it has:

- New connections queue for the handshake threads (128 per thread). Past that, and while the
  receive queues stay more than a quarter full, new INITIALs are dropped without an answer; the
  clients retry with backoff (300 ms doubling to 2 s, ±25 %, then the next server; reconnects 0.5 s
  doubling to 8 s, ±50 %). Established connections are never shed.
- `--v2-handshakes-per-s` caps new connections for everyone together.
- The kernel drops datagrams when a receive queue is full. Lost snapshots are replaced by newer
  state; lost reliable messages are resent.

### Measured

On a test rig: the server on an 8-vCPU, 8 GiB virtual machine (virtio NIC, `net.core.rmem_max`
64 MiB), clients simulated with `tests/bench/bench_v2load.c` from a second machine, logins
ramped at 1,000 per second, aircraft at 5 Hz, controllers 1 %.

| Scenario | Sessions held | Longest tick | Memory per session |
|---|---|---|---|
| global: pilots spread over the world's airports and routes | 54–57k, no session lost | 30–40 ms | 13 KB |
| event: 1,300 at one airport, the rest global | 33–39k | 35–50 ms | 20 KB |
| parked: 70 % on the ground at hubs | 33–34k | 35–50 ms | 16 KB |
| idle: parked alone, liveness traffic only | 75k | 40 ms | 11–12 KB |

Before the interest pass ran in steps (same rig and runs, the same day), the sessions held were
the same (global 57k, event 36k, parked 35k), but the pass stopped the loop once a second
for its 110–350 ms, and a session took 21–30 KB. (With one thread for everything, before the
snapshot threads, global collapsed at 18–26k.)

An idle session costs one datagram per second each way (the client's keepalive and the
server's acknowledgement carrying its time reply), about 40 B/s received and 60 B/s sent. At
50k idle sessions the loop thread was 62 % busy and the process held 570 MiB. In the global
scenario (54–57k) the server received about 1.7 and sent about 1.4 datagrams per second per
session (states, snapshots and their acknowledgements), about 85 B/s sent per session; the
process used 2.6–2.7 CPUs.

Past these points new logins wait: while the receive queues stay full, new handshakes are shed
and the clients back off, and the sessions already up keep working.

What limits it: the loop thread, busy 92–94 % at every plateau. It spends about 5 µs on each
datagram in or out (decryption and encryption are about an eighth of that; the rest is
acknowledgements, timers, sessions and the system calls' share), so 100k sessions, at two
datagrams per second each even when idle, need more than one loop thread can give. Where
pilots crowd together (event, parked), the snapshot builds take most of each tick as well.
Not reached: 100k sessions on this machine.

A small server (a quota of one CPU and 512 MiB, 50 clients) uses under 1 % of a CPU and 7.6 MiB
resident; idle, 0.2 % and 6.4 MiB.

### Tuning

- **`net.core.rmem_max`.** The server asks for 16 MiB of receive buffer per socket so that a
  long tick (tens of milliseconds at 50k clients) does not overflow the queue. An
  unprivileged process gets at most `net.core.rmem_max`, often 208 KiB by default: raise it, for
  example `sysctl -w net.core.rmem_max=67108864`. The kernel counts each small datagram as a
  few KiB, and memory is used only while datagrams wait.
- **Receive sockets.** On Linux the port is a group of `SO_REUSEPORT` sockets (half the CPUs, at
  most 16); the kernel spreads clients over them by address, and the snapshot threads read and
  write them in parallel. Elsewhere there is one socket.
- **Handshake rate.** Raise `--v2-handshakes-per-s` only if the handshake threads stay idle
  during a reconnect storm (`openfsd_v2_handshakes_pending` near 0 while clients wait).
- `/readyz` and `/metrics` show the tick, build and pass times: a pass (a round's steps
  together) near the pass period (1 s), a longest step
  (`openfsd_v2_interest_step_seconds`) or ticks above 30 ms mean the box is near its limit.

## Operations

- `/readyz` includes a `v2` object: sessions, connections, packets and bytes per second, the
  last snapshot build time, and resumes.
- `/metrics` has `openfsd_v2_*` series: sessions by role, logins, failures (busy refusals
  also on their own, `openfsd_v2_logins_busy_total`), sessions refused for the session limits
  (`openfsd_v2_refused_total{reason}`), resumes, abuse
  disconnects, packets, bytes, STATE records, tick, build and interest pass times (the pass and
  its longest step), visible pairs, and the handshake and receive overload counters
  ([capacity](#capacity)), with handshakes dropped by reason
  (`openfsd_v2_handshakes_dropped_total{reason}`: per-address rate, limits, bad cookies) and
  the session limit (`openfsd_v2_max_sessions`).
- Refused logins are logged at info with the address, the account and the reason, never what
  was sent (at most 10 lines every 10 s, then a count of the rest):
  `v2: login from 192.0.2.7 (cid 1004) refused: AUTH_FAILED (Invalid CID/password)`.
- Peer to peer ([p2p.md](p2p.md)): `openfsd_v2_p2p_*` series count tickets, direct pairs,
  revocations, refusals and spot-check mismatches.
- Abuse handling: messages are rate-limited per session, label searches and label changes have
  their own limits, and invalid STATE records are refused. Changes the server stores (flight
  plans filed or amended, sector claims, code requests) are limited to 1 a second per session with a burst of
  10; past that they are refused with `RATE_LIMITED` (`openfsd_v2_writes_limited_total`) and
  the session stays. A plaintext controller's amendments of a v2 pilot's plan are not refused;
  over the limit only the latest is stored, once the limit allows. A session that keeps breaking these
  rules is disconnected with `RATE_LIMITED`.

## Edges and a core

From level 3 on, the v2 server runs as an **edge** of a **core** ([deployment](deployment.md)).
The edge keeps everything on this page that is about clients: sessions, the world and interest,
snapshots and resume. It asks the core, over the control plane, for what must be decided once for
the whole network: logins, sectors, flight plans, kills and the label index. It exchanges
positions and messages with the other edges directly. A client sees every aircraft near it,
whichever edge the aircraft's pilot is on, and can text any session by id.

Session ids carry the number of the edge that issued them (`--edge-id`). A session that fails over
to another edge keeps its id, and the core publishes its new location.

## Not yet

- Core shards (level 4 runs one core group).
