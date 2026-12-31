# Deployment

openfsd is one binary. A deployment grows by starting more copies of it in other **roles**. It
never needs a different program or a change on the clients. The one step that touches the data,
turning a single server into a redundant group, is one command of the same binary
(`openfsd cluster seed`) that takes everything along; see [changing levels](#changing-levels).

| Role | `--role` | What it does |
|---|---|---|
| **all-in-one** | `all` (default) | Everything in one process: the core and an edge, the store, the web interface. |
| **core** | `core` | The control plane. Logins and account checks, sector ownership, flight plans, kills and bans. It also keeps the session registry and label index and the subscription map, signs the edge list and issues peer-to-peer tickets. It takes no clients. |
| **edge** | `edge` | The data plane. It takes clients over v2, keeps the world for them, and exchanges positions **directly** with the other edges that need them. It asks the core for everything durable. |
| **relay** | `relay` | Stateless forwarding between edges of different regions, so edges need fewer long-haul paths. It keeps no sessions and no store. |

The all-in-one is not a special case. It runs the same core and edge code, joined by function
calls instead of network messages. It also accepts remote edges, so an existing server becomes the
core of a larger network as soon as edges point at it.

## Levels

| Level | Who | Nodes | Command |
|---|---|---|---|
| **0. LAN** | friends on one network, a training room, tests | 1 | `./openfsd` |
| **1. Small community** | a group on the internet: one small VPS or a home PC | 1 | `./openfsd` |
| **2. One big box** | a large community or an event | 1 | `./openfsd`: snapshot, write, receive and handshake [threads](operations.md#threads) come with the load, as many as there are CPUs for |
| **3. A few regions** | users on several continents | 1 core (or a core group of 3) + edges near the users | the existing server stays; `./openfsd serve --role edge --core LINK` on each new box |
| **4. Massive** | very large networks | a core group of 3 or 5 + N edges per region + 2 relays per continent | as level 3, plus `--role relay` and `--region` |

`openfsd serve` and `openfsd` with no command are the same.

### Minimum node counts

Redundancy is a node count, not a different product.

| Deployment | Minimum | Survives without an operator | Data lost when a node is lost |
|---|---|---|---|
| Single server (levels 0–2) | 1 | a process crash or restart (the supervisor restarts it; clients resume) | none for crashes; on disk loss, back to the last backup |
| Small redundant (levels 1–2 as a group) | 3: three all-in-one nodes, or two plus a witness | any one node | none (writes commit on a majority) |
| Regional (level 3) | a core group of 3 voters (they may share boxes with edges) + 2 edges per region | one core node, one edge per region | none |
| Massive (level 4) | 3 voters per core group across 3 sites (5 to survive two failures) + 2 relays per continent + N+1 edges per region | any one node of any kind | none |

With two nodes alone, only active/standby with manual promotion is possible. A third node, even a
witness on a Raspberry Pi, makes failover automatic. Groups, witnesses and spares are described in
[clustering](clustering.md).

## Level 3: from one server to a few regions

Start with a level 1 server: `./openfsd` on `core.example.org`. Its log prints the join link:

```
v2 join link: openfsd://core.example.org:6810#<core key>
```

**1. Create each edge's key** on the edge's box, and note its key text:

```
openfsd cluster key --cluster-key /var/lib/openfsd/openfsd-v2.key
```

**2. Let the edges register.** Restart the existing server with the edges' keys. Its clients
resume within seconds and keep their sessions:

```
./openfsd --edge-keys <edge 2 key>,<edge 3 key>
```

**3. Start each edge**, with an edge number that is unique in the network (it becomes the top
16 bits of the session ids it issues) and the name clients reach it by:

```
./openfsd serve --role edge --core 'openfsd://core.example.org:6810#<core key>' \
    --edge-id 2 --region ap --v2-key /var/lib/openfsd/openfsd-v2.key \
    --v2-public-host edge-syd.example.org --db /var/lib/openfsd/edge.db
```

An edge has no FSD listener. It keeps a local database only for its web interface; accounts, bans,
sectors and flight plans live in the core's store. Once it is registered, `/readyz` on the edge
answers 200 with `"roles": {"role": "edge", "registered": true, ...}`.

**4. Clients.** Give users an edge's join link, or keep the existing server's. At login a client
gets the **edge list** (signed by the core, least loaded edges first) and keeps it for failover.
Nobody re-installs anything. A `--role core` node takes no clients, so its link is only for edges.

Shrinking is stopping the edges. Their clients fail over to the other edges or to the
all-in-one.

### A redundant core

Instead of one all-in-one, run a group of three ([clustering](clustering.md)). Each node can be
an all-in-one (it also serves its own clients) or `--role core` (control plane only):

```
./openfsd serve --role core --cluster-id net --node-id 1 --peers "$PEERS" \
    --cluster-dir /var/lib/openfsd/cluster --edge-keys "$EDGE_KEYS" --v2-public-host core1.example.org
```

The group's **leader** runs the core. The other members refuse edge registrations and name the
leader, and they keep serving their own clients if they are all-in-one. Give every edge every
core node, in failover order:

```
./openfsd serve --role edge --core "$CORE1" --core "$CORE2" --core "$CORE3" --edge-id 11 ...
```

### Relays (level 4)

A relay forwards edge-to-edge traffic for the edges of its region:

```
./openfsd serve --role relay --core "$CORE1" --core "$CORE2" --core "$CORE3" \
    --edge-id 201 --region eu --v2-public-host relay-fra.example.org
```

By default an edge (`--relay-policy auto`) reaches edges of **other** regions through a relay of
its own region when there is one, and edges of its own region directly. `always` uses relays for
every peer, and `never` uses none. If a relay is lost, the edge switches to another relay, or goes
direct, within a second.

## Changing levels

Every move between levels and between storage backends, with the same binary. What clients see
depends on three things:

- **The join link** is `openfsd://HOST:PORT#KEY` ([or without the port](v2-server.md#a-join-link-without-a-port)): the v2
  public host, the v2 port and the public half of the v2 static key (`openfsd-v2.key`, or `--v2-key FILE`). A server that keeps all three
  keeps its link. Keep the key file with the database when a server moves.
- **Resume tokens** last 2 minutes after a connection drops and each works once per server (the
  client that used one may use it again from the same transport key, if the answer was lost). A
  server verifies the tokens signed with its own key (derived from its v2 static key) and, in a
  group, those signed with the group's replicated token keys. A client whose token is refused
  logs in again with its stored password; nothing is weakened to carry tokens across.
- **Plaintext FSD clients** (`--fsd-legacy`, officially unsupported) have no tokens: their users
  reconnect after any restart.

| From → to | Commands | Automatic | By hand | Downtime | Clients see |
|---|---|---|---|---|---|
| 0 ↔ 1 (LAN ↔ internet) | restart with the public `--v2-public-host` (and without `--fsd-legacy` for the internet) | everything else | DNS, port forwarding | one restart | a new join link if the host changed; same link otherwise; sessions resume |
| 1 ↔ 2 (bigger box, same host) | restart | threads size themselves to the CPU | none | one restart | same link; sessions resume |
| 1/2 to another machine | `openfsd backup FILE` on the old box (or stop it and copy the file); copy `FILE` and `openfsd-v2.key`; `openfsd --db FILE --v2-key openfsd-v2.key` on the new one | all data | copy two files, move DNS | stop → start on the new box | same link if the host name and port move; tokens resume if they reach the new box within 2 minutes |
| 1/2 to another machine, while people are online | on the old box `--handoff on`; copy `openfsd-v2.key`; `openfsd --take-over OLD:6810 --take-over-as NEW:6810` on the new one ([moving a running server](handoff.md)) | all data, the clients, the old box sending latecomers on; the DNS too with [`--dns`](v2-server.md#a-name-that-follows-the-server) | copy the key, move DNS | writes wait 0.1–0.2 s | same link; sessions resume at once |
| single server → group (redundant 1/2) | stop it; `openfsd cluster seed openfsd.db --cluster-id … --node-id 1 --peers …`; start node 1 with its old `--v2-key`, host and port; start the others with empty directories | every table, verified row for row; the snapshot to the other members; their promotion to voters | keys and `--peers` for every member ([clustering](clustering.md#founding-a-group-from-an-existing-database)) | stop → node 1 ready: 2.7 s seed for 50,000 accounts, plus its start | node 1 keeps the link, and its own sessions resume there. Tokens are refused on the other members: log in again. Each member has its own link |
| PostgreSQL single server → group | as above with `openfsd cluster seed postgres://…` (a `make PG=1` binary) | same; an older schema is migrated in place | same | same | same |
| group → single server (SQLite) | stop every member but the leader; when `openfsd cluster status` shows `applied` equal to `commit`, `openfsd backup --db CLUSTER_DIR/store.db FILE`; stop it; `openfsd --db FILE --v2-key KEY` | all data | the order of stops | stop → start | the link of the member whose key, host and port the server takes. Tokens are signed by the group: log in again |
| group → PostgreSQL single server | the backup above, then `openfsd migrate --db postgres://… FILE` | every table, verified | create the empty database | as above plus the copy (1 min 51 s to a remote PostgreSQL for 50,000 accounts and 40,000 audit rows) | as above |
| SQLite ↔ PostgreSQL (single server) | stop; `openfsd migrate --db TARGET SOURCE`; start with `--db TARGET` | every table, verified | create the empty database | the copy | same link (same key); sessions resume within 2 minutes |
| 1/2 → 3 (edges) | restart the server with `--edge-keys`; start each edge with `--role edge --core LINK` ([above](#level-3-from-one-server-to-a-few-regions)) | edge registration, the edge list | edge keys, DNS for edges | one restart of the server | same link; sessions resume; new logins get the edge list |
| 3 → 1/2 | stop the edges | their clients fail over | none | none | clients of a stopped edge move to another edge or the all-in-one |
| one core → core group (3, 4) | seed the group from the core's database as above, node 1 keeping the core's key, host and port; restart each edge with every node in `--core` | as above | the edges' `--core` lists | the core's stop → node 1 ready (edges keep their clients meanwhile) | clients of an edge being restarted resume on another edge |
| core group → one core | as group → single server; restart the edges with the one `--core` | as above | as above | as above | as above |
| 3 → 4 (relays) | start `--role relay`; give edges `--region` | edges use relays of their region | relay keys in `--edge-keys` | none for relays; one restart per edge | clients of a restarting edge resume elsewhere |
| 4 → 3 | stop the relays | edges go direct within a second | none | none | nothing |
| a group that lost its majority for good → a new group | `openfsd cluster seed` from the newest backup or a survivor's copy, under a new `--cluster-id` ([runbook](runbook.md#restore-from-a-backup)) | as seeding | choose the survivor, move old directories aside | until the new group's node 1 is ready | writes after the backup are lost; tokens refused (the group's token key is new): log in again |

Not supported: loading data into a group that already runs (seed founds a new group; a group
takes writes only through its leader), and running a group on PostgreSQL (a group replicates its
own SQLite copies; PostgreSQL's redundancy is its own, see [storage](storage.md)).

## Options

| Flag | Environment | Roles | Meaning |
|---|---|---|---|
| `--role R` | `OPENFSD_ROLE` | all | `all` (default), `core`, `edge`, `relay` |
| `--core LINK` | `OPENFSD_CORE` (comma-separated) | edge, relay | the core's join link; repeat it for each node of a core group, in failover order |
| `--edge-keys KEYS` | `OPENFSD_EDGE_KEYS` | all, core | key texts of the edges and relays that may register, comma-separated; `any` for labs only |
| `--edge-id N` | `OPENFSD_EDGE_ID` | all | unique number of this server (1–65535) |
| `--region NAME` | `OPENFSD_REGION` | edge, relay | a relay serves the edges of its own region |
| `--relay-policy P` | `OPENFSD_RELAY_POLICY` | edge | `auto` (default), `always`, `never` |
| `--margin-nm N` | `OPENFSD_MARGIN_NM` | edge | subscribe to the world this far beyond what the edge's clients can see (default 30) |
| `--v2-public-host HOST` | `OPENFSD_V2_PUBLIC_HOST` | all | the name in this server's join link, and in the edge list |

An edge or core takes no plaintext FSD clients (`--fsd` is off). On an all-in-one they are
[officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported).

**Limit of this release:** an all-in-one with edges shows its plaintext FSD clients only the sessions connected
to itself, not the pilots and controllers of the other edges. Its web map, online list and datafeed have the same
limit. v2 clients are not affected: they see everyone, plaintext pilots of the all-in-one included. On a network
with edges, give pilots and controllers v2 clients ([adapters](adapters.md)).

## How it works

### Control plane (edge ↔ core)

Every edge holds one connection to the core leader over the [v2 transport](protocol-v2-transport.md)
(Noise IK, both keys pinned). It carries:

- **Registration and lease.** The edge registers with its id, incarnation, region and public
  address. Its load report every second is also its heartbeat. The core expires an edge that has
  been silent for the lease (3 s) and re-points everything the edge had.
- **Sessions.** The edge reports sessions up, down and changed, and their positions every 5 s
  (for searches by distance). From these the core keeps the session registry and the **label
  index**. Labels are not unique: a search by name returns candidates sorted by distance.
- **Logins** (password or device key) and device-key registration are forwarded to the core,
  which checks them against its store and the ban list. **Resume tokens** are verified at the
  edge, with the group's replicated token keys and without the core. A client that fails over
  therefore resumes even while the core is down. The core gives an edge the keys when it registers and again
  when they change. A core of v2.0.0-rc.1 or older does only the first: after `openfsd cluster rotate-key` on
  those, restart the edges one at a time. A group that has just been founded takes edges once it has made its
  first key. The tokens of a session that was killed are refused on every edge: the edge where it was tells
  the core, and the core tells the others, also those that register later. An edge without its core tells it
  when it is back. An edge of an older release does not know of this and still takes them.
- **Accounts that change** ([what counts as one](v2-server.md#accounts-that-change)): the core tells every edge. The edge ends the sessions
  of that account and refuses its tokens from before. An edge that registers hears it before it gets the keys
  for tokens, so there is no moment in which it takes an old one. An edge that is cut off from its core keeps its people
  and their tokens until it is back, for up to a day. Servers of v2.0.0-rc.1 or older: see
  [upgrades](upgrades.md#accounts-that-change-while-servers-differ).
- **The network's name** in the core's settings goes to every edge, at registration and when it
  changes: an edge has no settings of its own to tell its clients the name from.
- **Sectors** are claimed through the core, which uses the group's fenced sector store. An owner
  that is online on another edge keeps its sector.
- **Flight plans** are kept by the core's store under the pilot's account and label
  ([flight plans](v2-server.md#flight-plans)). An edge writes them (filing, amendments, and the
  activity of attached plans) and looks one up (at a login, a resume or a label change) through
  the core. Writes wait at the edge while the core is away. Each carries the time its change was
  made, and the store keeps the newest change, so a write queued on an edge the session has left,
  delivered late, cannot overwrite a plan filed since. A pilot whose edge dies gets its plan back on
  the edge it reconnects to. The core deletes expired plans; give it and every edge the same
  `--flight-plan-relink`. Prefiling (`/api/v1/flightplans`) works on the core's web interface;
  an edge's answers `404`.
- **Kills** are pushed to the edge that has the session. The website of a core without clients of its own shows nobody, and
  can disconnect nobody by hand. **Bans** are looked up at each login: a new one does not end a session.
- **Accounts are the core's.** An edge that has a website of its own signs people in there with the accounts of its own
  database. They are not those that people connect with, and a change to them disconnects nobody.
- **Subscriptions.** Each edge subscribes to the sim-area cells its clients can see, plus a
  margin: for a controller, around the position and every visibility centre, and at least a tenth of
  the range beyond it, because so far out an aircraft stays in view. An edge sends what changed once a
  second, and keeps a cell for 10 s after its last use, so scopes that move all the time cost some kB
  a second. The core pushes the subscription map to every edge.
- **Directory and edge list.** The core pushes the list of live edges and relays (with
  addresses, keys and regions) to edges, and a signed `EDGE_LIST` that edges hand to their
  clients.
- **Locations.** When a session moves to another edge (failover), the core publishes its new
  location, so messages addressed to it find it, and the old edge closes the copy still lingering
  there. An edge that registers gets every location, but closes a copy of its own only when the
  core, having heard the sessions the edge holds, finds the copy elsewhere newer.
- **Peer-to-peer tickets** for pilots on different edges ([P2P](p2p.md)).

If the core leader changes, edges connect to the next core node and **re-register** every session
they hold. The new leader rebuilds its soft state (the registry, label index, subscriptions and
locations) from the edges. Requests that wait on the core (logins, sector claims, flight plans)
are queued at the edge and sent again on the new link.

### Data plane (edge ↔ edge)

Positions never go through the core. An edge sends each of its aircraft to every edge subscribed
to the aircraft's cell, from the cached subscription map:

- **Per-tier forwarding.** A receiving edge asks for each aircraft at the tightest budget any of
  its clients needs (the same Demand tiers as clients). The sending edge forwards only when that
  view changes. An aircraft it has no state for yet is asked for at tier E until a state arrives.
  For scopes it asks for what their [rings](protocol-v2-motion.md#demand-and-tiers) need. An edge of a
  release without rings asks for the near ring's precision at any distance, and gets it.
- **A session that moves** may be bound by two edges for a moment. A receiving edge shows the one
  at the location the core published (failing that, the newer binding) and keeps the other, so
  the aircraft stays in view whichever of the two lets go first.
- **Latest-state reliability.** Lost state datagrams are replaced by the current state, not
  resent.
- **One path per pair of edges**, direct or through one relay, so messages between two edges keep
  their order.
- **Messages between sessions** (text, queries, flight plan relays) go to the edge that has the
  session. The edge number in the session id is the first guess; after a failover, the location
  the core published is used instead.
- **Clock offsets** between edges are measured on the data-plane pings and taken out of every
  state.

### Voice between edges

People on different edges hear each other as if they were on one server. It needs no setting.

- **Interest.** Every edge tells the others on which channels it has receivers, in which cells of
  the world (1.4° squares) and how high. A transmission goes to the edges where somebody may hear
  it. On VHF, an edge whose receivers are all beyond the radio horizon is left out; that bound is
  never too small, and HF counts as heard anywhere. In doubt it is sent.
- **One copy per edge**, however many people listen there. The receiving edge decides who hears
  it and how well, as for its own talkers. The audio is passed on as it is, in both.
- **Sent at once, never again.** Voice goes over the same links and the same path as positions,
  as datagrams that are neither queued nor resent. When a link loses more than 1 % of them, each
  frame brings the one before it along, until the loss is under 0.5 %.
- **Who talks, and from where** goes along when a transmission begins and once a second, so an
  edge that comes late hears the rest.
- **Coupled frequencies** work across edges too: the pilots, the controller who couples and the
  listeners may each be on an edge of their own.
- **Muted accounts** are muted on every edge ([muting](v2-server.md#voice)). The edge where a supervisor's
  decision takes effect tells the others how much time is left, so their clocks need not agree, and
  every edge tells what it knows to one that joins or comes back.
- **What came from an edge is never sent on** to another, so nothing goes round. If a transmission
  just stops arriving, it ends after half a second.
- **Bandwidth.** One talker (16 kbit/s of audio) is about 5.5 kB/s from their edge to each edge
  that hears them, and about 8 kB/s on a link with loss. Many talkers cost less each, because
  their frames share datagrams: 100 who talk at once are about 0.25 MB/s, 500 about 1.3 MB/s.

## Failure behaviour

| Failure | What happens | What users notice | Measured |
|---|---|---|---|
| Edge lost (`kill -9`, power) | Its clients hear nothing for 3 s and resume on the next edge of their list with their token: same session, same sectors. The core expires the lease after 3 s and publishes the sessions' new locations. | a 3–5 s freeze for that edge's users | clients resumed after a 3.9 s gap |
| Edge drained (`SIGTERM`, upgrade) | The edge tells its clients to migrate (an `EDGE_LIST` marking it draining), waits until they have gone (at most `--shutdown-grace-ms`), and the core steers new clients elsewhere. | nothing, or a syllable of who is talking | longest gap 0.4 s in text, 0.2 s in [voice](#voice-between-edges) |
| Core leader lost | The group elects a new leader. Edges reconnect and re-register. Logins and writes wait at the edges and are retried. | flying and chat go on; logins and plan filing wait a few seconds | new leader in 1.1 s; longest gap in positions and text 0.4 s; a login during the election was online 2.6 s after it started |
| Majority of the core group lost | The core is read-only: existing sessions keep flying and talking, and resumes with valid tokens are admitted. New logins, sector claims and flight plan writes are refused with a clear message. | "login temporarily unavailable" for new users | — |
| Network partition | The majority side carries on, and minority leaders step down (term fencing). Edges cut off from the core keep serving their sessions and keep exchanging positions with the edges they can reach. | users on the cut-off edge cannot log in anew | edge cut off for 15 s: no gap between its clients and the other edge's (longest 0.3 s, as without a fault) |
| Relay lost | The edges switch to another relay of the region, or go direct. | a gap under 1 s for some remote traffic | longest gap 0.7 s |

### Health

- `/readyz` on every role but a relay has a `roles` object: `role`, `id`, and for an edge whether it is
  `registered` and how many `peers` are up; for a core, the number of `edges` and `sessions`. An
  edge is not ready (503) until it is registered with a core. A relay has no web server: its log says
  `registered with the core`. A core group member that is
  not the leader is ready, but refuses edges and names the leader.
- `/metrics`:
  - core: `openfsd_core_leader`, `openfsd_core_edges{state}`, `openfsd_core_sessions{state}`,
    `openfsd_core_edges_expired_total`, `openfsd_core_edge_sessions{edge}` (the load reports),
    `openfsd_core_p2p_tickets_total{op}`, `openfsd_core_logins_total{result}` (forwarded logins
    checked, or answered busy by the shared password-check gate);
  - edge: `openfsd_edge_registered`, `openfsd_edge_core_down_ms`,
    `openfsd_edge_core_reconnects_total`, `openfsd_edge_peers{state}`, `openfsd_edge_relays`,
    `openfsd_edge_subscribed_cells`, `openfsd_edge_aircraft{dir}`, `openfsd_edge_states_total{dir}`,
    `openfsd_edge_routed_total{dir}`, `openfsd_edge_path_switches_total`,
    `openfsd_edge_pending_requests`; and `openfsd_metar_*`, since each edge fetches the
    [weather reports](operations.md#weather-reports) its own clients ask for;
  - edge, [voice](#voice-between-edges): `openfsd_edge_voice_transmissions{dir}`,
    `openfsd_edge_voice_frames_total{dir}`, `openfsd_edge_voice_datagrams_total{dir}`,
    `openfsd_edge_voice_bytes_total{dir}`, `openfsd_edge_voice_dropped_total{reason}` (`path`: no
    link to that edge takes voice; `unknown`: it was not yet known whose it is; `limit`,
    `malformed`), `openfsd_edge_voice_lossy_peers` (edges that get every frame twice),
    `openfsd_edge_voice_interest{of}`, `openfsd_edge_voice_couplers{of}`,
    `openfsd_edge_voice_mutes` (accounts muted now), `openfsd_edge_voice_unsure_total` (transmissions sent
    to more edges than needed, since looking for listeners [took too long](abuse-limits.md));
  - relay: `openfsd_relay_forwarded_total{kind}`, `openfsd_relay_dropped_total`,
    `openfsd_relay_voice_total{result}`;
  - canaries, when results are reported: `openfsd_canary_ok{path}`,
    `openfsd_canary_latency_ms{path}`, `openfsd_canary_failures_total{path}`.
- Load reports steer new connections: the signed edge list puts the least loaded edges first,
  and leaves out draining edges.

## Measured

`tests/roles/drill.sh` runs the drills on one Linux machine. It needs sudo for network namespaces,
`tc netem` and nftables, and puts everything back afterwards. It starts a 3-node core group
(`--role core`), two edges and a relay, each in its own namespace. `build/roles-probe` runs three
clients: a1 and a2 on edge A, b1 on edge B. They send a text and a transponder change (which
crosses the position path) every 200 ms. Client to edge A takes 20 ms ± 10 ms each way (a
20–60 ms RTT). Client to edge B takes 75 ms ± 5 ms each way (about 150 ms RTT).

```
make openfsd build/roles-probe && tests/roles/drill.sh all
```

Results on one 16-vCPU VM (Debian 13, kernel 6.12), 30 s per scenario. One-way
latency in ms. **Text** is the reliable message path. **Position** is a transponder change, seen in
the receiver's view: it goes through the sender's filter and both edges' worlds and snapshots,
and includes up to one 33 ms snapshot tick at each edge.

| Path | p50 | p95 | max |
|---|---|---|---|
| text, same edge (A, 20 ms legs) | 40 | 53 | 57 |
| text, across edges (A to B, 20 + 75 ms legs) | 94 | 106 | 108 |
| text, across edges, `relay` scenario (through the relay, direct after it was killed) | 96 | 107 | 489 |
| position, same edge | 86 | 135 | 154 |
| position, across edges | 156 | 197 | 209 |
| position, across edges, `relay` scenario | 159 | 202 | 210 |

Beyond the client legs, an edge-to-edge hop adds under 1 ms on one machine. Between edges in
different places it adds the network's one-way latency between them. Two pilots near each other
on one edge get the same-edge figures wherever they fly. Two pilots on edges 20 ms and 75 ms away
get about 95 ms for text and 155 ms for positions. Positions take about 45 ms longer than text: a
transponder change waits for the next filter frame, interest pass and snapshot.

| Scenario | What the probe saw |
|---|---|
| `kill-edge`: `kill -9` edge B | b1 failed over about 3 s after the kill (3 s of silence) and resumed on edge A with its session. Longest gap 3.9 s. Same-edge traffic on A was unaffected. |
| `kill-leader`: `kill -9` the core leader | A new leader after 1.1 s. Positions and text between the edges: longest gap 0.4 s, as without a fault. A login started just after the kill was online after 2.6 s. |
| `partition`: edge B cut off from all three cores for 15 s | The core expired edge B's lease, but edge A kept its data path to B. Longest gap 0.3 s, as without a fault. B re-registered when the partition healed. |
| `relay`: edges through a relay, `kill -9` the relay | The edges went direct. Longest gap 0.6 s for text and 0.7 s for positions. |

Voice in the same drill, on a container with 2 CPUs, 30 s per scenario: a1 and b1 talk all the
time, 50 frames a second. One-way latency in ms, without what sound devices and jitter buffers add.

| Path | p50 | p95 | max | frames lost |
|---|---|---|---|---|
| voice, same edge (A) | 41 | 55 | 61 | 0 |
| voice, across edges (A → B) | 96 | 107 | 113 | 0 |

| Scenario | Longest gap across edges | Frames lost |
|---|---|---|
| core leader killed; edge cut off from the cores for 15 s | 0.05 s, as without a fault | 0 |
| relay killed | 0.66 s | 32 |
| edge drained (`SIGTERM`) | 0.2 s | 12 |
| edge killed | 3.2 s (the client notices after 3 s) | 161 |
| 5 %, then 20 % loss between the edges, 6 s each | 0.08 s | 14 of 600 |

## Tests

- `make test` runs the in-process role tests (`tests/unit/test_roles.c`). They use 2–3 edges, a
  core and a relay in one process over the transport's simulated network. They cover positions
  and text across edges, subscriptions that follow movement, sectors across edges, edge failover
  with resume, edge drain, core restart and soft-state rebuild, relay loss, device-key logins and
  queries, and peer to peer across edges. A short seeded simulation of every role also runs.
  The suite `roles_voice` does the same for voice: one copy per edge, interest that comes and
  goes, loss, relays, lost links and edges and a drain while somebody talks, coupled frequencies
  over three edges, muted accounts, servers of an older release, and users and edges that send
  nonsense or too much.
- `make sim-roles` runs the long simulation: 200 seeds × 60 s of drop, delay, duplication,
  reordering, partitions, crashes and restarts of edges, core and relay. It checks the
  invariants: at most one sector owner per term; every client with a valid token resumes;
  positions keep flowing between healthy edges while the core is down; no acknowledged flight
  plan is lost; nobody hears their own voice or a frame twice, no transmission outlives its
  talker, and in the end everybody hears everybody. `ROLES_SIM_SEEDS`, `ROLES_SIM_SECONDS` and `ROLES_SIM_FIRST` change the sweep.

## Not yet

- **Synthetic canary clients.** The core collects canary results and exports them as metrics, but
  edges do not yet run the probe clients themselves.
  `tests/roles/drill.sh` and `build/roles-probe` do the same job from outside.
- **Core shards.** Level 4 runs one core group; the shard map is not built.
- Across edges, a direct P2P peer does not yet lower the sender's Demand, and the P2P spot check
  covers only pairs on one edge ([P2P](p2p.md)).
