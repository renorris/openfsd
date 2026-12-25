# Peer to peer

Two pilots flying close together (a formation, a crowded pattern) need each other's position at
up to 30 Hz. With peer to peer (P2P), their clients send that state **directly to each other**
over an encrypted UDP link instead of through the server. Pilots get lower latency, and the
server sends less.

The server stays in charge:

- **It vets every pair.** Nobody can open a link to someone the server did not introduce.
- **It is never bypassed.** Every client keeps sending its own state to the server, and
  everyone else still gets it from the server.
- **It can end any link at any time**, and it spot-checks what peers say against what they told
  the server.

P2P is off by default on the server, because it has not had an external security review yet. An
operator can turn it on with `--p2p on`; then still nothing happens for a user until that user
chooses it.
It works the same at every deployment level, the all-in-one server included.

Wire formats: [protocol-v2.md](protocol-v2.md#0x52-p2p_prefs). Transport and crypto:
[protocol-v2-transport.md](protocol-v2-transport.md), [crypto.md](crypto.md).

## The user's choice

| Choice | `P2P_PREFS.mode` | Meaning |
|---|---|---|
| **Off** | 0 | Never. Everything goes through the server. This is the default. |
| **My group** | 1 | Only with people who entered the same **group code**. |
| **Nearby (vetted)** | 2 | With any vetted aircraft in close range that also allows it. |

- **The choice is per session, and the user can change it at any time.** The client sends
  `P2P_PREFS` again, and the server revokes every ticket the new choice no longer allows.
- **Nothing is sent until the user chooses.** A client set to Off, or one that never asked, sends
  nothing about P2P: no preferences, no device key, no addresses.
- **What choosing it sends.** To be reachable, a client that takes part asks 6 public STUN servers
  which address they see it at, and asks the home router to forward a port to it
  ([below](#finding-the-ways-in)). So a few operators of public servers see the user's IP address, as
  any website does. The request says nothing else. `OPENFSD_NO_PORTMAP=1` (in code
  `v2c_config.p2p_no_portmap`) leaves the router alone.
- **The user chooses in the [openfsd client](client.md)**, once for each network. Its map uses the
  choice, and it goes to every [adapter](adapters.md) started from there (`--p2p`, `--p2p-group`), so
  pilots in the client they already have get P2P too.
- **In code:** `v2c_config.p2p_mode` / `p2p_group`, or `v2c_p2p_set()` at any time; in the adapter
  library `oa_config.p2p` / `p2p_group`.

**My group** has no server-side group object. It is an explicit code (TOKEN, 1–32 bytes) that
the members agree on, for example the formation's callsign plus a word. A pair is allowed when:

| A \ B | Off | My group (code G) | Nearby |
|---|---|---|---|
| **Off** | no | no | no |
| **My group (code G)** | no | yes if B's code is also G | yes if B's code is also G |
| **Nearby** | no | yes if A's code is B's code | yes |

Each side's choice must allow the pair (`v2_p2p_pair_allowed`). A "my group" user is therefore
only ever paired with someone who entered the same code. A Nearby user who also sets a code is
paired with Nearby users and with members of that group.

**Privacy: a user who declines looks like everyone else.**

- **No peer learns anyone's choice.** The `HANDLE_BIND` P2P flag is reserved and never set.
- **A refused ticket request** gets `ERROR` 40 without saying which rule failed.
- **A revocation** tells the party who caused it why (`BLOCKED`, `SETTING`, `BANNED`). The other
  party hears only `ENDED` (reason 0).
- **No address leaves the server without mutual opt-in** (see below).

## Device keys

A session can take part only after it proves an **Ed25519 device key** that is registered to its
account. This is the same device key the client core already uses for password-less login
([`DEVICE_KEY_REGISTER`](protocol-v2.md#0x50-device_key_register), `LOGIN` auth 3):

- **After a password or token login**, a client that takes part registers its key. The proof is a
  signature over the transport handshake hash, so it is bound to this connection.
- **After a device-key login**, the login itself is the proof.
- **A resumed session** keeps the proof of the session it resumes.

The key ties P2P standing to an account. It is **not** used on the P2P link itself (see
tickets), so peers never see a long-lived identifier.

## Tickets

The **core** issues tickets. Before it issues one, it checks every rule, each time:

1. Both choices allow the pair (table above), and the server runs with `--p2p on`.
2. Both sessions are online and have proven a device key.
3. Both are in **close range**: under `--p2p-range-nm` (5 nm by default). A ticket survives up
   to 120% of the range before it is revoked, so pairs at the edge do not flap.
4. Both accounts are in **good standing**: not killed or banned, not suspended by the spot check
   (below), and not currently over the misbehaviour count (below).
5. Neither account has **blocked** the other. `USER_BLOCK` stores blocks per account, so they
   survive restarts (`user_blocks` table, [storage](storage.md)).
6. Both are under the **peer cap**: `--p2p-peers`, 8 by default, at most 16.

The core issues tickets on its own after each interest pass. It takes the nearest candidates
first, and at most 4 new tickets per session per pass. `PEER_TICKET_REQUEST` asks for one at once
(2 per second, bursts of 8).

A ticket is a [`PEER_TICKET`](protocol-v2.md#0x54-peer_ticket) message:

| Field | Value |
|---|---|
| `ticket_id` | random, never 0; kept when the ticket is renewed |
| `not_before`, `not_after` | Unix seconds. The ticket lives 5 minutes. It is renewed (same id, later `not_after`) while less than 60 s are left and every rule still holds. Verifiers accept 5 s of clock skew. |
| `session_a`, `key_a` | The lower session id and its **transport static key** (X25519), the key it proved in its own handshake with the server. Session a is the Noise initiator. |
| `session_b`, `key_b` | The other peer and its transport static key. |
| `allowed` | `STATE` only (bit 2). Any other value is invalid. |
| `sig` | Ed25519 over every byte before it. Nothing may follow it: a ticket with extension bytes is invalid. |

The transport keys are created fresh each time the client starts. A peer therefore learns no key
it could recognise again later.

**Signing.** The signing key is derived from the server's **token-signing keys**, the same keys
that sign resume tokens:

- Ed25519 seed = BLAKE2b(keyed with the token key, `"openfsd p2p ticket key v1"`).
- The newest key signs, from a minute after it was made, and every current key verifies.
- In a cluster these keys are replicated (`group_token_keys`), so a ticket verifies on any node.
  This matters when the core and the edges are separate processes.

**Verification** (`v2s_ticket_verify`) checks:

- the signature;
- `allowed` is STATE only;
- `session_a < session_b`, and the ticket id is not 0;
- the validity window, with the skew allowance;
- that the message ends at the signature.

The edge and the clients both verify. A client also checks that it is one of the two parties and
that its own key in the ticket is its real transport key.

**Revocation.** [`PEER_TICKET_REVOKE`](protocol-v2.md#0x55-peer_ticket_revoke) is pushed to both
peers, and they close the link at once:

| Cause | The party who caused it hears | The other hears |
|---|---|---|
| Range exit | `RANGE` | `RANGE` |
| Expired without renewal | `EXPIRED` | `EXPIRED` |
| A blocks B | A: `BLOCKED` | B: `ENDED` |
| A is killed or banned | A: `BANNED` | B: `ENDED` |
| A changes the setting | A: `SETTING` | B: `ENDED` |
| A logs off, or is suspended by the spot check | — | B: `ENDED` |

## Flow

```mermaid
sequenceDiagram
    participant A as Client A
    participant S as Server (core + edge)
    participant B as Client B
    A->>S: P2P_PREFS nearby, DEVICE_KEY_REGISTER (if needed), RENDEZVOUS (own addresses, ticket 0)
    B->>S: P2P_PREFS nearby, DEVICE_KEY_REGISTER (if needed), RENDEZVOUS (own addresses, ticket 0)
    Note over S: interest pass: A and B close, all rules hold
    S->>A: PEER_TICKET (signed)
    S->>B: PEER_TICKET (same bytes)
    S->>A: RENDEZVOUS (B's addresses)
    S->>B: RENDEZVOUS (A's addresses)
    A->>B: Noise IK handshake and punches to every address (at the same time)
    B->>A: Noise IK handshake and punches to every address
    A->>B: STATE (own aircraft only), up to 30 Hz
    B->>A: STATE
    A->>S: PEER_STATUS direct, PEER_SAMPLE every 10 s
    B->>S: PEER_STATUS direct, PEER_SAMPLE every 10 s
```

## Rendezvous and NAT traversal

**Rendezvous is an edge function.** The edge knows two things about each session:

- its **reflexive address**, which is the address its transport sees and follows through
  migrations;
- up to 3 **addresses that the client reported** itself (`RENDEZVOUS` with ticket 0).

The edge releases a session's addresses to exactly one place: the other party of a ticket whose
signature, validity and parties it verified itself (`p2p_edge_release`). They are sent IPv6 first,
then the reflexive address before the reported ones. Every report goes on to the peers at once.

Everything else is the client's work (`src/client/direct.c`), and the server needs no setting, port
or service for it.

### Finding the ways in

A client collects its addresses once the user takes part, and again when its network changes. It also
asks the STUN servers again after an attempt that found no way, and when a new peer comes and the last
answer is old (10 minutes, or 1 minute when the server is reached over IPv6), at most once a minute:

| Address | From | Gets through |
|---|---|---|
| IPv6 address | the system | no NAT, only firewalls, which open from the inside |
| Forwarded port | the home router: PCP, NAT-PMP or UPnP, whichever answers. The client renews it while it runs and deletes it when the user turns P2P off or the client ends. A UPnP mapping it could not delete, for example after a crash, runs out within 2 hours. Some routers only take permanent ones: there it stays until someone deletes it. | any NAT of the peer's |
| Public address and port | STUN | see [NAT kinds](#nat-kinds) |
| Local addresses | the system | the same home network, a VPN both are in |

**Public STUN servers.** The client has a list of over 250 built in (`src/client/stun_servers.c`).
It picks some at random, asks 6 of them from the socket that peers will connect to, and asks others
if those stay silent. `tools/stun-servers.py` checks the servers and writes the list; run
`tools/stun-servers.py --recheck` before a release.

### NAT kinds

The answers of several STUN servers show how the client's NAT works:

- **Easy:** all of them see the same port. The NAT keeps one public port per socket, so peers can use
  it.
- **Hard** (symmetric): they see different ports. The NAT gives every destination a new one, so
  nobody can know the one a peer will see. The client reports two or more ports of its public
  address, and a peer takes that as the sign of a hard NAT.

A forwarded port makes a hard NAT easy, but only if the router's public address is the one that the
STUN servers see. Behind a carrier's NAT it is another one, and the port does not count.

One server that is wrong changes nothing: the majority counts.

### Making the connection

Both sides try everything at once:

1. **All addresses.** A handshake to each one, resent from 300 ms with backoff, and 12 small datagrams
   (32 bytes) to each in the first 4 s. What a side sends opens its own NAT for the other. This is
   enough unless a hard NAT meets a NAT or firewall that lets in only the exact port it sent to.
2. **The hunt,** from 1.2 s on, for a hard NAT on one side. That side opens 256 sockets towards
   the peer's port, so its NAT has 256 ports open for the peer. The other side sends to one port
   after another, 150 a second and at most 1536: first near the newest port it knows, then all over.
   About 1 attempt in 400 misses. When no STUN server answered and nobody knows who has the hard
   NAT, the sides take turns.
3. **Hard on both sides,** the ports have to follow a pattern. Some NATs count up, and carriers often
   give each customer a block of ports. Then both sides guess, with 64 sockets each. If either NAT
   picks its ports freely, there is no hunt, as it could not work.
4. **Unknown ports.** A datagram from a peer's address and a new port shows the port its NAT really
   used, and a handshake goes there.

**Hunts leave room for everything else.** Every datagram of a hunt can take an entry in the router's
table, and in a carrier's NAT one of the customer's ports. So all hunts of a client together send at
most 300 datagrams a second. Behind a NAT with a block of ports they take at most half of it within 5
minutes, over all peers and attempts, and 64 sockets for a peer instead of 256: the other side then
searches that block first.

**Hunts at claimed addresses.** The server vouches for the IPv4 address that a peer connects from. A peer
that connects over IPv6 names its IPv4 address itself, and could name someone else's. All hunts of a
client together send such addresses at most 1536 datagrams at once and 10 a second after that. (The list
looks the same when a peer connects over IPv4 and also reports an IPv6 address, so the limit holds
there too.)

The first connection that is up carries the state at once. A second later the ticket's session a
picks the best one by round-trip time, with a bonus for the local network and IPv6, and closes the
others.

**Who may connect.** The responder accepts an incoming handshake only if the hello names a ticket it
holds and the initiator's static key is the one in that ticket. There is no trust on first use.
Strangers get no answer at all: the client's socket filter (`v2c_filter`) lets in only datagrams from
its servers and from the IP addresses of its ticketed peers, before the transport sees them.

**Relay fallback.** If no direct path is up within 5 s (`p2p_direct_timeout_us`), the pair is
**relayed**: each keeps getting the other's state from the edge, as without P2P. A hunt goes on until
13 s. The client tries again after 30 s (`p2p_retry_us`), then after 1, 2 and 5 minutes, and at once
when one of its addresses changes, for example when the router has forwarded a port. The relay needs
no code of its own: it is the edge's normal state path.

**When a connection is lost,** both sides start again. A client whose own network changed does not
wait for the silence. A client that gets the peer's addresses again while its connection is silent
drops that connection after 1.5 s instead of 10 s.

**Older clients** connect to newer ones as they did before. A hunt needs a newer client on both sides.

**Security properties.** The peer link is an ordinary v2 transport connection:

- Noise IK with the ticket's keys, and new keys for every ticket;
- ChaCha20-Poly1305 with a replay window;
- connection-id filtering before any crypto;
- the same anti-amplification rule as with the server: the handshake request is padded to 1200
  bytes, and a reply is never larger than the request.

### Peers on different edges

When the two pilots are on different edges ([deployment](deployment.md)), the halves run on
different nodes:

1. Each edge sees the other pilot as a remote aircraft (the edge-to-edge data plane). After its
   interest pass, an edge checks **its own** party: in good standing, a device key, P2P on, not
   blocking the other's account, in range, under the cap. Then it asks the core for a ticket
   (`CT_P2P_WANT`: session, the other session, its transport key, its choice and group, tickets
   held). It asks at most 4 times per session per pass, and once per 2 s per pair.
2. The core keeps a table of cross-edge pairs. When **both** edges have asked within 5 s, it checks
   the rules neither edge can check alone: both choices allow the pair, and both are under the cap.
   Then it signs the ticket with the newest token key and sends it to both edges
   (`CT_P2P_TICKET`).
3. Each edge verifies the signature, the validity, and its own party's key, and gives the ticket
   to its client. Then it releases **its own party's** candidates to the other party. These are
   routed by session id, like any message between sessions on different edges. If an edge refuses
   a ticket, it tells the core (`CT_P2P_END`), and the core tells the other edge (`CT_P2P_REVOKE`).
4. Either edge can end a ticket: range exit (each edge checks the distance on its own world view),
   a block, a setting change, a log-off or expiry. It tells the core, and the core forwards it to
   the other edge, so both clients hear `PEER_TICKET_REVOKE`. Renewal is the same handshake with
   the ticket id: the core renews only when both edges ask, and keeps the id.
5. Blocks are kept in the core's store. An edge reads an account's blocks from the core when the
   session comes online (`CT_P2P_BLOCKS`) and writes new ones through it (`CT_P2P_BLOCK`). It keeps
   a block until the core confirms it.

Two things are not done across edges yet. A direct peer on another edge does not lower the
sender's Demand, so the edges keep forwarding the pair's state, which is the relayed path. The
spot check also runs only for pairs on one edge.

**Network time.** A peer's STATE carries the sender's network time, and the receiver checks it
against its own. So the edges of a group must agree on network time. Each edge (and every
`openfsd serve` that runs the control plane) uses Unix time at start-up, advancing with its
monotonic clock. Edges must therefore run NTP. The edge-to-edge data plane measures the remaining
offset between edges and corrects for it.

### NAT matrix

These results come from `tests/bench/p2p_nat.sh` on Linux. Each client sits in its own network
namespace behind a NAT made of the kernel's own (nftables), and the server and stand-ins for the STUN
servers are on the "internet" side, with 15 ms of delay towards each party. Each time is the slower
of the two peers, from the ticket to the direct path.

| A \ B | full cone | address-restricted | port-restricted | symmetric | symmetric, port block | symmetric, router forwards |
|---|---|---|---|---|---|---|
| **full cone** | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s |
| **address-restricted** | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s |
| **port-restricted** | 0.1 s | 0.1 s | 0.1 s | 1–7 s | 1.3 s | 0.1 s |
| **symmetric** | 0.1 s | 0.1 s | 1–7 s | relayed | relayed | 0.1 s |
| **symmetric, port block** | 0.1 s | 0.1 s | 1.4 s | relayed | relayed | 0.1 s |
| **symmetric, router forwards** | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s | 0.1 s |

- **Symmetric** gives every destination a random port. Against a port-restricted NAT, 36 of 36 runs
  got a direct path, in 2.6 s on average.
- **Port block:** the same, but from the 512 ports of one customer. Two of these are usually relayed
  at first. In the simulator about 1 in 5 get through in the first attempt, and about half within 15
  minutes.
- **Router forwards:** a symmetric NAT with `miniupnpd` on it.
- **Two symmetric NATs** without a pattern, a forwarded port or IPv6 stay relayed. No client can
  guess both ports.

`tests/unit/test_nat.c` runs the same pairs on a simulated network, with packet loss, silent STUN
servers and a carrier's NAT behind the home router (`NAT_MATRIX=20 build/unit-tests nat` prints the
tables). Real NATs differ from both: these numbers say what the method can do, not how many pairs on
the internet will be direct.

Each emulated NAT drops unsolicited inbound UDP, the way a home router's firewall does. Without
that rule, Linux conntrack can let a stale entry through and make some pairs look harder than
they are.

## Data on the peer link

- **STATE only.** Each datagram carries one full record for the sender's **own** aircraft, with
  handle 0. A receiver rejects anything else:
  - another datagram type;
  - a record for a different handle, or more than one record;
  - a record that does not decode;
  - a replayed or older sequence number.

  This check is `v2_p2p_state_check`. A peer link that collects more than 50 rejects is dropped.
- **Per-peer sender filter.** Each peer has its own `v2_filter` (one filter per destination). The
  sender computes the peer's **Demand** from the distance between them, using the same tier table
  as the server. A wingman 100 m away gets 30 Hz, and one 4 nm away gets far less.
- **Latest-state reliability.** This works as it does toward the server: a lost update is not
  resent once a newer one exists.
- **The uplink continues.** Every client still sends its state to its edge, at the rate everyone
  else needs:
  - The client reports `PEER_STATUS` (direct or relayed), and the edge stops counting a
    directly connected peer as an observer of that client's aircraft. That peer's demand then no
    longer drives the uplink.
  - While any peer is direct, the uplink keeps at least a tier-E floor (a few seconds per update).
    This feeds the spot check and gives a smooth takeover when a link drops.
- **The fresher state wins.** The uplink and the peer link share sequence numbers: when a frame
  goes to both, it carries the same sequence number on both. A receiver applies an update only if
  it is newer than what it shows, whichever path it came on.

**Result.** In the in-process test (`p2p formation`), two clients fly a 30 Hz formation for 10 s:

| | Without P2P | With P2P |
|---|---|---|
| Server bytes sent | 32,597 | 2,744 |
| Server packets sent | 816 | 70 |
| A's uplink states | 200 | 7 |

B shows A just as smoothly: 300 states arrived directly. When the direct path is then blocked,
the pair falls back to the relay, and the server again carries the formation.

## Abuse controls

- **Rules on every ticket:**
  - mutual choice and device keys;
  - close range, with revocation on exit;
  - the peer cap;
  - account-level blocks (`USER_BLOCK`, 1 per second, bursts of 5);
  - kills, bans and suspension revoke at once.
- **Short tickets.** Tickets last minutes and are renewed only while every rule still holds.
- **Own aircraft only.** A peer can only report its own aircraft. A record for anyone else is
  rejected (`v2_p2p_state_check`).
- **Spot check.** Every 10 s, each client reports one state it received directly
  (`PEER_SAMPLE`: the ticket id and the STATE body as received, with its sequence number). The
  edge compares it with the sender's own uplink:
  - **Exact match:** the uplink sent the same sequence number and time. Within 1 m, the sample
    passes.
  - **Otherwise:** the edge dead-reckons the newest uplink state at or before the sample's time.
    The sample must lie within 1.5 × the uplink's position budget plus 50 m.
  - **A mismatch** increments `openfsd_v2_p2p_mismatches_total` and logs a warning.
  - **When two different peers report mismatches** for the same session, its P2P standing is
    suspended for the rest of the session, and all its tickets end (`ENDED`).
  - **Reports are rate-limited** per reporter: one every 2 s, bursts of 4. A peer cannot flood
    the check.
- **Rate limits.** Per session: ticket requests 2/s (burst 8), rendezvous reports 0.2/s
  (burst 3), blocks 1/s (burst 5). Refusals are counted in `openfsd_v2_p2p_refused_total`.
  A session whose general misbehaviour count (refused messages of any kind, which decays by one
  per second) reaches 5 is not in good standing: it gets no new tickets, and its tickets are not
  renewed.

## Server settings and metrics

| Flag | Environment | Default | Meaning |
|---|---|---|---|
| `--p2p on\|off` | `OPENFSD_P2P` | `off` | Issue tickets at all. With `off`, the server does not advertise `CAP_P2P` and answers P2P messages with `UNKNOWN`. |
| `--p2p-range-nm N` | `OPENFSD_P2P_RANGE_NM` | `5` | Close range for a ticket, 0.5–50 nm. |
| `--p2p-peers N` | `OPENFSD_P2P_PEERS` | `8` | Direct peers per session, 1–16. |

`/metrics` has these P2P series:

- `openfsd_v2_p2p_tickets` and `openfsd_v2_p2p_direct` (gauges);
- `openfsd_v2_p2p_{issued,renewed,revoked,refused,rendezvous,samples,mismatches,device_keys}_total`;
- on a core, `openfsd_core_p2p_tickets_total{op="issued|renewed|ended"}` (pairs on different edges).

## For the security reviewer

P2P must have an **external security review before it is on by default**, and before anyone turns it
on for a public network. Check these points:

1. **Address release.** Find every path by which a client IP leaves the server: `RENDEZVOUS`
   from the edge, and anything else. Check that each one requires a currently valid,
   server-verified ticket naming both parties.
   - The tests assert this on **every message the server sends**, in every opt-in combination
     (`test_p2p.c`: the 3×3 matrix and `audit()`).
   - Before login, a client can only reach messages for session 0. The audit checks that no
     client IP appears in those either.
2. **Ticket integrity.**
   - The signature covers every byte, and trailing bytes are refused.
   - Key derivation from the token keys is domain-separated.
   - Rotating the keys keeps old tickets verifiable only until they expire.
   - Tests tamper with each field and check that verification fails.
3. **Ticket binding.**
   - The responder accepts only the initiator key named in a ticket it holds. The initiator
     checks the responder's key (Noise IK).
   - Neither side ever accepts a key it has not seen in a ticket.
   - A client's own key in the ticket must be its real transport key.
4. **Off means off.** A client set to Off, or one that never chose, sends no P2P message and no
   device key. Its socket answers no stranger.
5. **No leak of the choice.** Check that refusals and revocation reasons do not reveal another
   user's setting or block. Check timing too: `PEER_TICKET_REQUEST` is answered at once whether it
   is granted or refused.
6. **Amplification.** No P2P reply (handshake, retry, cookie) is larger than the request that
   caused it. A client never answers an address that the filter did not allow.
7. **Spoofing and replay.**
   - A peer can only report its own aircraft.
   - Replayed datagrams are dropped by the transport's window.
   - Sequence numbers make an older state lose to a newer one.
   - Tests: `p2p spoofed peer and replay`.
8. **Abuse.**
   - Rate limits on every C→S P2P message.
   - The spot-check thresholds and the two-reporter suspension: one malicious reporter cannot
     suspend anyone alone.
   - Blocks persist per account.
9. **Revocation latency.** Revocation is pushed at once on block, ban, setting change and kill,
   and at the next pass on range exit. A peer that ignores a revoke can keep sending until its
   peer closes the link. Receivers close on the revoke they get themselves.

10. **Datagrams a peer can cause.** A ticketed peer names up to 3 of its own addresses, and nobody
    can check them. Per attempt, a client sends each of them a handshake of 1200 bytes with resends
    and 12 datagrams of 32 bytes. A hunt adds up to 1536 datagrams of 32 bytes to one IPv4 address:
    the one the server sees, or, for a peer that is connected over IPv6, the first public one it
    names. For the latter there is a limit over all peers and attempts (see *Hunts at claimed
    addresses*). Attempts get rarer (see *Relay fallback*). From an address it hears from, a client opens at
    most 4 more connections per peer.
11. **What strangers can send.** The client reads answers of STUN servers (`src/client/stun.c`) and of
    the home router (`src/net/portmap_wire.c`). An answer counts only from the address that was asked
    and, for STUN, with the random transaction id. Of a router's URLs only the port and path are used,
    never the host. Both parsers are fuzzed (`make fuzz`, targets `stun` and `router`).
12. **A wrong STUN answer** can make a client report a wrong port of an address, or take its NAT for
    another kind. That costs a direct connection, never more: the peer link needs the key in the
    ticket. A link that a client ended for refused datagrams does not come back with the same ticket.
13. **The forwarded port** leads to the one socket that the filter guards. Nothing else on the host
    becomes reachable.

**Not done yet:**

- **Signed positions for abuse reports.** Each peer state would carry its own signature, so a
  report can be proven to a third party. Today the spot check compares against the uplink
  instead.
- **IPv6 on the test rig.** The matrix above is IPv4 only. IPv6 through two firewalls is tested on the
  simulated network.
- **Two real networks.** The STUN servers were asked for real. Connections were made through
  emulated NATs only.
