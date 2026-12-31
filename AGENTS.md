# openfsd — rules for agents and contributors

openfsd is **one C99 binary** (FSD server + HTTP API + web UI + SQLite). The plan of
record is `docs/design/c99-rewrite.md`; read it before structural changes when you have it.

`docs/design/`, `docs/research/` and `docs/security/` are local working notes: they are gitignored and
must never be committed (`make hygiene` fails if they are). Don't link to them from tracked files.

## Build and test

```bash
make            # ./openfsd
make test       # unit tests; make -j8 test compiles, then runs the suites, eight at a time
make asan       # unit tests under AddressSanitizer + UBSan
make windows    # mingw-w64 cross build → openfsd.exe
make crash-test # SIGKILL mid-write, restart, check data and time to ready
make handoff-check # a server moves to another place under load, and either one is killed
make quiet-check # a server restarts, or moves, and the programs of the people online tell them nothing
make idle-check # a server with nobody on it: no wakeups, no processor time, awake at once for whoever comes
make dns-check  # the program of --dns route53 against a stand-in for AWS, and servers whose name follows them
make hygiene    # no binaries or .research/ tracked; every source file has its SPDX license header
make hooks      # once per clone: pre-commit adds those headers to staged files, pre-push asks for a version when none is in progress
make ctl-check  # install.sh (openfsdctl) against this tree: lint, helpers, what it relies on
make adapter-lib      # the adapter library for this host; make adapter-windows: openfsd_adapter.dll, x86 and x64
make clients-check adapters-check   # the launcher, and how a release's adapters are built and installed, with fake ones
make text       # after a change to [ctl...] in locale/en.toml: its texts into install.sh
make text-check # locale/ against the code: every text used, no text for people written in the code
make PSEUDO=1 BUILD=build/pseudo BIN=build/pseudo/openfsd test  # in a made-up language: finds English that is not from locale/
make web-check  # the overview page's script (live.js) against a stand-in for the page and the stream; needs node
make pixelformat-check  # the one change to the vendored GLFW: nothing differs where there is a graphics driver
adapters/coreclr/tests/run.sh   # on a Mac, after touching adapters/coreclr/: a sample .NET client and its adapter; needs the .NET SDK 10
make adapter-probe    # build/adapter-probe: another pilot or controller, scripted (tests/adapter/probe.c)
make client-macos     # on Linux: the client for macOS without Apple's SDK; make macos-check, on a Mac, after touching tools/macos/ or macOS code
make dist       # dist/openfsd-linux-ARCH.tar.gz, the bundle install.sh installs
make sim SIM_SEEDS=N SIM_STEPS=M   # seeded Raft cluster simulation (long sweeps: not on a workstation)
make PG=1 test  # also build the PostgreSQL backend (libpq); OPENFSD_TEST_PG=conninfo tests it
```

A change is done when `make test`, `make asan` and `make windows` all pass with `-Werror`
(and `make ctl-check` when it touches anything `install.sh` relies on, `make web-check` when it touches the
overview page or its script, `make text-check` when it touches what people read).

## Layout and dependency direction

| Path | Owns | May include |
|---|---|---|
| `locale/` | every text that people read, by key: `en.toml`, and one file for each translation. `README.md`: the format and how code uses it; `STYLE.md`: how the English is written. `tools/text.c` makes C, C# and bash of it | — |
| `src/core/` | slices, buffers, JSON, logging, threads (POSIX/Win32) and how many CPUs the process may use, 32-bit atomics (`atomic.h`), which vector instructions there are (`cpu.h`), the texts of `locale/` and the languages (`text.h`, `textbuf.h`), unpacking of deflate (`inflate.h`) | libc only |
| `src/proto/` | FSD wire format: parse, serialize, validate. **Pure**: no I/O, no globals, no allocation | `core/` |
| `src/v2/` | v2 wire format (`docs/protocol-v2*.md`): application message catalog, FSD ↔ v2 translation, transport packets and frames (`packet.h`); the motion contract (`motion.c` model, `filter.c` sender filter/tiers/validator, `state.c` STATE/DEMAND bodies, `fsdmotion.c` FSD positions, `p2p.c` peer-to-peer pair and STATE rules); aircraft configuration, FSD's JSON ↔ the discrete state (`acconfig.c`); voice datagrams (`voice.c`) and the check of an Opus packet's framing, without decoding it (`opus.c`; `docs/protocol-v2-voice.md`). **Pure** like `proto/`; the motion files use no floating point | `core/ proto/` |
| `src/crypto/` | md5, sha256, hmac, bcrypt, base64, CSPRNG; ChaCha20-Poly1305, X25519, Ed25519, BLAKE2b (`aead.h`), many small packets sealed or opened at once with vector code (`aead_many.c`, through `aead.h`), Noise IK (`noise.h`), key text and join links (`keytext.h`). See `docs/crypto.md` | `core/`; `third_party/monocypher` from `aead.c` only |
| `src/net/` | event loop backends, sockets, UDP sockets (`udp.h`), timers, the system's clocks (`clock.c`: on Linux the kernel's own function, found in the vDSO by `vdso.c`: pure), how busy the loop is (`loop_busy_pct`), worker pool and the bounded gate password checks take to it, after a first look at the account that needs no place there (`gate.c`), which password attempts are checked at all, for each address and each account (`pwguard.c`: loop thread only, time passed in), how much each address may ask for (`ipbudget.c`) and how many of something it has (`ipcount.c`), fork-join pool (`fjpool.c`) and the write pool on it (`sendpool.c`), service-manager notify (`svc.c`), file helpers for backups and the terrain file (`fs.c`), where a server is by its name, SRV records included (`srv.c`: it asks the system's resolver and blocks), for the client this host's addresses and router (`netif.c`) and a port forwarded by the router (`portmap.c`: PCP, NAT-PMP, UPnP; its parsers in `portmap_wire.c`: pure), child processes (`child.c`: runs `curl` for `app/metar.c` and the program of `--dns` for `app/dnsname.c`, without a shell and without the server's descriptors) | `core/`; `crypto/` from `pwguard.c` only (keyed hashes) |
| `src/transport/` | v2 connections: cookies, Noise handshake, packet protection, ACKs and loss recovery, reliable stream, datagrams, network time, migration, failover, congestion control, voice frames sent at once and never queued (`voice.c`). **Pure and time-injected** (no I/O, no clocks; allocation bounded per connection); `driver.c` alone runs an endpoint on a UDP socket from the loop. See `docs/protocol-v2-transport.md` | `core/ crypto/ v2/`; `driver.c` also `net/` |
| `src/world/` | v2 server world store: latest motion model per aircraft and per-tier forwarded views, spatial grid, tiered interest (demand per sender, visible tables and handles per receiver), latest-state reliability, STATE records of each receiver's snapshot. No I/O; time passed in | `core/ v2/ net/fjpool.h`; `net/loop.h` for step timings only (`world_clock_us`) |
| `src/radio/` | who hears whom: the packed terrain grid (`terrain.h`), the signal between two antennas on VHF and HF (`path.h`, `hf.h`), and for each transmission the list of its listeners (`router.h`). **Pure**: no I/O, no clocks (time passed in), nothing of sessions or messages | `core/`; `crypto/crypto.h` from `terrain.c` only (the file's hash) |
| `src/voice/` | the client side of voice, never in the server: Opus codec, jitter buffer, the sound of a radio (`radiofx.c`), mixer, engine, the user's settings (`conf.c`). No I/O and no devices; time passed in | `core/`, `v2/opus.h`; `audio/audio.h` and `audio/ptt.h` from `conf.h` only (the settings' types); `third_party/opus` from `codec.c` only |
| `src/audio/` | sound devices, push-to-talk, the voice thread, for the client side only, never in the server | `core/`, `net/loop.h` (its clock); `third_party/miniaudio` from `dev_ma.c` and `ma_impl.c` only, as `audio/ma.h` |
| `src/fsd/` | sessions, login, registry, routing, handlers; peers (`peer.h`): server-side sessions that stand for v2 sessions, so plaintext clients see them | `core/ proto/ crypto/ net/ db/` |
| `src/sweatbox/` | the sweatbox's simulation (`sim.h`): training aircraft that taxi, take off, fly patterns and land as an operator says, in steps of 200 ms; its command table (`cmd.h`), aircraft types (`types.h`), airports and scenarios in openfsd's format and TWRTrainer's; navigation data (`navdata.h`): the builder that cuts it around an airport (`navset.c`), its rules (`navrule.c`), queries (`navfind.c`) and file (`navfile.c`, format in `docs/sweatbox-files.md`); what it is made from: X-Plane's files (`navxp.c`) and ARINC 424 records (`nav424.c`), with the meaning of ARINC's codes in one place for both (`navcode.c`); flying by navigation data (`fms.h`: `fmsplan.c`, `fmsroute.c`, `fmsproc.c` flight plans and every change to them, `fmsjoin.c` back onto them from anywhere, `fmsdest.c` destinations elsewhere and what happens at the end, `fmspath.c` the path of a leg, `fmsfly.c`, `fmsvert.c` flying it, `fmsview.c` what others see of it, `fmsback.c` a plan made of that again; `obeynav.c` the commands for it); IFR clearances (`clearance.h`: what one says, read, written, merged and read back in the words of the USA and of ICAO, and squawk codes; `simclear.c` gives one to an aircraft, whole or not at all: the command `clr`); speed limits: `speedlaw.c` what the law of each country says, a table (`speedlaw.h`; the user's version is in `docs/sweatbox.md`), `law.c` keeps every aircraft to it, `navair.c` and `navspace.c` the airspaces it depends on; the wind (`wind.h`: a forecast on a grid of the world, weather reports and what the instructor set, at any place, altitude and time; `windgrib.c` reads the forecast out of a GRIB2 file, whose bytes are not trusted; `simwind.c` a session's wind, what it wants to be given and the command `wind`; `airspeed.c` what it does to an aircraft: indicated, true and ground speed, drift and crab); X-Plane's airport data (`aptdat.h`: its list, one airport, and an airport file made of that) and the server's pack of it (`aptpack.c`, whose bytes are not trusted). **Pure and time-injected**: no I/O, clocks, globals or threads. A command changed in `cmd.c` changes in `docs/sweatbox-commands.md` too (a test compares them). See `docs/sweatbox.md` | `core/` |
| `src/v2srv/` | the v2 server (all-in-one): UDP listener and sessions, login, message routing, rate limits, sector authority (`v2srv_authority`), flight plans, resume tokens, sessions that go on after a restart or a move (`held.c`), names of sessions out of view (`names.c`), killed sessions, whose tokens count no more (`killed.c`), aircraft configuration for and from plaintext clients (`acconfig.c`), snapshot ticks on `world/`, peer-to-peer tickets and rendezvous (`p2p.c`, core and edge halves kept apart), demo traffic the server flies itself (`demo.c`), voice: rights, limits, recordings, forwarding (`voice.c`, who hears whom is `radio/`'s; `terrain_note.c`: a checked terrain file is not read again at the next start), sweatbox's sessions, operators, library and views (`sweatbox*.c`; `sweatbox_apt.c`: their airports, from the library or the server's airport data), and the bridge to plaintext FSD through `fsd/peer.h`. See `docs/v2-server.md`, `docs/p2p.md` | `core/ crypto/ net/ transport/ v2/ world/ store/`, `fsd/peer.h`, `fsd/server.h`; `voice.c` and `terrain_note.c` also `radio/` |
| `src/adapter/` | the adapter library (`adapter.h`, the `oa_*` C ABI): a v2 session in typed calls and events for programs that are not openfsd's own, with the session lifecycle, unique callsigns, device key, resume and hold. No FSD text. `core.c` is the session (pure, time-injected), `hub.c` everything the client's threads and the library's share (peers, event queue, calls: one mutex), `convert.c` messages, `track.c` motion, `speed.c` the simulator's speeds corrected by its positions, `alias.c` callsigns, `state.c` the state directory, `files.c` the threads that wait for the disk so that the one with the socket never does, `adapter.c` the thread and sockets; voice: `voice.c` joins the engine of `src/voice/`, the session and the calls (time passed in), `voicerun.c` has the devices, keys, voice thread and settings file; the sweatbox for a client's window: `sbxlink.c` on the library's thread, `sbxhub.c` what the hub keeps of it, `sbxhelp.c` buttons and completion (pure). Client adapters in `adapters/` are built on it. See `docs/adapters.md` | `core/ crypto/ net/ transport/ v2/ client/`, `app/keys.h`, `sweatbox/cmd.h` `sweatbox/sim.h`; the voice files also `voice/ audio/` |
| `src/ctl/` | multi-server roles (`ctl.h`): the edge↔core control plane (registration, leases, session registry, logins/plans/sectors forwarded to the core, subscriptions, edge list), the edge↔edge data plane (per-tier STATE forwarding with latest-state reliability, routed messages), voice between edges (`voice.c`; its bytes in `vwire.c`: pure) and relays. Loop thread only; the core's store calls run on workers. See `docs/deployment.md` | `core/ crypto/ net/ transport/ v2/ world/ store/`, `v2srv/v2srv.h`, `fsd/server.h`, `radio/path.h` `radio/router.h` (`voice.c`: how far a radio can reach, which names are one channel) |
| `src/client/` | the reusable v2 client core (`client.h`): connect, login, own-aircraft sender filter, received view, reliable messages, resume, network time; peer to peer: `peer.c` (choice, tickets, states), `direct.c` (getting a direct connection), `nat.c` (which kind of NAT), `stun.c` and `stun_servers.c` (public STUN servers; the list is written by `tools/stun-servers.py`). `voice.c`: voice frames and messages, no sound. `attach.c` alone has real sockets, the router's port mapping, and the only threads there are: they look up names (STUN servers', and those of the client's own servers when none answers) and touch only the lookup they were started for | `core/ crypto/ net/ transport/ v2/` |
| `src/gui/` | the GUI client `openfsd-client` (`make client`, `docs/client.md`): view model (`model.c`: no I/O, clock or threads), the base map of coastlines and borders (`geo.c`, data compiled in by `geo_data.c`), settings and device key (`settings.c`), the language it is in (`lang.c`), PNG writer, session on the client core (`session.c`), which part of the world the map asks the server for (`scope.c`: pure, time passed in), the map's status and command files (`mapstat.c`: pure), what the user does between two frames, in order (`input.c`: pure), the look and shared widgets (`widgets.c`), Nuklear screens (`ui_launcher.c`, `ui_map.c`, `ui_voice.c`), the Voice page's settings and its tests of microphone and headset (`voiceset.c`), fonts (`fonts.c`, compiled in from `third_party/fonts/`), the window (`backend_glfw.c`: the only file with OpenGL code), the two processes (`launcher.c`: networks, key store, starting maps and clients, updates; `mapwin.c`: one map window, started by the launcher with `--map`), updates (`update.c`: pure; `updater.c` and `platform.c`: `curl` child processes and the swap; the release key in `update_key.h`), join links and the single launcher (`request.c`: pure), the account check (`signin.c`), the six pilot and controller clients (`adapters.c`: the table and how each is found, `clistat.c`: a client's row, both pure; `clients.c`: starts their adapters), the adapter list and installed adapters (`adchan.c`, `fetch.c`; `unzip.c`: pure, stored zips for these, and any zip by the list at its end, with `inflate.c`: pure), the airports of a sweatbox session (`sbxplace.c`: finds them by code or name, pure; `sbxground.c`: each one's layout, read as it comes, and those of X-Plane for a session that asks; `ui_sbxplace.c`: the airport button, its list and the first page; `ui_sbxground.c`: which airport the map and the aircraft selected are at, and all that the map is told of airports), the sweatbox window's airport and scenario editors (`docs/sweatbox-editors.md`: `aptedit.c`, `airedit.c`, `airgen.c`: the documents and every change to them, pure; `edkit.c`: fields, menus and panels of both; `eddoc.c`, `edsave.c`: files, and the copy kept for a crash; `xpdata.c`: X-Plane's airports, on a thread of its own; `navimport.c`: navigation data from the user's folder, zip or file, on another; `ui_sbxapt*.c`, `ui_sbxair*.c`: the screens), its navigation data and routes (`docs/client.md`: `navkeep.c`: the sets kept on this computer; `sbxnav.c`: what the map and the list show of data and flight plans, and `sbxtry.c`: what a command would do, both pure; `sbxfiled.c`: a flight plan as text, and the command that files it, pure; `sbxclear.c`: the form for an IFR clearance, and its command, pure; `sbxsign.c`: the symbols of charts; `sbxpose.c`: where an aircraft is between two records of the server, by the motion contract; `ui_sbxnavdata.c`, `ui_sbxnavmap.c`, `ui_sbxplan.c`, `ui_sbxfiled.c`, `ui_sbxclear.c`, `ui_sbxalong.c`: the screens), `main.c`. Never linked into the server | `core/ crypto/ net/ transport/ v2/ client/ sweatbox/`, `app/keys.h`; `voiceset.c`, `ui_voice.c`, `launcher.c` also `voice/ audio/`; `widgets.c`, `ui_*.c`, `launcher.c`, `mapwin.c`, `backend_glfw.c` also `third_party/nuklear` (through `gui/nk.h`); `backend_glfw.c` also `third_party/glfw` and OpenGL |
| `src/store/` | the storage interface (`store.h`) every caller uses; the PostgreSQL-wire backend (`pg.c`, `make PG=1` only) | `core/ crypto/ db/`, libpq (`pg.c` only) |
| `src/db/` | the SQLite backend of `store/backend.h`: schema, migrations, legacy import | `core/ crypto/ store/`, `third_party/sqlite` |
| `src/cluster/` | Raft consensus: pure core and wire format, durable log store, node driver, replicated state machine interface; the replicated store's state machine (`rsm.c`); a group node on its own thread over the v2 transport (`group.c`, framing in `cnet.c`), the replicated store backend (`replstore.c`), the admin client (`admin.c`) | `core/ crypto/`; `rsm.c` also `store/ db/`; `group.c`, `replstore.c`, `cnet.c`, `admin.c` also `store/ net/ transport/` |
| `src/http/` | HTTP/1.1 server, router, forms, cookies, JSON | `core/ net/` |
| `src/app/` | settings cache, accounts and credentials (JWT, passwords, API tokens), passwords bcrypt has found right, remembered in memory only (`pwmem.c`), how long a refused password takes that needs no bcrypt (`pwpace.c`), FSD auth callback, `--help` (`usage.c`), key files (`keys.c`), the import from older servers (`migrate.c`, `oldenv.c`: their settings' old names), cluster flags and `openfsd cluster` (`cluster_cmd.c`), the `--role` flags and their wiring (`roles.c`), weather reports for both protocols (`metar.c`: cache, limits on the source, `curl`), the winds aloft for the sweatbox (`winds.c`: one forecast at a time, kept on disk; `curl.c`: what the two have in common; requests never say who asks), X-Plane's airports for the sweatbox (`airports.c`: the licence before anything else, the download, reading), the name in the join link that follows the server (`dnsname.c`: when its program is asked and what it may answer; nothing of any DNS provider, that is in `deploy/dns/`) | `core/ crypto/ store/`, `db/legacy.h` (migrate), `fsd/server.h`, `net/loop.h` (`auth.c`: its clock), `cluster/group.h` `cluster/admin.h` `cluster/rsm.h` `net/fs.h` (`cluster_cmd.c`), `ctl/ctl.h` `v2srv/v2srv.h` `cluster/cnet.h` `transport/driver.h` `net/` (`roles.c`), `net/child.h` `net/workers.h` `fsd/server.h` (`metar.c`), `net/child.h` `net/fs.h` `net/workers.h` `sweatbox/wind.h` `sweatbox/windgrib.h` (`winds.c`), `net/` `sweatbox/aptdat.h` `sweatbox/aptpack.h` (`airports.c`), `net/child.h` `net/udp.h` `net/workers.h` (`dnsname.c`) |
| `src/handoff/` | a server that moves to another machine while people are online (`docs/handoff.md`): what the two say (`wire.c`: pure), the pages that changed (`pages.c`), the file that says whose the database is (`state.c`), the server that hands over (`giver.c`), the one that takes over (`taker.c`), and what is left of the first (`redirect.c`). Only the giver decides, once, on the disk before it says so: a change here must keep `make handoff-check` passing | `core/ crypto/ net/ store/ db/ transport/ v2/`, `v2srv/v2srv.h` |
| `src/ops/` | health monitor (readiness, load shedding), backup schedule and retention | `core/ net/ store/`, `db/backup.h` (SQLite backups) |
| `src/web/` | pages, API v1, datafeed, live stream; what an address may ask for, and the queue in front of the workers (`limits.c`) | everything above **except** `fsd/` and `v2srv/` internals (use `fsd/control.h` and `v2srv/v2srv.h` only) |
| `src/web/static/` | the stylesheet and browser script, embedded at build time and served by content hash | — |
| `install.sh` | the installer and **openfsdctl** (`docs/install.md`): one bash script that installs the server, asks the setup questions, and manages it and every other server of the network over SSH (console, settings, updates and rolling updates, backups, adding and removing servers). Functions only; `main "$@"` is the last line | bash 4+, curl, jq, ssh, systemd |
| `tools/` | build-time host tools (`embed.c`; `text.c`: `locale/` into code; `icon.c` draws the GUI client's icon, `.ico` and `.icns`), `dist.sh` (`make dist`: the Linux bundle `install.sh` installs), `next-version.sh` (the version of the next development build or release candidate), `image-tags.sh` (the container image's tags; never the two of the older release), `legacy-export.sh` for `openfsd migrate`, `ci-apt.sh` (packages on CI machines: a stalled download is tried again; use it in workflows, not `apt-get`), `ci-alpine.sh` (a command in the Alpine that the released server is built in), `motion-replay.c` (`make motion-check`: synthetic flight corpus through the motion contract), the GUI client's release packaging (`client-dist.sh`, `client-setup.nsi` for NSIS, `client-verify.sh`, `client-notes.sh`) and its signed manifests (`release-sign.c`), the adapters of a release (`adapters-build.sh`: builds, checks and lists them; `adapter-check.py`: what a package may hold), `win64-vectors.sh` (run by the Windows builds: no AVX move that needs an aligned stack, which GCC does not give there), `naturalearth.py` (packs `third_party/naturalearth/geo.bin`; run by hand), `stun-servers.py` (checks public STUN servers and writes `src/client/stun_servers.c`; run by hand before a release, with `--recheck`), `terrain.py` (packs the terrain file of the voice system, see `third_party/gmted2010/`; run by hand) and `terrain-pack.sh` (the files of the release that holds only terrain, and the commands to publish them; its SHA-256 are in `terrain_pin` of `install.sh`), `airports.py` (packs X-Plane's airports, checks a pack and writes the `apt.dat` out of it again; `--fixture tests/fixtures/sweatbox --check` must pass) and `airports-pack.sh` (the files of the release that holds only them, and the commands to publish them; their SHA-256 are in `PINS` of `src/app/airports.c`) | libc only; `motion-replay.c` also `core/` and `v2/`; `release-sign.c` also `core/slice` and `crypto/`; `naturalearth.py`, `stun-servers.py`, `terrain.py`, `airports.py` and `adapter-check.py` python3 |
| `tools/macos/` | the macOS client without a Mac (`make client-macos`, on Linux; what releases have): our own declarations of the parts of Apple's frameworks in use (`include/`), which library has each symbol (`stubs.txt`, `stubs.py`), the pinned compiler and signing tool (`tools.sh`), the compiler as the builds call it (`cc.sh`), the build (`build.sh`), a look at the result (`macho.py`) and the disk image (`dmg.py`). `check.sh` (`make macos-check`, on a Mac) compares the declarations with Apple's SDK: never copy from the SDK. New use of macOS in the client needs its declaration here | python3 |
| `tools/wireshark/` | `openfsd.lua`, a Wireshark dissector for v2 that decrypts with an `OPENFSD_KEYLOG` key log; its message catalog is generated from `tests/fixtures/v2/gen.py` by `gen_catalog.py` (run it after a catalog change; `--check` must pass) | Lua (Wireshark 4.6+), python3 |
| `third_party/sqlite/` | vendored SQLite amalgamation (see its README) | — |
| `third_party/monocypher/` | vendored Monocypher 4.0.3 + its Ed25519 option (see its README); own flags, no `-Werror` | — |
| `third_party/glfw/`, `third_party/nuklear/` | vendored GLFW 3.4 and Nuklear 4.13.4 for the GUI client only (see their READMEs); own flags, no `-Werror` | — |
| `third_party/minhook/` | vendored MinHook 1.3.4 for `adapters/native/` only (see its README); own flags, no `-Werror` | — |
| `third_party/opus/` | vendored libopus 1.6.1 for the adapter library, the GUI client and the tests, **never the server**, which forwards voice as it comes (see its README): plain C, no neural parts; own flags, no `-Werror` | — |
| `third_party/miniaudio/` | vendored miniaudio 0.11.26, sound devices only, for the same three (see its README). Include it as `audio/ma.h`, never directly: every file has to see the same settings; own flags, no `-Werror` | — |
| `third_party/fonts/` | Inter 4.1 and JetBrains Mono 2.304 (SIL OFL 1.1) for the GUI client, embedded at build time (see its README) | — |
| `third_party/naturalearth/` | Natural Earth 5.1.2 coastlines and land borders for the GUI client's map, packed by `tools/naturalearth.py` (see its README); public domain | — |
| `third_party/xplane-airports/` | the licence of X-Plane's airport data (GPL 2.0), built into the server, which shows it before the data is downloaded; where the data is from (see its README). The data itself is never in this repository, nor in a bundle, an image or a test: tests have invented airports | — |
| `docs/examples/sweatbox/` | the airport and scenario of the sweatbox's manual. The airport is X-Plane's, under the GPL (see its README): it stays a file of the documentation, never built into a program or put in a bundle | — |
| `tests/unit/` | unit tests (`suites.h` registers suites; `nav_world.h` is an invented world of navigation data; `sim.c` is the simulated network for the transport, `natsim.c` its NATs and STUN servers) | anything |
| `tests/sim/` | deterministic Raft cluster simulation and linearizability checker (`make sim`) | anything |
| `tests/gui/` | `gui-demo`: a loopback v2 server with simulated traffic for the GUI client (`make gui-demo`); the launcher, and how a release's adapters are built and installed, with fake ones (`make clients-check`, `make adapters-check`), the sweatbox window without a display (`make sbx-check`, with memory checks `make sbx-asan`: `bench.h`, with `desk.c` for the server; `sbxui_world.c`: sessions of one and of five airports, and how many clicks and keys each task takes, none more than its limit; `sbxui_manual.c` does the manual's lesson and makes its pictures (`make manual-pictures` takes all of them again: look at each one beside its text), `sbxui_draw.c` clicks and draws taxi routes; `sbxui_fms.c` imports navigation data and flies by it, checks that no name on the map covers a route or another name, and makes the manual's pictures of an invented airport; the other `sbxui_*.c` for the editors, of which `sbxui_any.c` does anything at all, by a seed: `SBXUI_ONLY=any SBXUI_SEED=N`) and against a real server (`live.sh`, in `make clients-check`), the change to the vendored GLFW (`make pixelformat-check`), and by hand `launcher.sh` (screenshots) and `windows.ps1` (the whole way in on a Windows desktop; `windows-pack.sh` makes what it needs) | anything |
| `tests/adapter/` | `adapter-probe` (`make adapter-probe`): another pilot or controller on the adapter library, commands on stdin, events as JSON on stdout; `fake_sweatbox.h`, the sweatbox of the stand-in libraries; `sweatbox-pack.sh` and `sweatbox.ps1`, the adapters' sweatbox windows, native and .NET, used on a Windows desktop | `adapter/adapter.h`, `core/`, `net/loop.h` (its clock), `audio/audio.h`, `voice/codec.h` |
| `tests/fuzz/`, `tests/bench/` | the mutation fuzzer (`make fuzz`) and benchmarks | anything |
| `tests/store/` | storage drills: failover write loop, migration round trip | anything |
| `tests/cluster/` | cluster drills with real processes (`drill.sh`) and their driver (`make build/cluster-driver`) | anything |
| `tests/roles/` | role drills with real processes, netem and partitions (`drill.sh`) and their client probe (`make roles-probe`) | anything |
| `tests/fixtures/` | golden inputs: an invented piece of navigation data in both formats (`sweatbox/nav/gen.py`; never anything from real data), invented forecasts of the wind (`sweatbox/wind/gen.py`, an independent encoder of GRIB2; `--check` must pass), FSD packets, v2 messages/state/motion/transport (with their independent encoders `gen.py`), crypto test vectors, JWTs, legacy databases | — |
| `tests/locale/` | `check.py` (`make text-check`), `allowed.txt` (strings in the code that only look like texts, each with the reason), `texts.py` (the texts for tests that look for what a program says) | python3 |
| `tests/web/` | `live_check.js` (`make web-check`): runs `src/web/static/live.js` without a browser; people come, move, change and go, the stream breaks and comes back | node |
| `tests/handoff/` | `drill.py` (`make handoff-check`): real servers, one takes the place of the other under constant writes, and either is killed at random moments | python3 |
| `tests/quiet/` | `drill.py` (`make quiet-check`): a real server that restarts, moves or stops, with programs on the adapter library that must notice nothing | python3 |
| `tests/contract/`, `tests/crash/`, `tests/idle/` | `make contract` (`openapi_check.py`: a running binary against `docs/api/openapi.yaml`; `options_check.py`: every option takes its value), `make crash-test` (`crash_restart.py`) and `make idle-check` (`idle_check.py`, and `silent.c`: somebody who connects and never logs in) | python3; `silent.c`: what `tests/unit/` may |
| `tests/ops/` | `check-metrics.sh` (every metric the alert rules and dashboard use is served by a running binary) and `promtool test rules` cases for the alerts | — |
| `deploy/` | systemd unit, launchd plist, Prometheus alert rules, Grafana dashboard, `release.conf` (the version in progress and `min_upgrade_from`, for the release workflow); `dns/route53`, the program of `--dns route53` (bash, `docs/aws.md`): the only place that knows AWS, and what is secret goes to curl through a pipe, never on a command line | — |
| `tests/dns/` | `check.py` (`make dns-check`): `deploy/dns/route53` against `fake_aws.py`, a stand-in for the metadata service and Route 53 that checks each signature, then real servers whose name follows them. Nothing here ever talks to AWS | python3, bash, curl, jq |
| `tests/ctl/` | `check.sh` (`make ctl-check`): lints `install.sh`, tests its helpers, and checks every setting, API path and field, log line, CLI command and bundle file it relies on against this tree; `tty.py`: the terminal is as it was, however openfsdctl is left | bash, python3 |
| `tests/upgrade/` | upgrade drills with real older servers, there and back: `convert.sh` (the server on an old database), `compose.sh` (Docker Compose), `installer.sh` (install.sh, on a machine that can be thrown away: it takes the ports and `/etc/openfsd`), with `probe.py` (what users see before and after) and `screens.py` (a person at a terminal) | bash, python3, docker, the older release's programs |
| `adapters/native/` | the generic part of adapters for native Windows clients, x86 and x64 (`make adapters-native`): the launcher (`launch.c`, `find.c`, `inject.c`), and in the client's process the target resolver (`scan.c`: pure), hooks (`hook.c` on MinHook), gates that stay closed once the adapter is off (`gate.c`), fault guard, the library's threads included (`guard.c`), session, home thread and status (`host.c`), and the sweatbox's window for controller clients, on a thread of its own (`sweatbox.c`: when it is offered and its life; `sweatbox_win.c`, `sweatbox_file.c`; `sweatbox_view.c`: pure, layout and lists); `wire.c` (pure): command line, settings pipe, status.json; the voice window for clients without radios of their own (`voicewin.c`, `voice.c`; pure: `voicecore.c`, `voicelist.c`, `voiceview.c`, `voicewav.c`). `client.h` is the interface a client's own part implements; `build.sh` makes an adapter from the two. Windows-only outside the pure files, GNU C where marked; `tests/` has a sample client and the runner for Windows | `core/`, `crypto/crypto.h`, `adapter/adapter.h`; `voice/codec.h` from `voice.c` only (recordings); `third_party/minhook` from `hook.c` only |
| `adapters/managed/` | the generic part of adapters for .NET Framework clients, x86 and x64 (`adapters/managed/ci.sh`): the binding of `adapter.h` (`OaTypes.cs`; `abi/layout.py` checks it against the header), the launcher, the bootstrap in the client's AppDomain, gates and passes (`Gates.cs`), account windows, status, IL and reflection helpers, and the sweatbox's window for controller clients, the same as the native one (`Sweatbox.cs`: when it is offered and its life; `SweatboxWindow.cs`, `SweatboxControls.cs`; `SweatboxView.cs`: pure). `build.sh` makes an adapter from it and a client's own glue; `tests/` has a sample client, its glue and `run-windows.ps1`. C# for .NET Framework 4.7.2, not C99 | `adapter/adapter.h` through P/Invoke; Harmony (NuGet, pinned, locked) under a name of our own (`harmony/`) |
| `adapters/coreclr/` | the generic part of adapters for .NET clients on macOS, arm64 and x86_64: the launcher (`launch.c`), the library that the client's .NET runtime loads (`prof.c`: replaces the methods of a list, with no way back to the client's own code), the method bodies and signatures it writes (`il.c`: pure), App Nap (`nap.c`), and the glue's base (`src/Host.cs`; it uses `adapters/managed/src/Openfsd.Adapters/` for the rest). `build.sh` makes an adapter from it and a client's own part, on a Mac or on Linux; `tools/` reads a client's program without running it (`bundle.py`, `members/`); `tests/run.sh` (on a Mac) has a sample client. A client may have only a part of .NET in it: what the glue uses is compared (`uses.txt`, `tests/fits.sh` of the client) | `adapter/adapter.h`, `core/`, `crypto/`, `adapters/native/wire.h`; `adapters/managed/src/` |
| `adapters/clients/ID/` | what is specific to one client: `package.sh`, `supports`, `builds`; the glue (`native/`, or `glue/` with `standin/`: declarations to compile against, no code of the client's); `tools/` for its tables, `tests/`. `macos/` has the same for its adapter for macOS. `ci.sh` runs the tests that need no client (`make adapters-check` tests the packaging) | what `adapters/native/`, `adapters/managed/` and `adapters/coreclr/` offer |

## C rules

- C99, `-std=c99 -Wpedantic`. No VLAs, no GNU extensions outside `#if` guards, no C11 headers.
- Platform code (Win32 vs POSIX) only in `src/core/thread.c` (threads, plus `file_sync`/`file_replace` for
  durable files), `src/crypto/encode.c` (CSPRNG), `src/app/keys.c` (owner-only key files), `src/net/`
  (`child.c` is the only place in the server that starts a process),
  `src/audio/vthread.c` (the voice thread's wait and priority), `src/audio/ptt_win.c` (keys and joysticks) and
  `src/audio/stop_win.c` (stops the sound streams after a fault in the library),
  `src/gui/backend_glfw.c` (the GUI client's window and OpenGL) and `src/gui/platform.c` and `updater.c`
  (the GUI client's child processes, files and how it replaces itself). Everything else is portable.
- Vector code (AVX2, NEON) only behind the macros of `src/core/cpu.h`, and always with a portable version that gives
  the same result. (`src/fsd/registry.c` is older and has checks of its own.)
- Crypto goes through `src/crypto/aead.h` and `noise.h`; never include Monocypher elsewhere. Compare secrets with
  `crypto_ct_equal`, wipe them with `crypto_wipe_mem`, and never branch on or index by secret bytes.
- `src/cluster/raft.c` is pure and deterministic: no I/O, clock reads, threads or global state. Time and
  randomness come from the caller. Changes to it must keep `make sim` passing (a long sweep for anything
  touching elections, leases, membership or snapshots).
- Every buffer that holds network input has a size limit. Use `buf` (sticky `err`) and `slice`; never
  `strcpy`/`sprintf`/`strcat`/`gets`. `snprintf` only for logs.
- Parse numbers with `slice_to_*`, not `atoi`/`strtod` (locale and error handling).
- No `abort()`/`assert()` on input-dependent paths; return an error. `assert` is fine for internal invariants.
- One event-loop thread owns all session and registry state and the event loop. Worker threads touch
  only their job struct and hand results back through the loop's wakeup queue. No locks around the
  registry.
- A server starts with that thread alone. Others come one at a time, when those that run are overloaded, up to a
  limit, and leave when they are not needed (docs/operations.md, "Threads"). Nothing starts a thread at the start
  "to have it", and none wakes up by itself when it has nothing to do: the loop tells it to go. The loop's thread
  alone decides: every pass `workers_tick` and `fj_tick` (through `v2srv_threads_tick`, `fsd_server_threads_tick`,
  `metar_threads_tick`), with the time as an argument; `*_rest` when nobody is connected. A pool with a deadline says
  so through `*_wait_ms`. A job that keeps a CPU busy instead of waiting sets `no_grow` (`net/workers.h`).
- The one exception is fork-join (`src/net/fjpool.c`): the loop thread hands threads disjoint work,
  does its own share, and waits for all of them before it touches any session again. Nothing else runs
  while they are out. Threads join it and leave it between runs only, so inside a run the worker indices
  0..`fj_helpers` hold, and memory that is kept for an index is freed when its thread has left. The number can be
  another in the next run, and 0: a result must never depend on it. What is decided once (sockets, budgets, the length
  of queues) goes by the limit, `fj_max`. It is used for exactly these:
  - Socket writes (`src/net/sendpool.c`): inside a flush, write threads get disjoint `send_item`s
    (socket, pointer, length), read only the queued bytes and write only the item's result; the loop
    thread books the results, then closes or re-arms sessions (a close broadcasts, which grows other
    queues). Each session is in a batch at most once, so its bytes keep their order.
  - v2 snapshot builders (`src/world/`, `src/v2srv/`): they read the world store and write only their
    own buffers and results (their observers' visible tables and snapshot state, per-entity result
    slots, thread-local packet buffers, per-connection packet builds with `tp_conn_packet_begin_mt`);
    the loop thread still owns all mutable state, applies the results after the join and settles the
    connections.
  - v2 socket reads and writes (`tp_driver_shard_rx` in `src/transport/driver.c`): the server's port
    is a group of `SO_REUSEPORT` sockets, one task per socket. Reading, a task runs `recvmmsg` on its
    socket, one that the loop reported as ready, into that socket's own buffers and writes only its counts; after the join the loop thread
    hands every datagram to the endpoint itself (one client's datagrams arrive on one socket, so they
    keep their order). Writing, the loop thread first builds and encrypts the datagrams and gives each
    address to one socket; a task runs `sendmmsg` on its share and writes only how many went. The
    tasks never see the endpoint, its connections or sessions.
  - Voice to many listeners (`src/v2srv/voice.c` on `tp_voice_tx` in `src/transport/driver.h`): a round's
    frames, split by listener, not by frame, so every connection is in exactly one task and gets its
    packets in order. A task reads the frames, the lists of who hears them and its listeners' sessions,
    which nobody changes meanwhile. It touches its connections only through `tp_voice_tx_fan`, which reads
    keys, addresses and received ranges and writes the next packet number, budget, owed ACK, path
    allowance, notes on voice packets under way and counters; never the endpoint, and it raises no event.
    Packets go into the task's own `tp_voice_tx`, and the socket is only read (`udp_send_many`). Each task
    has another of the driver's sockets as far as there are enough. Outside Linux there is one, whose lock
    threads would wait for: there, and with an AF_XDP path, all of it stays on the loop thread.
    After the join the loop thread calls `tp_voice_tx_done` for each before anything else is done with
    the endpoint.
  Never give these threads anything else.
- The two sides of a handoff (`src/handoff/`) have a thread each, only while one is going on. The old server's
  (`giver.c`) copies and reads database files and queues messages under its mutex; the loop thread sends them, and
  only it touches the server and the transport. The new server's (`taker.c`) has an event loop, endpoint and socket of
  its own; the main thread asks it through a mutex. Between the two a store can be frozen (`store_freeze`): every
  write waits then, which is why nothing on an event loop may write to the store.
- A cluster group (`src/cluster/group.c`) runs on a thread of its own with its own loop, Raft node,
  transport endpoint and state machine; nothing else touches them. Other threads call `group.h`, which
  queues a request under the group's mutex and waits on a condition variable, so its blocking calls
  (writes, linearizable reads, sector claims) belong on worker threads, never on an event loop. Status,
  metrics and the token keys are copies published under that mutex.
- The v2 transport is loop-thread state like sessions: an endpoint and its connections belong to the thread
  that owns the loop, take time as an argument, and never touch sockets; `transport/driver.c` moves the
  datagrams. A server's handshake key work (`tp_hs_job`: copies of the static key and the INITIAL's bytes,
  room for the result; the worker touches nothing else) may run on a worker pool; the result comes back through the
  wakeup queue and the loop thread commits it (`tp_endpoint_handshake_done`).
- A slow client must never block the loop: sends append to a bounded per-client output buffer, and
  overflow disconnects that client.
- With nobody connected an all-in-one server sleeps until a socket has something or something is due: no wakeups, no
  processor time (`make idle-check`; `docs/operations.md`, "With nobody on the server"). So nothing polls. Whoever needs
  the loop at a time answers "in how many ms at the latest" in the one list there is, `wait_ms` in `src/main.c`, and
  what only expires is removed when somebody comes. A signal handler or a thread that sets a flag for the loop calls
  `loop_wake` (`src/net/loop.h`).
- Log with `log_*`; no `printf` outside `main.c` and tests.

## What people read

- Every text for people comes from `locale/en.toml`, by its key ([locale/README.md](locale/README.md)): screens, pages, messages
  from the server, errors, `--help`, log lines. None is written in the code. `make text-check` finds them.
- Write it as [locale/STYLE.md](locale/STYLE.md) says: everyday words, short sentences, what is the case and then what to do. One
  thing has one word everywhere: they are in its table.
- A text is a whole sentence, label or line, never a part that code joins to others. A comment above it tells a translator what they
  cannot see.
- The server answers in the language of whoever reads: `TL(lang, key)` with the session's or the request's language, never `T(key)`.
  Log lines (sections named `log`), API errors, `/readyz`, metrics and everything on plaintext FSD stay in English.
- Code never compares a text or looks for a word in it, and neither do tests: they take it from the same key.
- Which language somebody gets, and where they choose it: `docs/languages.md`.

## Storage

- Everything persistent goes through `store/store.h`; `app/` and `web/` never run SQL.
  docs/storage.md has the rules; in short: a write never reads the clock or the CSPRNG
  in SQL (the caller passes values in), IDs come from `AUTOINCREMENT`/`id_counters`
  (no sequences), and a new table is added to both backends' migrations and to
  `store_tables[]`.
- The default build must not need libpq: PostgreSQL code stays in `src/store/pg.c` or
  behind `#ifdef OPENFSD_PG`.

## Wire-format changes

- Golden fixture under `tests/fixtures/packets/` plus a unit test in `tests/unit/test_proto*.c`.
- v2 application messages: fixtures in `tests/fixtures/v2/messages/` come from `tests/fixtures/v2/gen.py`
  (an independent encoder), which also writes the catalog in `docs/protocol-v2.md`; run it after a
  catalog change, and `gen.py --check` must pass. Unit tests in `tests/unit/test_v2_*.c`.
- v2 motion (`docs/protocol-v2-motion.md`): STATE/DEMAND golden bodies in `tests/fixtures/v2/state/bodies.tsv`
  come from `tests/fixtures/v2/state/gen.py` (an independent encoder; `--check` must pass). The model and filter
  conformance vectors in `tests/fixtures/v2/motion/` are written by `make motion-vectors`; regenerate them only
  for a deliberate change to the model or filter, and keep `make motion-check` passing.
- Update the matching page under `docs/` with field table, server behavior, and evidence (record the
  evidence in the local `docs/research/evidence.md`). Examples in docs must be copied from fixtures.
- v2 transport changes: fixture in `tests/fixtures/v2/transport.tsv` (from an encoder independent of the C
  code), a test in `tests/unit/test_v2.c` or `test_transport.c`, and `docs/protocol-v2-transport.md`.
- Never reorder or silently change bytes the server forwards; the server relays lines verbatim
  unless the docs say it rewrites them.

## Server changes and openfsdctl

`install.sh` (openfsdctl) drives the server from outside: its settings (`OPENFSD_*`), CLI
commands (`openfsd cluster`, `migrate`, `backup`), HTTP API paths and fields, `/readyz` and
`cluster status` fields, startup log lines and the systemd unit. A change to any of them is a
change to `install.sh` too, in the same commit, and `make ctl-check` must pass. A new server
setting goes into its catalog (`catalog()`, with a type and help, or group `-` when the Network
screens own it). Bump `CTL_PROTO` when a node command or its output changes incompatibly.

CI builds and tests every push to `dev`, `beta` and `main` and every pull request. There are three
branches, one for each update channel (`docs/install.md`, "Releases"):

- `dev`: all work goes here. Every green push publishes a development build of the version in progress
  (`v2.1.0-dev.N`, or `v2.1.0-rc.1.dev.N` after a candidate).
  **Every new feature must be based on `dev`**: start its branch or worktree from the latest `origin/dev`, never
  from `beta` or `main`, and open its pull request against `dev`. Name the base, because a clone's default is
  another branch: `git fetch origin && git switch --no-track -c feat/NAME origin/dev`.
- `beta`: every green push publishes the next release candidate (`v2.1.0-rc.N`). It is only ever moved
  up to a commit of `dev`: `git push origin origin/dev:beta`.
- `main`: stable releases only. It is moved up to `beta` for a release, which is a tag on it (`v2.1.0`).
  It stays at the last version before v2 until v2.0.0 is released. Until then `beta` is the default branch
  on GitHub, so open pull requests against `dev` by hand; with that release, `main` becomes the default again.

Move `beta` or `main` up, or tag a release, only when the owner asks for it. The version in progress is
`version` in `deploy/release.conf`. When it is released and no candidate of a newer version is out, ask
the engineer for the next version number before pushing, never choose one: the pre-push hook
(`make hooks`) stops such a push, and CI publishes nothing without it. No Mac tests a push (GitHub often has none to give): before a
release, `make test` and `make macos-check` on a Mac.
Keep a rolling update working (servers of the previous
release run beside the new one; clients never have to update with the servers). A change that
cannot sets `min_upgrade_from` in `deploy/release.conf` and says how to update in the release notes.

Mixed releases (`docs/upgrades.md`): a new replicated op or SQLite migration raises
`OPENFSD_COMPAT` (`src/core/compat.h`): give the op its level in `rsm_op_level`, append the
schema to `level_schema[]` in `src/db/db.c`, and keep the code working on every level's schema
from `OPENFSD_COMPAT_MIN` up. PostgreSQL migrations only add. Messages between servers append
fields; never bump a strict format byte (`RSM_VERSION`, `SNAP_VERSION`, `HELLO_VERSION`,
`RAFT_WIRE_VERSION`, `CTL_VERSION`).

The GUI client updates itself from releases (`docs/client.md`): never change the release key in
`src/gui/update_key.h` (clients built with the old one would stop updating), and keep the asset
names `tools/client-dist.sh` gives (`openfsd-client-PLATFORM.manifest` and the file it names).
The adapters are files of every release, and a client takes those of its own release (`docs/client.md`,
"The adapters of a release"): never a release or tag of their own. A client's row in `docs/adapters.md` and
`README.md` says "not yet" until its adapter is verified.

## Plaintext FSD is officially unsupported

Clients that connect over plaintext FSD (TCP 6809, `--fsd-legacy`) are officially unsupported
([docs/v2-server.md](docs/v2-server.md#plaintext-fsd-officially-unsupported)). Say so wherever docs, help texts, log lines or setup screens mention
the port, and link there. Never recommend it or offer it as a way to connect. The port stays off the network on
a new server.

## HTTP API changes

- `docs/api/openapi.yaml` is the contract. Change it in the same commit as the handler, and keep
  `make contract` (validates a running binary's responses against it) passing.
- Endpoints that existed in v1.0 keep their request/response shapes.

## Research inputs

Client binaries (vPilot, vatSys, EuroScope, VRC) live in the gitignored `.research/clients/`. xPilot and
swift are open source, so read their source rather than a binary. Never commit binaries, decompiled output,
or `.research/`. Describe what decompiled code does in our own words; don't paste it. Notes on a client's
internals (its classes, hook points, private endpoints, data formats) go only in the gitignored
`docs/research/`, never in tracked docs or commit messages: those say what openfsd does and how to use it.
Adapter code that is specific to a client (hook targets, the glue that calls into it) is in
`adapters/clients/ID/`: code of our own, with the names and patterns it needs, and never a client's files,
assemblies made from them or decompiled code. Survey notes and what was extracted from a client stay out.

Never run client binaries or installers, with one exception the owner approved (2026-12-12 for vPilot,
2026-12-23 for the rest): vPilot, vatSys, EuroScope, VRC, swift and xPilot, and the adapters for them, may
run inside the dedicated Windows test VM on the test host, connected only to openfsd test servers, with
outbound firewall rules that keep them off VATSIM. One more (2026-12-28): xPilot 4.0.0-beta.9 may run on the owner's Mac,
only through `adapters/clients/xpilot/macos/tests/real.py`, whose sandbox lets it reach nothing but that computer and
neither read nor change the owner's own xPilot settings. Nothing else runs any client binary, anywhere. Never
change a client's files on disk, take secrets out of a client, or get around a licence check.

## Commits

Conventional prefixes (`feat(proto):`, `fix(fsd):`, `docs:`, `build:`, `test:`). One logical change per commit.
