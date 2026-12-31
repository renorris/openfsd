# Protocol v2: application layer

Status: **draft** (network v2, phase 1). Nothing in a release speaks v2 yet; the codec
(`src/v2/msg.c`) and the FSD translation (`src/v2/fsdmap.c`) exist and are tested, and this page is
their specification. Plaintext FSD ([protocol.md](protocol.md)) is unchanged, and [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported).

## Overview

v2 replaces FSD's text lines over TCP with binary messages over encrypted UDP. It is four
documents:

| Document | Covers |
|---|---|
| **This page** | identity and addressing, channels, the application message catalog, the datagram type registry, errors, rate limits, versioning, the security model, and the mapping from every FSD packet to v2 |
| [protocol-v2-transport.md](protocol-v2-transport.md) | packets, the handshake, connection IDs, acknowledgements, the reliable ordered message channel and the unreliable datagram frame, keepalives and time sync |
| [protocol-v2-motion.md](protocol-v2-motion.md) | the motion contract: the bodies of the `STATE` and `DEMAND` datagrams, the shared dead-reckoning model and when a sender must send |
| [protocol-v2-voice.md](protocol-v2-voice.md) | voice: radios, antennas and channels, the body of the `VOICE` datagram, what senders and receivers must do |

The transport delivers two things to this layer: **messages** on the reliable channel (ordered,
each one whole, opaque to the transport) and **datagrams** on the state channel (unreliable, each one
a type byte and an opaque body). Voice has a frame of its own with the same layout. This page defines
what is inside a message and assigns datagram types; the motion and voice documents define the
datagram bodies.

```
 application   messages (this page)                 STATE / DEMAND bodies (motion), VOICE bodies (voice)
 ─────────────────────────────────────────────────────────────────────────────────
 transport     reliable ordered channel             unreliable datagram and voice frames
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
So does a token of a session that ended with [`KILL`](#0x09-kill), and one from before its account got another password or a
lower rating.
One reuse is accepted: by the client that used the token, on its same transport static key. That
client's answer and its fresh token were lost with the connection, so it asks again with the token
it has.

### A server that restarts or moves

A server that is about to stop, and will be back, can say so with [`SERVER_AWAY`](#0x0d-server_away) (capability `AWAY`).
Its clients then show their users nothing: no lost connection, nobody who leaves and comes back.

1. The server sends each client a new `RESUME_TOKEN` that is good for `keep_s` seconds, and then `SERVER_AWAY` with `kind`
   1 (it restarts) or 2 (another server goes on in its place, perhaps at another address). From then on it sends nothing more on that
   connection. What comes up for the client waits.
2. The client answers with `SERVER_AWAY` of the same `kind`, and sends nothing more on that connection either. The stream keeps the order,
   so once the server has the answer it also has everything the client sent before it. When all have answered, or after a second,
   the server ends.
3. For `quiet_s` seconds the client goes on as if it were connected. The others fly on by their last motion. What the user
   sends is kept, in order. The client tries to resume about twice a second, and looks the server's name up again, because
   it may lead to another address by now.
4. The server that comes next holds the sessions of the one before for 20 seconds, or longer if clients may first have to learn its new address, if it knows them (openfsd [writes them
   down](v2-server.md#restarts), or gives them to the server that takes over). They are online there from its first moment: others see no `HANDLE_UNBIND`,
   and messages to them wait. Each client takes its session over with the token.
5. After `LOGIN_RESULT` the client gets its handles anew. It matches them to what it shows by session id, and removes
   who has not come back after a few seconds. It blends a difference of up to 5 km between where it showed an aircraft
   and where it is, over at most 12 seconds. Then it sends what it kept.

- **`kind` 0** means that the server stays after all. Both sides go on, on the same connection, with what they kept.
- **The time is over**, or the server refuses the token: the client says that the connection is lost, as after any other
  drop. It does so at once when the login gives it another session.
- **`KILL` counts** at any time. A session that ended with it is not held any more. Its client gets the `KILL` when it comes with the token, instead of a `LOGIN_RESULT`.
- **A client without the capability** is told nothing. It sees a drop, and resumes.
- **In a network of servers** a client that gets an [`EDGE_LIST`](#0x0a-edge_list) which sends it to another edge behaves in the same way, for up to 30 seconds.

Datagrams do not wait: positions and voice from this time are lost. Aircraft that are connected [peer to peer](p2p.md) go on seeing each other.

### Labels

- A **label** is what FSD calls a callsign: 2 to 10 characters of `A`–`Z`, `0`–`9`, `-` and `_`,
  and not `SERVER`, `CLIENT` or `FP`. This is exactly the FSD callsign rule (see
  [Server enforcement](protocol.md#server-enforcement-openfsd)), so every label is a valid FSD
  callsign and an FSD client can display it. The server also refuses `SWEATBOX` (`LABEL_INVALID`), the name of the
  [sweatbox](#sweatbox)'s desk, at a login and in `LABEL_SET`, whether or not it has a sweatbox.
- Labels are **not unique** and can change in flight ([`LABEL_SET`](#0x0b-label_set)). They are used
  for radar tags, flight plans, text display and squawk correlation, never as keys.
- **Finding someone by name** is a search: [`LABEL_SEARCH`](#0x12-label_search) returns the
  sessions with that label, nearest first ([`LABEL_RESULT`](#0x13-label_result)).
- ATC **authority** comes from **sector ownership** ([`SECTOR_CLAIM`](#0x32-sector_claim)), not from
  a label. A label like `EIDW_TWR` without the sector is shown as unverified; `HANDLE_BIND` flag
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

### Session names

A message names its sender, and whoever it is about, by session ID. Usually the receiver has a handle bound to
that session and knows its label. It has none for a supervisor or a distant controller who writes to it, or for the
aircraft of a flight plan from the other end of the network. So the server sends
[`SESSION_NAME`](#0x14-session_name) by itself, on the reliable channel right before such a message:

- **When.** Before a message whose `from`, `target`, `subject`, `owner` or talker (`VOICE_TALK`) is a session the client has no
  current `HANDLE_BIND` for. Once per client connection and session, and again after that session's label changed.
- **Bounded memory.** The server repeats a name once it has told the client 64 others since. A client therefore
  keeps at least the last 64 names.
- **IDs are never reused**, so a name never goes over to someone else. When another session takes a callsign, it has
  another ID and is named by itself.
- **Nothing new is disclosed.** The receiver has the ID from the message itself and may address it, and
  [`LABEL_SEARCH`](#0x12-label_search) makes labels public to everyone online. IDs that only repeat what the
  receiver sent are not named: the subject of an `ERROR`, and the target in a `REPLY` from the server.
- **Only to clients that set the capability** `SESSION_NAMES`. Others get the message alone, as before.
- **Between servers.** The edge that routes a message to another edge sends the names ahead of it, unless that
  edge already has the session's identity from its state feed.

A lookup by the client (ID → label) was the alternative. It costs a round trip with the message already on screen,
and a server would have to refuse guessing.

### Callsign aliases for FSD clients

FSD clients assume callsigns are unique. Whoever connects one to v2 keeps a map between session IDs
and **aliases**: a label that is unique in that client's view is shown as it is; a duplicate gets a
stable alias within the callsign rule. For plaintext FSD clients the server does that
([v2 server](v2-server.md)), in a client with an [adapter](adapters.md) the adapter library
(`src/adapter/alias.c`).
`src/v2/fsdmap.c` takes the server's map as a resolver callback (callsign → session ID when reading the
client's lines, session ID → alias when writing to it), so the translation itself has no table. See
[FSD mapping](#fsd-mapping).

## Channels

| Channel | Semantics | Carries |
|---|---|---|
| **Reliable** | ordered, acknowledged, retransmitted ([transport](protocol-v2-transport.md)) | every message in the [catalog](#message-catalog): login, text, flight plans, handoffs, queries and replies, kills, errors, MOTD, handle binds |
| **State** | unreliable datagrams, latest wins | `STATE` (positions, attitude, transponder, velocities) and `DEMAND` ([registry](#datagram-type-registry), bodies in [motion](protocol-v2-motion.md)) |
| **Voice** | unreliable, sent at once or not at all, not acknowledged | `VOICE` ([registry](#datagram-type-registry), body in [voice](protocol-v2-voice.md)) |
| **Legacy tunnel** | a message type ([`TUNNEL`](#0x7f-tunnel)) on the reliable channel | an FSD line the catalog does not model, carried verbatim with its type tag, so an adapter never blocks on an unmapped packet |

## Pressure altitude

`STATE` carries altitude above mean sea level. Radar shows pressure altitude (the flight level), and the two
differ by the day's pressure and temperature, often by several hundred feet. Only the pilot's client knows its
pressure altitude, so it sends the difference, and nobody on the way computes one.

- **Value.** [`PRESSURE_DELTA`](#0x15-pressure_delta): pressure altitude minus the altitude in the aircraft's `STATE`, in
  feet, within ±10,000. 0 means no difference is known: receivers then show the altitude as pressure altitude.
- **Pilots** send it for their own aircraft (`handle` 0) when it has changed by 20 ft or more, at most every 3 s,
  and again after a login or a resume. A client that stops knowing its pressure altitude sends 0.
- **The server** checks the range and keeps one value per aircraft. It sends the value to everyone who sees the
  aircraft, with their handle for it: after `HANDLE_BIND` if it is not 0, and at each change. It passes on a change
  of 20 ft or more, at most every 3 s per aircraft. A value that comes earlier waits, and only the newest one goes
  out, so a client that floods the server reaches nobody more often. Between servers it travels with the
  aircraft's identity.
- **Receivers** ease a change in over about 4 s, so a flight level does not flicker. A new `HANDLE_BIND` of the
  same handle and session keeps the value.
- **Plaintext FSD.** It is the last field of [`@`](protocol.md#pilot-position-), in both directions. An impossible value
  there changes nothing.
- **Earlier builds** neither get nor send it (capability `PRESSURE_DELTA`). They go on as before.

Why a message of its own:

| Option | Why not |
|---|---|
| reserved bits of the `STATE` record | receivers of earlier builds refuse a record with reserved bits set, so the whole aircraft would vanish for them. It would also cost bytes in every record, for a value that rarely changes |
| a new datagram type | needs its own resends and refreshes, which the reliable channel already has |
| a field in `HANDLE_BIND` | a field can only be added with a new application version, and every change would send the whole identity again |
| a query, or text between clients | every receiver would have to ask every aircraft, and ask again for changes |

## Ground elevation

Simulators do not agree on how high the ground is. An aircraft in the flare at its true altitude then floats
above the runway of another pilot's simulator, or sinks into it. So while an aircraft is low, its client also
says how high the terrain below it is, and receivers can put it at the right height above their own.

- **Value.** [`GROUND`](#0x16-ground): the terrain below the aircraft in feet above mean sea level, within ±30,000, as
  the aircraft's own simulator has it. `known` 0 means there is none. That is a state of its own, because 0 ft is a
  valid terrain. The aircraft's height is its altitude in `STATE` minus this value, so both are in the same frame: a
  simulator whose altitude carries an altimetry error (X-Plane 12 on a cold day) sends the altitude less its height
  above ground, not the bare elevation.
- **Pilots** send it for their own aircraft (`handle` 0) while it is less than 500 ft above the terrain, on the
  ground too: a change of 2 ft or more, at most every second, and again after a login or a resume. At 500 ft and
  above they send `known` 0, once.
- **The server** checks the range and keeps one value per aircraft. It sends the value to everyone who sees the
  aircraft, with their handle for it: after `HANDLE_BIND` if there is one, and after a change of 2 ft or more. It
  looks for changes once a second and sends only the newest value, so a client that floods the server reaches
  nobody more often. Between servers it travels with the aircraft's identity. It does not compare the value
  with the altitude: the two travel apart, and may arrive in either order.
- **Receivers** ease a change in over about 1 s, and take a first value and "none" at once. The value can be about
  3 s old: 1 s at the sender, up to 1 s at the server, 1 s of easing. On a runway that slopes by 1 % that is
  7 ft at 140 kt, so a receiver keeps an aircraft in the air above its own ground, and one on the ground
  (`ON_GROUND` in its `STATE`) on it. It ignores a value that does not go with the altitude, and should fade the
  correction out towards 500 ft.
- **Plaintext FSD.** `^`, `#SL` and `#ST` have the height above ground. From a plaintext pilot the server takes altitude
  minus height, if the height is less than 500 ft. A height of 0 in the air counts as none. In the lines of a v2
  aircraft it gives altitude minus terrain. If there is no terrain, the height is 0 on the ground, and in the air
  the altitude, but at least 200 ft.
- **Earlier builds** neither get nor send it (capability `GROUND`). They go on as before.

It is a message of its own for the reasons given for [pressure altitude](#pressure-altitude). It is the terrain and
not the height, because the height changes all the time in a descent, and the terrain below a runway hardly does.

## Aircraft configuration

Lights, gear, flaps, spoilers, engines and reversers are bits of the motion state
([discrete state](protocol-v2-motion.md)): everyone who sees an aircraft has them, newcomers too, and no v2
client asks another for them. FSD pilot clients exchange the same as JSON in
[`ACC`](protocol.md#acc-aircraft-configuration) queries. A server that takes plaintext FSD clients translates, and
the capability `AIRCRAFT_CONFIG` says so: set by such a client, it means "my configuration is in my `STATE`, speak
for me"; set by the server, that it does. No message is involved.

- **From plaintext pilots.** The server reads every configuration a plaintext pilot sends, whoever it is for, and
  puts it into the pilot's motion state. FSD clients still get the line exactly as it was sent. Changes count once
  a whole configuration has come, as between FSD clients. While it has none, and someone on v2 may see the
  aircraft, the server asks for one in its own name (`$CQSERVER:<callsign>:ACC:{"request":"full"}`), at most 4
  times: at the first position, then after 10 s, 1 min and 5 min. Until the answer comes, an aircraft on the ground
  has its gear down and nothing else is known.
- **To plaintext clients.** For a v2 pilot with the capability, the server answers `ACC` requests with the whole
  configuration, and `CAPS` with `ACCONFIG=1`, because FSD clients ask only those who say so. When the state
  changes, it sends what changed to the plaintext clients in range (`@94836`), at most every 2 s per aircraft; the
  first time it sends all of it. Lights and engines are always sent whole. A request to `@94836` is not answered.
- **What does not fit.** FSD has no word for wing and other lights, and knows four engines. v2 has one bit for all
  reversers: FSD clients then see every running engine reversing. v2 does not say how many engines there are, so
  all four are listed. `static_cg_height` is not carried, and `on_ground` from FSD is not used, because positions
  say it.
- **Bad input.** JSON over 2,048 bytes or 128 values, malformed, or with a known field of the wrong type changes
  nothing. Flaps beyond 0–100 % become the nearest value. Unknown fields are skipped.
- **Earlier builds.** A client without the capability gets `CAPS` and `ACC` as [`QUERY`](#0x20-query) and answers them
  itself, as before.

## Language

The server writes to every user in the user's own language: answers to a login, errors, notices, the sweatbox's
answers. With the capability `LANGUAGE`, a client says which one that is ([`LANGUAGE`](#0x0c-language)). The server uses
the first of these that it has texts for:

1. the language that the user chose in the program (`chosen` 1),
2. the language of the user's account, which they choose on the website,
3. the language of the user's computer (`chosen` 0),
4. English.

- **Before the login.** The client waits for `SERVER_INFO`. If it has the capability, the client sends `CLIENT_INFO`,
  `LANGUAGE` and `LOGIN` in this order, so the answer to the login is already in the right language. `SERVER_INFO` is the
  first message of every connection, so this costs no time worth mentioning.
- **At any time later.** The client sends `LANGUAGE` again when the user chooses another language. The server uses it from then on.
- **From the server.** After every login, and when the user changes the language of their account while they are
  online, the server sends `LANGUAGE` with the account's. A program in which the user chose nothing can then use the same language itself.
  After a resume on another server it may be missing, because that server does not read the account again. So that the
  user's language stays the same there, a client in which nothing is chosen sends the language it last got from a server
  (`chosen` 0) in place of the computer's.
- **What stays English.** Texts of other people, the welcome text of the network, reports such as METARs, codes and commands. A
  program must never find out what happened from a text: messages have codes for that.

Tags are BCP 47 (`de`, `pt-BR`). A server that has no `pt-PT` uses another Portuguese, and no error is sent for
a language that it does not have.

## Sweatbox

A server can fly training aircraft that operators steer (the sweatbox). To everyone else they are aircraft like any
other: bound, in `STATE`, with flight plans, and nothing on this page is different for them. An operator can steer them with
text alone. A client made for operators uses four messages instead, if the server set the capability `SWEATBOX`:

- **Watching.** The client sends the command `watch` ([`SWEATBOX_COMMAND`](#0x70-sweatbox_command)) after every login and
  resume. The server answers with a [`SERVER`](#record-1-server) record, also while the sweatbox is off or the
  account may not use it. An operator gets everything else too: the sessions, the one the operator is in, the library's
  files, that session's aircraft and its airport (`SWEATBOX_FILE`, LIVE). From then on the server sends what changes, and
  once a second where the aircraft are and how they move. When the sweatbox is switched on, or the account may use it now, everything comes without asking.
  Navigation data is only for clients that ask for it, because the first clients do not know that kind of file: with
  `watch navdata` the server also tells of those files in the library, and with `watch navdata live` it sends the
  navigation data of the session the operator is in too (`SWEATBOX_FILE`, LIVE, kind 4), once, and again when the session gets
  another one. A client also says that it takes files of more than 4 MB, with the word `world`: `watch navdata live world`. Without
  it, a GET of such a file is refused, and it is not sent as that of the session. All operators get all navigation data,
  whoever uploaded it. (Older servers keep it for the account that uploaded it: `nav_private`, `shared` and `closed` are about that.) A
  server that does not know these words takes them for `watch`, and its `SERVER` record has no `max_navdata`: a client must
  not send it a file of that kind, and none that is larger than `max_navdata`.
- **Several airports.** A session can have more than one airport. All of them are told only to a client that asks with the word
  `airports` in `watch`, after `navdata live`: `watch navdata live airports world`. Its `SERVER` record has `max_airports`,
  `CURRENT` says at which airport this operator works, and
  it gets an [`AIRPORT`](#record-13-airport) record for each airport of the session it is in, after `CURRENT`, and then their layouts
  (`SWEATBOX_FILE`, LIVE, kind 1, with the ICAO code as `name`). All pieces of one layout come before those of the next, and a piece with
  `offset` 0 ends one that is not complete. The layout that a client has holds until another one is complete or the airport is gone
  (`AIRPORT_GONE`). `RESET` is not about airports; `CURRENT` with another session is. Every other client gets the layout of the primary
  airport only, and the records that it always got: `max_airports`, `airports` of `SESSION` and `at` of `AIRCRAFT` are at the end of their
  records and are left out while they say nothing. A server that does not know the word ignores it, its `SERVER` record has no
  `max_airports`, and `SESSION` tells of the one airport.
- **Finding airports.** A server with `max_airports` answers the command `find`: `find TEXT` looks for airports by code or name, and
  `find @53.42,-6.27` for those around that place. The answer is one [`FOUND`](#record-16-found) record with the command's `id` and at most 20
  airports, best first, and then the last `SWEATBOX_REPLY`. The command does not wait behind others of the same client. A client may send 5
  in a second, and 3 can be under way: more are refused. [`SOURCE`](#record-15-source) says how the server's own airport data is.
- <a id="where-the-airports-are"></a>**Where the airports are.** For a map of all airports a client asks for their list with a GET of
  kind 5 and an empty name, when `SOURCE` has `places` 1. The answer is like that for a file: DATA pieces, then the `SWEATBOX_REPLY`. The
  list has a byte 1, its version, and then for each airport: a byte with the length of its code in bits 0 to 3 (1 to 7) and its size in
  bits 4 and 5 (0 a runway only, 1 taxiways too, 2 a tower, 3 a large airport), the code in capital letters and digits, and its latitude and
  longitude as `i32` each, in 1e-7 degrees. The airports that matter most come first. There are some 31,000 airports in 400 KB, so the server sends everything else
  that the client is to get before it. The list is only about the server's airport data, not about the airports of the library.
  A client that has the list needs to ask for it again only after the state in `SOURCE` was another one: the server's data can be new then.
- **Waiting for an airport.** A command that needs an airport which the session does not have waits until its layout is there, for a minute at
  most, and what stands behind it in the line waits too. Every 8 seconds a `SWEATBOX_REPLY` of kind 1 says so: a client that gives up a
  command after a time without an answer counts from the last one.
- **Commands.** `SWEATBOX_COMMAND` carries a line as a person types it and the aircraft it is for. The answer is one or more
  [`SWEATBOX_REPLY`](#0x71-sweatbox_reply) with the command's `id`; the last one has kind 2 (done) or 3 (refused).
- **Files.** A client stores a file with PUT pieces, in order, and gets the last `SWEATBOX_REPLY` once it is stored or
  refused. It asks for one with GET and gets DATA pieces, then the `SWEATBOX_REPLY`. Names are unique in the library, but
  navigation data for one airport, as older clients make it, has names for each account: GET takes the account's own file of that name, else another's. A
  server has the navigation data of the whole world once: a PUT with it replaces what was there, whoever had stored it. One transfer at a time each way. A PUT may
  hold any of the four formats of [the files](sweatbox.md#files); the server tells them apart by what is in them, and stores and
  sends openfsd's own. [Navigation data](sweatbox-files.md#navigation-data) has one format, and may have 16 MB. The pieces have a rate limit of their own: 40 a second, 40 at once. A client that sends them at
  32 a second and never has more than a few in flight stays below it, and commands go out in between.
- **Not trusted.** The server checks every message against the account's rating and the session's owner; the `may_operate`,
  `mine` and `may_admin` fields only tell a client what to show.

### Sweatbox records

The body of [`SWEATBOX_STATE`](#0x73-sweatbox_state) is records, one after another: `u8` kind, `vu` length, then
the fields. A receiver skips kinds it does not know and bytes after the last field it knows, and reads a field that is missing at
the end as zero (or empty). A text longer than its limit is cut at a character.

The last fields of an `AIRCRAFT` record, from `motion` on, are a `FULL` state of [v2 motion](protocol-v2-motion.md), the same that the
aircraft's `STATE`s are made from. A client that draws the aircraft evaluates that model at the network's time, and joins the next
record to what it shows as [receivers do](protocol-v2-motion.md#receiver-convergence) with a new `STATE`: a turning aircraft goes on turning between two
records. The record of an aircraft that stands still is not repeated; what it says holds. When the session is paused or goes on, and when an
aircraft is moved at once, a record comes at once.

<!-- sweatbox:begin (generated by tests/fixtures/v2/gen.py) -->

| Kind | Name | Purpose |
|---|---|---|
| 1 | [SERVER](#record-1-server) | What this operator may do here. The first record a client gets, and again when it changes. |
| 2 | [SESSION](#record-2-session) | One of the training sessions running: new, or changed. |
| 3 | [CURRENT](#record-3-current) | The session this operator is in now. |
| 4 | [SESSION_GONE](#record-4-session_gone) | A session was closed. |
| 5 | [AIRCRAFT](#record-5-aircraft) | An aircraft of the session the operator is in: new, or changed (where it is and how it moves once a second). |
| 6 | [GONE](#record-6-gone) | An aircraft of that session is gone. |
| 7 | [FILE](#record-7-file) | A file of the server's library: new, or changed. |
| 8 | [FILE_GONE](#record-8-file_gone) | A file was deleted. |
| 9 | [RESET](#record-9-reset) | Forget the aircraft; all of them follow (the operator joined another session, or it went back in time). |
| 10 | [ROUTE](#record-10-route) | The way that an aircraft of the session taxies along, and the one that comes after it: sent when it gets another one. It holds as long as `way` of its `AIRCRAFT` is the same number. |
| 11 | [FMS](#record-11-fms) | The flight plan that an aircraft of the session flies by, as it is now: sent when it gets another one, and when something about it changed, such as the leg it flies. It holds as long as `fms` of its `AIRCRAFT` is the same number. |
| 12 | [FMS_LINE](#record-12-fms_line) | The line that an aircraft will fly along its plan, with turns, arcs and holds, from about where it was at that time. Sent with `FMS`, and again when the line is another one now. |
| 13 | [AIRPORT](#record-13-airport) | An airport of the session the operator is in: new, or changed. Only to a client that sent `watch` with `airports`. |
| 14 | [AIRPORT_GONE](#record-14-airport_gone) | The session does not have that airport any more. |
| 15 | [SOURCE](#record-15-source) | The airports that the server has beside those of its library: X-Plane's airport data, which an administrator adds. Only to a client that sent `watch` with `airports`: after `SERVER`, and when it changes. |
| 16 | [FOUND](#record-16-found) | The airports that the command `find` found, those that fit best first. It comes before the `SWEATBOX_REPLY` that ends the command. Only to a client that sent `watch` with `airports`. |

#### Record 1 SERVER

What this operator may do here. The first record a client gets, and again when it changes.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `enabled` | u8 | 1: the sweatbox is on. |
| 2 | `forced` | u8 | 1: the server's options decide that; nobody can switch it. |
| 3 | `may_operate` | u8 | 1: this account may run sessions. |
| 4 | `may_admin` | u8 | 1: it may switch the sweatbox on and off. |
| 5 | `min_rating` | u8 | The rating it takes to run sessions. |
| 6 | `max_sessions` | vu | Sessions at once. |
| 7 | `max_aircraft` | vu | Aircraft in one session. |
| 8 | `max_navdata` | vu | Bytes that a file with navigation data may have; 0: this server knows no such files. |
| 9 | `max_airports` | vu | Airports that one session may have. Only to a client that sent `watch` with `airports`; to others it is left out. Left out or 0: `AIRPORT` records do not come, the session has one airport, and `SESSION` tells of it. |

Example (`sweatbox.tsv`, `server-on`): An instructor on a network where the sweatbox is on.

```text
hex 01 0c 01 00 01 00 08 10 c8 01 80 80 80 10
```

#### Record 2 SESSION

One of the training sessions running: new, or changed.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | Its number, 1.. |
| 2 | `name` | str TEXT, 0..32 bytes | Its name. |
| 3 | `icao` | str TEXT, 0..7 bytes | Its primary airport, empty before one is loaded. |
| 4 | `airport` | str TEXT, 0..48 bytes | That airport's name in the library, empty if it is not from there. |
| 5 | `owner` | str TEXT, 0..10 bytes | Callsign of the operator who opened it. |
| 6 | `owner_cid` | vu | Account. |
| 7 | `paused` | u8 | 1: nothing moves. |
| 8 | `mine` | u8 | 1: this operator may steer it. |
| 9 | `delete_parked` | u8 | 1: arrivals leave when they reach their parking space. |
| 10 | `spacing` | u8 | 1: taxiing aircraft stop behind others. |
| 11 | `reports` | u8 | 1: pilots report on the command frequency. |
| 12 | `elapsed_s` | vu | Seconds it has run, pauses not counted. |
| 13 | `arrivals` | vu | Landings so far. |
| 14 | `departures` | vu | Takeoffs so far. |
| 15 | `aircraft` | vu | Aircraft there now. |
| 16 | `waiting` | vu | Aircraft of the scenario still to come. |
| 17 | `next_s` | vu | Seconds to the next of them. |
| 18 | `freq_khz` | vu | The command frequency, kHz. |
| 19 | `rewind_s` | vu | How many seconds it can go back. |
| 20 | `operators` | str TEXT, 0..159 bytes | Callsigns of the operators in it, a blank between. |
| 21 | `taxi_kt` | vu | How fast aircraft taxi at most, knots. 0: each type its usual speed. |
| 22 | `navdata` | str TEXT, 0..48 bytes | The name of its navigation data in the library. Empty: none, or `nav_private` is set. |
| 23 | `nav_cycle` | str TEXT, 0..7 bytes | The cycle of that, such as `2601`, or empty. |
| 24 | `nav_to` | str TEXT, 0..11 bytes | The last day of that cycle, such as `2026-02-18`, or empty. |
| 25 | `nav_private` | u8 | Always 0. From older servers 1: the session flies by another account's file, and this client gets its cycle and last day, not its name or bytes. |
| 26 | `wind` | str TEXT, 0..23 bytes | The wind on the ground at its airport, magnetic: `270/15G25` (from 270 degrees at 15 knots with gusts of 25), `VRB/3`. Empty: calm, or an older server. |
| 27 | `wind_base` | u8 | The wind that nobody has set by hand: 1 is the real one, 2 is none. 0: an older server, and the fields after it say nothing. |
| 28 | `wind_from` | u8 | Where `wind` is from: 1 set by hand, 2 the airport's weather report, 3 an estimate from the forecast. 0: none of them, and it is calm. |
| 29 | `wind_lack` | u8 | Why it is calm where the real wind should be: 1 this server gets no real weather, 2 the forecast is not there yet, 3 it cannot be had at the moment. 0: there is a forecast, or `wind_base` is 2. |
| 30 | `forecast_min` | svu | Minutes since the forecast was made; -1: there is none. |
| 31 | `report_min` | svu | Minutes since the airport's weather report was made; -1: there is none. |
| 32 | `winds` | list, 0..24 | The wind above its airport, from low to high: at the standard altitudes and at those set by hand. Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows. |
| | `winds[].ft` | vu | The altitude, feet. |
| | `winds[].dir` | vu | Where it blows from, magnetic, 1 to 360; 0: calm. |
| | `winds[].kt` | vu | Knots. |
| | `winds[].hand` | u8 | 1: set by hand for this altitude. |
| 33 | `airports` | str TEXT, 0..127 bytes | The ICAO codes of the airports that are worked, the primary one first, a blank between. Left out while that is `icao` alone. |

Example (`sweatbox.tsv`, `session-dublin`): A session at Dublin with two operators.

```text
hex 02 8e 01 01 0d 45 76 65 6e 69 6e 67 20 63 6c 61 73 73 04 45 49 44 57 04
hex 45 49 44 57 0a 45 49 44 57 5f 49 5f 54 57 52 c1 84 3d 00 01 01 01 00 f2
hex 05 03 05 0c 04 2e 8f ae 08 ee 05 12 45 49 44 57 5f 49 5f 54 57 52 20 41
hex 42 43 5f 53 55 50 0f 09 45 49 44 57 20 32 36 30 31 04 32 36 30 31 0a 32
hex 30 32 36 2d 30 32 2d 31 38 01 09 32 37 30 2f 31 35 47 32 35 01 02 00 dc
hex 06 22 03 06 b8 17 98 02 18 00 07 b0 ea 01 a2 02 5a 01 06 d8 b0 02 00 00
hex 00
```

#### Record 3 CURRENT

The session this operator is in now.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | Its number, 0: none. |
| 2 | `at` | str TEXT, 0..7 bytes | The airport of the session where this operator works, by its ICAO code: commands that name none are about that one. Only to a client that sent `watch` with `airports`, and again when it changes. Left out or empty: the primary one. |

Example (`sweatbox.tsv`, `current`): The operator is in session 1.

```text
hex 03 01 01
```

#### Record 4 SESSION_GONE

A session was closed.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | Its number. |

Example (`sweatbox.tsv`, `session-gone`): Session 300 was closed.

```text
hex 04 02 ac 02
```

#### Record 5 AIRCRAFT

An aircraft of the session the operator is in: new, or changed (where it is and how it moves once a second).

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | Its session id on the network, as in `HANDLE_BIND`. |
| 2 | `callsign` | str TEXT, 0..10 bytes | Callsign. |
| 3 | `type` | str TEXT, 0..15 bytes | Type as filed, with prefix and equipment suffix. |
| 4 | `engine` | u8 | `P` piston, `T` turboprop, `J` jet, `H` helicopter (ASCII). |
| 5 | `weight` | u8 | `S` small, `M` small+, `L` large, `H` heavy. |
| 6 | `rules` | u8 | Flight rules: `V`, `I`, `D`, `S`. |
| 7 | `dep` | str TEXT, 0..7 bytes | Departure aerodrome. |
| 8 | `arr` | str TEXT, 0..7 bytes | Destination aerodrome. |
| 9 | `cruise_ft` | vu | Cruise altitude, feet. |
| 10 | `route` | str TEXT, 0..255 bytes | Route: its first 255 bytes; `route_rest` has the rest. |
| 11 | `remarks` | str TEXT, 0..127 bytes | Remarks (cut to fit). |
| 12 | `squawk` | vu | Transponder code, its four digits read as a decimal number. |
| 13 | `xpdr` | u8 | 0 standby, 1 normal, 2 identing. |
| 14 | `lat_e7` | i32 | Latitude, degrees × 10^7. |
| 15 | `lon_e7` | i32 | Longitude, degrees × 10^7. |
| 16 | `alt_ft` | i32 | Altitude above mean sea level, feet. |
| 17 | `vs_fpm` | i32 | Vertical speed, feet a minute. |
| 18 | `gs_kt` | vu | Ground speed, knots. |
| 19 | `hdg` | vu | Heading, magnetic, whole degrees. |
| 20 | `track` | vu | Track, true, whole degrees. |
| 21 | `on_ground` | u8 | 1: on the ground. |
| 22 | `st` | u8 | What it is doing: 1 parked, 2 taxiing, 3 holding, 4 holding short, 5 stopped behind someone, 6 lining up or lined up, 7 taking off, 8 departing, 9 flying where it was sent, 10 upwind, 11 crosswind, 12 downwind, 13 base, 14 final, 15 landing, 16 stopped on the runway, 17 leaving the runway, 18 clear of the runway. |
| 23 | `status` | str TEXT, 0..63 bytes | The same for people: `Holding short of 28L`. |
| 24 | `todo` | str TEXT, 0..95 bytes | Its instruction. |
| 25 | `runway` | str TEXT, 0..15 bytes | Runway it departs from or lands on, or empty. |
| 26 | `hold_short` | str TEXT, 0..15 bytes | What it holds short of now, or empty. |
| 27 | `on` | str TEXT, 0..15 bytes | Parking space, taxiway or runway it is on, or empty. |
| 28 | `want_hdg` | i32 | Heading it was given, magnetic; -1: none. |
| 29 | `want_alt` | i32 | Altitude it was given, feet; -1: none. |
| 30 | `want_kt` | i32 | Speed it was given, knots; on the ground the most it taxies at. -1: none. |
| 31 | `landing` | u8 | 0 full stop, 1 touch and go, 2 stop and go, 3 low approach. |
| 32 | `cleared_takeoff` | u8 | 1: cleared for takeoff. |
| 33 | `traffic` | i32 | Pattern: -1 left, 1 right, 0 not in it. |
| 34 | `helo` | u8 | 1: a helicopter. |
| 35 | `way` | vu | The number of the way it taxies along, as in `ROUTE`; 0: none. |
| 36 | `way_ft` | vu | How far along it, feet. |
| 37 | `way_held` | vu | The holds of that way that still hold it: bit 0 for the first. |
| 38 | `fms` | vu | The number of the flight plan it has, as in `FMS`; 0: none, and the fields after this one say nothing. |
| 39 | `fms_leg` | svu | The leg of that `FMS` it flies, 0 for the first; -1: it does not fly along its plan now. |
| 40 | `lnav` | u8 | Along the plan: 0 no, 1 yes, 2 on a heading until it meets a course or the localizer, 3 in a hold. |
| 41 | `vnav` | u8 | Altitudes: 0 as it was told, 1 as the procedure says, 2 as it was told, in time for a crossing restriction, 3 down an approach. |
| 42 | `next` | str TEXT, 0..11 bytes | The fix it flies to, or empty. |
| 43 | `next_nm10` | svu | How far that is along the plan, tenths of a nautical mile; -1: not known. |
| 44 | `next_s` | svu | Seconds until it is there; -1: not known. |
| 45 | `approach` | str TEXT, 0..7 bytes | The approach in its plan, or empty. |
| 46 | `app_cleared` | u8 | 1: cleared for that approach; 2: for the localizer only. |
| 47 | `missed` | u8 | 1: it flies the missed approach of its plan. |
| 48 | `motion` | u8 | 1: the fields after this one, up to `acc_vert`, are its motion, a `FULL` state of [v2 motion](protocol-v2-motion.md) in the units used there, with `lat_e7` and `lon_e7` as its place; 0: an older server, they say nothing. |
| 49 | `mflags` | u8 | Bit 0 on the ground, bit 1 paused, bit 2 teleport: it was put there, and is not to be drawn on the way. |
| 50 | `t0` | vu | Network time of that state, ms. |
| 51 | `alt_cm` | svu | Altitude, cm. |
| 52 | `hdg16` | vu | Heading, true, 16-bit binary angle. |
| 53 | `pitch16` | svu | Pitch, nose up, 16-bit binary angle. |
| 54 | `bank16` | svu | Bank, right wing down, 16-bit binary angle. |
| 55 | `vn` | svu | Velocity north, cm/s. |
| 56 | `ve` | svu | Velocity east, cm/s. |
| 57 | `vu` | svu | Velocity up, cm/s. |
| 58 | `yaw_rate` | svu | How fast the heading changes, 2^-19 turn/s. |
| 59 | `roll_rate` | svu | How fast the bank changes, 2^-19 turn/s. |
| 60 | `pitch_rate` | svu | How fast the pitch changes, 2^-19 turn/s. |
| 61 | `acc_along` | svu | Acceleration along the way, cm/s². |
| 62 | `acc_vert` | svu | Acceleration up, cm/s². |
| 63 | `exit` | str TEXT, 0..15 bytes | Taxiway along which it was told to leave the runway after the landing, or empty. Empty again when it has left it. |
| 64 | `exit_side` | svu | Side to which it was told to leave the runway: -1 left, 1 right, 0 none. |
| 65 | `waits` | u8 | Does it go on by itself? 0: yes, or it is parked. 1: it stands behind another aircraft, and goes on when that does. 2: it waits for an instruction, nothing happens before that. 3: it stands because it was told to hold position. |
| 66 | `waits_s` | svu | Since when it waits, in seconds as `elapsed_s` of `SESSION`; -1: it does not wait. `waits` and `waits_s` both 0: an older server, which does not say. |
| 67 | `behind` | str TEXT, 0..10 bytes | Callsign of the aircraft that it stands behind, or in the circuit is to land behind, or empty. |
| 68 | `cleared_land` | u8 | 1: an operator noted that it is cleared to land. 0 again when it has landed, goes around or gets another approach. It lands without it too. |
| 69 | `contact` | str TEXT, 0..23 bytes | Who its pilot talks to, as an operator wrote it (`TOWER 118.6`), or empty. |
| 70 | `route_rest` | str TEXT, 0..256 bytes | What follows `route` when the route is longer than that has room for, or empty. |
| 71 | `rerouted` | u8 | 1: an operator has given it another route since the one in `route` was filed. |
| 72 | `sid_top` | vu | With a departure in its flight plan, until it has flown that: the altitude its climb on it ends at, feet. 0: no departure ahead. |
| 73 | `sid_top_by` | u8 | Where `sid_top` is from. 0: there is none, or an older server. 1: the altitude that this aircraft was given. 2: the top altitude an operator or the scenario set for that departure. 3: the path of the departure ends at it. 4: the airport's initial climb altitude. |
| 74 | `ias_kt` | vu | Its indicated airspeed, knots, which is what `want_kt` is about; `gs_kt` is its speed over the ground. 0: on the ground, or an older server. |
| 75 | `clearance` | u8 | Its IFR clearance. 0: an older server, which has none. 1: it needs none, or none any more. 2: it is under IFR, before its departure and has none yet. 3: it has the one in `clr`. |
| 76 | `clr` | str TEXT, 0..319 bytes | What it is cleared for, as the command `clr` of the sweatbox takes it ([sweatbox commands](sweatbox-commands.md#the-ifr-clearance)), or empty. |
| 77 | `atc_squawk` | vu | The squawk code that a controller entered for it last, digits as a decimal number; 0: none. |
| 78 | `atc_temp_ft` | vu | The temporary altitude that a controller entered for it last, feet; 0: none. |
| 79 | `atc_cruise_ft` | vu | The final altitude that a controller entered for it last, feet; 0: none. |
| 80 | `at` | str TEXT, 0..7 bytes | The ICAO code of the airport it belongs to. Empty, or left out at the end of the record, while that is the primary one, the `icao` of `SESSION`. |
| 81 | `tod_nm10` | svu | While it cruises along its flight plan: how far it is to its top of descent, where it has to begin its descent or does so by itself, tenths of a nautical mile along the plan. Below 0: it is past that point and waits to be told to descend. Left out or 0: there is none, or an older server. |
| 82 | `circuit` | vu | In the traffic circuit, what it was told about this round, added up: 1 it makes a short approach, 2 it extends the leg that it is on until it is told to turn, 4 it will turn to the next leg by a 270. Left out or 0: nothing of that, or an older server. |
| 83 | `circuit_nm10` | vu | In the traffic circuit, the size of that: how far beside the runway its downwind is, tenths of a nautical mile (jets fly wider). Left out or 0: it is in none, or an older server. |

Example (`sweatbox.tsv`, `aircraft-holding`): Holding short at Dublin.

```text
hex 05 d1 01 00 02 d8 8b 87 d0 49 d0 06 41 41 4c 31 32 33 08 48 2f 42 37 37
hex 32 2f 4c 4a 48 49 04 45 49 44 57 04 4b 4a 46 4b b8 91 02 11 53 55 52 4f
hex 58 20 44 43 54 20 35 34 4e 30 31 35 57 03 2f 56 2f d9 10 01 1f d7 71 88
hex fc 43 42 38 00 00 00 f2 00 00 00 00 00 67 65 01 04 14 48 6f 6c 64 69 6e
hex 67 20 73 68 6f 72 74 20 6f 66 20 32 38 4c 13 54 61 78 69 20 74 6f 20 32
hex 38 4c 20 76 69 61 20 41 20 42 03 32 38 4c 03 32 38 4c 01 42 ff ff ff ff
hex ff ff ff ff ff ff ff ff 00 00 00 00 00 00 00 07 86 12 02 00 01 00 00 00
hex 01 01 00 00 00 01 01 80 b8 99 29 a0 73 d2 8f 01 00 00 00 00 00 00 00 00
hex 00 00 00 00 02 94 0b 00 00 00 00 00 00 00 00 02 00 00 00 00
```

#### Record 6 GONE

An aircraft of that session is gone.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | Its session id. |

Example (`sweatbox.tsv`, `gone`): The first of them left.

```text
hex 06 08 00 02 d8 8b 87 d0 49 d0
```

#### Record 7 FILE

A file of the server's library: new, or changed.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `kind` | u8 | 1 airport, 2 scenario, 3 saved session, 4 navigation data (only to a client that sent `watch navdata`). |
| 2 | `name` | str TEXT, 0..48 bytes | Name in the library. |
| 3 | `icao` | str TEXT, 0..7 bytes | Airport it is, or is for. Empty for navigation data: it is that of the whole world. |
| 4 | `owner` | str TEXT, 0..32 bytes | Name of who stored it. |
| 5 | `owner_cid` | vu | Account. |
| 6 | `mine` | u8 | 1: this operator may replace or delete it. |
| 7 | `size` | vu | Bytes. |
| 8 | `aircraft` | vu | Aircraft in it (scenario, saved session). |
| 9 | `changed` | vu64 | Unix time, seconds. |
| 10 | `cycle` | str TEXT, 0..7 bytes | Navigation data: the cycle, such as `2601`, or empty. |
| 11 | `from` | str TEXT, 0..11 bytes | Its first day, such as `2026-01-22`, or empty. |
| 12 | `to` | str TEXT, 0..11 bytes | Its last day, or empty. |
| 13 | `shared` | u8 | Navigation data: always 1, everybody who may use the sweatbox may have it. From older servers 0: only its owner may. |
| 14 | `closed` | u8 | Always 0. From older servers 1: another account's navigation data, shown to administrators. They can delete it, but not fetch or use it; the fields hold its name, size and owner, and are empty or 0 otherwise. |
| 15 | `source` | str TEXT, 0..47 bytes | Navigation data: where it is from, as the file says. |

Example (`sweatbox.tsv`, `file-scenario`): A scenario in the library.

```text
hex 07 32 02 10 45 49 44 57 20 6d 6f 72 6e 69 6e 67 20 28 32 29 04 45 49 44
hex 57 08 4a 61 6e 65 20 52 6f 65 c1 84 3d 01 8a 38 17 80 9b ad d9 06 00 00
hex 00 00 00 00
```

#### Record 8 FILE_GONE

A file was deleted.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `kind` | u8 | 1 airport, 2 scenario, 3 saved session, 4 navigation data (only to a client that sent `watch navdata`). |
| 2 | `name` | str TEXT, 0..48 bytes | Name in the library. |
| 3 | `owner_cid` | vu | Account. Navigation data is told apart by kind, name and account: each account has names of its own. Other files by kind and name. |

Example (`sweatbox.tsv`, `file-gone`): It was deleted.

```text
hex 08 15 02 10 45 49 44 57 20 6d 6f 72 6e 69 6e 67 20 28 32 29 c1 84 3d
```

#### Record 9 RESET

Forget the aircraft; all of them follow (the operator joined another session, or it went back in time).

Example (`sweatbox.tsv`, `reset`): Another session: forget the aircraft.

```text
hex 09 00
```

#### Record 10 ROUTE

The way that an aircraft of the session taxies along, and the one that comes after it: sent when it gets another one. It holds as long as `way` of its `AIRCRAFT` is the same number.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | The aircraft's session id. |
| 2 | `way` | vu | The number of this way; 0: it does not taxi yet, and there is only `then_points`. |
| 3 | `length_ft` | vu | Its length, feet. |
| 4 | `back` | vu | Up to this point the aircraft is pushed back, tail first; 0: not at all. |
| 5 | `points` | list, 0..240 | Points from its start to its end; between them the way is straight within some feet. |
| | `points[].lat_e7` | i32 | Latitude, degrees × 10^7. |
| | `points[].lon_e7` | i32 | Longitude, degrees × 10^7. |
| 6 | `holds` | list, 0..11 | Where it holds short, in their order. |
| | `holds[].at` | vu | The number of its point, 0 for the first. |
| | `holds[].name` | str TEXT, 0..15 bytes | What it holds short of; empty: clear of the runway that it leaves. |
| 7 | `push` | u8 | 1: a pushback, all of it. After the point `back` a tug pulls the aircraft forward. |
| 8 | `then_back` | vu | As `back`, for `then_points`. |
| 9 | `then_points` | list, 0..240 | The way that it was told for after this one: behind a pushback, or once it has landed. After a landing it begins where the aircraft is expected to leave the runway, and is sent again when that is another place. |
| | `then_points[].lat_e7` | i32 | Latitude, degrees × 10^7. |
| | `then_points[].lon_e7` | i32 | Longitude, degrees × 10^7. |
| 10 | `then_holds` | list, 0..11 | Where it holds short on that, in their order. |
| | `then_holds[].at` | vu | The number of its point, 0 for the first. |
| | `then_holds[].name` | str TEXT, 0..15 bytes | What it holds short of; empty: clear of the runway that it leaves. |

Example (`sweatbox.tsv`, `route`): Pushed back to the second point, then to runway 28L, with a hold short of 34 on the way. From an older server: it ends with `holds`.

```text
hex 0a 3f 00 02 d8 8b 87 d0 49 d0 07 94 14 01 05 1f d8 02 10 fc 44 cc c0 1f
hex d7 ee 88 fc 44 9d e0 1f d7 b3 f0 fc 44 09 70 1f d7 71 88 fc 43 42 38 1f
hex d7 69 b8 fc 43 22 f8 02 02 02 33 34 03 03 32 38 4c
```

#### Record 11 FMS

The flight plan that an aircraft of the session flies by, as it is now: sent when it gets another one, and when something about it changed, such as the leg it flies. It holds as long as `fms` of its `AIRCRAFT` is the same number.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | The aircraft's session id. |
| 2 | `fms` | vu | The number of this plan. |
| 3 | `dep` | str TEXT, 0..7 bytes | Departure airport, or empty. |
| 4 | `arr` | str TEXT, 0..7 bytes | Destination, or empty. |
| 5 | `rwy_dep` | str TEXT, 0..7 bytes | Runway of the departure, or empty. |
| 6 | `rwy_arr` | str TEXT, 0..7 bytes | Runway of the arrival, or empty. |
| 7 | `sid` | str TEXT, 0..7 bytes | Departure procedure, or empty. |
| 8 | `sid_trans` | str TEXT, 0..7 bytes | Its transition, or empty. |
| 9 | `star` | str TEXT, 0..7 bytes | Arrival procedure, or empty. |
| 10 | `star_trans` | str TEXT, 0..7 bytes | Its transition, or empty. |
| 11 | `app` | str TEXT, 0..7 bytes | Approach, or empty. |
| 12 | `app_trans` | str TEXT, 0..7 bytes | Its transition, or empty. |
| 13 | `legs` | list, 0..120 | Its legs, from a few before the one it flies. Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows. |
| | `legs[].name` | str TEXT, 0..11 bytes | Where it ends: `NEVRI`, `28L`; `(3000)` where that is an altitude. |
| | `legs[].via` | str TEXT, 0..7 bytes | The procedure or airway it belongs to; empty: direct. |
| | `legs[].sec` | u8 | 0 en route, 1 departure, 2 arrival, 3 approach, 4 missed approach. |
| | `legs[].flags` | vu | Bits: 0 flown already, 1 it flies this one, 2 fly over its end, 3 a hold, 4 nothing leads on from here, 5 a limit is the operator's, 6 initial approach fix, 7 final approach fix, 8 missed approach point, 9 a heading or course without an end. What the operator did to the plan: 10 told instead of it, and "on course" takes it out again, 11 a place put in front of it, 12 with bit 4: nothing is to follow, 13 with bit 0: passed over, not flown; without it: to be flown once more, 14 one of the places told last, which another "direct to" replaces. |
| | `legs[].lat_e5` | svu | Latitude of its end, degrees × 10^5, less that of the leg before (of the first: less 0). |
| | `legs[].lon_e5` | svu | Longitude, the same. |
| | `legs[].alt` | u8 | Altitude there: 0 any, 1 at, 2 at or above, 3 at or below, 4 between `alt1` and `alt2`, 5 `alt1` at the fix, and `alt2` where the leg meets the glide path. |
| | `legs[].alt1` | svu | Feet; of two the higher one. |
| | `legs[].alt2` | svu | Feet, the lower one. |
| | `legs[].spd` | u8 | Speed there: 0 any, 1 at, 2 at most, 3 at least. |
| | `legs[].kt` | vu | Knots. |
| | `legs[].crs` | svu | Course of the leg, magnetic; -1: none. |
| | `legs[].nm10` | vu | Its length, tenths of a nautical mile. |
| | `legs[].turn` | u8 | `L` or `R`: the turns of a hold, or the turn onto the leg where that is published; else 0. |

Example (`sweatbox.tsv`, `fms`): The plan of that arrival: made-up fixes, the second one is next, and it is to hold there with left turns.

```text
hex 0b a9 01 00 02 e5 cb d6 b8 4e 3a 0c 04 45 47 4c 4c 04 58 58 44 42 00 03
hex 32 38 4c 00 00 07 41 4c 50 48 4f 31 58 00 04 49 32 38 4c 05 42 52 41 56
hex 49 04 21 05 41 4c 50 48 4f 07 41 4c 50 48 4f 31 58 02 01 a0 e0 85 05 ff
hex bc 3f 02 d0 8c 01 00 00 00 01 00 00 23 05 42 52 41 56 49 07 41 4c 50 48
hex 4f 31 58 02 42 b0 ea 01 8f bf 05 04 80 7d e0 5d 02 dc 01 dc 04 bb 01 00
hex 15 05 42 52 41 56 49 00 00 88 08 00 00 00 00 00 00 00 dc 04 00 4c 1d 03
hex 32 38 4c 04 49 32 38 4c 03 84 02 90 c2 04 ef 99 07 01 f4 03 00 00 00 b0
hex 04 ad 02 00
```

#### Record 12 FMS_LINE

The line that an aircraft will fly along its plan, with turns, arcs and holds, from about where it was at that time. Sent with `FMS`, and again when the line is another one now.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | The aircraft's session id. |
| 2 | `fms` | vu | The number of the plan. |
| 3 | `points` | list, 0..400 | Points of the line; between them it is straight. None: it is not known. |
| | `points[].lat_e5` | svu | Latitude, degrees × 10^5, less that of the point before (of the first: less 0). |
| | `points[].lon_e5` | svu | Longitude, the same. |

Example (`sweatbox.tsv`, `fms-line`): The line of that plan.

```text
hex 0c 20 00 02 e5 cb d6 b8 4e 3a 0c 04 c0 fc 86 05 df 91 43 88 40 97 c0 01
hex b8 17 d7 36 e0 b8 04 af 8d 07
```

#### Record 13 AIRPORT

An airport of the session the operator is in: new, or changed. Only to a client that sent `watch` with `airports`.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `icao` | str TEXT, 0..7 bytes | Its ICAO code, by which it is known here. |
| 2 | `name` | str TEXT, 0..47 bytes | Its name, empty if it is not known. |
| 3 | `lat_e7` | i32 | Latitude of about its middle, degrees × 10^7. |
| 4 | `lon_e7` | i32 | Longitude, degrees × 10^7. Both 0: not known. |
| 5 | `field_ft` | svu | Elevation, feet. |
| 6 | `var10` | svu | Magnetic variation, tenths of a degree, east positive. |
| 7 | `state` | u8 | Its layout: 1 on its way to the server, 2 there, 3 nobody has it. |
| 8 | `primary` | u8 | 1: the primary airport, the `icao` of `SESSION`. One of them is. |
| 9 | `worked` | u8 | 1: its arrivals wait for a clearance to land; 0: it runs by itself. |
| 10 | `source` | u8 | Where the layout is from: 1 the server's library, 2 the server's [airport data](#record-15-source), 3 a scenario or a saved session; 0 not known. |
| 11 | `file` | str TEXT, 0..48 bytes | Its name in the library, empty if it is not from there. |
| 12 | `gen` | vu | The number of its layout: with another one, another layout follows (`SWEATBOX_FILE`, LIVE). 0: there is none yet. |
| 13 | `aircraft` | vu | Aircraft that belong to it. |
| 14 | `inbound` | vu | Aircraft filed to it that are near. |
| 15 | `waiting` | vu | Of its aircraft, those that wait for an instruction. |
| 16 | `wind` | str TEXT, 0..23 bytes | The wind on the ground there, magnetic, as in `SESSION`. Empty: calm, or there is no layout yet. |
| 17 | `wind_from` | u8 | Where `wind` is from, as in `SESSION`. |
| 18 | `report_min` | svu | Minutes since its weather report was made; -1: there is none. |
| 19 | `winds` | list, 0..24 | The wind above it, as in `SESSION`. None while there is no layout. What is the same for the whole session is only there: `wind_base`, `wind_lack`, `forecast_min`. |
| | `winds[].ft` | vu | The altitude, feet. |
| | `winds[].dir` | vu | Where it blows from, magnetic, 1 to 360; 0: calm. |
| | `winds[].kt` | vu | Knots. |
| | `winds[].hand` | u8 | 1: set by hand for this altitude. |
| 20 | `runways` | str TEXT, 0..95 bytes | The ends of its runways that are in use, with a blank between them: the active runway, then the end in use of each other one. Empty: there is no layout yet. |
| 21 | `runway_from` | u8 | Why that runway is the active one: 1 set by hand (`active 28L`), 2 the wind, 3 the traffic there while the wind is light, 4 neither: it stays as it was, at first the longest. 0: there is none. |

Example (`sweatbox.tsv`, `airport-primary`): The primary airport of a session, from the library.

```text
hex 0d 4c 04 45 49 44 57 06 44 75 62 6c 69 6e 1f d7 71 88 fc 43 42 38 e4 03
hex 1d 02 01 01 01 04 45 49 44 57 01 09 02 01 09 32 37 30 2f 31 35 47 32 35
hex 02 22 02 06 b8 17 98 02 19 00 07 b0 ea 01 a2 02 5a 01 0a 32 38 4c 20 32
hex 38 52 20 33 34 02
```

#### Record 14 AIRPORT_GONE

The session does not have that airport any more.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `icao` | str TEXT, 0..7 bytes | Its ICAO code. |

Example (`sweatbox.tsv`, `airport-gone`): Nobody has needed it for a while.

```text
hex 0e 05 04 58 58 44 42
```

#### Record 15 SOURCE

The airports that the server has beside those of its library: X-Plane's airport data, which an administrator adds. Only to a client that sent `watch` with `airports`: after `SERVER`, and when it changes.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `state` | u8 | 0 this server cannot have them, 1 an administrator has not added them, 2 on their way to the server, 3 there, 4 they could not be fetched, and the server tries again by itself. |
| 2 | `percent` | u8 | How much of them is there, 0 to 100, while `state` is 2. |
| 3 | `places` | u8 | 1: a GET of kind 5 gives the list of [where they are](#where-the-airports-are). Older servers do not send it. |

Example (`sweatbox.tsv`, `source-off`): A server that has only the airports of its library.

```text
hex 0f 03 01 00 00
```

#### Record 16 FOUND

The airports that the command `find` found, those that fit best first. It comes before the `SWEATBOX_REPLY` that ends the command. Only to a client that sent `watch` with `airports`.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | The number of the command. |
| 2 | `coming` | u8 | 1: the list of the server's airport data is not there yet, and these are from the library. The same command finds more later. |
| 3 | `airports` | list, 0..20 | Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows. |
| | `airports[].icao` | str TEXT, 0..7 bytes | Its ICAO code, or the one that it is known by where it has none: what `center` and `airport` take. |
| | `airports[].name` | str TEXT, 0..47 bytes | Its name, empty if it is not known. |
| | `airports[].lat_e7` | i32 | Latitude of about its middle, degrees × 10^7. |
| | `airports[].lon_e7` | i32 | Longitude, degrees × 10^7. Both 0: not known. |
| | `airports[].library` | u8 | 1: it is in the server's library. |

Example (`sweatbox.tsv`, `found`): Command 12 was `find bravo`: two made-up airports.

```text
hex 10 3e 0c 00 02 1a 04 58 58 44 42 0b 42 72 61 76 6f 20 46 69 65 6c 64 1f
hex 97 28 80 fc b8 c4 40 01 1f 04 58 42 31 32 10 42 72 61 76 6f 20 53 61 6e
hex 64 20 53 74 72 69 70 ff ff ff ff 6b 49 d1 ff 00
```

<!-- sweatbox:end -->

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
| `svu` | a signed number as a `vu`: `2n` for `n` from 0 up, `-2n - 1` for a negative `n`. Only in the [records of the sweatbox](#sweatbox-records) |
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

A field's table says which kinds it accepts; others are rejected.

### Rules every receiver follows

- Fields are read in order; a message that ends inside a field, a length or count out of range, a
  string outside its class or an out-of-range value is **malformed**. The receiver drops it and MAY
  answer `ERROR` 4 (`SYNTAX`). Malformed input never closes the session by itself.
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
| 0x0C | [LANGUAGE](#0x0c-language) | both | The [language](#language) that the user reads (C→S), and the one that their account has (S→C). Capability `LANGUAGE`. |
| 0x0D | [SERVER_AWAY](#0x0d-server_away) | both | The server is about to [restart or to move](#a-server-that-restarts-or-moves) (S→C), and the client's answer (C→S): nothing more comes from it on this connection. Capability `AWAY`. |
| 0x10 | [HANDLE_BIND](#0x10-handle_bind) | S→C | A session enters this client's view: binds a per-receiver state handle and carries its identity. Re-sent with the same handle when the label or other fields change. |
| 0x11 | [HANDLE_UNBIND](#0x11-handle_unbind) | S→C | A session leaves this client's view; the handle is free. |
| 0x12 | [LABEL_SEARCH](#0x12-label_search) | C→S | Find sessions by label. |
| 0x13 | [LABEL_RESULT](#0x13-label_result) | S→C | Candidates for a LABEL_SEARCH, nearest first. |
| 0x14 | [SESSION_NAME](#0x14-session_name) | S→C | Who a session is, for a client that has no handle bound to it. The server sends it by itself, right before a message from or about that session (see [Session names](#session-names)). Capability `SESSION_NAMES`. |
| 0x15 | [PRESSURE_DELTA](#0x15-pressure_delta) | both | Pressure altitude minus the altitude in the motion state, for one aircraft (see [Pressure altitude](#pressure-altitude)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `PRESSURE_DELTA`. |
| 0x16 | [GROUND](#0x16-ground) | both | The terrain below one aircraft, as its own simulator has it, while it is low (see [Ground elevation](#ground-elevation)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `GROUND`. |
| 0x18 | [TEXT](#0x18-text) | both | Text: private, radio (frequencies), broadcast, ATC chat, wallop. |
| 0x20 | [QUERY](#0x20-query) | both | A client query (FSD `$CQ`), generalized: every FSD query type travels in this shape. |
| 0x21 | [REPLY](#0x21-reply) | both | A client query response (FSD `$CR`); same layout as QUERY. |
| 0x22 | [PLANE_INFO_REQUEST](#0x22-plane_info_request) | both | Ask a pilot for model-matching information. |
| 0x23 | [PLANE_INFO](#0x23-plane_info) | both | Model-matching information. |
| 0x24 | [ATIS](#0x24-atis) | both | One part of a controller's ATIS / controller info reply. |
| 0x30 | [ATC_CONFIG](#0x30-atc_config) | both | A controller's frequencies, facility and visibility range (C→S when they change; S→C for controllers in view). Its position travels in STATE datagrams. |
| 0x31 | [VIS_CENTER](#0x31-vis_center) | C→S | An additional visibility centre: for multi-sector controllers, and for an observer whose map moves. |
| 0x32 | [SECTOR_CLAIM](#0x32-sector_claim) | C→S | Claim ATC authority for a sector. |
| 0x33 | [SECTOR_RELEASE](#0x33-sector_release) | C→S | Give a sector up. |
| 0x34 | [SECTOR_RESULT](#0x34-sector_result) | S→C | Outcome of a claim or release, or a change imposed by the server. |
| 0x35 | [HANDOFF](#0x35-handoff) | both | ATC handoff of a target between two controllers. |
| 0x36 | [POINTOUT](#0x36-pointout) | both | Point a target out to another controller. |
| 0x37 | [ATC_DATA](#0x37-atc_data) | both | Shared ATC state about a target (tracking, labels, estimates) and controller-to-controller signals. |
| 0x38 | [SQUAWK_ASSIGN](#0x38-squawk_assign) | both | Ask a pilot client to set its transponder code. |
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
| 0x56 | [RENDEZVOUS](#0x56-rendezvous) | both | Candidate addresses: a client reports its own (ticket 0), the server sends each peer the other's. |
| 0x57 | [PEER_STATUS](#0x57-peer_status) | C→S | How a ticketed peer reaches this client: lets the server stop counting a directly connected peer as an observer of this client's own aircraft. |
| 0x58 | [PEER_SAMPLE](#0x58-peer_sample) | C→S | A state a peer sent directly, reported for the server's spot check against that peer's own uplink. |
| 0x59 | [USER_BLOCK](#0x59-user_block) | C→S | Block (or unblock) the account behind a session for peer to peer: no ticket is ever issued between the two accounts again. |
| 0x60 | [RADIO_SET](#0x60-radio_set) | C→S | The radios of this client: what each is tuned to, and whether it receives and transmits (see [voice](protocol-v2-voice.md)). The whole set each time; it replaces the one before. Capability `VOICE`. |
| 0x61 | [SITE_SET](#0x61-site_set) | C→S | Antenna sites of a controller or an observer, which its radios and loops name by id. The whole set each time; it replaces the one before. Capability `VOICE`. |
| 0x62 | [VOICE_STATE](#0x62-voice_state) | S→C | What this session may do with voice, now. Sent after the login and at every change. Capability `VOICE`. |
| 0x63 | [VOICE_TALK](#0x63-voice_talk) | S→C | Who talks: a transmission this client hears has begun or ended. The talker may be far outside the client's view: the message needs no handle and no position. The audio does not wait for it. Capability `VOICE`. |
| 0x64 | [VOICE_MUTE](#0x64-voice_mute) | C→S | A supervisor stops an account from transmitting, or lets it transmit again. Capability `VOICE`. |
| 0x65 | [LOOP_PUT](#0x65-loop_put) | C→S | A part of a recording that the server repeats on a frequency (an ATIS). Capability `VOICE`. |
| 0x66 | [LOOP_DROP](#0x66-loop_drop) | C→S | Stop and forget a recording. Capability `VOICE`. |
| 0x70 | [SWEATBOX_COMMAND](#0x70-sweatbox_command) | C→S | A command for the server's sweatbox (see [Sweatbox](#sweatbox)). Capability `SWEATBOX`. |
| 0x71 | [SWEATBOX_REPLY](#0x71-sweatbox_reply) | S→C | A line of the answer to a command or transfer, or something an operator should know. Only to clients that set the capability `SWEATBOX`. |
| 0x72 | [SWEATBOX_FILE](#0x72-sweatbox_file) | both | A piece of a file: stored in the server's library (PUT), asked for (GET), sent (DATA), or an airport or the navigation data of the session the operator is in (LIVE). The server sends openfsd's own formats; a PUT may also be a TWRTrainer file. Capability `SWEATBOX`. |
| 0x73 | [SWEATBOX_STATE](#0x73-sweatbox_state) | S→C | What an operator's client is told about the sweatbox: [records](#sweatbox-records). Only to clients that set the capability `SWEATBOX`. |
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
FSD $ERserver:EIDW_GND:008:JBU325:No flightplan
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
| | `edges.host` | str TOKEN, 1..255 bytes | Host name or IPv4 address, or an IPv6 address in brackets with `-` for each colon: `[2001-db8--1]`. |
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

### 0x0C LANGUAGE

The [language](#language) that the user reads (C→S), and the one that their account has (S→C). Capability `LANGUAGE`. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `tag` | str TOKEN, 0..35 bytes | The language, as a BCP 47 tag (`de`, `pt-BR`). Empty: none. |
| 2 | `chosen` | u8 | C→S: 1 the user chose it in the program, 0 it is the language of their computer. S→C: 1 the user chose it for the account, 0 they chose none (`tag` is empty). |

Example (`messages/0c-language.txt`, fixture `language-chosen`): The user chose Brazilian Portuguese in the program.

```text
hex 0c 05 70 74 2d 42 52 01
```

### 0x0D SERVER_AWAY

The server is about to [restart or to move](#a-server-that-restarts-or-moves) (S→C), and the client's answer (C→S): nothing more comes from it on this connection. Capability `AWAY`. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `kind` | u8 | 0 it stays after all, 1 it restarts, 2 another server goes on in its place. The answer has the same three values. |
| 2 | `quiet_s` | u16 | For so many seconds the client tells its user nothing about it, and shows what it showed. |
| 3 | `keep_s` | u16 | For so many seconds the session is kept: its newest `RESUME_TOKEN` is good for that long. |

Example (`messages/0d-server-away.txt`, fixture `away-restart`): The server restarts. Clients are quiet about it for two minutes, and may resume for five.

```text
hex 0d 01 00 78 01 2c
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

### 0x14 SESSION_NAME

Who a session is, for a client that has no handle bound to it. The server sends it by itself, right before a message from or about that session (see [Session names](#session-names)). Capability `SESSION_NAMES`. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | Session id. |
| 2 | `kind` | u8 | 1 pilot, 2 ATC, 3 observer. |
| 3 | `label` | str LABEL, 2..10 bytes | Its label. |

Example (`messages/14-session-name.txt`, fixture `session-name`): A supervisor out of view is about to write.

```text
hex 14 00 01 3c 37 d1 94 dd ec 03 07 41 42 43 5f 53 55 50
```

### 0x15 PRESSURE_DELTA

Pressure altitude minus the altitude in the motion state, for one aircraft (see [Pressure altitude](#pressure-altitude)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `PRESSURE_DELTA`. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `handle` | vu | The aircraft's handle at the receiving client (1..2097151); 0 from a client: its own aircraft. |
| 2 | `delta_ft` | i32 | Pressure altitude − altitude, feet (±10000). 0: no difference known. |

Example (`messages/15-pressure-delta.txt`, fixture `pressure-delta-own`): A pilot's own aircraft: QNH 1000 hPa, so pressure altitude reads 359 ft above true altitude.

```text
hex 15 00 00 00 01 67
```

### 0x16 GROUND

The terrain below one aircraft, as its own simulator has it, while it is low (see [Ground elevation](#ground-elevation)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `GROUND`. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `handle` | vu | The aircraft's handle at the receiving client (1..2097151); 0 from a client: its own aircraft. |
| 2 | `known` | u8 | 1: `ground_ft` is the terrain. 0: not known, or the aircraft is not low. |
| 3 | `ground_ft` | i32 | Feet above mean sea level (±30000); 0 when `known` is 0. |

Example (`messages/16-ground.txt`, fixture `ground-own`): A pilot's own aircraft on final at Dublin: the terrain below it is 202 ft above mean sea level.

```text
hex 16 00 01 00 00 00 ca
```

### 0x18 TEXT

Text: private, radio (frequencies), broadcast, ATC chat, wallop. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Recipient (any dest kind). |
| 3 | `text` | str TEXT, 0..4096 bytes | The message. |

FSD: `#TM`.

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

Example (`messages/20-query.txt`, fixture `cq-atc`): Is EIDW_GND a valid controller? (to SERVER; target taken out of the args).

```text
FSD $CQEIDW_GND:SERVER:ATC:EIDW_GND
hex 20 00 01 a1 86 38 6e 51 05 00 01 00 00 01 a1 86 38 6e 51 05 00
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

Example (`messages/21-reply.txt`, fixture `cr-atc`): Server: EIDW_GND is a valid controller (target at arg 1).

```text
FSD $CRSERVER:EIDW_GND:ATC:Y:EIDW_GND
hex 21 00 00 00 00 00 00 00 00 01 00 01 a1 86 38 6e 51 05 01 00 00 01 a1 86
hex 38 6e 51 05 01 01 59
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
FSD $CREIDW_ATIS:JBU325:ATIS:A:D
hex 24 00 02 2d 1d 6d 6e 40 5a 00 02 97 be 7c 2b 71 f9 01 01 44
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

Example (`messages/30-atc-config.txt`, fixture `atc-config`): What `%EIDW_P_APP:28550:5:150:...` implies.

```text
hex 30 00 01 83 3a a7 bf f8 8c 05 96 01 01 a6 ec 07
```

### 0x31 VIS_CENTER

An additional visibility centre: for multi-sector controllers, and for an observer whose map moves. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `index` | u8 | Centre index, 0..15. |
| 3 | `lat_e7` | i32 | Latitude, degrees × 10^7 (±900000000). |
| 4 | `lon_e7` | i32 | Longitude, degrees × 10^7 (±1800000000). |

FSD: `'`.

Example (`messages/31-vis-center.txt`, fixture `vis-center`): Secondary visibility centre 1.

```text
FSD 'EIDW_APP:1:53.4213900:-6.2700700
hex 31 00 01 9f 94 6b a6 90 89 01 1f d7 75 0c fc 43 43 64
```

### 0x32 SECTOR_CLAIM

Claim ATC authority for a sector. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sector` | str TOKEN, 1..32 bytes | Sector id (for example `EIDW_TWR`). |
| 2 | `facility` | u8 | Facility, 0..6. |
| 3 | `freq_khz` | vu | Primary frequency in kHz, 0 if none. |

Example (`messages/32-sector-claim.txt`, fixture `sector-claim`): Claim EIDW tower on 118.600.

```text
hex 32 08 45 49 44 57 5f 54 57 52 04 c8 9e 07
```

### 0x33 SECTOR_RELEASE

Give a sector up. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sector` | str TOKEN, 1..32 bytes | Sector id. |

Example (`messages/33-sector-release.txt`, fixture `sector-release`): Release it.

```text
hex 33 08 45 49 44 57 5f 54 57 52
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
hex 34 08 45 49 44 57 5f 54 57 52 01 00 00 00 00 00 00 00 2a 00 00 00 00 00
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
FSD $HOEIDW_APP:EISN_E_CTR:ROU1887
hex 35 01 00 01 9f 94 6b a6 90 89 00 01 7f a4 14 44 ac d5 00 01 4c f8 77 c5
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
FSD #PCEIDW_APP:EISN_E_CTR:CCP:PT:ROU1887
hex 36 00 01 9f 94 6b a6 90 89 00 01 7f a4 14 44 ac d5 00 01 4c f8 77 c5 8f
hex 32
```

### 0x37 ATC_DATA

Shared ATC state about a target (tracking, labels, estimates) and controller-to-controller signals. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `to` | dest | Usually ATC_NEARBY (`@94835`) or a controller. |
| 3 | `op` | u8 | Operation (see ATC operations), 1..18. |
| 4 | `flags` | flags8 | Bit 0: the FSD form was `#PC CCP` rather than `$CQ` (a hint for adapters; ignored otherwise). |
| 5 | `target` | u64 | Aircraft the data is about, 0 for operations without one. |
| 6 | `args` | list, 0..16 | Remaining FSD fields. |
| | `args.arg` | str TEXT, 0..1024 bytes | One argument. |

FSD: `$CQ` to `@94835` and `#PC … CCP:<op>`.

Example (`messages/37-atc-data.txt`, fixture `cq-wh`): `$CQ` `WH`.

```text
FSD $CQEIDW_S_APP:@94835:WH:N7938C
hex 37 00 01 0c 80 47 48 97 33 08 01 00 00 02 7a a5 53 8f c6 50 00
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
FSD $CQEISN_CTR:ACA365:IPC:W:852:4372
hex 38 00 01 15 0d 50 aa c2 f7 00 02 82 1c 3c 50 5c a1 08 fa 01
```

### 0x40 FLIGHT_PLAN

File, amend, or deliver a flight plan. The server stores it against the subject's account and label, and attaches it again (filed anew to controllers) when that account comes online with that label within the relink window. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `op` | u8 | 1 file, 2 amend, 3 result (the server delivering a plan: query answer or relay). |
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

FSD: `$FP` (file / result) and `$AM` (amend). Plan fields stay text so every FSD value survives.

Example (`messages/40-flight-plan.txt`, fixture `fp-file`): A pilot files (to SERVER): op 1.

```text
FSD $FPAAL152:SERVER:I:H/B772/L:487:EIDW:250:250:35000:KJFK:7:10:8:45:KBOS:PBN/A1B1D1S2T1 DOF/250111 REG/N755SB EET/EGGX0040 CZQX0215 KZNY0645 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/:SUROX2C SUROX DCT 54N015W 54N020W 53N030W 51N040W 47N050W DCT ALLRY CAMRN4
hex 40 01 00 02 a9 dc d8 96 13 a3 00 00 02 a9 dc d8 96 13 a3 00 01 49 08 48
hex 2f 42 37 37 32 2f 4c 03 34 38 37 04 45 49 44 57 03 32 35 30 03 32 35 30
hex 05 33 35 30 30 30 04 4b 4a 46 4b 01 37 02 31 30 01 38 02 34 35 04 4b 42
hex 4f 53 67 50 42 4e 2f 41 31 42 31 44 31 53 32 54 31 20 44 4f 46 2f 32 35
hex 30 31 31 31 20 52 45 47 2f 4e 37 35 35 53 42 20 45 45 54 2f 45 47 47 58
hex 30 30 34 30 20 43 5a 51 58 30 32 31 35 20 4b 5a 4e 59 30 36 34 35 20 4f
hex 50 52 2f 41 41 4c 20 50 45 52 2f 44 20 52 4d 4b 2f 54 43 41 53 20 53 49
hex 4d 42 52 49 45 46 20 2f 56 2f 4a 53 55 52 4f 58 32 43 20 53 55 52 4f 58
hex 20 44 43 54 20 35 34 4e 30 31 35 57 20 35 34 4e 30 32 30 57 20 35 33 4e
hex 30 33 30 57 20 35 31 4e 30 34 30 57 20 34 37 4e 30 35 30 57 20 44 43 54
hex 20 41 4c 4c 52 59 20 43 41 4d 52 4e 34
```

### 0x41 FLIGHT_PLAN_QUERY

Ask the server for a session's flight plan. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `from` | u64 | Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it. |
| 2 | `subject` | u64 | Aircraft. |

FSD: `$CQ … SERVER:FP:<callsign>`. Answer: FLIGHT_PLAN op 3, or ERROR 8 with the subject.

Example (`messages/41-flight-plan-query.txt`, fixture `fp-query`): `$CQ … FP` from the docs.

```text
FSD $CQEIDW_GND:SERVER:FP:JBU325
hex 41 00 01 a1 86 38 6e 51 05 00 02 97 be 7c 2b 71 f9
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
FSD $AXEIDW_GND:SERVER:METAR:EIDW
hex 48 00 01 a1 86 38 6e 51 05 04 45 49 44 57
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
FSD $ARserver:EIDW_GND:METAR:EIDW 092330Z 28012KT 9999 FEW025 SCT040 12/07 Q1014 NOSIG
hex 49 00 39 45 49 44 57 20 30 39 32 33 33 30 5a 20 32 38 30 31 32 4b 54 20
hex 39 39 39 39 20 46 45 57 30 32 35 20 53 43 54 30 34 30 20 31 32 2f 30 37
hex 20 51 31 30 31 34 20 4e 4f 53 49 47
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

Candidate addresses: a client reports its own (ticket 0), the server sends each peer the other's. Direction: both.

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

### 0x60 RADIO_SET

The radios of this client: what each is tuned to, and whether it receives and transmits (see [voice](protocol-v2-voice.md)). The whole set each time; it replaces the one before. Capability `VOICE`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `gen` | u8 | Generation of the set, 0..255: the client's `VOICE` datagrams carry that of the set they were sent under. |
| 2 | `radios` | list, 0..32 | Radios, no two with the same index: |
| | `radios.index` | u8 | The client's number for the radio, 0..31. |
| | `radios.freq_khz` | vu | Tuned frequency in kHz, 1..999999. |
| | `radios.flags` | flags8 | Bit 0 receives, bit 1 may transmit. Neither: the radio is off. |
| | `radios.group` | u8 | 0 none, else 1..32: radios of the same group are cross-coupled. |
| | `radios.sites` | bytes, 0..64 | Where the radio's antennas are: `SITE_SET` ids, one byte each, no two the same. Empty: at the client's position. |

Example (`messages/60-radio-set.txt`, fixture `radios-pilot`): A pilot: COM1 on 121.800 receives and transmits, COM2 on 118.600 receives.

```text
hex 60 01 02 00 c8 b7 07 03 00 00 01 c8 9e 07 01 00 00
```

The server ignores a site id that the last `SITE_SET` does not have; a radio with sites, all of them
unknown, neither hears nor is heard. So a client sends a new site in `SITE_SET` first.

### 0x61 SITE_SET

Antenna sites of a controller or an observer, which its radios and loops name by id. The whole set each time; it replaces the one before. Capability `VOICE`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `sites` | list, 0..64 | Sites, no two with the same id: |
| | `sites.id` | u8 | The client's number for the site, 0..255. |
| | `sites.lat_e7` | i32 | Latitude, degrees × 10^7 (±900000000). |
| | `sites.lon_e7` | i32 | Longitude, degrees × 10^7 (±1800000000). |
| | `sites.height_ft` | i32 | Height of the antenna in feet, ±60000; not negative above ground. |
| | `sites.ref` | u8 | What the height is measured from: 0 mean sea level, 1 the ground (the server adds the terrain). |

Example (`messages/61-site-set.txt`, fixture `sites`): A tower 100 ft above the ground at Dublin, and an antenna on a hill, 2500 ft above mean sea level.

```text
hex 61 02 01 1f d8 86 e0 fc 44 76 d0 00 00 00 64 01 02 1f a7 2e 10 fc 3e b2
hex 40 00 00 09 c4 00
```

### 0x62 VOICE_STATE

What this session may do with voice, now. Sent after the login and at every change. Capability `VOICE`. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `state` | u8 | 0 no voice on this server, 1 receive only: the server knows no place for the client's radios yet, 2 ready, 3 muted by a supervisor, 4 the transmission was cut: it took too long. |
| 2 | `max_radios` | u8 | Most radios the server takes in `RADIO_SET`, 0..32. |
| 3 | `max_sites` | u8 | Most sites the server takes in `SITE_SET`, 0..64. |
| 4 | `seconds` | vu | State 3: how long the mute lasts from now. Else the longest transmission. 0: not said. |

Example (`messages/62-voice-state.txt`, fixture `voice-ready`): Ready: 32 radios, 64 sites, 180 s at a time.

```text
hex 62 02 20 40 b4 01
```

### 0x63 VOICE_TALK

Who talks: a transmission this client hears has begun or ended. The talker may be far outside the client's view: the message needs no handle and no position. The audio does not wait for it. Capability `VOICE`. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `tx` | u16 | The server's number for the transmission, 1..65535, as in its `VOICE` datagrams. |
| 2 | `session` | u64 | Who talks. If the client has no handle for it, `SESSION_NAME` comes first and gives its callsign (see [Session names](#session-names)). |
| 3 | `freq_khz` | vu | The frequency the client hears it on, in kHz, 1..999999. |
| 4 | `on` | u8 | 1 begins, 0 ended (or out of reach). |

Example (`messages/63-voice-talk.txt`, fixture `talk-begins`): EIDW_TWR begins to talk on 118.600: transmission 300.

```text
hex 63 01 2c 00 01 73 1d 5c 04 96 1e c8 9e 07 01
```

### 0x64 VOICE_MUTE

A supervisor stops an account from transmitting, or lets it transmit again. Capability `VOICE`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `session` | u64 | A session of that account. |
| 2 | `minutes` | vu | How long, 0..65535. 0 lifts the mute. |
| 3 | `reason` | str TEXT, 0..256 bytes | Reason, shown to the user. |

Example (`messages/64-voice-mute.txt`, fixture `voice-mute`): N172SP may not transmit for 15 minutes.

```text
hex 64 00 02 58 63 df 36 32 95 0f 16 4d 75 73 69 63 20 6f 6e 20 74 68 65 20
hex 66 72 65 71 75 65 6e 63 79
```

### 0x65 LOOP_PUT

A part of a recording that the server repeats on a frequency (an ATIS). Capability `VOICE`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `loop` | u8 | Which of the session's recordings, 0..3. |
| 2 | `freq_khz` | vu | Frequency in kHz, 1..999999. |
| 3 | `sites` | bytes, 0..64 | Antenna sites, as in `RADIO_SET`. |
| 4 | `total` | vu | Bytes of the whole recording, 1..262144. |
| 5 | `offset` | vu | Where in the recording these bytes go. |
| 6 | `data` | bytes, 1..4096 | The bytes; `offset` plus their number is at most `total`. |

Example (`messages/65-loop-put.txt`, fixture `loop-whole`): A recording of two packets in one part, on 124.525 at site 1.

```text
hex 65 00 ed cc 07 01 01 0b 00 0b 04 78 11 22 33 05 78 44 55 66 77
```

A recording is a row of Opus packets of 20 ms, each behind its length (`vu`, 1..160): see
[recordings](protocol-v2-voice.md#recordings). A client sends its parts in order, beginning with `offset` 0, and with
the same `freq_khz`, `sites` and `total` in each. The server begins to play it when it has all of it; until then it
goes on with the one before.

### 0x66 LOOP_DROP

Stop and forget a recording. Capability `VOICE`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `loop` | u8 | Which of the session's recordings, 0..3. |

Example (`messages/66-loop-drop.txt`, fixture `loop-drop`): Recording 0 stops.

```text
hex 66 00
```

### 0x70 SWEATBOX_COMMAND

A command for the server's sweatbox (see [Sweatbox](#sweatbox)). Capability `SWEATBOX`. Direction: C→S.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | The command's number, 1..: the answers carry it. |
| 2 | `aircraft` | u64 | The simulated aircraft it is for (its session id), 0 for none. |
| 3 | `line` | str TEXT, 1..1024 bytes | The command line, as typed. |

Example (`messages/70-sweatbox-command.txt`, fixture `sweatbox-taxi`): An operator sends a simulated aircraft to the runway.

```text
hex 70 07 00 02 d8 8b 87 d0 49 d0 0c 74 61 78 69 20 61 20 62 20 32 38 6c
```

### 0x71 SWEATBOX_REPLY

A line of the answer to a command or transfer, or something an operator should know. Only to clients that set the capability `SWEATBOX`. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | The command or transfer answered; 0: not an answer. |
| 2 | `kind` | u8 | 1 a line, more follows; 2 done (the last line, may be empty); 3 refused, and why (the last line); with id 0: 4 a pilot's report, 5 a notice from the session, 6 a command another operator gave. |
| 3 | `aircraft` | u64 | The aircraft it is about, 0 for none. |
| 4 | `text` | str TEXT, 0..1024 bytes | The line. |

Example (`messages/71-sweatbox-reply.txt`, fixture `sweatbox-done`): The command was obeyed.

```text
hex 71 07 02 00 02 d8 8b 87 d0 49 d0 14 54 61 78 69 20 74 6f 20 32 38 4c 20
hex 76 69 61 20 41 20 42 2e
```

### 0x72 SWEATBOX_FILE

A piece of a file: stored in the server's library (PUT), asked for (GET), sent (DATA), or an airport or the navigation data of the session the operator is in (LIVE). The server sends openfsd's own formats; a PUT may also be a TWRTrainer file. Capability `SWEATBOX`. Direction: both.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `id` | vu | The transfer's number, counted with the commands. Never 0, which the server refuses, but in LIVE. |
| 2 | `op` | u8 | 1 PUT (C→S), 2 GET (C→S, no data), 3 DATA (S→C), 4 LIVE (S→C). |
| 3 | `kind` | u8 | 1 airport, 2 scenario, 3 saved session, 4 navigation data (only if the server's `SERVER` record has `max_navdata`, and LIVE only to a client that sent `watch navdata live`), 5 [where the airports are](#where-the-airports-are) of the server's airport data (GET and DATA only, and only if `SOURCE` has `places`). |
| 4 | `name` | str TEXT, 0..48 bytes | Its name in the library: letters, digits, blank and `. _ - ( )`, neither first nor last a blank or a dot. LIVE: empty if it is not from the library; to a client that sent `watch` with `airports`, the ICAO code of the airport. |
| 5 | `total` | vu | Bytes in the whole file, 0..1048576, navigation data 0..33554432; 0 in a GET. LIVE with 0: there is no airport, or no navigation data. |
| 6 | `offset` | vu | Where `data` goes: the pieces come in order, without gaps. 0 in a GET. |
| 7 | `data` | bytes, 0..7168 | The piece; `offset` and its length are at most `total` together. |

Example (`messages/72-sweatbox-file.txt`, fixture `sweatbox-put`): The first piece of an airport on its way to the library, here in TWRTrainer's format.

```text
hex 72 0a 01 01 04 45 49 44 57 80 20 00 2f 5b 49 4e 46 4f 5d 0d 0a 69 63 61
hex 6f 20 3d 20 45 49 44 57 0d 0a 6d 61 67 6e 65 74 69 63 20 76 61 72 69 61
hex 74 69 6f 6e 20 3d 20 31 2e 35 0d 0a
```

### 0x73 SWEATBOX_STATE

What an operator's client is told about the sweatbox: [records](#sweatbox-records). Only to clients that set the capability `SWEATBOX`. Direction: S→C.

| # | Field | Wire type | Meaning |
|---|---|---|---|
| 1 | `body` | bytes, 1..7168 | Records, one after another. |

Example (`messages/73-sweatbox-state.txt`, fixture `sweatbox-state-off`): One record: the sweatbox is off, and the server's options say so.

```text
hex 73 0d 01 0b 00 01 00 01 0c 00 00 80 80 80 10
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
FSD #WXAAL365:SERVER:EIDW
hex 7f 03 00 02 e5 cb d6 b8 4e 3a 00 03 23 57 58 04 45 49 44 57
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
| 11 | `ACC` | – / arg 0 | – / arg 0 | in `STATE` ([aircraft configuration](#aircraft-configuration)) |
| 12 | `NEWINFO` | – | – | |
| 13 | `NEWATIS` | – | – | |
| 14 | `SIMDATA` | – | – | |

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

Flag bit 0 (`FSD_PC`) records which FSD form an operation that has both came from, so an adapter
renders it the same way; native clients send 0 and receivers otherwise ignore it.

## Datagram type registry

State datagrams carry a type byte and a body (framing in [transport](protocol-v2-transport.md)).
This page assigns the types; [motion](protocol-v2-motion.md) and [voice](protocol-v2-voice.md) define the bodies.

| Type | Name | Direction | Purpose |
|---|---|---|---|
| `0x00` | – | – | reserved, never sent |
| `0x01` | `STATE` | sender → edge → receivers; peer → peer | motion state of the sender's own aircraft or ATC position (sent by its owner), or of the sessions bound to handles (sent by the server) |
| `0x02` | `DEMAND` | edge → sender | the precision and rate ceiling the sender currently owes (its nearest observer's tier) |
| `0x03` | `VOICE` | sender → edge → listeners | one or two frames of speech, on radios of the sender, or as heard on radios of the receiver. Only in the transport's `VOICE` frame, and only to a side that set capability `VOICE` |
| `0x04`–`0x3F` | – | – | reserved for this registry |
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
| 2 | `LABEL_INVALID` | 002 | yes | label outside the [rule](#labels); not fatal after a `LABEL_SET` |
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
| Sessions: 20,000 online in total, 1,024 per address, 16 of one account at one address (openfsd's defaults) | `LOGIN_RESULT` with 12 (`SERVER_FULL`), fatal; for the limit per address 37 (`UNAVAILABLE`), and the client tries again as below. A resume that takes over a session still online is not counted again. New connections from an address with twice its limit are dropped before any key work (stateless cookie first, so a refusal costs the server nothing) and time out at the client; an FSD adapter shows `$ER` 012 |
| Wrong passwords: 10 per address per minute (burst and refill), and a limit for each account ([password attempts](abuse-limits.md#password-attempts)) | `LOGIN_RESULT` with 12 (`SERVER_FULL`), fatal |
| Logins and resumes of one account: 100 at once, then one a second | `LOGIN_RESULT` with 37 (`UNAVAILABLE`); the client tries again as below |
| Credential checks: 8 at once, 256 waiting (shared with plaintext FSD logins); none while the server is overloaded | further `LOGIN`s wait their turn; past the queue, or while overloaded, `LOGIN_RESULT` with 37 (`UNAVAILABLE`) and the connection closes. Clients retry later, after a growing delay (openfsd's client core: 2 s, doubling to 8 s, ±50 %, up to 8 times); never at once. Resumes need no credential check and are not refused this way |
| Input: 16 KiB/s per client, 128 KiB burst | the transport stops acknowledging (flow control), nothing is dropped. Messages are not refused for volume |
| METAR: 8 in flight per client, 32 in total | `ERROR` 9 with `ref_type` `0x48` |
| Text and queries to broadcast destinations (`*`, `*S`, `*A`, `*P`) | role checks as today (`$CQ` to `*` is controllers only): `ERROR` 14 |
| Changes the server stores: flight plans filed or amended and sector claims, 1 a second per session, burst 10 (openfsd's defaults) | `ERROR` 32 (`RATE_LIMITED`) with `ref_type` the refused message; the change is not made, and the sender may retry after a pause |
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
  P2P (see the catalog); `0x60`–`0x6F` voice; `0x70`–`0x73` the sweatbox; the rest up to `0x7E` reserved for this catalog; `0x7F` the tunnel; `0x80` and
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
| 8 | `SESSION_NAMES` | `SESSION_NAME`: set by a client that wants them, and by a server that sends them |
| 9 | `PRESSURE_DELTA` | `PRESSURE_DELTA`: set by a client that wants it for the others, and by a server that takes and sends it |
| 10 | `AIRCRAFT_CONFIG` | the [aircraft configuration](#aircraft-configuration) is in `STATE` only: set by a client that leaves FSD's `ACC` and `CAPS` queries to the server, and by a server that answers them |
| 11 | `GROUND` | `GROUND`: set by a client that wants it for the others, and by a server that takes and sends it |
| 12 | `VOICE` | [voice](protocol-v2-voice.md): the messages `0x60`–`0x66`, the transport's `VOICE` frame and datagram type `0x03`. A client that sets it sets `SESSION_NAMES` too |
| 13 | `LANGUAGE` | `LANGUAGE`: the [language](#language) that the user reads |
| 14 | `AWAY` | `SERVER_AWAY`: set by a client that hides [a restart or a move](#a-server-that-restarts-or-moves) from its user, and by a server that announces it |
| 16 | `SWEATBOX` | `SWEATBOX_*`: set by a server that has a [sweatbox](#sweatbox), also while it is switched off, and by an operator's client. Only clients that set it are sent `SWEATBOX_REPLY`, `SWEATBOX_FILE` and `SWEATBOX_STATE` |

FSD's own `CAPS` exchange is an ordinary `QUERY`/`REPLY` between clients, except that the server answers plaintext
clients for a client with `AIRCRAFT_CONFIG`.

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

`src/v2/fsdmap.c` translates between FSD lines and v2 in both directions, for the server's plaintext
clients. It is pure: the caller supplies the resolver (aliases) and buffers.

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
| `@` | [Pilot Position](protocol.md#pilot-position-) | `STATE` via `v2_fsd_position` | position | mode → `xpdr_mode`; squawk (octal) → `squawk`; rating; lat/lon ×10⁷; altitude ×100; ground speed; PBH as sent; field 9 → `pdelta_ft` → `PRESSURE_DELTA` | unit tests |
| `^` | [Fast Pilot Position](protocol.md#fast-pilot-position) | `STATE` via `v2_fsd_position` | position | lat/lon ×10⁷; altitude and AGL ×100; PBH; velocities ×10⁴; nose gear ×100. height above ground ↔ `GROUND` while low ([ground elevation](#ground-elevation)); without one it is written as 0 on the ground, else as the altitude and at least 200 ft | unit tests |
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
`RESUME_TOKEN`, `EDGE_LIST`, `LABEL_SET`, `LANGUAGE`, `SERVER_AWAY`, `LABEL_SEARCH`, `LABEL_RESULT`, `SESSION_NAME`,
`PRESSURE_DELTA` (the last field of `@`), `GROUND` (in the height above ground of `^`, `#SL` and `#ST`), `ATC_CONFIG` (part of the `%` the adapter synthesizes), the three `SECTOR_*` messages, the P2P messages and
the voice messages (`0x60`–`0x66`).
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
