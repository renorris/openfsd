# Clustering: the Raft core

openfsd's cluster mode keeps its shared state (accounts, settings, sector
claims) in a replicated log. This page describes the consensus layer in
`src/cluster/`: what it guarantees, how it is used, its wire and disk formats,
and the simulation suite that tests it. Nothing in the FSD server uses it yet;
the transport and the replicated SQLite backend build on it.

| File | What it is |
|---|---|
| `raft.h`, `raft.c` | The Raft state machine: pure and deterministic |
| `raft_wire.c` | Message and configuration encoding |
| `raft_store.h`, `raft_store.c` | Durable log, hard state and snapshot files; an in-memory filesystem for tests |
| `raft_node.h`, `raft_node.c` | A node: the core driven against storage and a replicated state machine |
| `kv.h`, `kv.c` | A small key-value state machine used by the tests and the simulation |

The implementation is our own and follows the Raft paper and Ongaro's thesis
("Consensus: Bridging Theory and Practice", 2014), referred to below as
"thesis §x". We did not vendor a library. The maintained C implementation
(canonical/raft) is LGPL, and the permissively licensed ones are unmaintained.
A small in-tree core lets the simulation suite below exercise every line we
ship.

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
snapshot only a full voter can send.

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

The state machine interface (`raft_sm`) is what the replicated SQLite backend
will implement:

- `apply(ctx, entry, result)`: called for every committed entry, in log
  order, with its index. NORMAL entries carry opaque bytes. It may write a
  result for the proposer.
- `save(ctx, out)`: serialize the whole state as of the last applied entry.
  SQLite will use the online backup API.
- `restore(ctx, bytes, n)`: replace the whole state.

A node opened with `sm == NULL` is a witness host.

Proposal outcomes:

| Status | Meaning |
|---|---|
| `RAFT_OK` | committed and applied; the result is passed along |
| `RAFT_ELOST` | a different entry committed at that index; it never will |
| `RAFT_EUNKNOWN` | no outcome within `request_ms` (default 10E), or a snapshot covered the index; the caller must not assume either way |


## Simulation suite (`tests/sim/`)

The simulation runs whole clusters of `raft_node`s with the KV state machine
in one process. A simulated network, simulated clocks and an in-memory disk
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
| `make test` | 300 seeds × 4000 steps, as part of the unit tests |
| `make sim SIM_SEEDS=N SIM_STEPS=M [SIM_START=S]` | a long sweep |
| `build/sim -s SEED -n 1 -t STEPS -v` | replay one seed with an event trace; `-vv` traces every message; `-k` keeps going after a failure |

A failure prints its seed and the reason; replaying the seed reproduces it
exactly. Long sweeps belong on a build or bench machine, not a workstation.
