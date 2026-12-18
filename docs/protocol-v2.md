# Protocol v2: application layer

Status: **draft** (network v2, phase 1). Nothing in a release speaks v2 yet; the codec
(`src/v2/msg.c`) and the FSD translation (`src/v2/fsdmap.c`) exist and are tested, and this page is
their specification. Plaintext FSD ([protocol.md](protocol.md)) is unchanged and stays available.

## Overview

v2 replaces FSD's text lines over TCP with binary messages over encrypted UDP. It is three
documents:

| Document | Covers |
|---|---|
| **This page** | identity and addressing, channels, the application message catalog, the datagram type registry, errors, rate limits, versioning, the security model, and the mapping from every FSD packet to v2 |
| [protocol-v2-transport.md](protocol-v2-transport.md) | packets, the handshake, connection IDs, acknowledgements, the reliable ordered message channel and the unreliable datagram frame, keepalives and time sync |
| [protocol-v2-motion.md](protocol-v2-motion.md) | the motion contract: the bodies of the `STATE` and `DEMAND` datagrams, the shared dead-reckoning model and when a sender must send |

The transport delivers two things to this layer: **messages** on the reliable channel (ordered,
each one whole, opaque to the transport) and **datagrams** on the state channel (unreliable, each one
a type byte and an opaque body). This page defines what is inside a message and assigns datagram
types; the motion document defines the datagram bodies.

```
 application   messages (this page)                 STATE / DEMAND bodies (motion)
 ─────────────────────────────────────────────────────────────────────────────────
 transport     reliable ordered channel             unreliable datagram frame
               (TUNNEL rides here too)              (type byte + body)
 ─────────────────────────────────────────────────────────────────────────────────
               Noise IK handshake, AEAD packets, connection IDs, acks  (transport)
```

The key words MUST, MUST NOT, SHOULD and MAY are used as in RFC 2119.

## Identity and addressing

Callsigns are not identities in v2. Two aircraft may both be `BAW123`, and nothing breaks.

### Sessions

- Every connection gets a **session ID**: 64 bits, assigned by the server at login. The top 16 bits
  are the **edge number** of the server the client first connected to (1 by default on an all-in-one
  server, set with `--edge-id`; 0 is never an edge number);
  the low 48 bits come from the server's CSPRNG, so IDs cannot be guessed or enumerated.
- The edge number is a **routing hint**: any server can route to a session without a lookup while
  the session stays on its first edge. The ID does not change when the session moves to another
  edge after a failure; servers then route by the session's published location instead.
- Session `0` is never assigned. In a `from` field it means **the server** (the network itself:
  MOTD, METAR, errors, server queries); in a target or subject field it means **none**.
- Everything is addressed by session ID: private text, queries and replies, handoffs, pointouts,
  kills, flight plans (which the server also stores against the account), supervisor actions, logs.
- **Accountability** is by account (`cid`) and session ID. Labels are display only.

### Resume tokens

After a successful login the server MAY send [`RESUME_TOKEN`](#0x05-resume_token). If the
connection is lost, the client reconnects (new transport session) and sends `LOGIN` with
`auth = 4` and the token as `secret`. Within the token's lifetime the server restores the same
session ID, label, handles and sector ownership (held for resume, `SECTOR_RESULT` result 5). A token
is single-use: every successful resume is answered with a fresh `RESUME_TOKEN`. An expired or
reused token gets `LOGIN_RESULT` with error 38 (`RESUME_EXPIRED`), and the client logs in normally.
One reuse is accepted: by the client that used the token, on its same transport static key. That
client's answer and its fresh token were lost with the connection, so it asks again with the token
it has.

### Labels

- A **label** is what FSD calls a callsign: 2 to 10 characters of `A`–`Z`, `0`–`9`, `-` and `_`,
  and not `SERVER`, `CLIENT` or `FP`. This is exactly the FSD callsign rule (see
  [Server enforcement](protocol.md#server-enforcement-openfsd)), so every label is a valid FSD
  callsign and an FSD client can display it.
- Labels are **not unique** and can change in flight ([`LABEL_SET`](#0x0b-label_set)). They are used
  for radar tags, flight plans, text display and squawk correlation, never as keys.
- **Finding someone by name** is a search: [`LABEL_SEARCH`](#0x12-label_search) returns the
  sessions with that label, nearest first ([`LABEL_RESULT`](#0x13-label_result)).
- ATC **authority** comes from **sector ownership** ([`SECTOR_CLAIM`](#0x32-sector_claim)), not from
  a label. A label like `EGLL_TWR` without the sector is shown as unverified; `HANDLE_BIND` flag
  bit 0 marks a verified controller.

### Handles

Inside one client's state datagrams an aircraft or controller is a small **handle** (1 to
2,097,151, at most three varint bytes), not its 8-byte session ID. Handles are **per receiving
client**: the server picks them and they reveal nothing global.

- [`HANDLE_BIND`](#0x10-handle_bind) is sent on the reliable channel **before** the first state
  datagram that uses the handle. It carries the session ID and everything a receiver needs to show
  the session: label, kind (pilot, ATC, observer), verified-ATC and P2P flags, account ID (or 0 if
  the server withholds it), rating, simulator type, aircraft type and name.
- A changed label, aircraft type or flag is announced by sending `HANDLE_BIND` again with the
  **same** handle.
- [`HANDLE_UNBIND`](#0x11-handle_unbind) frees a handle (out of view, logged off, killed, timed
  out). The server MUST NOT reuse a handle for another session until the client has acknowledged
  the unbind (the reliable channel's acknowledgement is enough).
- State datagrams naming an unknown handle are dropped by the receiver.

### Callsign aliases for FSD clients

FSD clients assume callsigns are unique. The adapter that connects an FSD client to v2 (the link
core) keeps, for its one client, a map between session IDs and **aliases**: a label that is unique in
that client's view is shown as it is; a duplicate gets a stable alias within the callsign rule.
`src/v2/fsdmap.c` takes this map as a resolver callback (callsign → session ID when reading the
client's lines, session ID → alias when writing to it), so the translation itself has no table. See
[FSD mapping](#fsd-mapping).

## Channels

| Channel | Semantics | Carries |
|---|---|---|
| **Reliable** | ordered, acknowledged, retransmitted ([transport](protocol-v2-transport.md)) | every message in the [catalog](#message-catalog): login, text, flight plans, handoffs, queries and replies, kills, errors, MOTD, handle binds |
| **State** | unreliable datagrams, latest wins | `STATE` (positions, attitude, transponder, velocities) and `DEMAND` ([registry](#datagram-type-registry), bodies in [motion](protocol-v2-motion.md)) |
| **Legacy tunnel** | a message type ([`TUNNEL`](#0x7f-tunnel)) on the reliable channel | an FSD line the catalog does not model, carried verbatim with its type tag, so an adapter never blocks on an unmapped packet |

## Encoding

A message on the reliable channel is

```
type (varint) || field 1 || field 2 || ... || extension bytes
```

The transport frames messages, so a message carries no length of its own. A message is at most
**8,192 bytes** (type and extension bytes included); a receiver drops a longer one and MAY answer
`ERROR` 34 (`TOO_LARGE`).

### Primitives

All multi-byte integers are big-endian.

| Primitive | Encoding |
|---|---|
| `u8`, `u16`, `u32`, `u64`, `i32` | fixed width; `i32` is two's complement |
| `flags8` | `u8` bit set; bits not defined for the field MUST be 0 (a receiver rejects the message otherwise) |
| `vu`, `vu64` | unsigned LEB128 varint: 7 bits per byte, low group first, high bit set on every byte but the last. **Minimal encoding only** (a final `0x00` byte after the first is rejected), at most 10 bytes, at most 64 bits. `vu` fields hold at most 32 bits and have the range the field states |
| `str CLASS, a..b` | `vu` length, then that many bytes; the length MUST be within `a..b` and the bytes within the class |
| `bytes, a..b` | `vu` length, then that many opaque bytes |
| `fix[N]` | exactly N bytes, no length (keys and signatures) |
| `dest` | `u8` kind, then: kind 1 a `u64` session; kind 6 a `vu` count (1..8) and that many `vu` frequencies in kHz (1..999,999); other kinds nothing |
| `list, a..b` | `vu` count within `a..b`, then that many elements, each the listed sub-fields in order |

String classes:

| Class | Allowed bytes |
|---|---|
| `TEXT` | strict UTF-8 (no overlong forms, no surrogates, nothing above U+10FFFF) without C0 controls (U+0000–U+001F) or DEL. C1 code points are allowed, so every Latin-1 FSD string converts |
| `LABEL` | the [label rule](#labels) |
| `TOKEN` | printable ASCII `0x21`–`0x7E` except `:`; no spaces (stations, sector IDs, host names, FSD type names) |
| `KEY` | `A`–`Z`, `0`–`9`, `_` |
| `LINE` | any byte except CR, LF and NUL (tunnelled FSD, which may be Latin-1) |

`dest` kinds, with their FSD spelling:

| Kind | Name | FSD | Meaning |
|---|---|---|---|
| 0 | `SERVER` | `SERVER` | the server |
| 1 | `SESSION` | a callsign | one session |
| 2 | `ALL` | `*` | everyone (supervisor broadcast) |
| 3 | `SUPERVISORS` | `*S` | wallop |
| 4 | `ALL_ATC` | `*A` | every controller |
| 5 | `ALL_PILOTS` | `*P` | every pilot |
| 6 | `FREQUENCY` | `@22800&@21950` | everyone in range tuned to one of the frequencies |
| 7 | `ATC_CHAT` | `@49999` | ATC chat |
| 8 | `ATC_NEARBY` | `@94835` | controllers in range |
| 9 | `NEARBY` | `@94836` | everyone in range |
| 10 | `NAS` | – | every session with capability `NAS` (supervisor broadcast to those clients; `TEXT` only) |

A field's table says which kinds it accepts; others are rejected.

### Rules every receiver follows

- Fields are read in order; a message that ends inside a field, a length or count out of range, a
  string outside its class or an out-of-range value is **malformed**. The receiver drops it and MAY
  answer `ERROR` 4 (`SYNTAX`). Malformed input never closes the session by itself.
- Fields marked *appended* in the catalog came after the message's first version. A message may
  end before them; a receiver that finds them missing uses their default (0 or empty). A sender
  leaves out trailing appended fields that hold their default, so older receivers see the same
  bytes as before.
- Bytes after the last field the receiver knows are **extension bytes** (see
  [Versioning](#versioning-and-extensions)). They are kept and forwarded unchanged.
- A decoder never allocates: strings borrow from the received message.

## Message catalog

<!-- catalog:begin (generated by tests/fixtures/v2/gen.py) -->

### Worked example

Fixture `text-radio-multi` (`messages/18-text.txt`), `#TMN7938C:@21950&@19600:Traffic`, field by field:

| Bytes | Field | Value |
|---|---|---|
| `18` | type | 0x18 TEXT |
| `00 02 7a a5 53 8f c6 50` | from | session 0x00027aa5538fc650 (N7938C) |
| `06 02 de b8 07 b0 a6 07` | to | FREQUENCY 121950 kHz, 119600 kHz |
| `07 54 72 61 66 66 69 63` | text | 7 bytes: "Traffic" |

### Summary

| Type | Name | Direction | Purpose |
|---|---|---|---|
| 0x01 | [SERVER_INFO](#0x01-server_info) | S→C | First message from the server after the handshake (the v2 `$DI`). |
| 0x02 | [CLIENT_INFO](#0x02-client_info) | C→S | Client identification, sent before LOGIN (the v2 `$ID`). |
| 0x03 | [LOGIN](#0x03-login) | C→S | Log in on the encrypted session. |
| 0x04 | [LOGIN_RESULT](#0x04-login_result) | S→C | Answer to LOGIN. |
| 0x05 | [RESUME_TOKEN](#0x05-resume_token) | S→C | Issue (or replace) the token that resumes this session after a reconnect. |
| 0x06 | [LOGOFF](#0x06-logoff) | C→S | Orderly logoff before closing. |
| 0x07 | [SERVER_NOTICE](#0x07-server_notice) | S→C | Message of the day and other server notices to this client. |
| 0x08 | [ERROR](#0x08-error) | S→C | An error caused by this client. |
| 0x09 | [KILL](#0x09-kill) | both | Supervisor removes a session (C→S); the victim is told why (S→C). |
| 0x0A | [EDGE_LIST](#0x0a-edge_list) | S→C | Join information: the nodes a client may connect or fail over to. |
| 0x0B | [LABEL_SET](#0x0b-label_set) | both | Change this session's label (C→S); the server echoes the accepted label (S→C). |
| 0x10 | [HANDLE_BIND](#0x10-handle_bind) | S→C | A session enters this client's view: binds a per-receiver state handle and carries its identity. Re-sent with the same handle when the label or other fields change. |
| 0x11 | [HANDLE_UNBIND](#0x11-handle_unbind) | S→C | A session leaves this client's view; the handle is free. |
| 0x12 | [LABEL_SEARCH](#0x12-label_search) | C→S | Find sessions by label. |
| 0x13 | [LABEL_RESULT](#0x13-label_result) | S→C | Candidates for a LABEL_SEARCH, nearest first. |
| 0x18 | [TEXT](#0x18-text) | both | Text: private, radio (frequencies), broadcast, ATC chat, wallop. |
| 0x20 | [QUERY](#0x20-query) | both | A client query (FSD `$CQ`), generalized: every FSD query type travels in this shape. |
| 0x21 | [REPLY](#0x21-reply) | both | A client query response (FSD `$CR`); same layout as QUERY. |
| 0x22 | [PLANE_INFO_REQUEST](#0x22-plane_info_request) | both | Ask a pilot for model-matching information. |
| 0x23 | [PLANE_INFO](#0x23-plane_info) | both | Model-matching information. |
| 0x24 | [ATIS](#0x24-atis) | both | One part of a controller's ATIS / controller info reply. |
| 0x30 | [ATC_CONFIG](#0x30-atc_config) | both | A controller's frequencies, facility and visibility range (C→S when they change; S→C for controllers in view). Its position travels in STATE datagrams. |
| 0x31 | [VIS_CENTER](#0x31-vis_center) | C→S | An additional visibility centre for multi-sector controllers. |
| 0x32 | [SECTOR_CLAIM](#0x32-sector_claim) | C→S | Claim ATC authority for a sector. |
| 0x33 | [SECTOR_RELEASE](#0x33-sector_release) | C→S | Give a sector up. |
| 0x34 | [SECTOR_RESULT](#0x34-sector_result) | S→C | Outcome of a claim or release, or a change imposed by the server. |
| 0x35 | [HANDOFF](#0x35-handoff) | both | ATC handoff of a target between two controllers. |
| 0x36 | [POINTOUT](#0x36-pointout) | both | Point a target out to another controller. |
| 0x37 | [ATC_DATA](#0x37-atc_data) | both | Shared ATC state about a target (tracking, labels, estimates) and controller-to-controller signals. |
| 0x38 | [SQUAWK_ASSIGN](#0x38-squawk_assign) | both | Ask a pilot client to set its transponder code. |
| 0x39 | [TRACK](#0x39-track) | S→C | The shared ATC state of a target, as the server keeps it: owner, pending handoff, point-outs and the data controllers set. Sent to controllers with capability `ATC_TRACKS` when the target enters their view and after every change. |
| 0x3A | [CODE_REQUEST](#0x3a-code_request) | C→S | Ask the server for a free transponder code for a target, from the controller's code banks. |
| 0x3B | [CODE_RESULT](#0x3b-code_result) | S→C | Answer to CODE_REQUEST. |
| 0x3C | [FACILITY_DATA](#0x3c-facility_data) | both | A shared facility record: state the controllers of one facility share (surface track annotations, temporary data, strip bays, clearances) that the server keeps and relays without reading it. Clients write it; the server sends it to every session subscribed to the facility. |
| 0x3D | [FACILITY_SUBSCRIBE](#0x3d-facility_subscribe) | C→S | Choose the facilities whose records this session receives. |
| 0x3E | [FILE_REQUEST](#0x3e-file_request) | C→S | Ask for part of one of the server's facility data files, by its content hash. |
| 0x3F | [FILE_DATA](#0x3f-file_data) | S→C | Part of a facility data file. |
| 0x40 | [FLIGHT_PLAN](#0x40-flight_plan) | both | File, amend, or deliver a flight plan. The server stores it against the subject's account and label, and attaches it again (filed anew to controllers) when that account comes online with that label within the relink window. |
| 0x41 | [FLIGHT_PLAN_QUERY](#0x41-flight_plan_query) | C→S | Ask the server for a session's flight plan. |
| 0x48 | [METAR_REQUEST](#0x48-metar_request) | C→S | Ask for a METAR. |
| 0x49 | [METAR](#0x49-metar) | S→C | A METAR for this client. |
| 0x50 | [DEVICE_KEY_REGISTER](#0x50-device_key_register) | C→S | Register a device identity key to the account (after a password or token login). |
| 0x51 | [DEVICE_KEY_RESULT](#0x51-device_key_result) | S→C | Answer to DEVICE_KEY_REGISTER. |
| 0x52 | [P2P_PREFS](#0x52-p2p_prefs) | C→S | The user's peer-to-peer choice (asked once, changeable at any time). |
| 0x53 | [PEER_TICKET_REQUEST](#0x53-peer_ticket_request) | C→S | Ask for a peering ticket with a session in close range now (the server also issues tickets on its own). |
| 0x54 | [PEER_TICKET](#0x54-peer_ticket) | S→C | A peering ticket, sent to both peers; re-sent with the same id and a later `not_after` to renew it. |
| 0x55 | [PEER_TICKET_REVOKE](#0x55-peer_ticket_revoke) | S→C | A ticket ends early; peers drop the link. |
| 0x56 | [RENDEZVOUS](#0x56-rendezvous) | both | Candidate addresses: a client reports its local ones (ticket 0), the server sends each peer the other's. |
| 0x57 | [PEER_STATUS](#0x57-peer_status) | C→S | How a ticketed peer reaches this client: lets the server stop counting a directly connected peer as an observer of this client's own aircraft. |
| 0x58 | [PEER_SAMPLE](#0x58-peer_sample) | C→S | A state a peer sent directly, reported for the server's spot check against that peer's own uplink. |
| 0x59 | [USER_BLOCK](#0x59-user_block) | C→S | Block (or unblock) the account behind a session for peer to peer: no ticket is ever issued between the two accounts again. |
| 0x7F | [TUNNEL](#0x7f-tunnel) | both | Legacy tunnel: an FSD line the catalog does not model, carried verbatim. |

### 0x01 SERVER_INFO

First message from the server after the handshake (the v2 `$DI`). Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `version` | vu | Application protocol version, 1..255. This document is version 1. |
| 2 | `edge` | u16 | Edge number of the server the client is connected to (0 in all-in-one). |
| 3 | `caps` | vu64 | Capability bits the server supports (see Capabilities). |
| 4 | `software` | str TEXT, 0..64 bytes | Server software and version. |
| 5 | `network` | str TEXT, 0..64 bytes | Network name for display. |

FSD: `$DI`: `software` is the version field; the adapter supplies its own challenge.

Example (`messages/01-server-info.txt`, fixture `server-ident`): `$DI` from the docs: the version string; the adapter renders its own challenge.

```text
FSD $DISERVER:CLIENT:VATSIM FSD V3.50:76617473696d
hex 01 01 00 00 00 10 56 41 54 53 49 4d 20 46 53 44 20 56 33 2e 35 30 00
```

### 0x02 CLIENT_INFO

Client identification, sent before LOGIN (the v2 `$ID`). Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `version` | vu | Application protocol version the client speaks. |
| 2 | `client_id` | u16 | Registered client software id (FSD `$ID` field 2), 0 if none. |
| 3 | `name` | str TEXT, 0..32 bytes | Client software name. |
| 4 | `ver_major` | vu | Client version, major (0..65535). |
| 5 | `ver_minor` | vu | Client version, minor (0..65535). |
| 6 | `cid` | vu | Account the client will log in as (0..2^31-1); must match LOGIN. |
| 7 | `machine_id` | str TEXT, 0..64 bytes | Opaque machine identifier (FSD system UID). |
| 8 | `sim` | str TEXT, 0..32 bytes | Simulator name, free text. |
| 9 | `caps` | vu64 | Capability bits the client supports. |

FSD: `$ID`; the VATSIM-auth challenge (field 8) is consumed by the adapter.

Example (`messages/02-client-info.txt`, fixture `client-ident-vpilot`): vPilot's `$ID`: the 9th field (client challenge) is consumed by the adapter.

```text
FSD $IDN172SP:SERVER:88e4:vPilot:3:8:123456:-582057156:6d6973746176
out $IDN172SP:SERVER:88e4:vPilot:3:8:123456:-582057156
hex 02 01 88 e4 06 76 50 69 6c 6f 74 03 08 c0 c4 07 0a 2d 35 38 32 30 35 37
hex 31 35 36 00 00
```

### 0x03 LOGIN

Log in on the encrypted session. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `role` | u8 | 1 pilot, 2 ATC, 3 observer. |
| 2 | `cid` | vu | Account id (0..2^31-1). |
| 3 | `auth` | u8 | 1 password, 2 token (JWT), 3 device key, 4 resume token. |
| 4 | `secret` | bytes, 0..2048 | Password or token bytes; for auth 3 exactly 96 bytes: device public key (32) then an Ed25519 signature (64) over the transport handshake hash; for auth 4 the resume token (16..128). |
| 5 | `label` | str LABEL, 2..10 bytes | Requested label (callsign). |
| 6 | `real_name` | str TEXT, 0..64 bytes | User's name for display. |
| 7 | `rating` | u8 | Requested rating (FSD network rating). |
| 8 | `sim_type` | vu | FSD simulator type (0..65535), 0 if none. |
| 9 | `fsd_rev` | vu | FSD protocol revision the client speaks through an adapter (100, 101), 0 for native clients. |

FSD: `#AP` (role 1) and `#AA` (role 2).

Example (`messages/03-login.txt`, fixture `add-pilot-token`): `#AP` from the docs, with a JWT: auth 2.

```text
FSD #APN7938C:SERVER:100000:eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJkdW1teSI6InRydWUifQ.WC-jYTEoENgaWQ9WUj9A9_-olUELBHmNOwv7UrCVn9w:1:101:2:John Doe
hex 03 01 a0 8d 06 02 67 65 79 4a 68 62 47 63 69 4f 69 4a 49 55 7a 49 31 4e
hex 69 49 73 49 6e 52 35 63 43 49 36 49 6b 70 58 56 43 4a 39 2e 65 79 4a 6b
hex 64 57 31 74 65 53 49 36 49 6e 52 79 64 57 55 69 66 51 2e 57 43 2d 6a 59
hex 54 45 6f 45 4e 67 61 57 51 39 57 55 6a 39 41 39 5f 2d 6f 6c 55 45 4c 42
hex 48 6d 4e 4f 77 76 37 55 72 43 56 6e 39 77 06 4e 37 39 33 38 43 08 4a 6f
hex 68 6e 20 44 6f 65 01 02 65
```

### 0x04 LOGIN_RESULT

Answer to LOGIN. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `result` | u8 | 0 success, else an error code (see Errors). |
| 2 | `session` | u64 | Assigned session id; 0 on failure. |
| 3 | `cid` | vu | Account id. |
| 4 | `rating` | u8 | Granted rating. |
| 5 | `role` | u8 | Granted role (0 on failure). |
| 6 | `message` | str TEXT, 0..256 bytes | Human-readable reason or greeting. |

FSD: Failure renders as `$ER`; success has no FSD form (FSD logins succeed silently).

Example (`messages/04-login-result.txt`, fixture `login-ok`): Successful login: session id assigned. No FSD form.

```text
hex 04 00 00 02 7a a5 53 8f c6 50 a0 8d 06 01 01 00
```

### 0x05 RESUME_TOKEN

Issue (or replace) the token that resumes this session after a reconnect. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `token` | bytes, 16..128 | Opaque token, signed by the core; present it in LOGIN auth=4. |
| 2 | `lifetime_s` | vu | Seconds the token stays valid after the connection is lost. |

Example (`messages/05-resume-token.txt`, fixture `resume-token`): A 32-byte token valid for 120 s after a disconnect.

```text
hex 05 20 c0 c1 c2 c3 c4 c5 c6 c7 c8 c9 ca cb cc cd ce cf d0 d1 d2 d3 d4 d5
hex d6 d7 d8 d9 da db dc dd de df 78
```

### 0x06 LOGOFF

Orderly logoff before closing. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `role` | u8 | 1 pilot, 2 ATC, 3 observer (selects `#DP` or `#DA`). |
| 3 | `cid` | vu | Account id, as FSD sends it. |
| 4 | `reason` | str TEXT, 0..128 bytes | Optional reason. |

FSD: `#DP` / `#DA`.

Example (`messages/06-logoff.txt`, fixture `delete-pilot`): `#DP` from the docs.

```text
FSD #DPAAL325:1400000
hex 06 00 02 9d ab 35 5a 5b 17 01 c0 b9 55 00
```

### 0x07 SERVER_NOTICE

Message of the day and other server notices to this client. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `kind` | u8 | 1 MOTD, 2 information, 3 warning, 4 maintenance (drain or restart). |
| 2 | `text` | str TEXT, 0..1024 bytes | One line of text. |

FSD: `#TMserver:<self>:<text>`.

Example (`messages/07-server-notice.txt`, fixture `motd`): One MOTD line.

```text
FSD #TMserver:N7938C:Welcome to openfsd
hex 07 01 12 57 65 6c 63 6f 6d 65 20 74 6f 20 6f 70 65 6e 66 73 64
```

### 0x08 ERROR

An error caused by this client. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `code` | u8 | Error code (see Errors), 1..41. |
| 2 | `flags` | flags8 | Bit 0: fatal, the server closes the session after sending it. |
| 3 | `ref_type` | vu | Type of the message that caused it, 0 if unknown. |
| 4 | `subject` | u64 | Session the error is about (FSD puts its callsign in the parameter), 0 if none. |
| 5 | `param` | str TEXT, 0..64 bytes | Parameter when it is not a session (a station, a field). |
| 6 | `message` | str TEXT, 0..256 bytes | Human-readable text. |

FSD: `$ER`; codes 1..17 are the FSD codes, the others map to the nearest FSD code.

Example (`messages/08-error.txt`, fixture `error-no-flight-plan`): `$ER 008` with the callsign as subject.

```text
FSD $ERserver:SAN_GND:008:JBU325:No flightplan
hex 08 08 00 00 00 02 97 be 7c 2b 71 f9 00 0d 4e 6f 20 66 6c 69 67 68 74 70
hex 6c 61 6e
```

### 0x09 KILL

Supervisor removes a session (C→S); the victim is told why (S→C). Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `target` | u64 | Session removed. |
| 3 | `reason` | str TEXT, 0..256 bytes | Reason shown to the victim. |

FSD: `$!!`.

Example (`messages/09-kill.txt`, fixture `kill`): `$!!` from the docs.

```text
FSD $!!ABC_SUP:N505GS:Refusing to follow ATC instructions
hex 09 00 01 3c 37 d1 94 dd ec 00 02 8f b9 15 3a e0 e7 23 52 65 66 75 73 69
hex 6e 67 20 74 6f 20 66 6f 6c 6c 6f 77 20 41 54 43 20 69 6e 73 74 72 75 63
hex 74 69 6f 6e 73
```

### 0x0A EDGE_LIST

Join information: the nodes a client may connect or fail over to. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `serial` | u32 | Increases with every change; a client keeps the highest it has seen. |
| 2 | `edges` | list, 0..16 | Entries: |
| | `edges.edge` | u16 | Edge number. |
| | `edges.flags` | flags8 | Bit 0 draining (do not connect), bit 1 relay. |
| | `edges.host` | str TOKEN, 1..255 bytes | Host name or address literal. |
| | `edges.port` | u16 | UDP port, 1..65535. |
| | `edges.key` | fix[32] | Static public key of the edge (pinned by the client). |
| 3 | `sig` | bytes, 0..64 | Empty, or an Ed25519 signature by the network key over the message bytes before this field. |

Example (`messages/0a-edge-list.txt`, fixture `edge-list`): Two edges, one a relay, signed.

```text
hex 0a 00 00 00 07 02 00 01 00 0f 73 79 64 2e 65 78 61 6d 70 6c 65 2e 6e 65
hex 74 1a 99 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f 20 21 22 23 24
hex 25 26 27 28 29 2a 2b 2c 2d 2e 2f 00 02 02 0f 6c 6f 6e 2e 65 78 61 6d 70
hex 6c 65 2e 6e 65 74 1a 99 a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 aa ab ac ad ae af
hex b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 ba bb bc bd be bf 40 40 41 42 43 44 45 46
hex 47 48 49 4a 4b 4c 4d 4e 4f 50 51 52 53 54 55 56 57 58 59 5a 5b 5c 5d 5e
hex 5f 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76
hex 77 78 79 7a 7b 7c 7d 7e 7f
```

### 0x0B LABEL_SET

Change this session's label (C→S); the server echoes the accepted label (S→C). Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `label` | str LABEL, 2..10 bytes | New label. |

Example (`messages/0b-label-set.txt`, fixture `label-set`): Change label in flight.

```text
hex 0b 06 42 41 57 31 32 33
```

### 0x10 HANDLE_BIND

A session enters this client's view: binds a per-receiver state handle and carries its identity. Re-sent with the same handle when the label or other fields change. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `handle` | vu | Handle used for this session in STATE datagrams, 1..2^21-1 (at most 3 bytes). |
| 2 | `session` | u64 | Session id. |
| 3 | `kind` | u8 | 1 pilot, 2 ATC, 3 observer. |
| 4 | `flags` | flags8 | Bit 0 verified ATC (owns the sector its label names). Bit 1 is reserved and never set: whether a session takes part in P2P is not disclosed. |
| 5 | `label` | str LABEL, 2..10 bytes | Label (not unique). |
| 6 | `cid` | vu | Account id, or 0 if the server withholds it. |
| 7 | `rating` | u8 | Rating. |
| 8 | `sim_type` | vu | FSD simulator type, 0 if unknown. |
| 9 | `aircraft` | str TOKEN, 0..16 bytes | ICAO aircraft type, empty if unknown. |
| 10 | `real_name` | str TEXT, 0..64 bytes | Name, or empty if the server withholds it. |

FSD: Synthesized `#AP` / `#AA` (peer add) with the receiver's alias.

Example (`messages/10-handle-bind.txt`, fixture `bind-pilot`): A pilot enters view; the adapter shows it as `#AP`.

```text
FSD #APN7938C:SERVER:100000::1:101:2:John Doe
hex 10 05 00 02 7a a5 53 8f c6 50 01 00 06 4e 37 39 33 38 43 a0 8d 06 01 02
hex 04 43 31 37 32 08 4a 6f 68 6e 20 44 6f 65
```

### 0x11 HANDLE_UNBIND

A session leaves this client's view; the handle is free. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `handle` | vu | Handle being released. |
| 2 | `session` | u64 | Session id. |
| 3 | `reason` | u8 | 1 out of view, 2 logged off, 3 killed, 4 timed out. |
| 4 | `kind` | u8 | 1 pilot, 2 ATC, 3 observer. |
| 5 | `cid` | vu | Account id or 0. |

FSD: Synthesized `#DP` / `#DA`.

Example (`messages/11-handle-unbind.txt`, fixture `unbind-pilot`): The pilot logged off.

```text
FSD #DPN7938C:100000
hex 11 05 00 02 7a a5 53 8f c6 50 02 01 a0 8d 06
```

### 0x12 LABEL_SEARCH

Find sessions by label. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `query_id` | vu | Echoed in LABEL_RESULT. |
| 2 | `label` | str LABEL, 2..10 bytes | Exact label to look for. |
| 3 | `max` | u8 | Most candidates wanted, 1..16. |

Example (`messages/12-label-search.txt`, fixture `label-search`): Who is BAW123?

```text
hex 12 01 06 42 41 57 31 32 33 08
```

### 0x13 LABEL_RESULT

Candidates for a LABEL_SEARCH, nearest first. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `query_id` | vu | From the search. |
| 2 | `candidates` | list, 0..16 | Entries: |
| | `candidates.session` | u64 | Session id. |
| | `candidates.kind` | u8 | 1 pilot, 2 ATC, 3 observer. |
| | `candidates.distance_dnm` | vu | Distance from the searcher in tenths of a nautical mile; 4294967295 = unknown. |
| | `candidates.label` | str LABEL, 2..10 bytes | Label. |

Example (`messages/13-label-result.txt`, fixture `label-result`): Two sessions share the label; the nearer one first.

```text
hex 13 01 02 00 01 c0 ff ee 00 00 01 01 0c 06 42 41 57 31 32 33 00 03 c0 ff
hex ee 00 00 02 01 d6 21 06 42 41 57 31 32 33
```

### 0x18 TEXT

Text: private, radio (frequencies), broadcast, ATC chat, wallop. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Recipient (any dest kind; NAS only here). |
| 3 | `text` | str TEXT, 0..4096 bytes | The message. |

FSD: `#TM`; dest NAS has no FSD form.

Example (`messages/18-text.txt`, fixture `text-private`): Private message (colons in the text survive).

```text
FSD #TMJBU325:N7938C:Hello: any colons survive?
hex 18 00 02 97 be 7c 2b 71 f9 01 00 02 7a a5 53 8f c6 50 1a 48 65 6c 6c 6f
hex 3a 20 61 6e 79 20 63 6f 6c 6f 6e 73 20 73 75 72 76 69 76 65 3f
```

### 0x20 QUERY

A client query (FSD `$CQ`), generalized: every FSD query type travels in this shape. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Recipient. |
| 3 | `kind` | u8 | Query kind (see Query kinds), 0 = other. |
| 4 | `name` | str TOKEN, 0..16 bytes | FSD type name when kind is 0, else empty. |
| 5 | `target` | u64 | Session the query is about, for kinds that name one (ATC, FP), else 0. |
| 6 | `args` | list, 0..32 | Remaining FSD fields; a kind's trailing free-text argument keeps its colons. |
| | `args.arg` | str TEXT, 0..4096 bytes | One argument. |

FSD: `$CQ`.

Example (`messages/20-query.txt`, fixture `cq-atc`): Is SAN_GND a valid controller? (to SERVER; target taken out of the args).

```text
FSD $CQSAN_GND:SERVER:ATC:SAN_GND
hex 20 00 01 aa cb ed d6 db 49 00 01 00 00 01 aa cb ed d6 db 49 00
```

### 0x21 REPLY

A client query response (FSD `$CR`); same layout as QUERY. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Recipient. |
| 3 | `kind` | u8 | Query kind, 0 = other. |
| 4 | `name` | str TOKEN, 0..16 bytes | FSD type name when kind is 0. |
| 5 | `target` | u64 | Session the reply is about (ATC: the controller), else 0. |
| 6 | `args` | list, 0..32 | Remaining FSD fields. |
| | `args.arg` | str TEXT, 0..4096 bytes | One argument. |

FSD: `$CR`.

Example (`messages/21-reply.txt`, fixture `cr-atc`): Server: SAN_GND is a valid controller (target at arg 1).

```text
FSD $CRSERVER:SAN_GND:ATC:Y:SAN_GND
hex 21 00 00 00 00 00 00 00 00 01 00 01 aa cb ed d6 db 49 01 00 00 01 aa cb
hex ed d6 db 49 01 01 59
```

### 0x22 PLANE_INFO_REQUEST

Ask a pilot for model-matching information. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | u64 | Session asked. |

FSD: `#SB … PIR`.

Example (`messages/22-plane-info-request.txt`, fixture `sb-pir`): Plane info request.

```text
FSD #SBN7938C:DAL625:PIR
hex 22 00 02 7a a5 53 8f c6 50 00 02 0e e3 65 3a 18 99
```

### 0x23 PLANE_INFO

Model-matching information. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | u64 | Session told. |
| 3 | `pairs` | list, 0..16 | Key/value pairs: |
| | `pairs.key` | str KEY, 1..16 bytes | A-Z 0-9 _ (EQUIPMENT, AIRLINE, LIVERY, CSL, ...). |
| | `pairs.value` | str TEXT, 0..128 bytes | Value. |

FSD: `#SB … PI:GEN`.

Example (`messages/23-plane-info.txt`, fixture `sb-pi-gen`): Plane info (docs example).

```text
FSD #SBDAL625:N7938C:PI:GEN:EQUIPMENT=B738:AIRLINE=DAL
hex 23 00 02 0e e3 65 3a 18 99 00 02 7a a5 53 8f c6 50 02 09 45 51 55 49 50
hex 4d 45 4e 54 04 42 37 33 38 07 41 49 52 4c 49 4e 45 03 44 41 4c
```

### 0x24 ATIS

One part of a controller's ATIS / controller info reply. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | u64 | Session that asked (QUERY kind ATIS). |
| 3 | `part` | u8 | 1 letter (A), 2 text line (T), 3 logoff time (Z), 4 voice server (V), 5 end marker with count (E). |
| 4 | `value` | str TEXT, 0..1024 bytes | The part's value. |

FSD: `$CR … ATIS:<A|T|Z|V|E>:<value>`.

Example (`messages/24-atis.txt`, fixture `atis-letter`): ATIS letter D.

```text
FSD $CRKSAN_ATIS:JBU325:ATIS:A:D
hex 24 00 02 c2 00 3b 7a b3 70 00 02 97 be 7c 2b 71 f9 01 01 44
```

### 0x30 ATC_CONFIG

A controller's frequencies, facility and visibility range (C→S when they change; S→C for controllers in view). Its position travels in STATE datagrams. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `facility` | u8 | 0 OBS, 1 FSS, 2 DEL, 3 GND, 4 TWR, 5 APP, 6 CTR. |
| 3 | `range_nm` | vu | Visibility range in nm, 0..65535 (the server clamps). |
| 4 | `freqs` | list, 0..8 | Frequencies: |
| | `freqs.freq_khz` | vu | kHz, 1..999999: 122.800 MHz = 122800. |

FSD: The non-positional fields of `%`.

Example (`messages/30-atc-config.txt`, fixture `atc-config`): What `%EWR_P_APP:28550:5:150:...` implies.

```text
hex 30 00 02 48 72 7a 73 c7 32 05 96 01 01 a6 ec 07
```

### 0x31 VIS_CENTER

An additional visibility centre for multi-sector controllers. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `index` | u8 | Centre index, 0..15. |
| 3 | `lat_e7` | i32 | Latitude, degrees × 10^7 (±900000000). |
| 4 | `lon_e7` | i32 | Longitude, degrees × 10^7 (±1800000000). |

FSD: `'`.

Example (`messages/31-vis-center.txt`, fixture `vis-center`): Secondary visibility centre 1.

```text
FSD 'SAN_APP:1:32.7335700:-117.1896600
hex 31 00 01 3f 85 8f 11 b6 bf 01 13 82 bf 14 ba 26 46 e8
```

### 0x32 SECTOR_CLAIM

Claim ATC authority for a sector. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sector` | str TOKEN, 1..32 bytes | Sector id (for example `EGLL_TWR`). Ids starting with `~` are the server's own (its facility automation's leases): a claim of one is denied. |
| 2 | `facility` | u8 | Facility, 0..6. |
| 3 | `freq_khz` | vu | Primary frequency in kHz, 0 if none. |

Example (`messages/32-sector-claim.txt`, fixture `sector-claim`): Claim EGLL tower on 118.505.

```text
hex 32 08 45 47 4c 4c 5f 54 57 52 04 e9 9d 07
```

### 0x33 SECTOR_RELEASE

Give a sector up. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sector` | str TOKEN, 1..32 bytes | Sector id. |

Example (`messages/33-sector-release.txt`, fixture `sector-release`): Release it.

```text
hex 33 08 45 47 4c 4c 5f 54 57 52
```

### 0x34 SECTOR_RESULT

Outcome of a claim or release, or a change imposed by the server. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sector` | str TOKEN, 1..32 bytes | Sector id. |
| 2 | `result` | u8 | 1 granted, 2 denied, 3 released, 4 revoked, 5 held for resume. |
| 3 | `term` | u64 | Fencing term of the grant (increases with every new owner). |
| 4 | `owner` | u64 | Current owner session (on denial), else 0. |
| 5 | `message` | str TEXT, 0..256 bytes | Human-readable reason. |

Example (`messages/34-sector-result.txt`, fixture `sector-granted`): Granted in term 42.

```text
hex 34 08 45 47 4c 4c 5f 54 57 52 01 00 00 00 00 00 00 00 2a 00 00 00 00 00
hex 00 00 00 00
```

### 0x35 HANDOFF

ATC handoff of a target between two controllers. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `op` | u8 | 1 request, 2 accept, 3 refuse, 4 cancel. |
| 2 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 3 | `to` | u64 | Other controller. |
| 4 | `target` | u64 | Aircraft handed off. |

FSD: `$HO` (1), `$HA` (2), `#PC … CCP:HC` (3, 4).

Example (`messages/35-handoff.txt`, fixture `ho-request`): `$HO` from the docs.

```text
FSD $HOSAN_APP:LAX_35_CTR:ROU1887
hex 35 01 00 01 3f 85 8f 11 b6 bf 00 01 42 a4 d3 e2 5e f1 00 01 4c f8 77 c5
hex 8f 32
```

### 0x36 POINTOUT

Point a target out to another controller. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | u64 | Controller. |
| 3 | `target` | u64 | Aircraft pointed out. |

FSD: `#PC … CCP:PT`.

Example (`messages/36-pointout.txt`, fixture `pointout`): `#PC CCP PT`.

```text
FSD #PCSAN_APP:LAX_35_CTR:CCP:PT:ROU1887
hex 36 00 01 3f 85 8f 11 b6 bf 00 01 42 a4 d3 e2 5e f1 00 01 4c f8 77 c5 8f
hex 32
```

### 0x37 ATC_DATA

Shared ATC state about a target (tracking, labels, estimates) and controller-to-controller signals. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Usually ATC_NEARBY (`@94835`) or a controller. |
| 3 | `op` | u8 | Operation (see ATC operations), 1..22; 19..22 only to sessions with capability `ATC_TRACKS`. |
| 4 | `flags` | flags8 | Bit 0: the FSD form was `#PC CCP` rather than `$CQ` (a hint for adapters; ignored otherwise). |
| 5 | `target` | u64 | Aircraft the data is about, 0 for operations without one. |
| 6 | `args` | list, 0..16 | Remaining FSD fields. |
| | `args.arg` | str TEXT, 0..1024 bytes | One argument. |

FSD: `$CQ` to `@94835` and `#PC … CCP:<op>`.

Example (`messages/37-atc-data.txt`, fixture `cq-wh`): `$CQ` `WH`.

```text
FSD $CQSCT_S_APP:@94835:WH:N7938C
hex 37 00 02 43 ca 7e d3 d2 7b 08 01 00 00 02 7a a5 53 8f c6 50 00
```

### 0x38 SQUAWK_ASSIGN

Ask a pilot client to set its transponder code. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | u64 | Pilot. |
| 3 | `code` | u16 | Code as an octal value, 0..4095 (07777). |
| 4 | `flags` | flags8 | Bit 0: force (set it without asking). |

FSD: `$CQ … IPC:W:852:<code>`.

Example (`messages/38-squawk-assign.txt`, fixture `ipc`): Force squawk 4372.

```text
FSD $CQTOR_CTR:ACA365:IPC:W:852:4372
hex 38 00 01 3d 47 6d 2f 32 5d 00 02 82 1c 3c 50 5c a1 08 fa 01
```

### 0x39 TRACK

The shared ATC state of a target, as the server keeps it: owner, pending handoff, point-outs and the data controllers set. Sent to controllers with capability `ATC_TRACKS` when the target enters their view and after every change. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `target` | u64 | Aircraft. |
| 2 | `revision` | vu | Increases with every change (a receiver ignores a lower one than it has). |
| 3 | `writer` | u64 | Session whose change made this revision; 0 = the server. |
| 4 | `flags` | flags8 | Bit 0 `GONE`: the target left (between servers only; clients see `HANDLE_UNBIND`). Bit 1 `SNAPSHOT`: sent because the target entered the receiver's view, not for a change (an adapter replays it; changes it renders from the `ATC_DATA` that made them). |
| 5 | `owner` | u64 | Controller tracking it; 0 = untracked. |
| 6 | `owner_label` | str TOKEN, 0..16 bytes | The owner's callsign, empty when untracked (for receivers that do not see the owner). |
| 7 | `handoff_to` | u64 | Controller a handoff is offered to; 0 = none. |
| 8 | `temp_alt` | vu | Temporary (cleared) altitude in feet, 0 = none. |
| 9 | `final_alt` | vu | Final (requested or assigned) altitude in feet, 0 = none. |
| 10 | `beacon` | u16 | Assigned code as an octal value 0..4095 (07777), 65535 = none. |
| 11 | `voice` | str TOKEN, 0..8 bytes | Voice type (`v`, `r`, `t`), empty = unknown. |
| 12 | `scratchpad` | str TEXT, 0..64 bytes | Scratchpad. |
| 13 | `scratchpad2` | str TEXT, 0..64 bytes | Second scratchpad. |
| 14 | `global_data` | str TEXT, 0..256 bytes | Global data (`GD`). |
| 15 | `pointouts` | list, 0..8 | Point-outs: |
| | `pointouts.from` | u64 | Controller that pointed it out. |
| | `pointouts.to` | u64 | Controller it was pointed out to. |
| | `pointouts.status` | u8 | 1 pending, 2 accepted, 3 rejected. |
| 16 | `beacon_by` | u64 | Appended (optional): Session that set the assigned code (its `BEACON`, or the requester of a `CODE_REQUEST`); 0 = none or unknown. |

Example (`messages/39-track.txt`, fixture `track`): SAN_APP tracks ROU1887, offers it to LAX_35_CTR and has pointed it out to SAN_TWR.

```text
hex 39 00 01 4c f8 77 c5 8f 32 07 00 01 3f 85 8f 11 b6 bf 00 00 01 3f 85 8f
hex 11 b6 bf 07 53 41 4e 5f 41 50 50 00 01 42 a4 d3 e2 5e f1 f8 55 b8 91 02
hex 09 81 01 76 03 53 46 52 00 00 01 00 01 3f 85 8f 11 b6 bf 00 01 b6 ad eb
hex bc 93 7e 01
```

The server builds a track from every controller's `HANDOFF`, `POINTOUT`, `ATC_DATA` and `CODE_REQUEST`, v2 and plaintext FSD alike; see [Shared tracks](#shared-tracks).

### 0x3A CODE_REQUEST

Ask the server for a free transponder code for a target, from the controller's code banks. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `req_id` | vu | Chosen by the client, echoed in the result. |
| 2 | `target` | u64 | Aircraft the code is for. |
| 3 | `ranges` | list, 1..8 | Code banks to choose from, in order of preference: |
| | `ranges.first` | u16 | First code, octal value 0..4095. |
| | `ranges.last` | u16 | Last code (inclusive), not below `first`. |

Example (`messages/3a-code-request.txt`, fixture `code-request`): A code for ROU1887 from 4601-4677, else 0301-0377.

```text
hex 3a 01 00 01 4c f8 77 c5 8f 32 02 09 81 09 bf 00 c1 00 ff
```

The server picks the first code, in the order given, that no target's track and no aircraft's transponder uses, records it as the target's assigned code (as an `ATC_DATA` `BEACON` from the requester, which controllers in view and plaintext clients see) and answers `CODE_RESULT`.

### 0x3B CODE_RESULT

Answer to CODE_REQUEST. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `req_id` | vu | The request's. |
| 2 | `target` | u64 | The request's. |
| 3 | `code` | u16 | The code assigned, octal value 0..4095, or 65535 when none was free. |

Example (`messages/3b-code-result.txt`, fixture `code-result`): 4602 (4601 was taken).

```text
hex 3b 01 00 01 4c f8 77 c5 8f 32 09 82
```

### 0x3C FACILITY_DATA

A shared facility record: state the controllers of one facility share (surface track annotations, temporary data, strip bays, clearances) that the server keeps and relays without reading it. Clients write it; the server sends it to every session subscribed to the facility. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `facility` | str TOKEN, 1..32 bytes | Facility id (an airport, a terminal facility, a centre). |
| 2 | `kind` | u8 | Record kind, 1..255, chosen by the clients that use it (opaque to the server, but for the kinds its facility automation writes: see [Shared facility data](#shared-facility-data)). |
| 3 | `key` | str TOKEN, 0..64 bytes | Record key within the facility and kind. |
| 4 | `revision` | vu | The server's: increases with every change. Clients send 0. |
| 5 | `writer` | u64 | Session whose change made this revision; 0 = the server. Clients send 0. |
| 6 | `subject` | u64 | A session the record is about; the record ends when that session leaves for good. 0 = none. |
| 7 | `flags` | flags8 | Bit 0 `DELETE`: the record is gone (value empty). Bit 1 `SNAPSHOT`: sent because the receiver subscribed, not for a change. |
| 8 | `value` | bytes, 0..6144 | The record, opaque to the server. |

Example (`messages/3c-facility-data.txt`, fixture `facdata-write`): SAN_TWR writes a record about ROU1887 for KSAN (the client's form).

```text
hex 3c 04 4b 53 41 4e 01 06 30 78 31 38 38 37 00 00 00 00 00 00 00 00 00 00
hex 01 4c f8 77 c5 8f 32 00 07 93 01 a3 53 46 52 c2
```

Needs capability `FACILITY_DATA`. The server takes a record from a controller (at most 10 a second, bursts of 100), gives it the next revision and the writer's session, keeps it (last writer wins) and sends it to every session subscribed to its facility, the writer included. A `DELETE` removes it. See [Shared facility data](#shared-facility-data).

### 0x3D FACILITY_SUBSCRIBE

Choose the facilities whose records this session receives. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `facilities` | list, 0..16 | Facility ids (the whole set; an empty list ends every subscription): |
| | `facilities.facility` | str TOKEN, 1..32 bytes | Facility id. |

Example (`messages/3d-facility-subscribe.txt`, fixture `facsub`): Records of KSAN and ZLA.

```text
hex 3d 02 04 4b 53 41 4e 03 5a 4c 41
```

The server answers with every record of each facility newly in the set (flag `SNAPSHOT`), then sends their changes as they happen.

### 0x3E FILE_REQUEST

Ask for part of one of the server's facility data files, by its content hash. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `req_id` | vu | Chosen by the client, echoed in every `FILE_DATA` of the answer. |
| 2 | `hash` | fix[32] | SHA-256 of the file; all zero: the manifest (every file's hash, size and path). |
| 3 | `offset` | vu64 | First byte wanted. |
| 4 | `length` | vu | Bytes wanted from `offset`, 1..262144 (fewer come at the end of the file). |

Example (`messages/3e-file-request.txt`, fixture `file-request-manifest`): The manifest, first 64 KiB.

```text
hex 3e 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
hex 00 00 00 00 00 00 00 00 00 00 00 80 80 04
```

Needs capability `FACILITY_FILES`, and is accepted before `LOGIN` too (a client fetches the data it needs to start). The server answers with `FILE_DATA` chunks covering the range in order. See [Facility data files](#facility-data-files).

### 0x3F FILE_DATA

Part of a facility data file. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `req_id` | vu | The request's. |
| 2 | `hash` | fix[32] | The file's SHA-256 (for a manifest request, the manifest's own). |
| 3 | `size` | vu64 | Size of the whole file. |
| 4 | `offset` | vu64 | Where `data` starts. |
| 5 | `flags` | flags8 | Bit 0 `NOT_FOUND`: no file has that hash now (the data changed; fetch the manifest again); `data` empty. |
| 6 | `data` | bytes, 0..6144 | The bytes. |

Example (`messages/3f-file-data.txt`, fixture `file-data`): The last 3 bytes of a 6147-byte file.

```text
hex 3f 02 68 9f fe 32 2a b6 bb fe b4 57 a2 ae d6 ee da e7 c8 87 06 c3 30 f7
hex 96 b2 b3 5f 5b 39 08 69 d8 3d 83 30 80 30 00 03 5a 4c 41
```

### 0x40 FLIGHT_PLAN

File, amend, or deliver a flight plan. The server stores it against the subject's account and label, and attaches it again (filed anew to controllers) when that account comes online with that label within the relink window. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `op` | u8 | 1 file, 2 amend, 3 result (the server delivering a plan: query answer or relay), 4 withdrawn (the plan ended; to sessions with capability `NAS` only). |
| 2 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 3 | `to` | dest | SERVER, a session, ALL_ATC (`*A`) or ATC_NEARBY. |
| 4 | `subject` | u64 | Aircraft the plan belongs to. |
| 5 | `revision` | vu | Server-assigned revision, 0 from clients. |
| 6 | `rules` | str TEXT, 0..4 bytes | Flight rules (I, V, D, S). |
| 7 | `aircraft` | str TEXT, 0..64 bytes | Aircraft type / equipment (`H/B772/L`). |
| 8 | `tas` | str TEXT, 0..8 bytes | Filed true airspeed. |
| 9 | `dep` | str TEXT, 0..8 bytes | Departure aerodrome. |
| 10 | `dep_time` | str TEXT, 0..8 bytes | Estimated departure time. |
| 11 | `act_dep_time` | str TEXT, 0..8 bytes | Actual departure time. |
| 12 | `alt` | str TEXT, 0..16 bytes | Cruise altitude. |
| 13 | `dest` | str TEXT, 0..8 bytes | Destination aerodrome. |
| 14 | `hrs_enroute` | str TEXT, 0..4 bytes | Hours en route. |
| 15 | `min_enroute` | str TEXT, 0..4 bytes | Minutes en route. |
| 16 | `hrs_fuel` | str TEXT, 0..4 bytes | Hours of fuel. |
| 17 | `min_fuel` | str TEXT, 0..4 bytes | Minutes of fuel. |
| 18 | `alternate` | str TEXT, 0..8 bytes | Alternate aerodrome. |
| 19 | `remarks` | str TEXT, 0..1024 bytes | Remarks. |
| 20 | `route` | str TEXT, 0..2048 bytes | Route. |
| 21 | `label` | str TOKEN, 0..10 bytes | Appended (optional): The subject's callsign, empty if not given. The server fills it in every delivery; a controller amending by callsign sends subject 0 and the callsign here. |

FSD: `$FP` (file / result) and `$AM` (amend). Plan fields stay text so every FSD value survives; op 4 has no FSD form.

Example (`messages/40-flight-plan.txt`, fixture `fp-file`): A pilot files (to SERVER): op 1.

```text
FSD $FPAAL152:SERVER:I:H/B772/L:487:KLAX:250:250:35000:KDFW:2:40:4:5:KOKC:PBN/A1B1D1S2T1 DOF/250111 REG/N755SB EET/KZAB0032 KZFW0138 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/:DOTSS2 CNERY BLH J169 TFD J50 SSO J4 INK GEEKY BOOVE7
hex 40 01 00 02 a9 dc d8 96 13 a3 00 00 02 a9 dc d8 96 13 a3 00 01 49 08 48
hex 2f 42 37 37 32 2f 4c 03 34 38 37 04 4b 4c 41 58 03 32 35 30 03 32 35 30
hex 05 33 35 30 30 30 04 4b 44 46 57 01 32 02 34 30 01 34 01 35 04 4b 4f 4b
hex 43 5e 50 42 4e 2f 41 31 42 31 44 31 53 32 54 31 20 44 4f 46 2f 32 35 30
hex 31 31 31 20 52 45 47 2f 4e 37 35 35 53 42 20 45 45 54 2f 4b 5a 41 42 30
hex 30 33 32 20 4b 5a 46 57 30 31 33 38 20 4f 50 52 2f 41 41 4c 20 50 45 52
hex 2f 44 20 52 4d 4b 2f 54 43 41 53 20 53 49 4d 42 52 49 45 46 20 2f 56 2f
hex 35 44 4f 54 53 53 32 20 43 4e 45 52 59 20 42 4c 48 20 4a 31 36 39 20 54
hex 46 44 20 4a 35 30 20 53 53 4f 20 4a 34 20 49 4e 4b 20 47 45 45 4b 59 20
hex 42 4f 4f 56 45 37
```

Server behavior: an amendment (op 2) with subject 0 names its aircraft by `label`. A pilot online
with that callsign gets the amendment; otherwise the server keeps the plan for the callsign under a
subject id of its own and delivers it to every controller as op 3 to ALL_ATC (with the label), the
sender included, so it learns the id. Controllers amend it by that id or the callsign. When a pilot
connects with the callsign the plan becomes the pilot's (filed anew, op 1) and the kept plan ends with
op 4 for its id; one nobody claims ends the same way after the relink window. Sessions with capability
`NAS` also get op 4 when a pilot has left for good (its plan is no longer anyone's). Plaintext
controllers see kept plans as `$AM` to the callsign, and their own `$AM` to a callsign nobody online
uses makes or changes a kept plan.

### 0x41 FLIGHT_PLAN_QUERY

Ask the server for a session's flight plan. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `subject` | u64 | Aircraft; 0 (from a controller or observer with capability `NAS`): every plan on the network. |

FSD: `$CQ … SERVER:FP:<callsign>`. Answer: FLIGHT_PLAN op 3, or ERROR 8 with the subject. Subject 0: one op 3 per plan the servers keep (their pilots', and plans kept for aircraft not connected); no FSD form.

Example (`messages/41-flight-plan-query.txt`, fixture `fp-query`): `$CQ … FP` from the docs.

```text
FSD $CQSAN_GND:SERVER:FP:JBU325
hex 41 00 01 aa cb ed d6 db 49 00 02 97 be 7c 2b 71 f9
```

### 0x48 METAR_REQUEST

Ask for a METAR. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `station` | str TOKEN, 1..8 bytes | ICAO station. |

FSD: `$AX … SERVER:METAR:<station>`.

Example (`messages/48-metar-request.txt`, fixture `metar-request`): `$AX` from the docs.

```text
FSD $AXSAN_GND:SERVER:METAR:KSAN
hex 48 00 01 aa cb ed d6 db 49 04 4b 53 41 4e
```

### 0x49 METAR

A METAR for this client. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `station` | str TOKEN, 0..8 bytes | Station, empty if unknown (FSD does not carry it). |
| 2 | `text` | str TEXT, 0..1024 bytes | The report. |

FSD: `$ARserver:<self>:METAR:<text>`. No report: ERROR 9.

Example (`messages/49-metar.txt`, fixture `metar`): A METAR (the station is not in the FSD form).

```text
FSD $ARserver:SAN_GND:METAR:KSAN 092351Z 30003KT 10SM CLR 18/05 A3008 RMK AO2 SLP185 T01830050 10211 20172 55001 $
hex 49 00 56 4b 53 41 4e 20 30 39 32 33 35 31 5a 20 33 30 30 30 33 4b 54 20
hex 31 30 53 4d 20 43 4c 52 20 31 38 2f 30 35 20 41 33 30 30 38 20 52 4d 4b
hex 20 41 4f 32 20 53 4c 50 31 38 35 20 54 30 31 38 33 30 30 35 30 20 31 30
hex 32 31 31 20 32 30 31 37 32 20 35 35 30 30 31 20 24
```

### 0x50 DEVICE_KEY_REGISTER

Register a device identity key to the account (after a password or token login). Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `key` | fix[32] | Ed25519 public key. |
| 2 | `name` | str TEXT, 0..32 bytes | Device name for the user's key list. |
| 3 | `proof` | fix[64] | Signature by the key over the transport handshake hash (proof of possession). |

Example (`messages/50-device-key-register.txt`, fixture `device-key`): Register a device key.

```text
hex 50 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f 20 21 22 23 24 25 26
hex 27 28 29 2a 2b 2c 2d 2e 2f 07 48 6f 6d 65 20 50 43 40 41 42 43 44 45 46
hex 47 48 49 4a 4b 4c 4d 4e 4f 50 51 52 53 54 55 56 57 58 59 5a 5b 5c 5d 5e
hex 5f 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76
hex 77 78 79 7a 7b 7c 7d 7e 7f
```

Server behavior: the proof is checked against the handshake hash of the connection the message
arrived on; the key is stored against the account and bound to its current credential epoch (a
password change retires it). `DEVICE_KEY_RESULT.result` is 0, `SYNTAX` (4) for a malformed key or
name, `AUTH_FAILED` (6) for a bad proof or an account the server's store does not hold,
`SERVER_FULL` (12) for a new key when the account already holds as many as the server keeps
(openfsd: 16 of its current credential epoch; registering one of them again is not refused),
`RATE_LIMITED` (32) after four registrations in one session, `UNAVAILABLE` (37) when the store
cannot write, or `INTERNAL` (41). A later `LOGIN` with auth 3 succeeds while
the key is stored and the epoch unchanged; otherwise it fails with `AUTH_FAILED` and the client
logs in with its password again.

A session that registered a key, or logged in with auth 3, has proven a device key: only such a
session can take part in peer to peer ([p2p.md](p2p.md)). A client registers its key only once the
user takes part (a client set to Off sends nothing for P2P).

### 0x51 DEVICE_KEY_RESULT

Answer to DEVICE_KEY_REGISTER. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `result` | u8 | 0 registered, else an error code. |
| 2 | `key` | fix[32] | The key concerned. |

Example (`messages/51-device-key-result.txt`, fixture `device-key-ok`): Registered.

```text
hex 51 00 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f 20 21 22 23 24 25
hex 26 27 28 29 2a 2b 2c 2d 2e 2f
```

### 0x52 P2P_PREFS

The user's peer-to-peer choice (asked once, changeable at any time). Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `mode` | u8 | 0 off, 1 my group, 2 nearby (vetted). |
| 2 | `group` | str TOKEN, 0..32 bytes | Group code the user shares with the members of their group (a formation, a squadron); empty for none. Required for mode 1. |

Example (`messages/52-p2p-prefs.txt`, fixture `p2p-nearby`): Nearby (vetted) peers, no group.

```text
hex 52 02 00
```

### 0x53 PEER_TICKET_REQUEST

Ask for a peering ticket with a session in close range now (the server also issues tickets on its own). Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `peer` | u64 | Session to peer with. |

Example (`messages/53-peer-ticket-request.txt`, fixture `ticket-request`): Ask to peer with N172SP.

```text
hex 53 00 02 58 63 df 36 32 95
```

### 0x54 PEER_TICKET

A peering ticket, sent to both peers; re-sent with the same id and a later `not_after` to renew it. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `ticket_id` | u64 | Ticket id (random, never 0). |
| 2 | `not_before` | u32 | Valid from (Unix time, seconds). |
| 3 | `not_after` | u32 | Valid until (Unix time, seconds; minutes later). |
| 4 | `session_a` | u64 | First peer: the Noise IK initiator. |
| 5 | `key_a` | fix[32] | First peer's transport static key (X25519), as it proved it in its own handshake with the server. |
| 6 | `session_b` | u64 | Second peer: the responder. |
| 7 | `key_b` | fix[32] | Second peer's transport static key (X25519). |
| 8 | `allowed` | vu64 | Bit n set: datagram type n may flow between the peers (STATE only: 0x02). |
| 9 | `sig` | fix[64] | Core signature (Ed25519) over the message bytes before this field; nothing may follow it (a ticket with extension bytes is invalid). |

Example (`messages/54-peer-ticket.txt`, fixture `ticket`): A 5-minute ticket for STATE datagrams only.

```text
hex 54 11 22 33 44 55 66 77 88 6b 49 d2 00 6b 49 d3 2c 00 02 7a a5 53 8f c6
hex 50 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f 20 21 22 23 24 25 26
hex 27 28 29 2a 2b 2c 2d 2e 2f 00 02 58 63 df 36 32 95 a0 a1 a2 a3 a4 a5 a6
hex a7 a8 a9 aa ab ac ad ae af b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 ba bb bc bd be
hex bf 02 40 41 42 43 44 45 46 47 48 49 4a 4b 4c 4d 4e 4f 50 51 52 53 54 55
hex 56 57 58 59 5a 5b 5c 5d 5e 5f 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d
hex 6e 6f 70 71 72 73 74 75 76 77 78 79 7a 7b 7c 7d 7e 7f
```

### 0x55 PEER_TICKET_REVOKE

A ticket ends early; peers drop the link. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `ticket_id` | u64 | Ticket id. |
| 2 | `reason` | u8 | 0 ended (no reason given: what the other peer did is never disclosed), 1 expired, 2 out of range, 3 you blocked the peer, 4 you were banned, 5 your setting changed. |

Example (`messages/55-peer-ticket-revoke.txt`, fixture `ticket-revoke`): Revoked: out of range.

```text
hex 55 11 22 33 44 55 66 77 88 02
```

### 0x56 RENDEZVOUS

Candidate addresses: a client reports its local ones (ticket 0), the server sends each peer the other's. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `ticket_id` | u64 | Ticket the addresses are for, 0 for the client's own report. |
| 2 | `addrs` | list, 0..4 | Addresses, IPv6 first: |
| | `addrs.family` | u8 | 4 or 6. |
| | `addrs.addr` | bytes, 4..16 | 4 bytes (IPv4) or 16 (IPv6), network order. |
| | `addrs.port` | u16 | UDP port. |

Example (`messages/56-rendezvous.txt`, fixture `rendezvous`): The peer's IPv6 and IPv4 candidates.

```text
hex 56 11 22 33 44 55 66 77 88 02 06 10 20 01 0d b8 00 00 00 00 00 00 00 00
hex 00 00 00 07 c3 cb 04 04 cb 00 71 07 c3 cb
```

### 0x57 PEER_STATUS

How a ticketed peer reaches this client: lets the server stop counting a directly connected peer as an observer of this client's own aircraft. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `ticket_id` | u64 | Ticket id. |
| 2 | `path` | u8 | 0 connecting, 1 direct (receiving the peer's state peer to peer), 2 relayed (direct failed: the server path carries it), 3 closed. |

Example (`messages/57-peer-status.txt`, fixture `peer-direct`): Receiving the peer directly.

```text
hex 57 11 22 33 44 55 66 77 88 01
```

### 0x58 PEER_SAMPLE

A state a peer sent directly, reported for the server's spot check against that peer's own uplink. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `ticket_id` | u64 | Ticket id. |
| 2 | `state` | bytes, 6..101 | A STATE body with exactly one full record, handle 0, as the peer sent it. |

Example (`messages/58-peer-sample.txt`, fixture `peer-sample`): A state N172SP sent peer to peer, for the spot check.

```text
hex 58 11 22 33 44 55 66 77 88 21 40 42 0f 00 01 00 01 e8 03 63 f0 d8 3a 5d
hex 35 ab 85 cb 40 be 10 c8 af 8e 07 13 b0 ea 01 bf b8 02 00
```

### 0x59 USER_BLOCK

Block (or unblock) the account behind a session for peer to peer: no ticket is ever issued between the two accounts again. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `subject` | u64 | Session whose account is blocked. |
| 2 | `block` | u8 | 1 block, 0 unblock. |

Example (`messages/59-user-block.txt`, fixture `user-block`): Block the account flying N172SP.

```text
hex 59 00 02 58 63 df 36 32 95 01
```

### 0x7F TUNNEL

Legacy tunnel: an FSD line the catalog does not model, carried verbatim. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `flags` | flags8 | Bit 0 header mode (from/to taken out of the line), bit 1 the line had fields after `to`. |
| 2 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 3 | `to` | dest | Recipient; SERVER in raw mode. |
| 4 | `tag` | str TOKEN, 0..3 bytes | FSD prefix (`#PC`, `$PI`, ...); empty in raw mode. |
| 5 | `body` | str LINE, 0..4096 bytes | Header mode: the line after `<to>:`; raw mode: the whole line. Opaque bytes, no CR, LF or NUL. |

FSD: Any line not modelled, or modelled but not reproduced byte for byte.

Example (`messages/7f-tunnel.txt`, fixture `tunnel-wx`): `#WX` (not modelled): header mode.

```text
FSD #WXAAL365:SERVER:KDFW
hex 7f 03 00 02 e5 cb d6 b8 4e 3a 00 03 23 57 58 04 4b 44 46 57
```

<!-- catalog:end -->

## Query kinds

`QUERY` and `REPLY` carry every FSD client query type ([Client Query Types](protocol.md#client-query-types))
in one shape. `kind` names the type; `target` is the session a type is about (FSD puts its
callsign in a payload field, which is taken out of `args`); `args` are the remaining FSD fields. A
**tail** argument is the rest of the FSD line, colons included.

| Kind | FSD type | Query target / tail | Reply target / tail | Native form |
|---|---|---|---|---|
| 0 | any other (in `name`) | – | – | – |
| 1 | `ATC` | arg 0 / – | arg 1 / – | |
| 2 | `CAPS` | – | – | |
| 3 | `C?` | – | – | |
| 4 | `RN` | – | – | |
| 5 | `SV` | – | – | |
| 6 | `ATIS` | – | – / arg 1 | replies are [`ATIS`](#0x24-atis) messages |
| 7 | `IP` | – | – | |
| 8 | `INF` | – / arg 0 | – / arg 0 | |
| 9 | `FP` | arg 0 / – | – | [`FLIGHT_PLAN_QUERY`](#0x41-flight_plan_query) |
| 10 | `IPC` | – | – | [`SQUAWK_ASSIGN`](#0x38-squawk_assign) |
| 11 | `ACC` | – / arg 0 | – / arg 0 | |
| 12 | `NEWINFO` | – | – | |
| 13 | `NEWATIS` | – | – | |
| 14 | `SIMDATA` | – | – | |
| 15 | `VERSION` | – | – | native only: asked of the server (`to` SERVER) about `target`; the server answers with args `name`, `version` (from the target's `CLIENT_INFO`, or a plaintext client's `$ID`) |

A query whose target is not a session the sender can see, or whose fields do not fit the kind, still
travels: generically (`kind` 0) or through the tunnel.

## ATC operations

[`ATC_DATA`](#0x37-atc_data) carries the shared ATC state FSD sends as `$CQ` to `@94835` and as
`#PC … CCP:<op>` ([ATC Shared State](protocol.md#atc-shared-state-pc)). The target aircraft is always
FSD argument 0 when the operation has one.

| Op | Name | FSD `$CQ` | FSD `#PC CCP` | Target | Tail |
|---|---|---|---|---|---|
| 1 | WHO_HAS | `WH` | – | yes | – |
| 2 | I_HAVE | – | `IH` | yes | – |
| 3 | INIT_TRACK | `IT` | – | yes | – |
| 4 | DROP_TRACK | `DR` | – | yes | – |
| 5 | TRACK_ACCEPTED | `HT` | – | yes | – |
| 6 | TEMP_ALT | `TA` | `TA` | yes | – |
| 7 | FINAL_ALT | `FA` | `FA` | yes | – |
| 8 | BEACON | `BC` | `BC` | yes | – |
| 9 | SCRATCHPAD | `SC` | `SC` | yes | arg 0 |
| 10 | VOICE_TYPE | `VT` | `VT` | yes | – |
| 11 | GLOBAL_DATA | `GD` | `GD` | yes | arg 0 |
| 12 | ESTIMATE | `EST` | – | yes | arg 3 |
| 13 | PUSH_DEP | – | `DP` | yes | – |
| 14 | STRIP | – | `ST` | yes | – |
| 15 | RELIEF | `BY` | – | – | – |
| 16 | RELIEF_CANCEL | `HI` | – | – | – |
| 17 | HELP | `HLP` | – | – | arg 0 |
| 18 | HELP_CANCEL | `NOHLP` | – | – | arg 0 |
| 19 | SCRATCHPAD2 | – | – | yes | arg 0 |
| 20 | POINTOUT_ACCEPT | – | – | yes | – |
| 21 | POINTOUT_REJECT | – | – | yes | – |
| 22 | POINTOUT_RECALL | – | – | yes | – |

Operations 19 to 22 have no FSD form: plaintext clients never see them, and a session sends or
receives them only with capability `ATC_TRACKS` (the server refuses them from others with `ERROR`
33). `SCRATCHPAD2` sets the second scratchpad. The point-out answers go to the controller that
pointed the target out (`dest` = that session), from the one it was pointed out to; the recall goes
the other way.

Flag bit 0 (`FSD_PC`) records which FSD form an operation that has both came from, so an adapter
renders it the same way; native clients send 0 and receivers otherwise ignore it.

## Shared tracks

FSD leaves the ATC state of an aircraft with the controllers: each client keeps its own copy from
the `$CQ`/`#PC` lines it hears, so a controller who logs in late, or who was out of range when a
line went out, does not know who tracks an aircraft or what its scratchpad says. The v2 server keeps
that state, one **track** per aircraft, and gives it to controllers that ask for it with capability
`ATC_TRACKS` (bit 8).

**What feeds it.** Every controller's coordination, whatever its client: v2 `HANDOFF`, `POINTOUT`,
`ATC_DATA` and `CODE_REQUEST`, and the same lines from plaintext FSD controllers (`$HO`, `$HA`,
`#PC … HC`/`PT`, `$CQ … @94835` and `#PC … CCP`). The rules are FSD's: the last writer wins and the
server refuses nobody; clients keep enforcing their own rules (who may set a scratchpad, accept a
handoff, and so on). The one rule the server applies is that a `DROP_TRACK` from anyone but the
owner changes nothing.

| Input | Effect on the track |
|---|---|
| `INIT_TRACK`, `I_HAVE`, `TRACK_ACCEPTED`, `HANDOFF` accept | the sender owns it; a pending handoff ends |
| `HANDOFF` request | `handoff_to` set (an untracked target is owned by the sender first) |
| `HANDOFF` refuse or cancel | `handoff_to` cleared |
| `DROP_TRACK` from the owner | untracked, the pending handoff ends |
| `TEMP_ALT`, `FINAL_ALT` | feet, or `FLnnn` as hundreds of feet; anything else clears it |
| `BEACON` | four octal digits; anything else clears it. `beacon_by` names the sender (for `CODE_REQUEST`, the requester) |
| `SCRATCHPAD`, `SCRATCHPAD2`, `VOICE_TYPE`, `GLOBAL_DATA` | the text (empty clears it) |
| `POINTOUT` | a pending point-out from the sender to the receiver |
| `POINTOUT_ACCEPT`, `POINTOUT_REJECT`, `POINTOUT_RECALL` | that point-out accepted, rejected or removed |

**What a controller gets.** A session with `ATC_TRACKS` receives `TRACK` with flag `SNAPSHOT` when a
target with a track enters its view (right after the target's `HANDLE_BIND`), and `TRACK` without it
after every change while the target is in view, alongside the message that made the change. A
client keeps the highest `revision` it has. A track with nothing in it (no owner, no data, no
point-outs) is deleted; receivers learn that as a `TRACK` with every field empty, and forget its
revision with it: the next track for that target starts again from revision 1.

**When people leave.** When the owner leaves for good (a logoff, a kill, or the end of its resume
window), its tracks become untracked; handoffs offered to it and point-outs from or to it end. When
the target leaves for good, its track is deleted. A session that drops and resumes keeps both.

**Codes.** `CODE_REQUEST` asks for a free code from the controller's banks. The server picks the
first code, in the order of the banks, that no other track or plan holds and no other aircraft squawks, skipping
0000, 1200, 2000, 7000, 7500, 7600, 7700 and 7777. A target already holding a code from the banks
keeps it. The code is recorded as a `BEACON` from the requester, so every controller in view sees
it, plaintext ones as `$CQ … BC`. For a kept plan the automation reserves the code under the
plan's callsign and assigns it to the aircraft on connection. On a network of edges the request
for a kept plan goes to the edge holding the ARTCC automation lease. The answer is `CODE_RESULT` (65535
when no code is free or the server could not reserve it).

**Between servers.** On a network of edges, every change goes from the edge where it was made to
every other edge as a `TRACK`; each edge keeps a copy of every track and takes one with a higher
revision (equal revisions: the higher writer). Codes are unique among the tracks an edge knows, so
two controllers on different edges asking within the same moment can be given the same code.

## Flight plans for aircraft not connected

A controller may file or amend a plan for a callsign no aircraft uses yet: `FLIGHT_PLAN` operation
`AMEND` with `subject` 0 and `label` the callsign (a plaintext controller: `$AM` to that callsign).
If an aircraft with that callsign is online the plan is its own, as if amended by session. Otherwise
the server **keeps** it under a subject id of its own and sends it, operation `RESULT` with the
label, to every controller and observer, the sender included (that is how the sender learns the id);
plaintext controllers see `$AM` from the sender on that edge and from `server` on other edges. Later amendments by callsign or by
that id change it. A server keeps a limited number (4096) and answers `ERROR` `SERVER_FULL` past it.

When an aircraft with the callsign connects, v2 or plaintext, the kept plan becomes its plan (filed
anew under the aircraft's session, `$FP` to plaintext controllers) and the kept one ends. A kept
plan nobody claims ends after the server's plan relink window. The store preserves its subject,
revision and last change across restarts, so a restart leaves the deadline unchanged. When a kept plan ends, and when an
aircraft leaves for good, sessions with capability `NAS` get `FLIGHT_PLAN` operation `WITHDRAWN` for
its subject; other clients do not.

`FLIGHT_PLAN_QUERY` with `subject` 0 from a non-pilot with capability `NAS` asks for every plan: the
server sends each plan it knows (aircraft and kept), as operation `RESULT` with the label. On a
network of edges each edge answers for its own aircraft and plans; kept plans travel between edges
as `RESULT` to `ALL_ATC` (refreshed every minute) and `WITHDRAWN`.

## Shared facility data

Some state belongs to a facility rather than to one aircraft or one controller: the annotations a
surface display puts on its targets, temporary map data, a tower's strip bays, departure clearances.
FSD has no messages for it, so every client keeps its own. The v2 server keeps it for the clients
that want it as **records**. Each has a facility id, a kind and a key
chosen by the clients that use them, and an opaque value up to 6144 bytes. Sessions ask for it with
capability `FACILITY_DATA` (bit 9); controllers may write and subscribe, observers may subscribe and
write only records about themselves (`subject` their own session, and not a record another session's).

**Active positions.** Clients setting `POSITION` (bit 12) and `FACILITY_DATA` send `ATC_CONFIG`
after resolving their label. That is when the server introduces them to plaintext clients.
Controllers start inactive. To activate, send a nonzero facility allowed by the controller's
rating, then write the session's position (kind 20) with its primary position active. The key
is the session id in 16 hexadecimal digits, the subject is the session, and the facility is
the ARTCC. A position can be updated or deleted only by its own session. Its value is a
MessagePack array with the following fields.

| Index | Type | Meaning |
|---|---|---|
| 0 | integer | Version 1 |
| 1 | boolean | Active, matching the primary position |
| 2 | integer | Controller (0), observer (1), student (2) or instructor (3) |
| 3 | integer | Rating |
| 4 | unsigned integer | Network time in ms |
| 5, 6 | strings | Session label and real name |
| 7 | array | Primary position, then up to eight secondary positions |
| 8 | array | Optional surface display facility ids |

Each position lists primary and active flags, subset or nil, facility and position ids, position
and facility names, type, radar facility, sector, radio name, handoff string, NAS id, callsign,
frequency in Hz, track ids and a reserved nil. Readers ignore trailing fields.

Facility 0, an inactive update or a deletion ends control. The session can read and subscribe,
message other sessions and update its own position. Observers always stay inactive. Control
writes, radio transmissions and other record changes while inactive receive `NOT_AUTHORIZED`.
Clients and servers without `POSITION` keep the earlier role-based behavior.

**Writing.** A controller sends `FACILITY_DATA` with `revision` and `writer` 0. The server gives the
record the next revision and the writer's session, keeps it (the last writer wins), and sends it to
every session subscribed to its facility, the writer included, so every client ends up applying
changes in the server's order. `DELETE` removes it. A session may write 10 records a second (bursts of 100) and is refused
past that with `ERROR` `RATE_LIMITED`, like any other write. A server keeps a limited number of
records per facility and in all (server settings; 4096 and 65536 by default) and refuses a new
record past that with `ERROR` `RATE_LIMITED`.

**Reading.** `FACILITY_SUBSCRIBE` names the facilities whose records a session receives (up to 16;
each one replaces the set before). For every facility new to the set the server first sends each
record it has, with flag `SNAPSHOT`. A client that applied a write of its own before the server
refused it gets back in step by subscribing to an empty set, then to its set again, and keeping only
the records that arrive.

**Records the server writes.** A server may publish records of its own, with `writer` 0, from data
it has and clients do not: the weather radar picture of a facility (kind 40; see the
[server](v2-server.md#weather-radar)), and the results of the facility automation it runs for the
facilities in its [facility data](v2-server.md#facility-data): terminal radar line numbers, conflict
alerts, approach spacing and coasting tracks (kinds 31 to 34); en route computer ids and conflict
alerts (kinds 28 and 38) and the codes of plans kept for aircraft not connected (kind 16); surface
hold bars, safety alerts and coasting tracks (kinds 8, 9, 11 and 14); strip printing and departure
clearance lists (kinds 15 and 17). Clients trust a record of those kinds only with writer 0. Some
other kinds both write: the server writes en route tracks apart from their targets (kind 39) and the
strips it prints (kind 10) beside the clients' own.

An en route flight plan transfer makes an existing plan visible at the receiving centre
outside its normal coverage. The record ends when the aircraft leaves. Older clients
ignore it and continue to apply their normal plan filters.

| Field | Flight plan transfer |
|---|---|
| Facility and kind | Receiving ARTCC and 21 |
| Key | Aircraft callsign |
| Writer and subject | Sending controller and aircraft session |
| Value | Aircraft session ID in 16 lower-case ASCII hexadecimal digits |

The server records a reached altitude once a target comes within 200 feet of its
assignment. The record persists if the aircraft later drifts from that level. Changing or
removing the assignment clears it. New displays learn it in the subscription snapshot.

| Field | Reached altitude |
|---|---|
| Facility and kind | ARTCC and 19 |
| Key | Target session ID in 16 lower-case hexadecimal digits |
| Writer and subject | Zero and the target session |
| Value | MessagePack unsigned integer, assigned altitude in feet |

A controller can select a shared departure clearance configuration (kind 18). The record's
facility is the ARTCC, its key is the airport facility ID and its subject is zero. The value
is a MessagePack array. Readers ignore trailing fields. Older displays ignore this kind.

| Index | Type | Meaning |
|---|---|---|
| 0 | string | Operating configuration ID, empty for the base list |
| 1 | string | Temporary departure frequency in MHz, empty to use the facility defaults |

The server relays this configuration like any other controller record.
The server publishes such a record again if a client overwrites or deletes it, and refuses client
writes of the automation's kinds (`ERROR` `NOT_AUTHORIZED`) for a facility whose automation it runs.

**When people leave.** A record may name a `subject` session (the aircraft an annotation is about).
When that session leaves for good, the server deletes the record and tells subscribers. A session
that drops and resumes keeps its records; one that resumes on a new connection subscribes again.

**Between servers.** On a network of edges, every change goes from the edge where it was made to
every other edge; each keeps a copy of every record and takes one with a higher revision (equal
revisions: the higher writer). The edge that made the latest change of a record sends it again every
minute, so an edge that starts later catches up.

## Facility data files

A server that has [facility data](v2-server.md#facility-data) (the facility documents, navigation and
aircraft data and map files its operator placed on it) offers them to clients with capability
`FACILITY_FILES` (bit 11), so a client needs no copy of its own. Files are addressed by content: the
**manifest** lists every file as a line `<SHA-256 in hex> <size> <path>`, sorted by path, after a first
line `openfsd-facility-files 1`. A client asks for the manifest with `FILE_REQUEST` naming the hash of
zeros, then for the files it needs by their hashes, and keeps what it fetched by hash: a file whose
hash it already has needs no transfer.

`FILE_REQUEST` asks for up to 256 KiB from an offset; the server answers with `FILE_DATA` chunks of at
most 6144 bytes covering the range in order, each naming the file's hash and size. A request for a hash
no file has (the operator changed the data meanwhile) is answered with one `FILE_DATA` flagged
`NOT_FOUND`; the client fetches the manifest again. A client may send `FILE_REQUEST` before `LOGIN`
(after `CLIENT_INFO` with the capability), so it can fetch what it needs before it knows who will log
in; such a connection stays open while it keeps fetching (up to 30 minutes), and closes after the
login timeout once it stops. The server limits each connection to about 2 MiB a second and four
requests at a time, and answers a request past that with `ERROR` `RATE_LIMITED`.

## Datagram type registry

State datagrams carry a type byte and a body (framing in [transport](protocol-v2-transport.md)).
This page assigns the types; [motion](protocol-v2-motion.md) defines the bodies.

| Type | Name | Direction | Purpose |
|---|---|---|---|
| `0x00` | – | – | reserved, never sent |
| `0x01` | `STATE` | sender → edge → receivers; peer → peer | motion state of the sender's own aircraft or ATC position (sent by its owner), or of the sessions bound to handles (sent by the server) |
| `0x02` | `DEMAND` | edge → sender | the precision and rate ceiling the sender currently owes (its nearest observer's tier) |
| `0x03`–`0x3F` | – | – | reserved for this registry |
| `0x40`–`0x7F` | – | – | reserved for experiments; never sent to a peer that did not advertise them |
| `0x80`–`0xFF` | – | – | reserved |

A receiver drops a datagram of an unknown type. The bit for type *n* in a peering ticket's
`allowed` field is `1 << n`; tickets issued today allow `STATE` only (`0x02`).

**The position seam.** FSD positions (`@`, `^`, `#SL`, `#ST`, `%`) are not messages. `fsdmap`
turns each into a neutral `v2_fsd_position` (fixed-point integers, exactly the decimals the client
sent, see `src/v2/fsdmap.h`) and back; the motion layer turns that into canonical `STATE` and
decides when to send. The non-positional fields of `%` (frequencies, facility, range) become
[`ATC_CONFIG`](#0x30-atc_config); the transponder code, mode and rating of `@` belong to the motion
state.

## Errors

[`ERROR`](#0x08-error) and `LOGIN_RESULT.result` share one code space. Codes 1–17 are the FSD `$ER`
codes with the same numbers ([Server Error Codes](enumerations.md#server-error-codes)), so an adapter
can pass them through; 32 and up exist only in v2 and are rendered to FSD as the nearest code.

| Code | Name | FSD | Fatal | When |
|---|---|---|---|---|
| 1 | `CALLSIGN_IN_USE` | 001 | yes | never sent by v2 servers: labels are not unique |
| 2 | `LABEL_INVALID` | 002 | yes | label outside the rule |
| 3 | `ALREADY_LOGGED_IN` | 003 | yes | second `LOGIN` on one session |
| 4 | `SYNTAX` | 004 | no | malformed message or field |
| 5 | `SOURCE_INVALID` | 005 | no | a `from` that is not the sender's own session |
| 6 | `AUTH_FAILED` | 006 | yes | wrong account, password, token or device key |
| 7 | `NO_SUCH_SESSION` | 007 | no | target session unknown or out of view |
| 8 | `NO_FLIGHT_PLAN` | 008 | no | no plan for the subject |
| 9 | `NO_WEATHER` | 009 | no | no METAR / weather for the station, or too many requests in flight |
| 10 | `VERSION` | 010 | yes | unsupported application version or FSD revision |
| 11 | `RATING_TOO_HIGH` | 011 | yes | requested rating above the account's |
| 12 | `SERVER_FULL` | 012 | yes | connection or login limits |
| 13 | `SUSPENDED` | 013 | yes | account suspended or banned |
| 14 | `NOT_AUTHORIZED` | 014 | no | action needs a role or rating the session lacks |
| 15 | `RATING_TOO_LOW` | 015 | yes | position not allowed for the rating |
| 16 | `SOFTWARE` | 016 | yes | client software not allowed |
| 17 | `AUTH_TIMEOUT` | 017 | yes | no `LOGIN` in time |
| 32 | `RATE_LIMITED` | 012 | no | a [rate limit](#rate-limits) refused a message |
| 33 | `UNKNOWN_MESSAGE` | 004 | no | a message type the server does not know, where it matters (`ref_type` names it) |
| 34 | `TOO_LARGE` | 004 | no | message over 8,192 bytes |
| 35 | `AMBIGUOUS_LABEL` | 007 | no | an FSD line named a callsign that matches several sessions and no alias decides |
| 36 | `SECTOR_TAKEN` | 014 | no | sector owned by another session |
| 37 | `UNAVAILABLE` | 012 | no | a service (core, store) is temporarily unreachable, or the server is too busy to check credentials now; retry later, after a delay |
| 38 | `RESUME_EXPIRED` | 006 | no | resume token expired or used |
| 39 | `TICKET_INVALID` | 004 | no | bad peering ticket request |
| 40 | `P2P_REFUSED` | 004 | no | peering not allowed for this pair (never says why) |
| 41 | `INTERNAL` | 012 | no | server fault |

- **Fatal** errors set `ERROR.flags` bit 0; the server closes the session right after sending it.
  The fatal set follows what openfsd does with each `$ER` code today (it disconnects after the
  login and limit errors).
- `ref_type` is the message type that caused the error, 0 if none; `subject` is the session the
  error is about (FSD puts its callsign in the parameter field), else `param` carries the
  parameter.
- A v2 server never sends `$ER` 018 (`Unknown`); an FSD line carrying it is tunnelled.

## Rate limits

v2 keeps today's limits ([Server enforcement](protocol.md#server-enforcement-openfsd)) and makes
their effect explicit:

| Limit | v2 behaviour |
|---|---|
| Sessions: 20,000 online in total, 16 per address (openfsd's defaults) | `LOGIN_RESULT` with 12 (`SERVER_FULL`), fatal; a resume that takes over a session still online is not counted again. New connections from an address with twice its limit are dropped before any key work (stateless cookie first, so a refusal costs the server nothing) and time out at the client; an FSD adapter shows `$ER` 012 |
| Logins: 10 per address per minute (burst and refill; a success gives its attempt back) | `LOGIN_RESULT` with 12 (`SERVER_FULL`), fatal |
| Credential checks: 8 at once, 256 waiting (shared with plaintext FSD logins); none while the server is overloaded | further `LOGIN`s wait their turn; past the queue, or while overloaded, `LOGIN_RESULT` with 37 (`UNAVAILABLE`) and the connection closes. Clients retry later, after a growing delay (openfsd's client core: 2 s, doubling to 8 s, ±50 %, up to 8 times); never at once. Resumes need no credential check and are not refused this way |
| Input: 16 KiB/s per client, 128 KiB burst | the transport stops acknowledging (flow control), nothing is dropped. Messages are not refused for volume |
| METAR: 8 in flight per client, 32 in total | `ERROR` 9 with `ref_type` `0x48` |
| Text and queries to broadcast destinations (`*`, `*S`, `*A`, `*P`) | role checks as today (`$CQ` to `*` is controllers only): `ERROR` 14 |
| Changes the server stores: flight plans filed or amended, sector claims and the every-plan `FLIGHT_PLAN_QUERY`, 1 a second per session, burst 10 (openfsd's defaults); 5 a second, burst 30, for controllers with `ATC_TRACKS` | `ERROR` 32 (`RATE_LIMITED`) with `ref_type` the refused message; the change is not made, and the sender may retry after a pause |
| Per-message-type limits added later (text flood, label changes, searches) | `ERROR` 32 (`RATE_LIMITED`), never fatal; the message is dropped and the sender may retry after a pause |

Rate limits are server configuration; clients MUST NOT assume particular values. A server never
answers a refused message with more bytes than it received (no amplification).

## Versioning and extensions

- `SERVER_INFO.version` and `CLIENT_INFO.version` carry the **application version** (this page is
  version 1). A server that cannot serve a client's version answers `LOGIN_RESULT` 10.
- **New fields are appended** to the end of a message, and only in a new application version. An
  older receiver sees them as extension bytes, ignores their meaning and **forwards them
  unchanged** when it relays the message; a newer receiver reading an older message finds them
  missing and uses the documented default. Fields are never removed, reordered or retyped.
- **Unknown message types** are dropped without closing the session; a server MAY answer `ERROR`
  33 with `ref_type` set. Types are never reused.
- **Type ranges**: `0x01`–`0x5F` session, identity, text, queries, ATC, flight plans, weather and
  P2P (see the catalog); `0x60`–`0x7E` reserved for this catalog; `0x7F` the tunnel; `0x80` and
  above (two-byte varints) reserved for extensions, which a peer sends only after the other side
  advertised the matching capability.
- **Capability bits** (`SERVER_INFO.caps`, `CLIENT_INFO.caps`, `vu64`) say what each side
  supports beyond the core catalog. A side MUST NOT send messages that depend on a bit the other
  did not set. Unknown bits are ignored.

| Bit | Name | Meaning |
|---|---|---|
| 0 | `TUNNEL` | accepts `TUNNEL` (every adapter and server sets it) |
| 1 | `LABEL_SEARCH` | `LABEL_SEARCH` / `LABEL_RESULT` |
| 2 | `SECTORS` | `SECTOR_CLAIM`, `SECTOR_RELEASE`, `SECTOR_RESULT` |
| 3 | `RESUME` | `RESUME_TOKEN` and `LOGIN` auth 4 |
| 4 | `P2P` | device keys, `P2P_PREFS`, peering tickets, `RENDEZVOUS` |
| 5 | `EDGE_LIST` | `EDGE_LIST` |
| 6 | `DEVICE_LOGIN` | `LOGIN` auth 3 |
| 7 | `VIS_CENTERS` | `VIS_CENTER` |
| 8 | `ATC_TRACKS` | `TRACK`, `CODE_REQUEST`, `CODE_RESULT`, `ATC_DATA` operations 19 to 22 ([shared tracks](#shared-tracks)) |
| 9 | `FACILITY_DATA` | `FACILITY_DATA`, `FACILITY_SUBSCRIBE` ([shared facility data](#shared-facility-data)) |
| 10 | `NAS` | a client of the NAS family: receives `TEXT` to `NAS`, `FLIGHT_PLAN` operation `WITHDRAWN`, and may ask `FLIGHT_PLAN_QUERY` for every plan ([kept plans](#flight-plans-for-aircraft-not-connected)) |
| 11 | `FACILITY_FILES` | `FILE_REQUEST` / `FILE_DATA` ([facility data files](#facility-data-files)) |
| 12 | `POSITION` | controller activation through `ATC_CONFIG` and the session's position ([shared facility data](#shared-facility-data)) |

FSD's own `CAPS` exchange is unaffected: it is an ordinary `QUERY`/`REPLY` between clients.

## Security model

- **Transport** ([transport](protocol-v2-transport.md)): Noise IK against the server's pinned
  static key (from a join link or a signed edge list), forward secrecy, AEAD on every packet,
  replay windows, a stateless cookie before any server state, and connection IDs. Everything on
  this page runs inside it, so passwords and tokens are never visible on the network.
- **Account login** happens inside the encrypted session: `LOGIN` with a password (auth 1) or a
  token (auth 2), then the client registers a **device key** ([`DEVICE_KEY_REGISTER`](#0x50-device_key_register):
  an Ed25519 public key, a name for the user's key list, and a signature over the transport's
  handshake hash, which proves possession and binds the key to this session). Later logins use auth
  3: the secret is the public key followed by a signature over the new session's handshake hash, so
  no password is sent at all. Resume (auth 4) uses the token from `RESUME_TOKEN`. Peer to peer
  needs a session that proved a device key one of these two ways.
- **The server sets every `from`.** A client sends its own session ID or 0 in `from`; the server
  overwrites it with the sender's session before relaying, and answers `ERROR` 5 if a client
  claims another session. Receivers trust `from` because only the server writes it.
- **Authority** is checked by the server on every message: kills and broadcasts need supervisor
  rights, ATC operations need a verified sector or the controller role, flight plan amendments
  need ATC, as today.
- **Edge lists** may be signed by the network key (`EDGE_LIST.sig`, Ed25519 over the bytes before
  the field); clients pin edge keys from a signed list or the join link.
- **Peer to peer** is server-vetted and never authoritative ([p2p.md](p2p.md) has the whole design):
  1. The user chooses: off, my group (a group code shared by its members), or nearby
     ([`P2P_PREFS`](#0x52-p2p_prefs)), changeable at any time. A client sends nothing about P2P
     until the user chose something other than off, and no peer ever learns anyone's choice.
  2. The core issues tickets on its own after each interest pass (nearest first), and
     [`PEER_TICKET_REQUEST`](#0x53-peer_ticket_request) asks for one now. A ticket needs both
     users' choices to allow the pair, both online and within the close range (5 nm by default),
     both accounts in good standing with a registered device key, neither having blocked the other
     ([`USER_BLOCK`](#0x59-user_block)), and both under the peer cap (8 by default); otherwise
     `ERROR` 40, which never says which condition failed.
  3. [`PEER_TICKET`](#0x54-peer_ticket) goes to **both** peers: both session IDs and both
     transport static keys (fresh per client run, never a long-lived identity), a validity window
     of minutes, the datagram types allowed (`STATE` only), and the core's Ed25519 signature over
     the whole message but the signature. Peers run Noise IK with the ticket's keys: no trust on
     first use. The core renews a ticket (same id, later `not_after`) while the rules still hold.
  4. [`RENDEZVOUS`](#0x56-rendezvous): each client reports its local candidate addresses
     (`ticket_id` 0); the edge sends each peer the other's candidates (IPv6 first) **only** for a
     ticket whose signature, validity and parties it verified itself, so no address leaves the
     server without mutual opt-in.
  5. [`PEER_TICKET_REVOKE`](#0x55-peer_ticket_revoke) ends a ticket early (range, block, ban,
     setting change, spot-check suspension); the party whose action caused it hears why, the other
     hears only "ended".
  6. A peer may only report its own aircraft (one full record, handle 0, per datagram); every
     client still sends its state to its edge at the rate everyone else needs, the peers report
     how they receive each other ([`PEER_STATUS`](#0x57-peer_status)) and sample what they received
     ([`PEER_SAMPLE`](#0x58-peer_sample)), which the edge compares with the sender's own uplink.
- **Handles and session IDs** reveal nothing global: handles are per receiver, session IDs are
  random below the edge number.
- **Tunnelled FSD** is relayed verbatim but never trusted: the server applies the same checks to a
  tunnelled line as to a plaintext FSD line from that session (sender, role, recipients).

## FSD mapping

`src/v2/fsdmap.c` translates between FSD lines and v2 in both directions. It is used by the
link core (an FSD client on one side, v2 on the other) and can be used by the server's plaintext
listener. It is pure: the caller supplies the resolver (aliases) and buffers.

### Rules

1. **Byte-exact or tunnelled.** For every type below marked *verified*, the line is mapped to a
   message, the message is rendered back to FSD, and the two must be identical byte for byte. If
   they are not (unusual spacing, leading zeros, a field the model does not carry, a callsign that
   is not a session), the next mapper is tried and finally the [`TUNNEL`](#0x7f-tunnel), so a line
   relayed between two FSD clients through v2 never changes.
2. **Canonical types** (logins, logoffs, `$ID`, `$DI`, `$!!`, `'`) are never tunnelled, because
   the server must understand them. They are normalized: the [exceptions](#not-byte-identical)
   list what changes.
3. **Positions** go to the motion layer as `v2_fsd_position` ([the seam](#datagram-type-registry)).
4. **Local** lines are answered by the adapter and never sent: `$ZC`/`$ZR` (the FSD client
   challenge is between the client and the adapter; the v2 transport authenticates the server),
   `$SF` (the server's [`DEMAND`](#datagram-type-registry) replaces it; the adapter sends `$SF` to
   its client itself), `$XX` (replaced by [`EDGE_LIST`](#0x0a-edge_list)), and `$PI`/`$PO` to or
   from `SERVER` (the transport measures round trips).
5. **Addresses.** `SERVER` (or `server`) as a sender is session 0. A recipient that is a valid
   callsign must resolve to a session, or the line is refused with `$ER` 007 for that callsign
   (*unresolved*); a recipient that is not a callsign at all (`FP`, `CLIENT`, `unknown`, an unknown
   `@` number) is not an error: the line goes to the tunnel in raw mode. A callsign **inside** a
   payload (a handoff target, a query's subject) that does not resolve also sends the line to the
   tunnel rather than refusing it.
6. **Text.** FSD text is Latin-1; v2 `TEXT` is UTF-8. Bytes `0x80`–`0xFF` become U+0080–U+00FF and
   back; characters above U+00FF become `?` when rendered for an FSD client. Text containing a
   control character cannot be v2 `TEXT` and is tunnelled.
7. **Server spelling.** openfsd writes the sender as lowercase `server` in `$ER`, `$AR`, `#TM` and
   `#PC`, and `SERVER` elsewhere; the renderer does the same. A line with the other spelling is
   tunnelled (rule 1).
8. **Line length.** A v2 message whose FSD form would be longer than 4,096 bytes has no FSD form
   (the adapter drops it with a log line); v2 strings are bounded but can exceed one FSD line.
9. **Tunnel contents are not translated.** Callsigns inside a tunnelled line (a landline target, a
   `PI:X` reply) are passed as they are, without alias translation. Tunnelling is for the rare and
   the unknown; a type that needs aliases gets modelled.

### Mapping table

Section links point into [protocol.md](protocol.md); fixture names are in
`tests/fixtures/v2/messages/` and their bytes are shown in the [catalog](#message-catalog).

| FSD | Evidence | v2 | Mode | Fields | Fixtures |
|---|---|---|---|---|---|
| `$DI` | [Server Identification](protocol.md#server-identification-di) | `SERVER_INFO` | canonical | version → `software`; the challenge is the adapter's own (`fsdmap.di_challenge`); from `SERVER`, to `CLIENT` | `server-ident` |
| `$ID` | [Client Identification](protocol.md#client-identification-id) | `CLIENT_INFO` | canonical | client ID (hex) → `client_id`; name; major; minor; CID; system UID → `machine_id`; the challenge (field 8) stays with the adapter | `client-ident-vpilot` |
| `#AP` | [Add Pilot](protocol.md#add-pilot-ap) | `LOGIN` role 1 (client); `HANDLE_BIND` kind 1 renders it (server) | canonical | callsign → `label`; CID; password → `secret` (auth 2 if it has the JWT shape, else 1); rating; revision → `fsd_rev`; sim type; real name (control bytes dropped, ≤ 64) | `add-pilot-token`, `add-pilot-password`, `bind-pilot` |
| `#AA` | [Add ATC](protocol.md#add-atc-aa) | `LOGIN` role 2; `HANDLE_BIND` kind 2 | canonical | callsign; real name; CID; password; rating; revision | `add-atc-token`, `bind-atc` |
| `@` | [Pilot Position](protocol.md#pilot-position-) | `STATE` via `v2_fsd_position` | position | mode → `xpdr_mode`; squawk (octal) → `squawk`; rating; lat/lon ×10⁷; altitude ×100; ground speed; PBH as sent; field 9 → `pdelta_ft` | unit tests |
| `^` | [Fast Pilot Position](protocol.md#fast-pilot-position) | `STATE` via `v2_fsd_position` | position | lat/lon ×10⁷; altitude and AGL ×100; PBH; velocities ×10⁴; nose gear ×100 | unit tests |
| `#SL` | [Slow Variant](protocol.md#fast-pilot-position-slow-variant-sl) | as `^` | position | as `^` | unit tests |
| `#ST` | [Stopped Variant](protocol.md#fast-pilot-position-stopped-variant-st) | as `^` without velocities | position | as `^` | unit tests |
| `%` | [ATC Position](protocol.md#atc-position) | `STATE` + `ATC_CONFIG` | position | frequencies (`28550` → 128550 kHz; `99998` → 199998) → `ATC_CONFIG.freqs`; facility; range (clamped to 65,535); rating; lat/lon; field 7 → `elevation` | `atc-config` |
| `$PI` | [Ping](protocol.md#ping-pi) | local (to `SERVER`) / `TUNNEL` | local / verified | between clients: header tunnel, tag `$PI` | `tunnel-ping`, `tunnel-no-body` |
| `$PO` | [Pong](protocol.md#pong-po) | local / `TUNNEL` | local / verified | as `$PI` | `tunnel-pong` |
| `$CQ` | [Client Query](protocol.md#client-query-cq), [types](protocol.md#client-query-types) | `QUERY`, `FLIGHT_PLAN_QUERY` (`SERVER:FP:<cs>`), `SQUAWK_ASSIGN` (`IPC:W:852:<octal>`), `ATC_DATA` ([operations](#atc-operations)) | verified | from; to → `dest`; type → `kind` or `name`; [target and tail](#query-kinds); other fields → `args` | `cq-*`, `fp-query`, `ipc`, ATC_DATA `cq-*` |
| `$CR` | [Client Query Response](protocol.md#client-query-response-cr) | `REPLY`; `ATIS` for `ATIS:<A\|T\|Z\|V\|E>` | verified | as `$CQ`; ATIS letter → `part`, rest → `value` | `cr-*`, `atis-*` |
| `$AX` | [METAR Request](protocol.md#metar-request-ax) | `METAR_REQUEST` | verified | from; station (`SERVER:METAR:<station>`) | `metar-request` |
| `$AR` | [METAR Response](protocol.md#metar-response-ar) | `METAR` | verified | `server:<cs>:METAR:<text>` → `text`; `station` empty | `metar` |
| `#WX` | [Weather Profile Request](protocol.md#weather-profile-request-wx) | `TUNNEL` | verified | header mode, tag `#WX` | `tunnel-wx` |
| `#WD` | [Wind Data](protocol.md#wind-data-wd) | `TUNNEL` | verified | header mode | – |
| `#CD` | [Cloud Data](protocol.md#cloud-data-cd) | `TUNNEL` | verified | header mode | – |
| `#TD` | [Temperature Data](protocol.md#temperature-data-td) | `TUNNEL` | verified | header mode, from session 0 | `tunnel-td` |
| `$HO` | [Handoff Request](protocol.md#handoff-request-ho) | `HANDOFF` op 1 | verified | from; to; target | `ho-request` |
| `$HA` | [Handoff Accept](protocol.md#handoff-accept-ha) | `HANDOFF` op 2 | verified | from; to; target | `ho-accept` |
| `$FP` | [Flight Plan](protocol.md#flight-plan-fp) | `FLIGHT_PLAN` op 1 (to `SERVER`) or op 3 | verified | the sender is the subject; 15 plan fields as text, route = rest of line | `fp-file`, `fp-result` |
| `$AM` | [Flight Plan Amendment](protocol.md#flight-plan-amendment-am) | `FLIGHT_PLAN` op 2 | verified | from; to; aircraft → `subject`; 15 plan fields | `fp-amend` |
| `#DP` | [Delete Pilot](protocol.md#delete-pilot-dp) | `LOGOFF` role 1 (client); `HANDLE_UNBIND` renders it (server) | canonical | callsign → `from`; CID (non-numeric → 0) | `delete-pilot`, `delete-pilot-vrc`, `unbind-pilot` |
| `#DA` | [Delete ATC](protocol.md#delete-atc-da) | `LOGOFF` role 2; `HANDLE_UNBIND` | canonical | as `#DP` | `delete-atc` |
| `$!!` | [Kill Request](protocol.md#kill-request) | `KILL` | canonical | from; victim → `target`; reason (≤ 256) | `kill` |
| `$ZC` | [Auth Challenge](protocol.md#auth-challenge-zc) | local | local | answered by the adapter | – |
| `$ZR` | [Auth Response](protocol.md#auth-response-zr) | local | local | checked by the adapter | – |
| `#PC` | [ATC Shared State](protocol.md#atc-shared-state-pc), [types](protocol.md#shared-state-types) | `HANDOFF` op 4 (`HC`), `POINTOUT` (`PT`), `ATC_DATA` (`IH SC GD TA FA VT BC DP ST`), `TUNNEL` (`VER ID DI`, landlines, others) | verified | from; to; op; target; args | `ho-cancel`, `pointout`, ATC_DATA `pc-*`, `tunnel-pc-ver`, `tunnel-landline` |
| `#SB` | [SquawkBox Data](protocol.md#squawkbox-data-sb) | `PLANE_INFO_REQUEST` (`PIR`), `PLANE_INFO` (`PI:GEN`), `TUNNEL` (`PI:X`, `FSIPI`, `FSIPIR`, `I`, `VI`) | verified | from; to; `KEY=value` pairs | `sb-pir`, `sb-pi-gen`, `tunnel-pi-x` |
| `#TM` | [Text Message](protocol.md#text-message-tm), [recipients](protocol.md#special-recipients) | `TEXT`; `FP` recipient → raw `TUNNEL` | verified | from; recipient → `dest` (frequencies: `@22800` → 122800 kHz, `&`-lists); text = rest of line | `text-*`, `tunnel-raw-fp` |
| `$ER` | [Server Error](protocol.md#server-error-er) | `ERROR`; failed `LOGIN_RESULT` renders as `$ER` | verified | code (3 digits); parameter → `subject` if it is a session, else `param`; description → `message` | `error-*`, `login-failed` |
| `'` | client evidence, not yet in protocol.md | `VIS_CENTER` | canonical | index (0–15); lat/lon ×10⁷ | `vis-center` |
| `$SF` | [Fast Pilot Positions](protocol.md#fast-pilot-positions) | local | local | replaced by `DEMAND` | – |
| `$XX` | client evidence, not yet in protocol.md | local | local | replaced by `EDGE_LIST` | – |
| `#MU`, `#DL`, unknown | client evidence, not yet in protocol.md | `TUNNEL` raw | raw | the whole line | `tunnel-raw-unknown` |

Messages with no FSD form (an adapter consumes them itself or drops them): `LOGIN_RESULT` success,
`RESUME_TOKEN`, `EDGE_LIST`, `LABEL_SET`, `LABEL_SEARCH`, `LABEL_RESULT`, `ATC_CONFIG` (it becomes
part of the `%` the adapter synthesizes), the three `SECTOR_*` messages and the P2P messages.
`SERVER_NOTICE` renders as `#TMserver:<self>:<text>` (the MOTD form), `METAR` as `$AR`,
`HANDOFF` refuse as `HC` (FSD has no refuse).

### Not byte-identical

Canonical types and positions are normalized. Everything else either round-trips byte for byte or
is tunnelled. The unit tests (`test_v2_fsdmap.c`) check both on every docs example and fixture.

| FSD | What changes when it is rendered back |
|---|---|
| `$DI` | the challenge is the adapter's |
| `$ID` | the client challenge (field 8) is dropped; the client ID is four lowercase hex digits |
| `#AP` / `#AA` from the server | synthesized from `HANDLE_BIND`: empty password, revision 101 (pilots) or 100 (ATC), the receiver's alias |
| `#AP` / `#AA` from a client | control bytes in the real name are dropped and it is cut to 64 bytes; numbers lose leading zeros |
| `#DP` / `#DA` | a non-numeric CID (VRC sends `SERVER`) becomes `0`; extra fields are dropped |
| `$!!` | control bytes in the reason are dropped; an empty reason drops the field |
| `'` | coordinates are written with seven decimals |
| `@` | latitude and longitude with seven decimals; altitude in whole feet (decimals some clients send are rounded) |
| `^` `#SL` `#ST` | seven decimals for coordinates, two for altitudes and nose gear, four for velocities; `-0.0000` becomes `0.0000` |
| `%` | coordinates with seven decimals; range clamped to 65,535 |

## Fixtures

Every byte example on this page is generated from `tests/fixtures/v2/messages/` by
`tests/fixtures/v2/gen.py`, an encoder written independently of the C code; the unit tests decode
each fixture, re-encode it, check every truncation and both FSD directions, and
`make fuzz` mutates them. See `tests/fixtures/v2/README.md`.
