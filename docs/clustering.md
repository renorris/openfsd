# Clustering

openfsd's cluster mode keeps its shared state (accounts, settings, sector
claims, token-signing keys) in a replicated log. This page describes how to
run a group ([Operating a group](#operating-a-group)), the group services the
servers use, and then the consensus layer in `src/cluster/`: what it
guarantees, its wire and disk formats, and the simulation suite that tests it.

| File | What it is |
|---|---|
| `raft.h`, `raft.c` | The Raft state machine: pure and deterministic |
| `raft_wire.c` | Message and configuration encoding |
| `raft_store.h`, `raft_store.c` | Durable log, hard state and snapshot files; an in-memory filesystem for tests |
| `raft_node.h`, `raft_node.c` | A node: the core driven against storage and a replicated state machine |
| `kv.h`, `kv.c` | A small key-value state machine used by the tests and the simulation |
| `rsm.h`, `rsm.c` | The replicated SQLite state machine: operation records, apply, snapshots, the member directory and token keys |
| `group.h`, `group.c` | A group node on its own thread: Raft over the v2 transport, request forwarding, membership upkeep, the group services |
| `cnet.h`, `cnet.c` | Cluster message framing, the connection hello, peer lists |
| `replstore.c` | The replicated store backend (`store_ops`) on top of a group |
| `admin.h`, `admin.c` | Client side of the admin commands (`openfsd cluster`, the drill driver) |

A group can also be the **core** of a network of edges: each member runs with
`--role core` (control plane only) or as an all-in-one, and the group's leader
serves the edges ([deployment](deployment.md)). The other members answer
edges with the leader's address. Edges re-register with a new leader, which
rebuilds its session registry from them, and the data plane between edges
keeps flowing meanwhile.

The implementation is our own and follows the Raft paper and Ongaro's thesis
("Consensus: Bridging Theory and Practice", 2014), referred to below as
"thesis §x". We did not vendor a library. The maintained C implementation
(canonical/raft) is LGPL, and the permissively licensed ones are unmaintained.
A small in-tree core lets the simulation suite below exercise every line we
ship.

## Operating a group

A group is three or more members that each run openfsd with the same
`--cluster-id` and `--peers` list. Every full member serves clients and keeps
a complete copy of the store; the group stays writable while a majority of
the voters can reach each other.

| Role | Votes | Store copy | Serves clients | Size |
|---|---|---|---|---|
| `voter` | yes | yes | yes (FSD, web, API) | a full server |
| `witness` | yes | no | no | 1 vCPU, 512 MB: it only stores the log's metadata and votes |
| `spare` | no (a Raft learner) | yes | yes | a full server; takes a dead voter's vote after `--cluster-spare-after` (5 min) |

Typical shapes: three voters (any one may fail), or two voters and a witness
(either voter may fail; the witness keeps the tie broken), optionally with a
spare that replaces a voter that stays dead.

### Flags

| Flag | Default | |
|---|---|---|
| `--cluster-id ID` | | the group's name (up to 64 bytes); members of other groups are refused |
| `--node-id N` | | this member's id; ids are never reused (a member that lost its disk rejoins under a new id) |
| `--peers LIST` | | `id@ip:port#key[/voter\|/witness\|/spare]`, comma-separated, this node included; numeric addresses, IPv6 in brackets |
| `--cluster-listen ADDR` | own `--peers` entry | the UDP address the cluster transport binds |
| `--cluster-dir DIR` | `cluster` | `raft.log`, `raft.snap`, `store.db` (rebuilt at every start), `node.key`, and the v2 key `openfsd-v2.key` unless `--v2-key` names one |
| `--cluster-key PATH` | `DIR/node.key` | this member's X25519 key, created on first use |
| `--cluster-bootstrap` | | found the group (first start of each founder; ignored once the log exists) |
| `--cluster-spare-after D` | `5m` | `90s`, `10m`, `off` |
| `--cluster-heartbeat-ms`, `--cluster-election-ms` | 250, 1000 | Raft timing: heartbeats every 250 ms, election timeouts random in 1-2 s |

All have `OPENFSD_CLUSTER_*` environment equivalents (`OPENFSD_CLUSTER_ID`,
`_NODE_ID`, `_PEERS`, `_LISTEN`, `_DIR`, `_KEY`, `_SPARE_AFTER`). In cluster
mode `--db` is not used.

The member's v2 key (its join link) defaults to `DIR/openfsd-v2.key`. Members started before that
default kept it in the working directory: if `openfsd-v2.key` is there and not in `DIR`, the member
goes on using it and logs where it is; move it into `DIR` (or pass `--v2-key`) when convenient. A
member never gets a new key by this.

Members talk over the v2 transport (`docs/protocol-v2-transport.md`): one
UDP port per member, Noise IK with every member's static key pinned by
`--peers`, reliable ordered messages. A connection is accepted only from a key
the directory lists for the node id it claims. The admin commands use the
same port and are accepted from any member's key.

### Founding a group

1. On each host, create the key and note the public key:

   ```
   openfsd cluster key --cluster-dir /var/lib/openfsd/cluster
   ```

2. Write the peer list once, for example
   `1@10.0.0.1:7100#<key1>,2@10.0.0.2:7100#<key2>,3@10.0.0.3:7100#<key3>/witness`.
3. Start every founder with the same `--cluster-id` and `--peers` and
   `--cluster-bootstrap`. The founders agree on the configuration (the
   listed voters and witnesses, spares as learners), elect a leader, record
   the peer list as the member directory, and the leader creates the
   token-signing key and the first administrator (its password is logged
   once, on the node that created it).
4. Later starts need no `--cluster-bootstrap` (it is harmless: a node with a
   log ignores it).

A member waits at startup until its copy has every committed write
(a linearizable barrier) before it opens its FSD and web ports.

### Founding a group from an existing database

A single server's data (SQLite, or PostgreSQL/YugabyteDB with a `PG=1`
build), or a backup of it or of a group member, becomes a new group's first
state with `openfsd cluster seed`. Run it once, on the first member, before
that member's first start:

```
openfsd cluster seed /var/lib/openfsd/openfsd.db \
    --cluster-id net --node-id 1 --peers "$PEERS" --cluster-dir /var/lib/openfsd/cluster
```

1. Create every member's key and write `--peers` as for any group (above).
2. Stop the single server: writes it takes after the seed are not copied.
3. Run `openfsd cluster seed SOURCE` on member 1's host with its flags. It
   copies every table of `store_tables[]` (accounts with their CIDs and
   password hashes, settings and the JWT secret, web sessions, API tokens,
   flight plans, sectors, bookings, bans, blocks, the audit log) into
   `cluster/store.db`, reads both sides back and compares every row, and
   writes the result as the group's first snapshot (`raft.snap`), with
   member 1 as its only voter and every `--peers` entry in the member
   directory. It prints the row counts.
4. Start member 1 (`--cluster-bootstrap` is harmless: the node has a log).
   It elects itself, creates the token-signing key, and adds the other
   members of the directory one at a time: as a learner, then the snapshot,
   then a promotion.
5. Start the other members with empty directories and **without**
   `--cluster-bootstrap`. They wait until member 1 adds them, then catch up
   from the snapshot. `openfsd cluster status` shows every member a `voter`
   with `match` equal to `commit` when it is done.

The source is only read. A SQLite source is copied with the online backup
API first (so it may be a running server's file, though its later writes are
lost) and an older schema is migrated on that copy; a newer schema than the
binary's, a database of an earlier release (convert it with
`openfsd migrate`) and a file without openfsd data are refused. A PostgreSQL
source with an older schema is migrated in place, as starting this
release's server on it would.

The seed refuses to run when:

- the member's `--cluster-dir` already holds a Raft log: a group is seeded
  once. There is no way to load data into an existing group;
- member 1 is running (it would race the seed);
- another member of `--peers` answers with a log of its own: a group with
  this `--cluster-id` exists already. Seed a new group under a new id;
- member 1 is not a voter in `--peers`;
- the database does not fit in a snapshot (256 MiB serialized).

The snapshot is in term 2, so a member that was wrongly started with
`--cluster-bootstrap` (whose first entry is in term 1) can never match the
seeded log: it is refused rather than mixed in. Do not do it anyway: a
majority of such members would found a second, empty group.

Measured on an 8-vCPU VM, a single server with 50,000 accounts,
5,000 flight plans and 5,000 audit rows (a 7.3 MB database): the seed took
2.4-2.8 s in 5 runs, about 1 s of it waiting for the other members to answer
(they are not running yet), at 26-28 MB peak memory; the three members were
voters and caught up 3.3-3.8 s after member 1 started. With 500,000 accounts
(a 73 MB database) the seed took 17 s at 154 MB peak memory, and a second
member received the snapshot and was promoted 3 s after it was added.
Peak memory is about twice the database size (its serialized image and the
snapshot file's buffer), the same as any snapshot of that group.

The same command founds a new group after the loss of a majority: see the
[runbook](runbook.md#restore-from-a-backup).

### Adding, removing, replacing

```
openfsd cluster seed     SOURCE --node-id 1  # found a group from a database (above)
openfsd cluster status   [--node N]          # the group as N sees it (JSON)
openfsd cluster add      4@10.0.0.4:7100#<key4>/voter
openfsd cluster remove   2
openfsd cluster transfer 3                   # hand leadership to 3
openfsd cluster rotate-key                   # new token-signing key
```

Every command takes `--cluster-id`, `--peers` and `--cluster-key` (or
`--cluster-dir`) like the server and runs on any member's host; it finds a
member that answers and follows "not leader" answers to the leader.

- **Add:** start the new node first (with the group's `--peers` plus its
  own entry, no `--cluster-bootstrap`); it waits. `cluster add` records it in
  the directory; the leader adds it as a learner, sends it a snapshot and the
  log, and promotes it to voter (or witness) once it has caught up. A spare
  stays a learner.
- **Remove:** `cluster remove ID` takes it out of the directory; the leader
  demotes and removes it one step at a time, and hands leadership away first
  if it is the one leaving. Removing voters below a majority of what is left
  is refused by Raft's single-server rule, so remove one at a time. "ok" means
  that the directory has changed; stop the removed member only when a member
  that stays leads and takes writes (`/readyz`: `cluster.leader`,
  `cluster.writable`). Of two members, the one that stays needs the vote of the
  one that leaves: the two stay connected until the Raft configuration has let
  it go.
- **Rotate the key:** every member and every edge of the group's core accepts
  the new key at once and signs with it a minute later, so nobody meets a
  token it cannot check. The 3 newest keys count: a third rotation within
  minutes ends sessions that move, and throws out a key that has leaked.
- **Disk loss:** a member whose directory is gone must not rejoin under its
  old id (it could vote twice in a term). Remove the old id, give the host a
  new id and add it as above.
- **Spares:** a spare is a learner kept up to date. When a voter or witness
  has been silent for `--cluster-spare-after`, the leader gives its vote to a
  caught-up live spare in one directory change: the spare becomes a voter, a
  dead voter becomes a spare (it catches up as a learner when it returns), a
  dead witness leaves.

### Failure behaviour

- **One member fails** (three voters, or two voters and a witness): a new
  leader is elected within one to two election timeouts if the leader was
  lost; writes in flight are retried by the member that made them and applied
  once. Clients of the failed member reconnect to another one.
- **Majority lost: read-only.** Members that cannot reach a majority keep
  serving what they hold: live traffic, lists, the web pages. They refuse
  everything that needs the group's authority: new FSD logins ("Logins are
  paused (server cluster read-only); try again shortly"), API logins and
  writes (`503` with the reason), sector claims, settings changes. `/readyz` is
  not ready with the reason `cluster: no leader known (read-only)`, and its
  `cluster` object shows `"writable": false`. When the majority returns, a
  leader is elected and writes resume; nothing needs restarting. If it never
  returns, seed a new group from a survivor's latest backup
  ([runbook](runbook.md#restore-from-a-backup)).
- **A paused or partitioned leader** loses its lease after one election
  timeout and stops granting authority (Check Quorum), so the other side can
  elect a new leader without two members acting as leader in one term.
- **Storage failure** on a member (a failed write or fsync of its log) stops
  that member from taking part until it is restarted.

`/readyz` carries the group's state on every member:

```json
{"ready":true,"status":"ready",...,"cluster":{"node":1,"role":"voter","leader":2,"term":7,"writable":true},"reasons":[]}
```

and `/metrics` adds `openfsd_cluster_*`: term, leader, `is_leader`,
`writable`, seconds without a leader, elections won, leader and term changes,
commit and applied index and the apply lag, snapshots saved, restored and
chunks sent, writes committed, failed and retried, forwarded writes served,
linearizable reads, and on the leader `openfsd_cluster_replication_lag{node}`
(entries behind) and `openfsd_cluster_member_last_ack_seconds{node}`.

### Group services (`group.h`)

What the servers build on, callable from any thread (the blocking ones from
worker threads only):

| Call | |
|---|---|
| `group_store` | the replicated store (`store.h`): writes through the log, authority reads linearizable, display reads local |
| `group_leader`, `group_lease_term` | the leader and term; the fencing term while this node leads with a valid lease (0 otherwise) |
| `group_sector_claim/hold/release/get` | sector ownership: at most one owner, the sector's `term` is its fencing token and rises on every change of owner; `hold` keeps it for a grace period after its owner disconnected |
| `group_token_keys`, `group_token_key_rotate` | the token-signing keys (resume tokens, peering tickets), the one that signs first (a new one signs a minute after it was made): identical on every member, so tokens survive leader changes |
| `group_member_add/remove`, `group_transfer` | membership |
| `group_ready`, `group_metrics`, `group_status_get` | health |
| `group_propose`, `group_barrier` | a raw operation record; a linearizable read barrier |

### Failure drills

`tests/cluster/drill.sh` runs each failure against real processes: it founds a
fresh group, writes continuously through it with `build/cluster-driver` (one
write at a time, retried at the next member after 500 ms without an answer),
injects the failure, heals it, and verifies that every acknowledged write is
present exactly once on every member and that all members' copies have the
same table digests. The longest gap between two acknowledged writes is the
outage a client saw, including the driver's 500 ms detection time.

Measured on two 16- and 8-vCPU VMs on one host (0.4 ms between them), default
timing (heartbeat 250 ms, election timeout 1-2 s), 25-30 s of back-to-back
writes per run (about 2,500-4,000 acknowledged writes a second from one
writer), December 2026:

| Scenario | What happens | Longest write gap | Verified |
|---|---|---|---|
| `kill-leader` | `kill -9` the leader, restart it 10 s later | 1.50 s, 1.54 s; 1.49 s with the leader on the other VM | no acknowledged write lost, copies identical |
| `kill-follower` | `kill -9` a follower, restart it 10 s later | 0.50 s (the driver's detection time: no outage) | same |
| `pause-leader` | `SIGSTOP` the leader for 10 s, then `SIGCONT` | 1.70 s | same; the resumed leader steps down |
| `partition-leader` | nftables drops the leader's cluster traffic for 10 s | 1.20 s; 1.71 s with the leader cut off on the other VM | same; the isolated node reports read-only |
| `disk-loss` | `kill -9` a follower, wipe its directory, `remove` it, `add` it under a new id | 0.50 s | the new member caught up from a snapshot, copies identical |
| `spare` | 3 voters + spare, `--cluster-spare-after 10s`: `kill -9` a voter | 0.50 s | spare promoted 11.1 s after the kill, the dead voter demoted at 11.5 s; a second voter then killed, the group kept writing |
| `witness` | 2 voters + witness: `kill -9` the leader, later the witness too | 1.71 s for the leader; read-only while both were down | the survivor refused writes and linearizable reads, served local reads, `/readyz` not ready; writing again 1.6 s after the restart |
| `readonly` | 3 voters: `kill -9` two | read-only until they return | API login `503` with the reason, probe as above; writing again within 2 s of the restart |
| `seed` | a single server with 50,000 accounts, settings, sessions, tokens, flight plans, bookings, bans, blocks and audit rows; `cluster seed` from its file; 3 members; `kill -9` the leader | 1.3-2.2 s in 5 runs after the fix below (3.1-3.9 s in 4 runs before it) | every table on every member equal to the source; node 1 serves the old join link; API logins on every member; data intact on the new leader; a member's backup runs as a single server and, through `openfsd migrate`, in PostgreSQL; a group seeded from that PostgreSQL database |

The `seed` drill found that members which joined as learners kept a
learner's election timeout (three times a voter's) after their promotion,
until their next election: the first failover of a group that grew by
`cluster add` (or by seeding) took 3-4 s. The timeout now follows the
member's current kind.

Failover (a client's write stalled by the loss of the leader) is 1.2-1.7 s
against a target of 5 s: one election timeout to notice, a PreVote and vote
round, and up to 0.5 s of the driver's own detection. The deterministic
simulation adds sweeps across thousands of seeds: 30,000 seeds of the
key-value model and 9,000 of the replicated SQLite state machine (`-S`) at
4,000 steps each passed with no failures.

Rerun them with:

```
make openfsd build/cluster-driver
tests/cluster/drill.sh all                 # sudo for nftables (partition-leader)
REMOTE=user@other IP=<this host> REMOTE_IP=<other host> REMOTE_DIR=<checkout> \
  tests/cluster/drill.sh partition-leader  # node 3 on another machine
```

## The core (`raft.h`)

The core does no I/O. It reads no clocks, starts no threads and keeps no
global state. The caller supplies:

- received messages (`raft_step`);
- the time (`raft_tick`), in milliseconds of a monotonic clock the caller owns;
- client requests: `raft_propose`, `raft_propose_conf`, `raft_read`,
  `raft_transfer` and `raft_compact`;
- a PRNG seed (`raft_options.seed`), the only source of randomness, used for
  election timeouts.

A run is therefore a pure function of its inputs.

Call `raft_tick` with the current time before the other inputs: lease
decisions use the time of the last tick.

Output is pulled in batches, called "readies":

```
while (raft_has_ready(r)) {
    raft_ready rd;
    raft_ready_get(r, &rd);
    1. stage rd.chunk; if rd.snap_install, persist the staged snapshot
       and restore the state machine from it
    2. append rd.entries (the store drops entries >= entries[0].index first),
       write rd.hs if rd.hs_changed, fsync
    3. send rd.msgs
    4. apply rd.committed in order; serve rd.reads once applied >= their index
    5. raft_advance(r, &rd)
}
```

- `raft_advance` acknowledges steps 2 and 4: it is the "persisted up to" and
  "applied up to" signal.
- Messages may only go out after the fsync, because votes and append acks
  promise durable state.
- Between `raft_ready_get` and `raft_advance`, only read-only queries may be
  called. Inputs return `RAFT_EBUSY`.
- Pointers in a ready stay valid until `raft_advance`.

`raft_node` implements this loop. Use the core directly only for a different
storage design.

### Elections

- **Timeouts.** A follower that hears no leader for its election timeout
  starts a campaign. The timeout is drawn from [E, 2E), where E is
  `election_ms` (default 1000).
- **PreVote (thesis §9.6).** A campaign starts with a pre-vote round that does
  not change anyone's term. Only if a majority would grant the vote does the
  node increment its term and ask for real votes. A node rejoining after a
  partition therefore cannot force a healthy leader to step down.
- **Leader stickiness (thesis §4.2.3).** A node that heard from a leader
  within the last E ignores (pre)vote requests for a higher term. A leader
  always ignores them. Requests carrying the TRANSFER flag are the exception.
  The node counts its own start-up as leader contact. This rule is also what
  makes leases safe (see below).
- **CheckQuorum.** A leader that has not heard from a majority of voters
  within E steps down.
- **Up-to-date check.** A vote is granted only to a candidate whose log is at
  least as up to date (last term, then last index), and at most once per
  term. The vote is persisted before the response leaves.
- **Who campaigns:**
  - Full voters, with the base timeout.
  - Witnesses, with a base of 2E, so full voters usually win first.
  - Learners and servers outside their own latest configuration, with a base
    of 3E, as a last resort (thesis §4.2.2). Such a server can hold the only
    up-to-date log, for example after the leader that fed it died while a
    voter's uncommitted configuration counted it as a voter.
- **Last-resort leaders.** A learner or non-member leader counts only the
  voters of its configuration and takes no writes. It hands leadership to a
  full voter as soon as one is caught up (see "Leaders that cannot take
  writes"). A removed leader steps down once the configuration that removed
  it commits.

### Replication

The leader tracks each peer in one of three states:

- **PROBE**: one append at a time, until the follower's position is known.
- **REPLICATE**: pipelined appends, up to `max_inflight` messages (at most
  256), each with at most `max_msg_bytes` of entries.
- **SNAPSHOT**: the follower is behind the leader's log start and is receiving
  a snapshot.

A follower that rejects an append returns a conflict hint: the term of its
entry at the probed index, and the first index of that term in its log, or
its last index + 1 if its log is too short. The leader skips the whole
conflicting term in one round trip.

Commit rule: the leader commits index N when a majority of voters hold N and
the entry at N is from the current term. This is the Figure 8 rule; earlier
entries commit with it. The leader counts itself only up to `stable`, the
index it has durably written. Every new leader appends an empty NOOP entry so
that its term can commit.

A follower never overwrites a committed entry. An append that would do so is
ignored.

### Reads

`raft_read(r, ctx, lease_ok)` asks for a linearizable read. A read state
`{ctx, index}` comes out in a later ready, and the caller serves the read once
its state machine has applied `index`.

- **ReadIndex (thesis §6.4).** The leader records its commit index, sends a
  heartbeat round, and answers once a majority has acknowledged that round.
  It first waits for an entry of its own term to commit.
- **Lease read.** With `lease_ok`, a leader holding a valid lease answers
  immediately.
- **Followers.** A follower forwards the request to the leader (READ_INDEX)
  and serves the read locally once it has applied the returned index.

Read ids must be unique for the life of a process and across restarts: a late
answer to an earlier process's read must not match a new one. `raft_node`
starts its counter at a random value.

### Leases and the fencing term

A leader holds a lease while all of the following hold:

1. it is leader;
2. it has committed an entry in its term;
3. it is not transferring leadership and has not forfeited the lease in this
   term;
4. the current time is before *start* + *L*, where:
   - *start* is the leader's clock reading at which it sent the newest message
     that a majority of voters, itself included, has since acknowledged;
   - *L* = E × (100 − d) / (100 + d), and d is `drift_pct` (default 5): the
     largest amount, in percent, by which any node's clock rate may differ
     from real time.

Why this is safe: every voter that acknowledged that message heard from the
leader after *start*. By the stickiness rule it refuses votes for at least E
of its own clock, which is at least E/(1 + d) real time. The leader's lease
lasts at most L of its own clock, which is at most L/(1 − d) = E/(1 + d) real
time. A majority therefore refuses to elect anyone else until the lease has
ended. The only exception is a transfer, and starting a transfer forfeits the
lease first.

The bound assumes clock *rates* stay within d. Clock *values* may differ
freely. Use a monotonic clock, never wall time.

`raft_lease_term(r, now)` returns the current term while the lease is valid,
and 0 otherwise. This is the **fencing term**:

- Anything granted under a lease (a lease read, a sector claim) carries it.
- A node that gets 0 must not act as the owner.
- Downstream checks compare fencing terms: a higher term supersedes a lower
  one.
- The simulation checks that no two nodes ever hold a valid lease at the same
  real time.

`raft_lease_until` gives the leader-clock time at which the lease ends.

### Membership

Configurations change one server at a time (thesis §4.1), not by joint
consensus. Any two majorities of consecutive single-server configurations
overlap, which keeps changes simple, and the operations we need (adding a
spare, promoting it, removing a dead node) are all single-server changes. A
configuration takes effect as soon as it is appended, not when it commits.

| Operation | Effect | Preconditions |
|---|---|---|
| `RAFT_CONF_ADD_LEARNER` | new member that receives the log but has no vote | not already a member; at most 16 members |
| `RAFT_CONF_PROMOTE` | learner → voter | its match index ≥ the leader's commit index (`RAFT_ENOTREADY` until then) |
| `RAFT_CONF_PROMOTE_WITNESS` | learner → witness | same |
| `RAFT_CONF_DEMOTE` | voter or witness → learner | — |
| `RAFT_CONF_REMOVE` | member → gone | — |

Every change also requires:

- the leader is a full voter;
- an entry of the leader's current term has committed (the fix from Ongaro's
  raft-dev post of 2015 for single-server changes across leader changes);
- no earlier configuration entry is still uncommitted;
- the result has at least one full voter, and no more witnesses than full
  voters.

A spare joins as a learner, catches up (by snapshot if needed), and is then
promoted. A node whose disk was lost must rejoin under a **new id** as a
learner, and its old id is removed. Its durable promises (votes, acked
entries) were lost with the disk, so reusing the id would be unsafe.

### Witnesses

A witness is a voter that runs no state machine. It:

- votes;
- stores log entries, so it can decide whether a candidate is up to date;
- counts toward commit;
- never serves clients and never sends snapshots;
- compacts its log only up to the **floor** the leader sends in every append
  and heartbeat: the lowest match index among full voters, capped at commit.
  Any full voter that falls behind can therefore still be caught up from a
  log. The witness's snapshot file holds metadata only.

A witness can still win an election, because it may be the only node with the
newest entries. It then behaves as described below.

### Leaders that cannot take writes

Some leaders cannot take writes or send snapshots: a witness, a learner or
non-member leader, or a node opened without a state machine
(`raft_options.stateless`, which `raft_node` sets when `sm` is NULL). Such a
leader:

- replicates its log;
- picks the full voter with the highest match index;
- transfers leadership to it as soon as that voter is caught up.

It does not wait for its own term to commit, because that could need a
snapshot only a full voter can send. If it has no state to send and every
live full voter needs a snapshot (their logs end before its first entry), it
sends TIMEOUT_NOW to a live learner that holds its whole log instead: the
learner wins with the voters' votes, sends the snapshot, and hands leadership
on to the voter.

### Leadership transfer

`raft_transfer(r, to)` (thesis §3.10):

1. The leader stops taking writes and forfeits its lease for the term.
2. It brings the target up to date, then sends TIMEOUT_NOW.
3. The target campaigns at once with the TRANSFER flag, which overrides
   stickiness.

If the target has not caught up within E, the transfer is abandoned. If
TIMEOUT_NOW was already sent and nothing happened within E, the old leader
steps down instead of keeping leadership without a lease.

### Snapshots and compaction

`raft_node` saves a state machine snapshot every `snapshot_every` applied
entries (default 1024). It persists the snapshot, then calls `raft_compact`,
which drops the log up to that index.

For a follower behind the leader's first index, the leader sends
InstallSnapshot in chunks:

- The core emits chunk requests that carry the offset, and the node fills in
  up to `chunk_bytes` (default 256 KiB) of snapshot bytes, the total size and
  the LAST flag.
- The follower accepts chunks strictly in order. It stages each chunk through
  the ready, and on the last one installs the snapshot and restores its state
  machine.
- It acknowledges each chunk with the next offset it wants; the leader
  resends a stale chunk after E/2.
- If the follower's log contains the snapshot's last entry with the same term,
  it keeps the entries after it. Otherwise it discards its log.

## Wire format

Every message is a little-endian byte string with a version byte. Decoding
checks every bound, rejects trailing bytes, and returns pointers into the
input. The receiver must keep the input buffer alive while it uses the
message.

Header (92 bytes, then the body):

| Offset | Size | Field | Use |
|---|---|---|---|
| 0 | 1 | version | 1 |
| 1 | 1 | type | 1 APPEND, 2 APPEND_RESP, 3 VOTE, 4 VOTE_RESP, 5 PREVOTE, 6 PREVOTE_RESP, 7 HEARTBEAT, 8 HEARTBEAT_RESP, 9 SNAPSHOT, 10 SNAPSHOT_RESP, 11 TIMEOUT_NOW, 12 READ_INDEX, 13 READ_INDEX_RESP |
| 2 | 1 | flags | 0x01 REJECT, 0x02 TRANSFER, 0x04 LAST, 0x08 DONE, 0x10 LEASE |
| 3 | 1 | zero | must be 0 |
| 4 | 8 | from | sender id (non-zero) |
| 12 | 8 | to | receiver id |
| 20 | 8 | term | sender's term (pre-vote: the term it would campaign in) |
| 28 | 8 | index | append: previous index; vote: last index; responses: matched or rejected index; read response: read index |
| 36 | 8 | log_term | append: previous term; vote: last term |
| 44 | 8 | commit | leader commit index |
| 52 | 8 | hint_index | append reject: first index of the conflicting term |
| 60 | 8 | hint_term | append reject: conflicting term (0: log too short) |
| 68 | 8 | ctx | heartbeat round; read request id |
| 76 | 8 | ts | leader clock at send; echoed in responses (lease) |
| 84 | 8 | floor | witness compaction floor |
| 92 | — | body | by type, below |

Bodies:

- **APPEND**: u32 count (≤ 4096), then per entry: u64 term, u8 type (0
  NORMAL, 1 CONF, 2 NOOP), u32 length (≤ 4 MiB), data. Entry *i* has index
  `index + 1 + i`. Decoding rejects entry terms above the message term, terms
  that go down, and terms below `log_term`.
- **SNAPSHOT**: u64 snapshot index, u64 snapshot term, configuration, u64
  offset, u64 total, u32 chunk length (≤ 1 MiB), chunk. With LAST,
  offset + length must equal total.
- **SNAPSHOT_RESP**: u64 snapshot index, u64 snapshot term, u64 next offset
  wanted. DONE means installed or not needed.
- **All other types**: no body.

Configuration: u8 count (≤ 16), then per member u64 id (non-zero, unique) and
u8 kind (0 learner, 1 voter, 2 witness). Standalone, as in a CONF entry's data
or a snapshot record, it is preceded by a version byte.

A whole message is at most 16 MiB. The transport frames messages; this layer
does not.

`make fuzz` includes a `raft` target. It checks that decoding never reads
outside its input and that anything that decodes re-encodes to the same
bytes.

## Persistence format

Each node keeps two files, named from a path prefix:

- `<prefix>.log`: the log and hard state;
- `<prefix>.snap`: the latest snapshot.

All file access goes through a small interface (`rfs_ops`) with two
backends:

- `rfs_stdio`, for real files, using `file_sync` (fsync, `_commit` on Windows)
  and `file_replace` (rename, then fsync of the directory; `MoveFileEx` with
  write-through on Windows) from `src/core/thread.c`;
- an in-memory filesystem that can lose unsynced writes and tear them, used by
  the tests and the simulation.

### Log file

The header is `ORAFTLOG` followed by u32 version 1. Records follow:

| Size | Field |
|---|---|
| 4 | payload length |
| 4 | CRC-32C over the length bytes, the type byte and the payload |
| 1 | type |
| n | payload |

Record types:

| Type | Payload |
|---|---|
| 1 hard state | u64 term, u64 vote, u64 commit (the last record wins) |
| 2 entry | u64 index, u64 term, u8 entry type, data. An entry at or below the last stored index truncates the log there first. |
| 3 snapshot marker | u64 index, u64 term, configuration. The log continues from index + 1. |

Each ready appends records and then calls fsync once.

**Recovery** reads records up to the first one that is short or fails its CRC
and discards everything after it. Only unsynced writes can be torn, and those
were never acknowledged. A whole, checksummed record that makes no sense (a
gap, an unknown type) is reported as `RAFT_ECORRUPT`; it is never silently
skipped.

If a torn tail kept entries but lost a later hard-state record, the stored
term can be older than the last entry's term. The core then raises its term
to that entry's term, with no vote. This is safe: it never votes twice in a
term it already voted in, because the vote record it lost had not been synced
and therefore was never sent.

### Snapshot file

`ORAFTSNP`, u32 version, u64 index, u64 term, u32 configuration length,
configuration, u64 data length, data, then a u32 CRC-32C of everything before
it.

### Saving a snapshot

1. Write the snapshot to a temporary file, sync it, and rename it over the
   old one.
2. Rewrite the log the same way: header, snapshot marker, hard state, and any
   entries kept after the snapshot index.

If the node crashes between the two steps, recovery sees a snapshot file
newer than the log's marker. It applies the same keep-or-discard rule as
InstallSnapshot and rewrites the log.

## Node layer and the replicated state machine

`raft_node` owns one core, one store and one state machine. It has no thread
and no socket of its own. Every input takes the current time:

- `raft_node_tick`
- `raft_node_receive`
- `raft_node_propose`
- `raft_node_read`
- `raft_node_conf`
- `raft_node_transfer`

Output goes through callbacks: `send` (encoded bytes for a peer),
`proposal_done` and `read_done`.

The state machine interface (`raft_sm`) is what the replicated SQLite state
machine (`rsm.c`) implements:

- `apply(ctx, entry, result)`: called for every committed entry, in log
  order, with its index. NORMAL entries carry opaque bytes. It may write a
  result for the proposer.
- `save(ctx, out)`: serialize the whole state as of the last applied entry
  (for SQLite, the serialized database).
- `restore(ctx, bytes, n)`: replace the whole state.

A node opened with `sm == NULL` is a witness host.

Proposal outcomes:

| Status | Meaning |
|---|---|
| `RAFT_OK` | committed and applied; the result is passed along |
| `RAFT_ELOST` | a different entry committed at that index; it never will |
| `RAFT_EUNKNOWN` | no outcome within `request_ms` (default 10E), or a snapshot covered the index; the caller must not assume either way |


## The replicated store's state machine (`rsm.c`)

Each NORMAL entry is an operation record: a version byte, an operation code,
the proposer's id and sequence number, then the operation's arguments with
every value already computed (times, ids from the front end, random tokens).
`apply` runs it against the member's own SQLite copy inside one transaction
and writes the result (a return code, then any rows or ids) for the proposer.
Results of each proposer's recent records (128 per proposer, 64 proposers)
are remembered, so a record proposed again after a leader change returns the
first result instead of applying twice. The same records carry the member
directory (`MEMBER_SET`, `MEMBER_DEL`, `MEMBER_REPLACE`) and the token-signing
keys (`KEY_ADD`, at most three kept).

A snapshot is the applied index, a running hash of everything applied, the
directory, the keys, the retry memory and the serialized database. Restoring
checks the image (`quick_check`) in memory before it replaces the copy.

## Simulation suite (`tests/sim/`)

The simulation runs whole clusters of `raft_node`s with the KV state machine
in one process (or, with `-S`, the replicated SQLite state machine on
temporary files). A simulated network, simulated clocks and an in-memory disk
are all driven by one seed. Events sit in a heap ordered by (time, sequence),
so a seed replays exactly on any machine and with any compiler. The code
therefore draws at most one random number per statement, because C leaves
argument evaluation order unspecified.

### Clusters

Each seed picks one of:

- 3 voters;
- 5 voters;
- 2 voters and a witness;

optionally with a founding learner. Clients (2 to 8) issue puts,
compare-and-sets, lease reads, ReadIndex reads and gets against random nodes.
Every value written is unique.

### Faults

- **Network:** drop, duplicate (including replay of an old copy much later),
  delay and reorder, latency spikes.
- **Partitions:** isolate one node, split into two sides, asymmetric (one
  direction only), and cutting the leader off in various ways.
- **Crashes:** a random node, two nodes, the leader; crash points before
  fsync, after fsync and after send; torn writes (a random prefix of unsynced
  bytes survives, possibly with one corrupted byte); bursts of very high
  crash rates; restart from what the disk holds.
- **Disk loss:** the node's files are wiped and it rejoins under a new id as a
  learner. The operator removes the old id.
- **Clocks:** per-node rates within ±`drift_pct`, changing over time.
- **Membership and transfers mid-chaos:** add spares, promote, demote, remove
  learners and voters, transfer leadership.

### Invariants, checked continuously

- **Election safety:** at most one leader per term.
- **Log matching:** entries with the same index and term are identical, and
  so are all entries before them. Checked across all live nodes.
- **Leader completeness and state machine safety:** an oracle records, for
  each committed index, its term, a hash of its data and the KV state after
  it. Every node that applies that index must match, and no leader may lack a
  committed entry.
- **No acknowledged write lost:** a write reported `RAFT_OK` that later reads
  do not reflect fails the linearizability check below. Every history ends
  with reads taken after healing, and the oracle forbids any committed index
  from changing.
- **Leases:** at most one node holds a valid lease at any real time, which
  means at most one lease holder per fencing term.
- **Linearizability:** after the run, each key's history (with unknown
  outcomes as possibly-applied) is checked with a Wing–Gong search plus Lowe's
  memoization (`lincheck.c`). A final read of every key closes the history.

With `-S` (store mode), keys are config rows and sectors of the real SQLite
state machine, audit writes are re-proposed after random delays to exercise
the retry memory, and the run also checks that at most one session owns a
sector in any term, that every acknowledged audit write is applied exactly
once, and that every member's copy has identical table digests at the end.

### Liveness

After the chaos phase, every partition heals, crashed nodes restart and the
network becomes reliable. Then:

- a leader with a valid lease must appear within 5 s;
- client operations must complete again, with no client left waiting;
- every node must catch up to the leader's commit index and reach the same
  final state.

### Running it

| Command | What it runs |
|---|---|
| `make test` | 300 seeds × 4000 steps, plus 40 store-mode seeds × 3000 steps, as part of the unit tests |
| `make sim SIM_SEEDS=N SIM_STEPS=M [SIM_START=S] [SIM_STORE=1]` | a long sweep (`SIM_STORE=1`: the replicated SQLite state machine) |
| `build/sim -s SEED -n 1 -t STEPS -v` | replay one seed with an event trace; `-vv` traces every message; `-k` keeps going after a failure |

A failure prints its seed and the reason; replaying the seed reproduces it
exactly. Long sweeps belong on a build or bench machine, not a workstation.
