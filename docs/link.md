# openfsd link

`openfsd link` connects an FSD client (vPilot, xPilot, VRC, vatSys, or anything else that speaks
[FSD](protocol.md)) to an openfsd [v2](protocol-v2.md) network. It runs on the same computer as the
client, listens on the loopback address, and behaves toward the client exactly like openfsd's FSD
server. Toward the network it is a v2 client: encrypted, pinned to the server's key, sending its
aircraft only when it changes, resuming after a drop or a server restart.

```text
FSD client ──TCP 127.0.0.1:6809──▶ openfsd link ──UDP, Noise──▶ openfsd v2 server
```

The same engine is a library, **liblink**, with a C ABI ([below](#liblink)), for programs that want
to embed it instead of running a separate process.

## Using it

```sh
openfsd link 'openfsd://fsd.example.net:6810#k1Qm...'         # a join link from the network
openfsd link --server fsd.example.net:6810 --key k1Qm...      # or an address and the server key
```

Then point the FSD client at `127.0.0.1` (port 6809) and log in with your CID and password as
usual. Options:

| Option | Default | Meaning |
|---|---|---|
| `JOIN_LINK` | — | `openfsd://host:port#key`, as the network publishes it |
| `--server HOST:PORT --key KEY` | — | the same, as an address and the server's static key ([key text](crypto.md)) |
| `--listen ADDR` | `127.0.0.1:6809` | where the FSD client connects. Loopback only (`127.x.x.x`, `[::1]`, `localhost`); anything else is refused, so the plaintext FSD side never leaves the computer |
| `--p2p off\|group\|nearby` | asked once | peer-to-peer preference, stored ([below](#peer-to-peer)) |
| `--p2p-group CODE` | asked with `group` | the code everyone in your group enters, stored |
| `--state DIR` | `~/.openfsd-link`, `%APPDATA%\openfsd-link` | the device key and settings |
| `--device-name NAME` | `openfsd link` | how this computer is listed against your account |
| `--hold SECONDS` | `60` | how long the session waits for an FSD client that disconnected without logging off ([below](#when-the-client-goes-away)); `0`: log off at once. Up to 86400; a trailing `s` is accepted |
| `--resume-file PATH\|off` | `<state>/resume.state` | where the session's resume token is kept, so a restarted link resumes the session ([below](#when-the-link-itself-restarts)); `off`: nowhere |
| `--log-level LEVEL` | `info` | `debug`, `info`, `warn`, `error` |

One link serves one FSD client at a time; a second connection gets `$ERserver:unknown:012::…` and is
closed. A client that logs off (`#DP`/`#DA`) ends the session at once. A client that just goes away
(the simulator crashed, the client was closed without disconnecting) leaves the session held for
`--hold` seconds, so it can come back to it ([below](#when-the-client-goes-away)).

## What the link does for the client

**Login.** The client gets `$DISERVER:CLIENT:openfsd:<challenge>` on connect, as from the FSD
server. Its `$ID` and `#AP`/`#AA` are checked the same way, with the same `$ER` codes and texts:
`004 Expected client identification`, `010 Invalid protocol revision`, `002 Callsign invalid`,
`006 Invalid CID/password`. Then the link logs in to the v2 server; while that runs, the client's
lines wait and are processed in order afterwards, as on the FSD server. Login refusals from the
server (`AUTH_FAILED`, `SUSPENDED`, `RATING_TOO_HIGH`, …) reach the client as the same FSD codes
(006, 013, 011, …) and close the connection. There is no `001 Callsign already in use`: v2 labels
are not unique ([aliases](#callsigns-and-aliases)).

**Online.** The link answers what the FSD server answers itself: `$PI…:SERVER` with `$PO`, the
VATSIM-auth challenge `$ZC` with `$ZR` (from the client's initial challenge in a 9-field `$ID`, else
`$ER 016`), `$ER 005 Source invalid` for a line from another callsign, `004` for too few fields,
unknown packet types and control characters, `003 Already registered` for a second add packet, and
`#DP`/`#DA` as a logoff. Everything else is translated to v2 ([the FSD mapping](protocol-v2.md)) and
back: text, frequencies, client queries and replies, flight plans and amendments, handoffs and
controller coordination (`#PC`), squawk assignments, ATIS, METAR requests, kills. The server's
MOTD arrives as `#TMserver:<callsign>:<line>`, its errors as `$ERserver:…`, a kill as
`$!!<from>:<callsign>:<reason>` followed by the close.

**Positions from the client.** FSD clients send positions at a fixed rate (`@` every 5 s, `^` five
times a second after `$SF 1`, `%` every 5 or 15 s). The link turns each into a motion "truth" and
runs it through the v2 sender filter, so the network gets a state only when the aircraft does
something the receivers' models would not predict. What FSD does not carry is derived from
successive positions: vertical speed and turn rate from `@` alone (clients without velocity
packets), along-track and vertical acceleration from successive `^`/`#SL`. A velocity packet less
than 7 s old wins over `@`, which then only updates the transponder (vPilot's `@` can carry an
indicated altitude). On-ground comes from the PBH bit or an AGL under 10 ft with no vertical speed;
a jump that the speed cannot explain (a slew, a new flight) is flagged as a teleport, so receivers
snap instead of blending. A controller's `%` becomes its position and, when the frequency,
facility or range changes, an `ATC_CONFIG`.

**`$SF` (send fast).** The FSD server tells a rev-101 pilot `$SF 1` when another rev-101 pilot is
within 5 nm. The link sends `$SF 1` when the server's demand for this aircraft goes above 1 Hz
(tiers A to C: someone close needs its motion), and `$SF 0` when it drops, only on change.

**Positions to the client** are synthesized from the v2 models of everyone in view, at the rates
each kind of client expects:

| The client | `@` | `#SL` / `#ST` | `^` | `%` |
|---|---|---|---|---|
| rev 101 (vPilot, xPilot) | every 5 s per aircraft | with each `@` (`#ST` when at rest) | by distance from the own aircraft: ≤ 2 nm 5 Hz, ≤ 5 nm 2.5 Hz, ≤ 15 nm every 1.2 s, beyond that none; none for an aircraft at rest | every 5 s per controller |
| rev 100 and 9 (VRC, vatSys, others) | every 5 s | — | — | every 5 s |

These are the FSD server's distance tiers for `^`, and the 5 s period every FSD client sends at, so
a client never gets more than it would from an FSD server. The client interpolates between them as
usual. `^`/`#SL` carry the model's velocities and rotation rates; the AGL is 0 on the ground and at
least 200 ft in the air (v2 has no height above ground, and xPilot takes an AGL under 100 ft as
terrain data). A controller's `%` carries its frequency, facility and range from its `ATC_CONFIG`
(`99998` until it has one).

**Who is there.** Someone coming into view is announced with `#AP`/`#AA` (name, rating, sim type
from the server's bind; the FSD revision field says 101 for pilots, 100 for controllers), and with
`#DP`/`#DA` when they leave. After a reconnect, everyone the server binds again keeps their name
without a new `#AP`; whoever is not back within 5 s gets the `#DP`.

**Reconnects.** When the connection drops (network change, server restart, failover to another
server in the join link), the client stays connected to the link and notices nothing but a pause.
Positions keep the truth current; text and other lines wait (up to 256 KB) and go out once the
session and the others in view are back, about 5 s after reconnecting. The link resumes the same
session (same id) with the server's resume token; if that is refused it logs in again. A
controller's frequencies, facility and range go to the server again at once, since a restarted
server does not have them, and the client's `%` repeats them unchanged.

## When the client goes away

An FSD client that disconnects without `#DP`/`#DA` has usually crashed, or the simulator has. The
link does not log off then: it **holds** the session for `--hold` seconds (60 by default), and logs
it off only when the hold runs out. Meanwhile:

- **The aircraft stops where it was.** A v2 receiver keeps flying a silent sender along its last
  model for up to the model's 5-minute horizon ([motion](protocol-v2-motion.md#time)); 60 s of that
  at cruise speed is 15 km. So the link sends one more state for the own aircraft: the last truth
  carried to the moment of the disconnect, as `STATIC` with `PAUSED`, which is exactly what a paused
  simulator sends. Receivers show it standing still where it was; the link repeats the state each
  second through the filter, which sends it only until it is delivered. Controllers sent nothing to
  freeze.
- **The session stays** with its id, label, sectors and flight plan; others see no `#DP`. Reconnects
  and resumes go on as usual. What arrives for the client (text, positions) has nobody to go to and
  is dropped; the latest own flight plan (filed by the client, amended by a controller, or attached
  by the server) is kept.
- **Logging in again reattaches.** A client that connects and logs in with the same CID, the same
  callsign, the same kind (pilot or controller) and the **same password** gets the held session
  back. The password is compared in constant time with the one the session logged in with, which
  the client core keeps in memory anyway for reconnects; nothing more is stored. The client then
  sees what a fresh connect shows: `#AP`/`#AA` of everyone in view, their positions at the usual
  rates, and its own flight plan as `$FP<callsign>:*A:…`. Its first position is sent as a teleport,
  so receivers snap to it instead of blending from the frozen spot. The server's MOTD is not
  repeated.
- **Anything else ends the hold:** a login with another CID, callsign or password logs the held
  session off first and then logs in as usual (and is refused if the password is wrong); so does a
  kill, a fatal error from the server, or the hold running out. A connection that goes away again
  before logging in leaves the hold as it was.

`--hold 0` restores the old behavior: the link logs off as soon as the client disconnects. Quitting
the link (Ctrl-C, `olink_free`) always logs off.

## When the link itself restarts

If the link's process dies (a crash, or an adapter's host process with liblink inside it), the
server keeps the session for 10 s, then marks it gone; the resume token is good for 2 minutes after
the drop ([v2 server](v2-server.md#resume-and-restarts)). To use it, the link keeps the token in a
**resume file** (`<state>/resume.state`, or `--resume-file`), rewritten whenever the server sends a
fresh token (about once a minute) and on each login:

```text
# openfsd link resume state. Secret; expires by itself; deleted at logoff.
openfsd-resume-v1
server <4|6> <address, 32 hex digits> <port> <server key, base64url>
session <16 hex digits>
cid <CID>
role <role number>
label <callsign>
expires <unix seconds>
check <salt, base64url> <HMAC-SHA256(salt, password), base64url>
token <resume token, base64url>
```

The next link to start reads it, and the first login with the same CID, callsign, role and password
(checked against `check`) offers the token to the server, which resumes the same session: others
see no `#DP`/`#AP`, the controller keeps its sectors, the plan stays attached. A token that is
expired, for another server, or refused by it falls back to a normal login. The check means a
client on the same computer that does not know the password cannot take over the session with the
file. The token is used once and the file then follows the new session.

The file is a secret (whoever holds the token can resume the session until it expires): it is
written owner-only (`0600`, through a temporary file and a rename, as the device key is) and a
file that group or others can read is refused. On Windows it inherits the directory's ACL. A clean
logoff overwrites it with zeros and deletes it; so does a start that finds it expired or
unreadable. Token bytes are never logged.

## Callsigns and aliases

v2 identifies sessions by a 64-bit id; a callsign is only a label, and two sessions may share one.
FSD clients key everything by callsign, so the link gives every session the client sees a name of
its own:

- **Unique labels are shown as they are.** The first session with a label gets the plain label.
- **Duplicates get an alias:** the label with `_2`, `_3`, … appended, shortened so the whole stays
  within 10 characters (`BAW123_2`, `ABCDEFGH_2`, `ABCDEFG_12`). Aliases use only `A-Z0-9_`, which
  every FSD client accepts as a callsign.
- **The client's own callsign is its label,** never aliased, and never given to anyone else: another
  `DLH123` appears as `DLH123_2`. There is no "callsign in use" refusal.
- **Stable:** a session keeps its name for as long as it is in view, and gets the same name back if
  it returns within 10 minutes and nobody took it meanwhile. A name someone leaves is held for 60 s
  before another session may take it, so a reconnecting aircraft does not swap names with a
  newcomer. If a session changes its label, the client sees `#DP` of the old name and `#AP` of the
  new one.
- **Lines to a name go to that session:** `#TMDLH1:BAW123_2:hi` reaches the second BAW123 only. A
  name the link does not know (someone out of view) is looked up with `LABEL_SEARCH`, nearest
  session first; if nobody has it, the client gets `$ER 007 No such callsign`.
- **Senders out of view** (a private message from far away, a supervisor) show under a placeholder
  `X` + 7 hex digits of their session id until the link learns their label: v2 has no lookup from
  session to label. Answers to the placeholder reach the sender; once the client addresses the
  sender by callsign, the search finds it and the real name replaces the placeholder.

Aliases exist only between the link and its client. The network, other clients and the server's
logs see the session id and the real label.

## Credentials and the device key

FSD clients send the password with every login. The link uses it once: after the first password
(or token) login it registers a **device key** (Ed25519) for the account on that network
(`DEVICE_KEY_REGISTER`, [protocol](protocol-v2.md#0x50-device_key_register)). From then on it logs
in with the key: a signature over the new connection's handshake hash, no password on the wire at
all, even inside the encryption. If the server refuses the key (the password was changed, or the
server was reset), the link logs in with the password the client just sent and registers again.
A server keeps a limited number of device keys per account (openfsd: 16); when the account is at
that limit the registration is refused, the link says so in its log and keeps logging in with the
password. Changing the account's password retires all its keys.
A password that looks like a JWT (`xxx.yyy.zzz`) is sent as a token.

The key is in `<state>/device.key`, created on first use: owner-only (`0600`) on POSIX, and a file
that group or others can read is refused. On Windows it inherits the directory's ACL, so keep the
state directory under your profile. The OS key stores (macOS Keychain, Windows DPAPI) are not used
yet; the file is the fallback the design requires and the only store today. `link.conf` beside it
records on which networks and accounts the key is registered, and the P2P choice. Deleting the
state directory makes the link start over with a new key.

## Peer-to-peer

v2 can exchange motion directly between clients that are close to each other ([p2p.md](p2p.md)).
Direct traffic shows your IP address to those peers, so it is never on unless you choose it. The
first time `openfsd link` runs interactively without `--p2p`, it explains this and asks:
`off`, `group` (only people you fly with in a group) or `nearby`; Enter means `off`. For `group`
it also asks for the group code, which everyone in the group enters the same. The answers are
stored in `link.conf`; `--p2p` and `--p2p-group` change them. Run without a terminal and without a
stored choice, the link sends nothing and the server's default (off) applies.

The link hands the choice to the client core, which does the rest: it registers the device key
(if the login was not already made with it), receives the server's tickets, opens the direct
links and sends your aircraft's state to those peers, falling back to the server when a direct
path cannot be made. Your FSD client notices nothing but smoother nearby traffic.

## What each client sees

The fidelity tests (`tests/unit/test_link.c`) replay vPilot-, xPilot-, VRC- and vatSys-like sessions
(logins, positions at each client's rate, text on frequency and private, a flight plan and its
retrieval, client queries and replies, a handoff, `#PC` coordination, a squawk change, a logoff)
through link → v2 server → link and through openfsd's FSD server, and compare what every client
receives. Positions are compared by kind and value (within 0.002° and 100 ft), the rest line for
line. These are the differences, all expected:

| | FSD server | Through a link | Why |
|---|---|---|---|
| D1 | `$DI` challenge | another random challenge | random |
| D2 | `#AP` revision field = the other client's | 101 for pilots, 100 for controllers | v2 does not carry other clients' FSD revision |
| D3 | positions relayed byte for byte | synthesized from the model at the rates above | the network carries motion models, not FSD lines |
| D4 | `#AP`/`#AA` once, to everyone, at the other's login | when someone comes into view, also for those who logged in before | v2 shows what is in view |
| D5 | `$CR…:IP:` the client's address | the link's public address | the server sees the link |
| D6 | `$SF 0` only after the next own position | `$SF 0` as soon as the demand drops | demand is pushed by the server |
| D7 | a track's `$CQ…:@94835:IT`, `SC`, `TA`, `FA`, `BC`, `VT`, `GD` (and `$HO`, `#PC…PT` to this controller) only when a controller sends them | also when the aircraft comes into view, from its owner | the server keeps the shared track ([below](#shared-tracks)) |
| D8 | — | senders out of view under a placeholder name | no session-to-label lookup in v2 yet |

Other behavior worth knowing:

- **vPilot / xPilot (rev 101).** Get `@`, `#SL`/`#ST` and `^` as above; `$SF` from demand. A client
  that sends faster than it should (the tests send `@` at 20 Hz) costs nothing: the filter sends on
  change, and receivers still get one `@` per 5 s. vPilot's own challenge (`$ZC` from the client)
  is not forwarded anywhere: v2 has no such step; the link answers the client's
  VATSIM-auth challenge itself when the client asks.
- **VRC / vatSys (rev 100).** Get `@` and `%` every 5 s, never `^`, `#SL` or `#ST` (they do not parse
  them). vatSys's `$CQ…:SERVER:ATC:<self>` at login is answered `Y`, as the FSD server does, before
  its first `%`.
- **Text to an alias** reaches the session behind it; text from it shows the alias.

### Shared tracks

A controller's link asks the server for shared tracks ([protocol](protocol-v2.md#shared-tracks)).
When an aircraft with a track comes into view, the client gets, after its `#AP`, the lines that
built the track as if its owner had just sent them: `$CQ<owner>:@94835:IT:<cs>`, then `TA`, `FA`,
`BC`, `SC`, `VT` and `GD` for what is set, a `$HO<owner>:<self>:<cs>` when the handoff is offered to
this controller, and a `#PC<from>:<self>:CCP:PT:<cs>` for each point-out to it still pending. So a
controller who logs in late sees who tracks what, with the same tags as everyone else. Later changes
arrive once each, as the line that made them. A plan request (`$CQ…:SERVER:FP:<cs>`) is answered,
as by the FSD server, with the plan and then `#PCserver:<self>:CCP:BC:<cs>:<code>`, the code the
track holds (`0` if none).

## Checklist for the real clients

The tests use scripted clients; nobody has run the real ones through a link yet. Before calling it
done, run each of these by hand against a test network (`openfsd` with v2 on, one account per
client), with `openfsd link` on the client's computer:

**vPilot**

1. Connect to `127.0.0.1`: login completes, MOTD shows, no error.
2. Fly near a second pilot (another vPilot or xPilot through its own link): both see each other,
   smooth within 2 nm (`$SF 1` arrives; check vPilot's log for `^` traffic), no warping at 5 s.
3. Private message and frequency message both ways; a controller's `#TM` on your frequency arrives.
4. Two other pilots with the same callsign: both appear (one as `CALLSIGN_2`), messages to each
   reach the right one.
5. Change squawk and ident: the controller sees it within a few seconds.
6. Kill from a supervisor: `$!!` message shown, disconnect.
7. Pull the network for 20 s mid-flight, then restore: vPilot stays connected, traffic resumes, no
   aircraft disappear and reappear.
8. Restart the server mid-flight: same as 7.
9. Reconnect after a password change on the website: login still works (falls back to the password).

**VRC**

1. Connect as a controller (`%` with frequency): login, MOTD.
2. Aircraft in range appear with tags, move every 5 s, flight plans open (`$CQ…:FP`), amendments save.
3. `.contactme`, private chat, frequency chat, ATIS query on another controller.
4. Handoff to and from another controller (VRC or vatSys through a link, or EuroScope on plaintext
   FSD), and a point-out.
5. Squawk assignment shows on the pilot's side.
6. Two aircraft with the same callsign: both tagged, distinguishable (`_2`).

**vatSys**

1. Connect with the LocalHost profile pointing at `127.0.0.1`: login, `ATC` query answered, no
   "not a valid controller" warning.
2. Aircraft tracks update every 5 s, no dropouts at 30 s (vatSys times out after 30 s without a
   position).
3. Flight plans, coordination (`#PC`), handoffs with VRC.
4. Server restart: tracks freeze briefly and continue, no track drops.

Record results, client versions and anything odd in the issue tracker; differences not in the table
above are bugs.

## liblink

`make liblink` builds, under `build/`:

| Directory | Files |
|---|---|
| `liblink/` | `liblink.a`, `liblink.dylib` (macOS) or `liblink.so` (Linux) |
| `liblink-win64/` | `link.dll`, `liblink.dll.a` (import library), `liblink.a` (x64, mingw-w64) |
| `liblink-win32/` | the same for x86 (`i686-w64-mingw32`) |

The header is `src/link/link.h`. It depends on nothing outside this repository (SQLite is not
linked). Link a program against the static library with `-lm -lpthread` (Windows:
`-lws2_32 -lbcrypt -ladvapi32`). Only the `olink_*` functions are exported from the shared
libraries. On Windows, define `OLINK_USE_DLL` when compiling against the DLL; the calling convention
is the compiler default (cdecl).

```c
olink_config cfg;
olink *k;
char err[256];
olink_config_init(&cfg);
cfg.join_link = "openfsd://fsd.example.net:6810#k1Qm...";
cfg.state_dir = "/home/me/.openfsd-link";      /* device key; NULL: password every time */
cfg.resume_file = "/home/me/.openfsd-link/resume.state"; /* optional: resume after a crash */
k = olink_new(&cfg, err, sizeof err);
olink_listen(k, "127.0.0.1:6809");              /* socket mode */
for (;;)
    olink_run(k, 250);                          /* or olink_start(k) for a thread of its own */
```

**ABI rules.** `OLINK_ABI` (3) is the version of `olink_config`; it only grows at the end, and a
newer library accepts an older `cfg.abi`. ABI 2 added `resume_file` (the [resume file](#when-the-link-itself-restarts);
NULL: none, the default) and `hold_s` (the [hold](#when-the-client-goes-away) in seconds;
`olink_config_init` sets 60, and an ABI 1 caller gets 60). ABI 3 added the account to log in with,
for a host that keeps it for the user (the openfsd client's launcher, [client.md](client.md#the-launcher)):
`login_cid` (0, the default: the FSD client's own), `login_password` (copied, wiped at `olink_free`;
empty: the device key alone) and `login_name` (the real name; NULL: the client's). With `login_cid`
set, the CID, password and name in the client's `#AP`/`#AA` are not used; its callsign is. ABI 3
also added `p2p_group`, the group code stored in `state_dir` with the P2P choice. Strings are UTF-8, copied. `olink_run` and the setup calls
belong to one thread; `olink_client_open`, `olink_client_write`, `olink_client_close`, `olink_stop`
and `olink_get_status` may be called from any thread. Callbacks run on the link's thread.

**In-process mode** is for an adapter inside a client: instead of a socket, the adapter calls
`olink_client_open` when the client would connect, hands the client's outgoing bytes to
`olink_client_write` (any split; CRLF or LF line ends), receives the bytes the client should read
through `cfg.to_client`, and calls `olink_client_close` when the client disconnects (the session is then held for `hold_s`). The
link ends the session through `cfg.client_closed` (logoff, kill, refused login). Nothing else changes: the
same FSD emulation, aliases, filter and synthesis. See [adapters](adapters.md).

The library sets the process-wide log sink while `cfg.log` is set, and ignores `SIGPIPE` on POSIX
(as the server does).

## Not yet

- OS key stores (Keychain, DPAPI) for the device key; the 0600 file is used everywhere.
- A page to list and revoke device keys (changing the password revokes them all).
- A session-to-label lookup in v2, so senders out of view show their callsign (D8).
- The real-client checklist above.
