# The v2 server

`./openfsd` runs two protocols side by side in one process:

- **v2**: encrypted UDP on port 6810 ([protocol](protocol-v2.md), [motion](protocol-v2-motion.md),
  [transport](protocol-v2-transport.md), [crypto](crypto.md)). Clients pin the server's key, so
  nobody on the path can read passwords or traffic or pretend to be the server.
- **Plaintext FSD**: the classic TCP protocol ([protocol](protocol.md)) on port 6809. It is
  **[officially unsupported](#plaintext-fsd-officially-unsupported)**, and by default it listens on
  `127.0.0.1` only, where nobody else can reach it.

Both kinds of client share one world. A plaintext FSD pilot sees v2 aircraft as ordinary position
lines, and a v2 controller sees FSD aircraft on its scope. Text, flight plans and ATC messages pass
between the two kinds of client.

## Deployment levels

| Level | Who | What to run |
|---|---|---|
| **0. LAN / local** | friends on one network, a training room, tests | `./openfsd` with no options. Users open the join link in the [openfsd client](client.md). |
| **1. Small community** | a group on the internet, on one small VPS or a home PC | `./openfsd` with no options. Users open the join link in the [openfsd client](client.md). |
| **2. One big box** | a large community or an event | The same command. Snapshot and write [threads](operations.md#threads) come with the load, as many as there are CPUs for. |
| **3. A few regions** | users on several continents | The existing server becomes the core; `./openfsd serve --role edge --core LINK` near the users. See [deployment](deployment.md). |
| **4. Massive** | very large networks | A core group, edges in every region, relays per continent ([deployment](deployment.md)). |

Every level runs the same binary with the same defaults: the embedded SQLite store, the web
interface and the v2 listener. Level 1 needs no configuration, certificates or DNS name. It runs
on 1 vCPU and 512 MB, and an idle server uses about no CPU. On one CPU the server starts no extra
threads.

## Join links

On first start the server creates its static key (X25519) and stores it beside the database as
`openfsd-v2.key` (on a member of a cluster, in its `--cluster-dir`), readable by its owner only. It loads that key on every later start. The server
logs the **join link** at each start. The website shows it on its first page to everybody who is signed in, and to nobody else;
`sudo openfsdctl link` prints it:

```
openfsd://fsd.example.org:6810#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE
```

The link holds the host, the UDP port and the server's public key ([format](crypto.md)). A
client that opens it connects only to a server that proves it holds that key. A wrong key fails
the handshake and the client sees an error; nothing falls back to plaintext.

- **Back up the key file.** If you lose it, every user needs a new link.
- **Give the link a host name if you can.** Then the server can move to another address: when nobody
  answers for a second, the client looks the name up again (and then after 2 s, 4 s, up to every 30 s),
  and goes to the new address with its session. A link with an address in it only leads there. The server can
  [keep the name's address right](#a-name-that-follows-the-server) by itself.
- A link can [do without the port](#a-join-link-without-a-port).
- The host in the link comes from `--v2-public-host`. Without it, the server uses the listen
  address, or this machine's own address when it listens on all interfaces. In containers and
  behind NAT, set `--v2-public-host` to the name clients use.

### A join link without a port

```
openfsd://fsd.example.org#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE
```

`--v2-link-port off` (`OPENFSD_V2_LINK_PORT=off`, in openfsdctl *Port in the join link*) takes the port out of the
link. The client then asks the DNS where the server is:

1. It looks for **SRV records** of `_openfsd._udp.` and the name in the link. Each one names a host and a port.
2. Without any, it is the host in the link itself, at UDP port 6810.

So a server on port 6810 needs nothing more than the setting. For another port, add this record where you manage the
domain. The server writes it to its log at every start, ready to copy:

```
_openfsd._udp.fsd.example.org.  300  IN  SRV  0 0 7000 fsd.example.org.
```

- The four values are the priority, the weight, the port and the host. The host needs an address record (A, AAAA or
  both) and must not be a CNAME. It can be another one than the name in the link, so the name in the link need not
  lead to your server at all: `openfsd://example.org#…` works while `example.org` is your website.
- With several records, clients try the one with the lowest priority first. Among equal priorities they choose by lot,
  by the weights. **Every host must have the key in the link**, because clients accept no other: the same server at two
  addresses, or the machine that takes over in a [handoff](handoff.md).
- A client that loses its server asks for the records again, as for an address. Change the record when the server moves,
  and give it a short lifetime (the 300 seconds above).
- A record with the host `.` says that there is no server at this name.
- IP addresses have no records: a link with an address keeps its port, unless that is 6810. Names of a local network
  (`box`, `box.local`) are not asked for records either.
- Clients older than this option refuse a link without a port. Links with one go on working in every client, so the
  setting is `on` until you change it.

### A name that follows the server

Where machines are replaced and addresses change, somebody has to change the DNS each time. With `--dns` the server
has it done. It runs a program that knows your DNS provider:

| `--dns` | |
|---|---|
| `off` | the default: you change the DNS yourself |
| `route53` | the program that is shipped with openfsd, for a server on Amazon EC2 with its name in Route 53. [Running openfsd on AWS](aws.md) says how to set it up |
| `/usr/local/bin/my-dns` | your own program, by its full path, for any other provider |

```
openfsd --v2-public-host fsd.example.org --dns route53 ...
```

The name is the one in the join link, so `--v2-public-host` has to be a name and not an address. The server checks where
it has to lead:

- when it has started, and when it has [taken over](handoff.md) from another machine,
- when clients have fallen silent, at most every 30 seconds: perhaps the machine has another address now.

If the addresses are others than before, it changes the DNS, and logs `dns: fsd.example.org leads to 203.0.113.7 now, port 6810`.
If something fails, it logs the reason and tries again after 5 seconds, then after longer and longer, up to 5 minutes.
People can play meanwhile.

- **One name, one server.** Two servers with the same name would take it from each other. In a network of several servers
  give each one a name of its own. A relay needs none.
- **A server that has handed over never changes the name again,** also after a restart.
- **An address that changes while nobody is online** is not noticed: an empty server sleeps. A machine that was stopped and
  started again is no problem, because the server starts then too. After any other change, restart the server.
- **Only addresses that the server listens on.** With `--v2-listen 0.0.0.0:6810` the name gets no IPv6 address.
- `--dns-ttl` (30 seconds) is how long others may remember the address. Some DNS servers remember it for longer all the same.

#### A program of your own

The server calls it in two ways, without a shell:

```
PROGRAM addresses
PROGRAM point NAME PORT TTL ADDRESS...
```

- `addresses` prints the public addresses of this machine, one on each line, and nothing else. The first IPv4 address
  and the first IPv6 address count. It has 45 seconds.
- `point` makes the name lead to these addresses: one IPv4 address, one IPv6 address, or both. If one kind is missing, it
  removes the record of that kind, because clients would go on trying it. `PORT` is for an
  [SRV record](#a-join-link-without-a-port), if you want one, and `TTL` is in seconds. It has 150 seconds.
- Exit code 0 means that it worked. With any other, the last line that it printed is the reason in the server's log. What it
  writes to standard error is dropped.
- It can be called again with the same values, and must do no harm then.
- It runs as the user of the server. A server that was installed with `install.sh` can write only to its own folder, and to
  a `/tmp` of its own.
- It does not get all of the server's environment, which can hold passwords. It gets `PATH`, `HOME`, `TMPDIR`,
  `CREDENTIALS_DIRECTORY`, the usual names for proxies and certificates (`HTTPS_PROXY`, `SSL_CERT_FILE` and so on),
  `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_SESSION_TOKEN` and `OPENFSD_ROUTE53_ZONE`. Read anything else from a file.

A small one, for a server with one fixed place to ask for its address:

```bash
#!/bin/bash
case $1 in
addresses) curl -fsS --max-time 20 https://ip.example.org ;;
point) # NAME PORT TTL ADDRESS...
    curl -fsS --max-time 60 --config /etc/openfsd/my-dns.conf \
        --data-urlencode "name=$2" --data-urlencode "ttl=$4" --data-urlencode "address=$5" \
        https://dns.example.org/update >/dev/null || { echo "dns.example.org refused the change"; exit 1; } ;;
*) exit 2 ;;
esac
```

A password for the provider belongs into a file that only the server's user can read, as here, and not on a command line, where
every user of the machine can see it.

## IPv4 and IPv6

The server listens on every address the computer has, IPv4 and IPv6, on one port: UDP 6810 for clients and TCP 8000 for
the website. On a computer without IPv6 it uses IPv4 alone.

- **A name with both** (an A and an AAAA record): the client begins with IPv4, or with IPv6 if the user's network has
  no IPv4, and goes on to the other when nobody answers for 3 seconds.
- **An IPv6 address in a link or an option** stands in brackets when a port follows: `[2001:db8::7]:6810`.
- **One kind only:** `--v2-listen 0.0.0.0:6810` is IPv4 alone. Setups of older versions wrote it when they changed the
  port. `sudo openfsdctl set OPENFSD_V2_LISTEN=:7000` listens on both.
- A computer often has several IPv6 addresses. The server answers from the one the client wrote to.
- Limits for one address count an IPv6 `/64` as one, which is what a household gets.
- [Edges](deployment.md) and a [handoff](handoff.md) work over either, and clients can be sent from one kind to the
  other. Members of a [core group](clustering.md) can have IPv6 addresses too.
- In Docker, publish the port for both (`-p 6810:6810/udp` does, when Docker has IPv6 turned on).

## Options

| Flag | Environment | Default | |
|---|---|---|---|
| `--v2-listen ADDR` | `OPENFSD_V2_LISTEN` | `:6810` | UDP listen address, by default every IPv4 and IPv6 address; `off` disables v2 |
| `--v2-key PATH` | `OPENFSD_V2_KEY` | `openfsd-v2.key` beside the database; on a cluster member in `--cluster-dir` ([clustering](clustering.md)) | the static key, created if missing |
| `--v2-public-host HOST` | `OPENFSD_V2_PUBLIC_HOST` | see above | the host named in the join link |
| `--v2-link-port on\|off` | `OPENFSD_V2_LINK_PORT` | `on` | `off`: the join link has no port ([below](#a-join-link-without-a-port)) |
| `--dns PROGRAM` | `OPENFSD_DNS` | `off` | makes the name of the join link lead to this server ([below](#a-name-that-follows-the-server)): `route53`, or the full path of a program |
| `--dns-ttl D` | `OPENFSD_DNS_TTL` | `30s` | how long others may remember the address that `--dns` has set, `1s`–`1d` |
| `--v2-hidden on\|off` | `OPENFSD_V2_HIDDEN` | `on`; `off` in a network of several servers | `on`: only programs that have the server's public key get an answer ([below](#a-port-that-nobody-sees)) |
| `--edge-id N` | `OPENFSD_EDGE_ID` | `1` (in a cluster: the node id) | the edge number, which is the top 16 bits of every session id (1–65535) |
| `--v2-handshakes-per-s N` | `OPENFSD_V2_HANDSHAKES_PER_S` | `500` for each handshake thread there can be (`2000` on 8 CPUs), `500` on one CPU | new connections per second from all clients together. Clients over the limit retry, so a reconnect storm cannot starve the sessions already up. `0` means no limit |
| `--p2p on\|off` | `OPENFSD_P2P` | `off` | server-vetted peer to peer between users who both opt in ([p2p.md](p2p.md)) |
| `--p2p-range-nm N` | `OPENFSD_P2P_RANGE_NM` | `5` | close range for a peering ticket, 0.5–50 nm |
| `--p2p-peers N` | `OPENFSD_P2P_PEERS` | `8` | direct peers per session, 1–16 |
| `--flight-plan-relink D` | `OPENFSD_FLIGHT_PLAN_RELINK` | `24h` | how long after its last use a stored flight plan is attached again when its account connects with its label ([flight plans](#flight-plans)); `90m`, `24h`, `2d`, at least `1m`. Give the core and every edge the same value |
| `--demo-pilots N` | `OPENFSD_DEMO_PILOTS` | `0` | [demo traffic](#demo-traffic): N simulated aircraft (1–1000) the server flies itself. All-in-one servers only |
| `--demo-center LAT,LON` | `OPENFSD_DEMO_CENTER` | `53.42,-6.27` | where the demo traffic flies (EIDW, Dublin Airport); latitude within ±80 |
| `--voice on\|off` | `OPENFSD_VOICE` | `on` | [voice](#voice) |
| `--terrain FILE` | `OPENFSD_TERRAIN` | `terrain.bin` beside the program, else beside the database | the [terrain file](install.md#terrain) for the range of radios; `off` for a smooth earth. Without a file the earth is smooth, and the log says so |
| `--voice-sunspots N` | `OPENFSD_VOICE_SUNSPOTS` | `100` | the smoothed sunspot number, 0–200, for shortwave (HF) |
| `--sweatbox on\|off\|auto` | `OPENFSD_SWEATBOX` | `auto` | the [sweatbox](#sweatbox): training aircraft steered by instructors. `auto`: as an administrator switched it, off at first. All-in-one servers only. [More options](sweatbox.md#limits-and-settings) |
| `--v2-logins-per-min N` | `OPENFSD_V2_LOGINS_PER_MIN` | `10` | wrong passwords per address per minute, also at once; right ones, device keys and resumes do not count, and the first attempt of each account at an address has an allowance of its own ([password attempts](abuse-limits.md#password-attempts)). `0` lifts every per-address limit, handshakes and sessions per address included; use it only for load tests |
| `--v2-max-sessions N` | `OPENFSD_V2_MAX_SESSIONS` | `20000` | sessions online at most on this server (each edge counts its own); more logins get `SERVER_FULL`. The default is below what one 8-CPU server held in the [capacity](#capacity) tests (33–57k); raise it on such a machine. `0` means no limit |
| `--v2-max-per-ip N` | `OPENFSD_V2_MAX_PER_IP` | `1024`, and 16 of one account | sessions online per address (IPv6 per /64, and 16 times as many per /48). A number given here holds alone, without the limit for each account. More get `UNAVAILABLE` "There are too many connections from your internet address.", and their clients try again by themselves for about a minute; new connections from an address with twice as many sessions (online or logging in) are dropped before any key work. A resume that takes over a session still online is not counted twice. Raise it for an event with more people than that behind one address. `0` (or `--v2-logins-per-min 0`) means no limit |
| `--auth-queue N` | `OPENFSD_AUTH_QUEUE` | `256` | password checks waiting for a worker, FSD and v2 logins together (8 run at once); more logins are refused as busy and v2 clients retry later ([login](#login)) |
| `--fsd-legacy ADDR` | `OPENFSD_FSD_LEGACY` | `127.0.0.1:6809` | plaintext FSD listen address; `off` disables it. **[Officially unsupported](#plaintext-fsd-officially-unsupported)** |
| `--fsd ADDR` | `OPENFSD_FSD_ADDR` | | an older name for `--fsd-legacy` |

Why port 6810: it is next to FSD's 6809, so it is easy to remember, and no common service uses it.

### A port that nobody sees

The server answers on its UDP port only when the other side has shown that it has the server's public key,
which is in the join link. A scanner that tries the port hears nothing, the same as from an address where
nothing runs. Users notice nothing: the proof is in the first packet that their client sends anyway
([the protocol](protocol-v2-transport.md#the-knock)).

- **Old programs.** Clients and servers of v2.0.0-rc.1 and older do not send the proof, so a hidden server
  does not answer them; for their users it looks as if the server were off. `--v2-hidden off` lets them in.
  `openfsd_v2_handshakes_dropped_total{reason="no_key"}` counts their packets, and those of scanners.
- **Several servers.** Edges, relays and members of a core group have it off by default, because during a rolling
  update an older server must still be able to connect. Once all of them have a newer release, and
  the clients too, set it to `on` on each. The port of the core group itself (`--cluster-listen`) always answers:
  open it in the firewall for the other members only.
- **The website shows the join link only to people who are signed in.** Whoever has the link has the key, so send it to your
  users and do not publish it. It cannot be taken back: that takes a new key for the server, and a new link for everybody.
- **The firewall must drop, not reject.** If it rejects packets to closed ports (firewalld does by default; ufw
  and the firewalls of cloud providers drop them), the one port that stays silent stands out. And while openfsd is not
  running, the operating system itself reports the port as closed.

### Demo traffic

`--demo-pilots N` makes the server fly N aircraft of its own, so a network with nobody on it
still has something to show. Every client sees them like any other pilot: v2 clients get them
bound with their STATE by tier, and plaintext clients, `/api/v1/online`, the datafeed and the
web map list them through FSD peers, which get a position every 5 s while plaintext clients are
online and every 30 s otherwise.

- They fly circles 3–9 nm across at 160–310 kt and 2,000–14,000 ft, in a square grid 9 nm apart
  around `--demo-center`.
- Callsigns are an airline code and a number (`EIN100`, `RYR107`, `BAW114`, ...), the real name
  is *Demo Pilot*, and the CIDs are 999000 and up.
- They file no flight plans and answer no messages. Nothing about them is written to the
  database.
- A kicked demo aircraft leaves and comes back after a minute.
- They stand still while nobody could see them: with no client connected and nobody on the website's map. The server
  [sleeps](operations.md#with-nobody-on-the-server) then. When somebody comes they fly on from where they were.
- Each one is a world entry with no connection, so it costs a few hundred bytes and no
  bandwidth until someone is near it.

The server logs at startup: `v2: demo traffic: N aircraft around LAT,LON`.

### Sweatbox

An all-in-one server can fly training aircraft that instructors steer ([the guide](sweatbox.md)). This is how it fits into the
server:

- **Each aircraft is a session without a connection**: it has a session id, a label, a flight plan, an FSD peer and an entry in
  the world, so everything that works with a pilot works with it. It has no resume token, no peer-to-peer, and nothing of it is
  written to the database. It counts against no limit of sessions, logins or addresses, and is not in `openfsd_v2_sessions`.
- **Its motion** goes through the same [sender filter](protocol-v2-motion.md) as a client's own aircraft, so it moves just as smoothly.
  Where it is moved at once (`back`, `moveto`), its state says so and clients do not glide there. The operators' record of it, once
  a second, has the same state with its rates (`sb_motion` in `src/v2srv/sweatbox.c` makes both).
- **It answers** the queries a pilot's client answers (capabilities, COM1, real name, plane type, configuration, flight plan).
- **The simulations** run on the event loop in steps of 200 ms, for 12 ms of a tick at most. Files are read, checked and
  written on worker threads.
- **Airports** are loaded while a session runs, up to 16 in each. A layout is in memory once, however many sessions have it, and all of them have 128 MB
  at most. Worker threads read, check and prepare them; the event loop only puts them in. Commands that need one wait, and
  nothing else does. What the server's airport data says is checked like a file from outside: its size, whether it is the airport that was asked
  for, and whether that is where the data says. With no session open there is nothing to do for airports, and the list of them is not in memory.
- **The desk**, a session labelled `SWEATBOX`, takes commands as private messages. Clients with the capability `SWEATBOX`
  use [messages of their own](protocol-v2.md#sweatbox).
- **Stopping the server** keeps the running sessions in the database. They come back paused, and their rows
  stay until the session is closed or kept anew, so that a crash finds them too. `--sweatbox off` leaves them there.

### Plaintext FSD: officially unsupported

**Connecting clients over plaintext FSD, the classic protocol on TCP port 6809, is officially
unsupported.** The supported way to connect is the [openfsd client](client.md) with an
[adapter](adapters.md), over the encrypted protocol on UDP port 6810. The old port is still in the
server for networks whose users have not changed over yet. If you open it, you do so at your own
risk:

- **It is not secure, and cannot be made so.** Passwords, private messages and every position cross
  the network unencrypted. Anyone on the path can read a password and log in with it.
- **There is no help with it.** Problems with a client that connects this way are not looked into,
  and faults that only show there may stay.
- **It may change or go away in any release.** Do not build anything on it, and do not plan a new
  network around it.
- **It does less.** Sessions do not survive a server restart, other aircraft move less smoothly, and
  on a network of several servers its clients do not see everyone
  ([deployment](deployment.md#options)).

A new server therefore keeps it off the network: it listens on `127.0.0.1:6809`, which only
programs on the same machine can reach. A server that took over the accounts of an older openfsd
leaves the port open, so that nobody is cut off on the day of the move. That is a transition, not a
supported setup: move your users to the openfsd client, then close the port with
`--fsd-legacy 127.0.0.1:6809`, or `off`.

While the port is open to the network:

- the server logs at startup: `plaintext FSD is open on ADDR: it is officially unsupported, and
  others on the network can read passwords and traffic`
- supervisors and administrators see a notice on every web page: *This server is open for
  plaintext FSD, which is officially unsupported: others on the network can read passwords and traffic.*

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

**The network's name.** Before the login the server says what it is (`SERVER_INFO`). Its `network` is the
network name in the settings (**Settings** on the website, or openfsdctl), which the openfsd client shows as
the network's name. A change goes to connections made after it. An edge has the name from its core.

A v2 client logs in over the reliable channel with its CID and its password or API token. The
server checks it the same way as an FSD login: the same accounts, ratings, suspensions and bans,
with bcrypt run on worker threads. Failed logins are rate-limited per address. A refused login
gets a catalog error code, such as `AUTH_FAILED` or `SUSPENDED`, and the connection closes.

**Passwords that are known.** bcrypt takes 40 to 60 ms of CPU. After it has found an account's password
right, the server keeps a fingerprint of that password in memory for 24 hours, and the account's next
logins, right or wrong, are answered from it. The account itself is read from the store every time, so a
new password, another rating, a suspension, a ban or a deleted account counts for every login from then on. What
happens to people who are online already: [accounts that change](#accounts-that-change). If the store does not
answer, also when it is asked who is banned, nobody is let in: the client hears `UNAVAILABLE` and asks again by
itself. After a restart bcrypt runs again for everybody. What the fingerprint is worth to somebody who can read the server's
memory: [cryptography](crypto.md#passwords).

**A refused password** takes as long as a check of one, about 50 ms, and waits its turn among the checks,
whether the password is wrong or the account does not exist: the time of the answer must not tell which
accounts there are ([how](crypto.md#passwords)). A remembered password is answered at once, also with "suspended".
So is a token, good or bad. The website does not say that an account is suspended: it answers as to a wrong password.

**Welcome text.** After a login (not a resume) the server sends the welcome message, one
`SERVER_NOTICE` (kind MOTD) per line (blank lines are left out), or "Connected to openfsd" when none
is set. Accounts that hold the Administrator rating (12), whatever rating they log in with, then get
one more line when a newer release is waiting (`--update-notice`, written by openfsdctl's hourly
check; [install guide](install.md#updates)):

```text
Administrators: openfsd v2.1.0 is available (this server runs v2.0.3). Update with: sudo openfsdctl
```

Plaintext FSD clients get the same lines as `#TMserver:<callsign>:<text>`.

**Too many wrong passwords** from one address, or for one account from places where it never logged in, and
further attempts are refused with `SERVER_FULL` before the password is looked at, also a right one. Whoever
logged in from an address before is not held up by what others try at their account from elsewhere
([password attempts](abuse-limits.md#password-attempts)).

**Busy.** Password checks, FSD and v2 together, go through one gate: 8 run at once and up to
`--auth-queue` (256) wait their turn. A login that finds [no place in the queue](abuse-limits.md#who-waits-for-a-check), has
waited there for 25 s, or arrives while the server sheds load ([operations](operations.md#load-shedding)), is refused with
`UNAVAILABLE` ("The server is too busy to check your login now. Try again in a minute."), without a check, and
the attempt does not count as a wrong one; `openfsd_v2_logins_busy_total` counts these. A login that needs no check does not
wait for a place: its password is [remembered](crypto.md#passwords), or it has a token or a device key. Clients retry later: openfsd's
client core (in the openfsd client and the adapters) waits 2 s, then doubles the wait up to 8 s, each
wait ±50 %, and gives up after 8 refusals in a row. Resumes need no password check and are never refused as
busy. On an edge the core checks the passwords: the edge lets at most 528 logins wait for
the core, each for 20 s, and the core answers busy from its own gate the same way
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
The openfsd client and the [adapters](adapters.md) use this.

**Server queries.** `QUERY` to `SERVER` kinds `IP` and `CAPS` are answered by the v2 server itself,
as the FSD server answers `$CQ…:SERVER:IP` and `CAPS`: the session's address, and
`ATCINFO=1:SECPOS=1:MODELDESC=1:ICAOEQ=1`. `ATC` answers `Y` for a controller rated S1 or above
who staffs a facility or has not sent its first position yet, like the FSD server.

Everything the server says to a user, from the answer to the login on, is in the language that the user reads
([languages](languages.md)). Log lines are always in English.

### Accounts that change

When an account gets a new password or a lower rating (a suspension is one), or is deleted, on the website, by the
API or with openfsdctl:

- everybody who is online with it is disconnected and told why, on every server of the network
- a login that is being checked at that moment does not count. The client asks again by itself, and gets the answer
  for the account as it is now
- [resume tokens](#resume-tokens) from before the change are refused on every server, also after a restart and after
  the server has [moved](handoff.md)
- the account is signed out of the website, also where somebody signed in with the old password at that moment. The
  browser in which you change your own password stays signed in

Whoever logs in after the change is not affected. No clock decides what is before and after: every account has a
number, its *epoch*, which goes up with each such change, and sessions and tokens carry the one they were made with.

A higher rating disconnects nobody: it counts from the next login.

## How traffic flows

- Each sender's own client filters its aircraft's motion. The server tells each pilot, through
  **Demand**, how close its nearest observer is (tiers A–E, from under 0.5 nm out to 50 nm, plus
  controller scopes). A pilot nobody can see sends almost nothing.
- A scope has two rings. Near its centre, aircraft have the precision and refresh of the facility:
  within 50 nm of a tower, 150 nm of an approach, 400 nm of a centre, 100 nm of an observer. Farther
  out an aircraft in steady flight is sent once a minute, and otherwise when it is more than 50 m from
  where it is shown. A new transponder code is shown as fast in both. So is a climb or a turn, as soon
  as it makes those 50 m: for DEL, GND and TWR, which have 10 m near the centre, the altitude of an
  aircraft beyond 50 nm can be about 200 ft off while it climbs. So a wide scope costs little, to the
  controller and to the pilots far away ([demand and tiers](protocol-v2-motion.md#demand-and-tiers)).
- When a scope is zoomed or moved, aircraft that come near its centre are sent in the next snapshot
  with all the server knows, and their pilots are told at once to be more exact (those of another
  server within about 3 s). What a scope loses by being zoomed in stays with it for 5 s, so turning the
  wheel to and fro sends nothing twice.
- A scope's radius and its centres count in the order in which the client sends them. Four changes in
  quick succession are looked at at once. If more follow, the server looks twice a second at where the
  scope is by then, so a client that moves its scope all the time costs little.
- The server keeps the latest motion model of every aircraft. For each tier it also keeps the
  model it last forwarded, and it forwards only when that tier's view changes beyond the tier's
  budget, on a discrete change (transponder, lights, on-ground), or at the tier's refresh
  interval. A receiver promoted to a closer tier gets the full current state at once.
- Snapshots are built every tick (30 Hz) on several threads and sent as STATE datagrams. Lost
  datagrams are replaced with the newest state rather than resent (latest-state reliability).
- Plaintext FSD clients get v2 aircraft as `@` lines every 5 s, and as `^` fast lines every
  200 ms while a plaintext pilot of protocol revision 101 is within 5 nm. Such a pilot gets up to 5
  lines a second from each v2 aircraft nearby, thinned by distance: what plaintext pilots get from
  [each other](protocol.md#fast-positions-by-distance). Their own positions
  enter the world through a filter on the server, so v2 clients see them like any other aircraft.
  The last field of `@`, the difference between pressure altitude and altitude, is carried both
  ways ([pressure altitude](protocol-v2.md#pressure-altitude)), and so is the height above ground of a low
  aircraft in `^` and `#SL` ([ground elevation](protocol-v2.md#ground-elevation)). So are lights, gear, flaps, spoilers and
  engines, which FSD clients send as JSON: the server translates, and answers their requests for v2 aircraft
  ([aircraft configuration](protocol-v2.md#aircraft-configuration)).

## Restarts

**Restart the server whenever you like: the people online do not notice.** Before it ends, the server tells their programs that it will
be back. They show what they showed before, the other aircraft fly on, and what somebody writes meanwhile arrives a moment later. When the
server is there again, everybody goes on in the same session, with the same callsign, flight plan, sectors and voice.

It works like this for every planned stop: `systemctl restart`, a new container, an update, a reboot of the machine.

| How long the server is gone | What people notice |
|---|---|
| a second or two: a restart, an update | nothing. Whoever is talking has a gap of that length |
| up to two minutes: a reboot | no message, and nobody disappears. But nobody can talk, and nobody can see that another aircraft turns: it flies on as it did last. When the server is back it glides to its real place, or jumps there if that is more than 5 km away |
| longer than two minutes | their programs say that the connection is lost, and go on trying |

For a reboot, or to go to another machine, [move the server](handoff.md) first: then it is never gone at all. The other machine can be a small one
that you need for five minutes.

- `--restart-quiet` (`OPENFSD_RESTART_QUIET`, 120) is the two minutes. Take more if your machine needs longer to start. With 0
  programs say at once that the connection is lost, as they do after a crash.
- **A stop for good.** `openfsdctl stop` and Ctrl+C in a terminal tell people that the server ends. If you stop it another way and it is
  not to come back, send it `SIGUSR1` first (`systemctl kill -s USR1 openfsd`), and then stop it.
- **A crash** cannot be announced. Programs say that the connection is lost, and resume by themselves.
- **Everybody has to have a program that knows it**, and the server too. Older ones show a short drop, as before.
- [Sweatbox](sweatbox.md) sessions that ran go on running. The seconds without a server are caught up.
- **Plaintext FSD clients** ([officially unsupported](#plaintext-fsd-officially-unsupported)) are disconnected.

The list of who was online is in `<database>.sessions` while the server is down. It has the addresses of the people and messages that wait for them, so
only the server's user can read it. The next start reads it and deletes it. A list more than five minutes old (`--restart-quiet` and three minutes) is not used. A server
of a [network](deployment.md) writes none, since its clients go to the other servers. A [cluster](clustering.md) member and a server with PostgreSQL do not write it either: after
the restart people there are seen leaving and coming back by the others, while their own programs stay quiet.

## Resume tokens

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

A session that is **killed** loses its tokens: a supervisor kicked it, or its [account changed](#accounts-that-change).
A token says what its account might do when the token was made, so it could bring back a rating that has been
taken away. Whoever was kicked can log in again with the password, and gets a new session with what the account may do now.

An account that changed takes the tokens of everybody with it, also of somebody who had left before and was in no session
that could be killed. The token has the account's epoch in it, so the server needs no look into the store to refuse it, and an
edge can do so without its core.

The server remembers killed sessions for as long as a token lasts, and changed accounts for a day, so that an edge that was
cut off from its core still hears of them. Beyond 1,024 changed accounts it forgets the oldest, but none whose tokens could
still be good. Both are kept across a restart: the list is in the store, in the configuration table
(`v2.killed.<edge>` and, with a number from 1 to 31, `v2.killed.<edge>.<n>`), as `<session>:<until>` and
`@<cid>/<epoch>/<why>:<until>`.

### In a cluster

On a node of a cluster (see [clustering](clustering.md)), the v2 server uses the group:

- Resume tokens are signed with the group's replicated token keys, so a token verifies on every
  node. A client whose node fails resumes on another one with the same session id.
- Sectors are claimed through the replicated store, so the sector's term is the group's fencing
  token. When a controller resumes, the node looks up the sectors the session held in the store.
- Each node is an edge. Without `--edge-id`, its edge number is its node id, so session ids are
  unique across the group.

Single-use tokens are tracked per node, so a stolen token could be replayed once on each node
within its 2-minute lifetime. Killed sessions and changed accounts are known to every member and to all
[edges](deployment.md) of a core: each member reads the others' lists as soon as they are replicated, and ends the
sessions it has itself.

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

## Voice

Pilots, controllers and observers talk over the connection they have; there is no second server and no second port.
What clients send and get is in [the voice protocol](protocol-v2-voice.md). The server never decodes audio: it checks
that a packet is well formed, decides who hears it, and passes the bytes on as they are.

- **Who hears whom** follows from the frequency, the places of both antennas and what lies between them. Hearing does
  not depend on seeing: two aircraft 200 nm apart that never appear in each other's view hear each other, and
  each gets the other's callsign. No frequency has a fixed range.
- **Terrain.** With a terrain file, hills block radio. [Servers installed with
  openfsdctl have one](install.md#terrain). The server checks it on a worker thread at the start, unless it is the
  file that it has checked before, looks again every 30 seconds, and takes a new file once it was the same at two looks,
  without a restart. A damaged one is not taken, and the one from before stays in use. A file that somebody writes into
  while it is in use is dropped. Without a file the earth is smooth. The log says which it is.
- **Places.** An aircraft's radio is where the aircraft is; on the ground its antenna is 3 m above the wheels. A
  controller's radios are at its position and visibility centres, at a height that fits its facility (50 ft above
  the ground for a ground controller, 1,200 ft for a centre), or at the antennas its client names. A pilot whom nobody sees
  reports its position only about every 10 seconds, so after a jump across the map its radio follows that late.
- **Who may transmit.** Pilots and observers anywhere; controllers on their own frequencies and 121.500; supervisors
  anywhere.
- **Muting.** A supervisor can mute an account for some minutes. The mute belongs to the account, on every server of
  the network: it holds for all its sessions, when it reconnects or moves to another server, and for a new login, until the
  time is over or the mute is lifted. It covers everything that goes out under the account: its voice, what its coupled
  radios repeat, and its recordings. All of it stops at once and comes back when the mute is over; the account hears the
  others all the time. Mutes are kept in memory only. A server that restarts gets them from the others, but when all servers
  restart at the same time, or the only one does, they end.
- **Recordings.** A controller can leave a recording (an ATIS) that the server repeats with a pause of 2.5 seconds.
  It is kept in memory only and ends with the session.
- **Several servers.** People on different edges of a network hear each other as on one server
  ([voice between edges](deployment.md#voice-between-edges)).
- [Plaintext FSD](#plaintext-fsd-officially-unsupported) clients have no voice.

**How it keeps up.** A frame goes out in the same round of the loop that read it. The loop thread sends small
rounds by itself and shares larger ones with the snapshot threads: from 200 µs of work, by what a datagram was measured
to cost (often some 100 datagrams). If voice keeps it busy and there are no such threads yet, they are started. On macOS and Windows it sends everything itself: there is one socket, and threads
would only wait for each other.

Many small rounds cost far more than a few large ones. So when voice takes more than a tenth of the loop's time,
frames wait for others to go out with: the longer the more it takes, up to 2 ms (3 ms with the timer's resolution) from a
quarter of the loop's time on, or when there is more to send than the budget allows. They go sooner when there is enough
work for all threads, and always before a snapshot tick. All frames wait alike, the first and the last of a transmission
too. `openfsd_v2_voice_gather_seconds` says how long at present: 0 on most servers.

A snapshot tick can take tens of milliseconds on a full server, so voice is also read and sent between its phases and
between slices of the snapshot build, about every 5 ms. The lists of listeners are computed anew once a second for each
transmission, in slices of about 1 ms, with voice served in between: when time is short, a list gets old before a frame
waits.

**Overload.** The server measures what a voice datagram costs and lets voice have at most two thirds of the loop's time
(and at most 6,000 datagrams in 20 ms for each thread that sends). When frames nevertheless wait in the server for more
than 20 ms, that share shrinks, down to a fifth, and below 20 ms it grows again, slower the closer the wait is to that.
What is over the budget is not sent late but not at all, and counted
(`openfsd_v2_voice_dropped_total{reason="overload"}`):

- Every 20 ms the server puts all transmissions on the air together with all their listeners, and leaves out those with
  the weakest signals, whichever frequency they are on.
- A quarter of the budget is shared equally among the transmissions, for the best signals of each, at least one
  listener. So none falls silent. With more transmissions than half the budget, they take turns at that.
- Among equal signals others have their turn once a second, so that people hear whole words.
- ENDs always go out.

When something held the server up, frames that lay in it for more than 60 ms are dropped (`reason="old"`): the
listeners have gone on without them. Frames that were late on their way to the server are passed on.

Messages about who is talking come after the audio, at most 500 in 20 ms. A transmission that is over before its name was
told is not told at all, so the queue stays short however often people press the key. A listener is told of 64
transmissions at a time; with more, the others follow as those end.

## Capacity

One process serves every v2 client of a server. It starts with the loop's thread alone. The others are added one at a time
when they are needed, and end when they are not ([when exactly](operations.md#threads)):

| Thread | At most | Work |
|---|---|---|
| Loop | 1 | every received datagram (decrypt, acknowledgements, timers, sessions, messages), the interest pass's serial parts, committing handshakes, building the datagrams it sends |
| Snapshot (fork-join) | CPUs − 1, up to 7, besides the loop thread | the interest pass (a step every tick) and the 30 Hz snapshot builds, the system calls that read and write the UDP sockets, and [voice](#voice) for many listeners; the loop thread waits while they run |
| Handshake | half the CPUs, 1–4 (none on one CPU) | the X25519 work of new connections |

The interest pass (who sees whom, and each sender's Demand) runs in rounds of about a second,
spread over the ticks: a round evaluates every position and builds the grid once, then each
tick does the share of the work its time calls for, weighted by how crowded each aircraft's
surroundings are, so no tick holds the loop for long. What a round costs, in time and memory,
follows the aircraft and controllers there are, not the size of the map. Each pair is judged
where both aircraft are at that tick (extrapolated from the round's positions), and a newcomer,
a jump or a reconnect is handled at the next tick, out of turn.

The loop thread is the limit. When it falls behind, the server protects the sessions it has:

- New connections queue for the handshake threads (128 for each there can be). Past that, and while the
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
resident; with nobody on it, no CPU and 6.4 MiB.

### Tuning

- **`net.core.rmem_max`.** The server asks for 16 MiB of receive buffer per socket so that a
  long tick (tens of milliseconds at 50k clients) does not overflow the queue. An
  unprivileged process gets at most `net.core.rmem_max`, often 208 KiB by default: raise it, for
  example `sysctl -w net.core.rmem_max=67108864`. The kernel counts each small datagram as a
  few KiB, and memory is used only while datagrams wait.
- **`net.core.wmem_max`.** With [voice](#voice) on, the server asks for 4 MiB of send buffer per socket, since one frame
  goes to all its listeners at once. An unprivileged process gets at most `net.core.wmem_max`; with 208 KiB, a frame to
  1,000 listeners lost 29 %. Set it to 4 MiB or more: `sysctl -w net.core.wmem_max=4194304`. The log warns when a socket
  gets less than 1 MiB.
- **Voice in large numbers.** Give a VM as many NIC queues as vCPUs, use `fq_codel` or `fq` as queueing discipline, and
  exempt the v2 port from connection tracking ([the details](operations.md#v2-udp-transport-tuning-linux)). As a rule of
  thumb, 450,000 voice packets a second (9,000 people who each hear one talker) cost 1.0 to 1.3 cores for sending alone.
- **Receive sockets.** On Linux the port is a group of `SO_REUSEPORT` sockets (half the CPUs, at
  most 8, decided at the start); the kernel spreads clients over them by address, and the snapshot
  threads read those that have something, and write them, in parallel. Elsewhere there is one socket.
- **Handshake rate.** Raise `--v2-handshakes-per-s` only if the handshake threads stay idle
  during a reconnect storm (`openfsd_v2_handshakes_pending` near 0 while clients wait).
- `/readyz` and `/metrics` show the tick, build and pass times: a pass (a round's steps
  together) near the pass period (1 s), a longest step
  (`openfsd_v2_interest_step_seconds`) or ticks above 30 ms mean the box is near its limit.
  `sudo openfsdctl performance` shows it live, tick by tick, with what the event loop's thread does
  in them ([Performance](install.md#performance)).

## Operations

- With nobody connected an all-in-one server has no ticks and sleeps:
  [with nobody on the server](operations.md#with-nobody-on-the-server).
- `/readyz` includes a `v2` object: sessions, connections, packets and bytes per second, the
  last snapshot build time, and resumes.
- `/metrics` has `openfsd_v2_*` series: sessions by role, logins, failures (busy refusals
  also on their own, `openfsd_v2_logins_busy_total`), sessions refused for the session limits
  (`openfsd_v2_refused_total{reason}`), resumes, abuse
  disconnects, packets, bytes, STATE records, tick, build and interest pass times (the pass and
  its longest step), visible pairs, and the handshake and receive overload counters
  ([capacity](#capacity)), with handshakes dropped by reason
  (`openfsd_v2_handshakes_dropped_total{reason}`: per-address rate, limits, no public key, bad cookies) and
  the session limit (`openfsd_v2_max_sessions`).
- Refused logins are logged at info with the address, the account and the reason, never what
  was sent (at most 10 lines every 10 s, then a count of the rest):
  `v2: login from 192.0.2.7 (cid 1004) refused: AUTH_FAILED (The CID or the password is wrong.)`.
- [Voice](#voice): `openfsd_v2_voice_*` series ([the list](operations.md#metrics)). `openfsd_v2_voice_wait_max_seconds` says
  how long a voice datagram waited in the server at worst.
- Peer to peer ([p2p.md](p2p.md)): `openfsd_v2_p2p_*` series count tickets, direct pairs,
  revocations, refusals and spot-check mismatches.
- Abuse handling: messages are rate-limited per session, label searches and label changes have
  their own limits, and invalid STATE records are refused. Changes the server stores (flight
  plans filed or amended, sector claims) are limited to 1 a second per session with a burst of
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
