# openfsd client

`openfsd-client` is a desktop program for watching a [v2](protocol-v2.md) network. You log in as an
observer and see a live traffic map. You can also chat by private message and on frequencies, read
flight plans, find anyone on the network by callsign, and see your connection's state, including
peer to peer. It needs no simulator. It is one native window, written in C like the server. It uses
[Nuklear](https://github.com/Immediate-Mode-UI/Nuklear) for the interface and
[GLFW](https://www.glfw.org/) with OpenGL to draw it, and both are vendored under `third_party/`.

```text
openfsd-client ──UDP, Noise──▶ openfsd v2 server
```

The client connects only to the server named in the join link you give it, and it pins that
server's key. The password is used for the first login only, to register this computer's device
key. Later logins sign with the key, and the password is never written anywhere.

## Installing

Download the client from the [latest release](https://github.com/renorris/openfsd/releases/latest).
None of them needs an administrator, and each updates itself afterwards (see *Updates*).

| System | Download | Then |
|---|---|---|
| Windows 10 or 11 (64-bit) | `openfsd-client-setup-windows-x86_64.exe` | Run it. It installs for you alone, in `%LOCALAPPDATA%\Programs\openfsd-client`, with a Start menu entry and an entry in *Apps & features* to remove it. Tick *vPilot adapter* to fly vPilot on the network too (ticked already where vPilot is installed); see *Programs and adapters*. Windows may warn about an unknown publisher: choose *More info*, then *Run anyway* |
| macOS 11 or later (Apple silicon or Intel) | `openfsd-client-macos.dmg` | Open it and drag *openfsd client* to *Applications*. The first time, right-click it and choose *Open*: the app is not notarized by Apple |
| Linux (x86_64 or aarch64, X11 or XWayland) | `openfsd-client-linux-ARCH.tar.gz` | Unpack it and run `sh install.sh` inside: the client goes in `~/.local/lib/openfsd-client`, the command `openfsd-client` in `~/.local/bin`, and an entry in your applications menu. `sh install.sh --remove` takes it away |

Every release also has the bare program (`openfsd-client-windows-x86_64.exe`,
`openfsd-client-linux-ARCH`), which runs from anywhere. Uninstalling keeps your settings and
device key (see *Settings and keys*).

## Building

The client has its own build target. The default `make` and the server binary do not change: they
need no graphics library.

| Command | Builds | Needs |
|---|---|---|
| `make client` | `./openfsd-client` (macOS, Linux and the BSDs) | macOS: Xcode command line tools. Linux: the X11 and OpenGL headers (Debian: `libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev libgl-dev`) |
| `make client-windows` | `openfsd-client.exe`, cross-built with mingw-w64 like `make windows` | `x86_64-w64-mingw32-gcc` |
| `make gui-demo` | `build/gui-demo`, a demo network on loopback | nothing more |

GLFW and Nuklear are compiled with their own flags, without the project's warnings, the way SQLite
and Monocypher are. Project code is built with `-Werror`. GLFW's Wayland backend is not vendored.
On Linux the client runs under X11, or under XWayland on a Wayland desktop. OpenGL 2.1 is enough:
the client draws with the fixed-function pipeline, so Mesa's software renderer (llvmpipe) works too.

## Running

```sh
./openfsd-client                                               # the launcher
./openfsd-client --link 'openfsd://fsd.example.net:6810#k1Qm...' --cid 123456 --label OBS1
```

### The launcher

The client opens on its **launcher**: one place for every network you use, your account on each,
and what you start on it. On the left are your saved networks and *+ Add a network*; on the right,
the selected one:

| Field | |
|---|---|
| Name | what the launcher calls the network (the join link's host to start with) |
| Join link | `openfsd://host:port#key`, as the network publishes it. The key in it is the server's static key; the connection fails if the server cannot prove it holds it |
| CID | your account |
| Your name | your real name, shown to others |
| Password | needed once per program, computer and account, unless the launcher remembers it (below). The client logs in with it and registers its device key (`DEVICE_KEY_REGISTER`); the launcher says when that key is registered and the map needs no password |
| Remember it in ... | keep the password in the operating system's key store: the Windows Credential Manager, the macOS Keychain, or the Secret Service on Linux (GNOME Keyring, KWallet). It is saved once a login with it works, used for every later start on this network, and dropped when you untick this, press *Forget* or remove the network. Never in a file of the client's. Without a key store (a Linux desktop with no keyring running) the box is not offered |
| Peer to peer | `off`, `group` (with a group code) or `nearby`, as in [peer to peer](p2p.md) |

What it starts:

- **Open the map**, as the callsign beside it (letters, digits, `_` and `-`, uppercased): this
  window, connected as an observer (*The window* below).
- **Fly with vPilot** (Windows, with the vPilot adapter installed; *Install vPilot adapter* when it
  is not): starts vPilot at once, with the adapter loaded and no window of the adapter's own. vPilot
  goes online on this network as this account, whatever CID and password vPilot's own settings
  have; vPilot still chooses the callsign and aircraft in its Connect dialog. The password reaches
  the adapter on its standard input, never on a command line. A line beside the button follows it:
  starting, *press Connect in vPilot*, logging in, online as its callsign, reconnecting, or what
  went wrong. The Start menu's *vPilot (openfsd)* (`openfsd-client --launch vpilot`) starts it on
  the network the launcher shows, with no window; with no network saved yet it opens the launcher.
  vPilot's adapter keeps its state (its own device key, resume state, settings copy and
  `status.json`) in the `vpilot` folder of the settings directory.

`--link` on the command line selects the saved network with that link, or starts a new one.

**Windows adapters on macOS and Linux (for testing).** With `OPENFSD_CLIENT_WINE` set to a command
that runs a Windows program (Wine, or a script around a CrossOver bottle), the client counts the
Windows adapters as this computer's and starts them as `COMMAND PROGRAM ARGUMENTS`; *Fly with
vPilot* then works as on Windows. `OPENFSD_CLIENT_ADAPTERS=DIR` says where installed adapters are,
in place of the `adapters` folder beside the client (inside a macOS app bundle nothing may be added).
A release for macOS or Linux carries no Windows adapter, so that folder is filled by hand.

Options (`openfsd-client --help`):

| Option | Meaning |
|---|---|
| `--link URL`, `--cid N`, `--label CALLSIGN`, `--name TEXT` | fill in the form (they override the saved settings) |
| `--password-env VAR` | take the password from environment variable `VAR`, never from the command line |
| `--connect` | connect at start |
| `--p2p off\|group\|nearby`, `--group CODE` | peer-to-peer choice |
| `--center LAT,LON`, `--range NM` | where the map looks, and its range from the centre to the nearer edge |
| `--select CALLSIGN` | select that aircraft once it is in view (and ask for its flight plan) |
| `--tune FREQ` | open a frequency channel, e.g. `122.800` |
| `--config DIR` | settings directory (default `~/.openfsd-client`, `%APPDATA%\openfsd-client` on Windows) |
| `--size WxH`, `--scale F` | window size in screen units (default `1280x800`); interface scale (default: the screen's, 2 on a Retina display) |
| `--screenshot FILE --exit-after S` | after `S` seconds, write a PNG of the window to `FILE` and exit |
| `--exit-after S` | exit after `S` seconds |
| `--quiet` | no log on stderr (the log pane still shows it) |
| `--version` | print the version and exit |

### Settings and keys

The settings directory holds two files, both owner-only:

- `device.key`: this computer's Ed25519 device key. The format is the one `openfsd link` uses, and
  it is created on first start.
- `client.conf`: one setting per line, written when you connect, start a program and when the window
  closes. It holds the launcher's networks (`net N KEY VALUE`: `title`, `link`, `cid`, `name`,
  `label`, `p2p`, `p2p-group`, `remember on|off`, and `saved on` while the key store has its
  password; `net-selected N`), the map's centre and range, and the networks and accounts this device
  key is registered for, as `device <network key in hex> <cid>`. The selected network is also
  written as the single lines `link`, `cid`, `label`, `name`, `p2p` and `p2p-group` that clients
  before the launcher used; a file with only those (from such a client) becomes network 1. There is
  no line for a password. A file the client cannot read (another user's, or readable by others) is
  left as it is and nothing is saved over it.

A remembered password is in the key store under the account `<network key in hex>:<cid>`: service
`openfsd-client` in the Keychain and the Secret Service (schema `org.openfsd.Client`), target
`openfsd-client:<account>` in the Credential Manager.

If the server stops accepting the key (for example, you removed the device on the web), the next
login without a password stops with *this device is not registered for the account: enter the
password once*. That `device` line is then dropped.

### Updates

A released client checks GitHub for a newer release 20 s after it starts and then every 6 hours.
It downloads one in the background and says so at the top of the map:

> openfsd client v2.1.0 is ready  [Restart now] [When I quit] [Skip it]

- **Restart now** closes the client, puts the new version in place and starts it again. You log in
  again with the device key, without a password.
- **When I quit** hides the banner. The new version goes in place when you close the client, and
  starts next time. Closing the window without choosing does the same.
- **Skip it** keeps this version and does not offer that release again. A newer one is still
  offered.

A download the network breaks off is tried again an hour later, without a word. If an update
cannot be installed (a download that does not match, a folder the client cannot write to), the
banner says why and offers the download page; the running client is never touched. Nothing is
installed that is not exactly what the release signed:

1. Each release has, for each system, a manifest naming the download, its SHA-256 and its size
   (`openfsd-client-PLATFORM.manifest`). It is signed with the release key, an Ed25519 key whose
   public half is compiled into the client (`src/gui/update_key.h`). The client refuses a manifest
   whose signature does not check out, or that names a different version.
2. The download must have the manifest's size and SHA-256, or it is thrown away.
3. Then the new version takes the place of the old by renaming, so a crash at any moment leaves one
   or the other. On Windows the running program is moved aside to `openfsd-client.exe.old` (a
   running program cannot be replaced, but it can be renamed); on macOS the whole app is swapped,
   unpacked beside it first. Leftovers are removed at the next start.

The client uses `curl` to download: it is part of Windows 10 (1803 and later), macOS and nearly
every Linux. It can update only where it can write: the installers put it where it can. A client
in a folder it cannot write to (`/usr/local/bin`, say) says so and points to the download page.

Which releases it takes follows the client's own: a release takes releases (the stable channel),
a release candidate takes release candidates and releases (beta), and a development build of
`dev` takes development builds too (dev). Builds made with `make client` have no release version
and never update. Settings in `client.conf`:

| Line | Means |
|---|---|
| `updates off` | do not look for updates (default `on`) |
| `update-channel stable\|beta\|dev` | which releases to take (default: as above) |
| `update-skip VERSION` | the release *Skip it* was chosen for |

The release key's secret half is the release workflow's `OPENFSD_RELEASE_SIGNING_KEY` secret.
`tools/release-sign.c` makes keys, writes manifests and signs them (`make build/release-sign`), and
`tools/client-dist.sh` packages a client for a release. To try updates against a local release
server, a test sets `OPENFSD_CLIENT_UPDATE_URL` (a base URL serving `/releases` like GitHub's API
and `/download/TAG/FILE`) and `OPENFSD_CLIENT_UPDATE_KEY` (a base64 public key); the client then
also checks in `--exit-after` runs.

### Programs and adapters

*Programs* in the status bar (or `openfsd-client --programs`; on Windows the Start menu's
*openfsd client - Programs and updates*) opens a window with this client's version, the last update
check and *Check for updates*, and the **client adapters** for this computer: programs that let a
pilot client use the network directly ([adapters.md](adapters.md)). Today that is the vPilot adapter,
on Windows.

| Button | Does |
|---|---|
| **Install** | downloads the adapter of this client's own release, checks it against the release's signed manifest, and unpacks it beside the client |
| **Start** | starts it (`openfsd-client --launch vpilot` does the same, from the Start menu's *vPilot (openfsd)*) |
| **Update** | shown when the adapter is of another release than the client: installs this client's |
| **Remove** | removes it |

Adapters follow the client: when the client updates, it brings each installed adapter to the same
release, downloaded and checked like the client and put in place when the client's new version is.
An adapter that cannot be downloaded keeps its version and says why in this window; the client
update goes on. Each adapter is published in every release as `openfsd-adapter-ID-PLATFORM.zip`, its
files stored uncompressed, and named in the platform's manifest:

```text
adapter vpilot windows-x86_64 openfsd-adapter-vpilot-windows-x86_64.zip SHA256 SIZE
```

Clients that predate adapters skip that line. Installed, an adapter lives beside the client:

| Path | Holds |
|---|---|
| `adapters/ID/VERSION/` | the adapter's files, one directory per release |
| `adapters/ID/current` | the version in use |
| `adapters/ID/previous` | the one before, whose directory the client removes at its next start (an adapter still running keeps its files until then) |

The client unpacks a zip only if every entry is stored, unencrypted, matches its CRC-32 and has a
plain relative name (no `..`, no absolute path, no drive, no backslash). A build made with
`make client` installs no adapters: it has no release to take them from.

### Trying it without a network

`build/gui-demo` starts a v2 server on `127.0.0.1:6810` with an in-memory database. Simulated pilots
fly circles near San Diego International (KSAN), file flight plans, and with `--chatter` talk on 122.800. The demo prints
the join link, and any CID logs in with the password `demo`.

```sh
make client gui-demo
build/gui-demo --pilots 24 --chatter --link-file demo.link     # in one terminal; prints the link
DEMO_PW=demo ./openfsd-client --link "$(cat demo.link)" --cid 2001 --label OBS1 \
    --password-env DEMO_PW --connect --tune 122.800            # in another
```

## The window

The traffic map fills the upper left. The traffic list is at the top right with the selected
aircraft below it, chat and the log run along the bottom, and the status bar sits underneath.
Screenshots of the demo network show:

- **Connect form** over an empty map. The form shows the join link, CID, callsign and name, a
  masked password field, a note on whether a password is needed, and the three peer-to-peer
  choices. The status bar reads *OFFLINE, not connected*. The log pane shows where the device key
  was created.
- **Map**: the map is dark blue-black. It has a lat/lon grid labelled in degrees and minutes, and
  green range rings around the centre cross labelled in nautical miles. Airborne aircraft are
  green diamonds and aircraft on the ground are grey squares. The selected aircraft is amber.
  Each airborne aircraft has a line showing where it will be in one minute. Each aircraft has a
  three-line data block: callsign; altitude (`A045` below 18,000 ft, `FL350` above, `GND` on the
  ground) with a climb `^` or descent `v` mark and the ground speed in knots; and the aircraft
  type from its flight plan. Data blocks sit in one of eight places around their symbol, chosen
  so they overlap little and do not jump between frames. A leader line joins block and symbol.
  The corners show the map's range and centre, the position under the mouse, and how many
  aircraft are on the map and in view.
- **Traffic list**: callsign, type, altitude and ground speed for everything in view, in callsign
  order. A filter field above it matches callsign or type. A *Network* search field below the
  filter sends `LABEL_SEARCH` and lists the matches with their distance. Clicking a match selects
  it if it is in view, and otherwise opens a private chat with it.
- **Selected**: role and rating, session id, CID, name, aircraft, position, altitude, speed and
  track, heading and vertical speed, and squawk and transponder mode. For controllers it shows
  facility, frequencies and range. Below that are the buttons *Flight plan*
  (`FLIGHT_PLAN_QUERY`), *Message* and *Centre*, then the flight plan: route, rules, aircraft,
  cruise level and TAS, departure times, en route and fuel times, the route string and remarks.
  Selecting a pilot asks for its plan once.
- **Chat**: one tab per channel, with unread counts. The channels are *Server* (notices and
  errors, read-only), one per private conversation, one per frequency, and Broadcast, ATC and
  Nearby when such text arrives. Type in the field at the bottom and press Enter or *Send*. The
  *Tune* field opens a frequency channel. The server gives a frequency message to everyone who
  can see the sender ([v2 server](v2-server.md)), so the observer sees frequency text from the
  traffic on its map.
- **Status bar**: the state (*CONNECTING*, *ONLINE*, *RECONNECTING*, *FAILED*). Then the callsign,
  server and how you logged in (password or device key), the round-trip time and packet loss of
  the transport, and the drops, resumes and failovers. Last come the peer-to-peer mode with its
  peer count (and how many of them are direct), the off/group/nearby switch, and *Disconnect*.
- **Log**: the client's log lines and the session's events, such as logins, resumes, failovers,
  refusals and errors from the server.

Mouse: drag to pan, scroll to zoom about the pointer, right-click to centre the map there, and click
an aircraft or its data block to select it.

## How it works

The code is in three layers under `src/gui/`. Only the window layer knows about windows or OpenGL.

| File | Does | Tested by |
|---|---|---|
| `model.c` | The view model: everything the window shows, built from client core events. That covers status, traffic and shown positions, controller frequencies, selection, flight plans, search results, chat channels and the log. It also holds the map's math: an azimuthal equidistant projection centred on the view, pan and zoom, picking, data block placement and redraw pacing. No I/O, clock or threads | `tests/unit/test_gui_model.c` |
| `settings.c`, `png.c` | the settings file and the device key; a PNG writer for `--screenshot` (no zlib) | `test_gui_model.c` |
| `session.c` | One [client core](link.md) (`src/client`) on a UDP socket and an event loop. It logs in as an observer, feeds events and each frame's positions into the model, and does the window's actions | `tests/unit/test_gui_session.c`, against a real server |
| `ui.c` | the screens, in Nuklear: reads the model, calls the session | the smoke test below |
| `backend_glfw.c` | the window, input, HiDPI and OpenGL drawing; the only file with platform or GL code | the smoke test below |
| `main.c` | options, settings, the main loop | |
| `update.c` | updates, the pure half: version order, channels, picking the release from GitHub's list, reading and checking a signed manifest | `tests/unit/test_gui_update.c` |
| `updater.c`, `platform.c` | updates, the rest: runs `curl` as a child process polled from the main loop (no threads), checks the download, swaps the program; `platform.c` has the processes, files and paths for POSIX and Win32 | the update drills below |

**One thread.** The client core has no threads, so the window's thread runs it. Each pass of the
main loop does three things. It waits for window events for at most 15 ms. It runs the network loop
without blocking. Then it draws, but only if something changed. A change is input, something the
model shows (a message, a login, traffic entering or leaving), or motion. The motion interval is how
long the fastest aircraft on the screen takes to move half a pixel, between 16 ms and 1 s. Frames
are capped at 60 a second. With traffic moving at normal zoom the client draws a few frames a
second. With nothing moving it draws once a second for the status bar. On the development Mac it
used about 1.5 % of one core while watching 24 aircraft.

**Smooth motion.** The model does not extrapolate on its own. Each frame, `session.c` asks the
client core for every aircraft's blended pose at that instant (`v2c_pose`): the motion contract's
model ([v2 motion](protocol-v2-motion.md)) run forward from the newest state, blended from the
previous one. So aircraft glide between the server's snapshots rather than jump.

**The observer's view.** An observer has no aircraft, but the server's interest management still
works from its position. So the session keeps the client core's own state at the map's centre,
standing still, and updates it at most five times a second (the client core's sender filter
decides when it goes out). It also sends `ATC_CONFIG` with facility OBS and a range that covers
the map's corners; the server limits the range to 1500 nm. The scope is sent again when the map's
size changes by more than a sixth, at most every 2 s. The server's OBS sweep refreshes a scope
every 12 s, and the blended poses keep the map moving in between.

**HiDPI.** The interface works in logical units, which are framebuffer pixels divided by the
window's scale. The font (ProggyClean, embedded in Nuklear) is baked at the real pixel density, so
text is sharp on Retina and on scaled Windows screens. The window can be resized, down to 640×420.

## Tests

- `test_gui_model.c` (`make test`, `make asan`) checks the following:
  - Projection round trips for six centres (the pole, the date line, the equator), 24 bearings
    and six distances. True distances and north-up are checked too.
  - Pan and zoom keep the point under the cursor in place.
  - Labels avoid overlaps and the edges, and keep their place.
  - Events change the state as expected. That includes login, refusal, drop and resume,
    failover, kill, bind and unbind, flight plans, missing plans, search results, server notices
    and controller frequencies.
  - The session index holds through 5000 random binds and unbinds.
  - Chat routing and channel eviction work.
  - Picking, the filter and the redraw pacing behave correctly.
  - The settings file round-trips, and no password appears in it.
  - The PNG writer produces valid chunks, CRCs, stored deflate blocks and Adler-32.
- `test_gui_session.c` (`make test`) starts a real v2 server on loopback with four simulated pilots,
  and logs in through `session.c` with a password. It checks the following:
  - The device key gets registered.
  - All four pilots show on the map with their types, and an aircraft's shown position advances
    at its ground speed.
  - A private message reaches a pilot, a pilot's private message reaches its channel, and
    frequency text arrives.
  - A flight plan query returns the filed plan.
  - A lower-case label search finds the right session.
  - The round-trip time is reported.
  - Logging in again without a password uses the device key.
  - An unregistered key without a password ends in *enter the password*.
  - Bad input to the form is refused.
- `test_gui_update.c` (`make test`) checks version order (the same as openfsdctl's), channel
  choice, picking a release (drafts, channels, skipped versions, missing manifests), manifest
  signatures (a changed byte, the wrong key, a different version or platform) and the update lines
  of `client.conf`.
- **Update drills** (by hand, with a local release server and a test key): a `v8.0.0` client finds
  `v9.0.0`, downloads and checks it, shows the banner and installs it when it closes, on macOS (the
  `.app`) and on Linux (after the tarball's `install.sh`, under Xvfb). A download changed after
  signing, and a manifest signed with another key, are refused and the client stays as it was. On
  Windows (Wine) the installer installs and uninstalls per user, and `platform.c` runs a child
  process, renames the running program aside and starts the new one.
- **Headless smoke test** (Linux, by hand): on Debian 13 with Xvfb and Mesa's llvmpipe, build
  `make client gui-demo`. Run `build/gui-demo --chatter`, then
  `xvfb-run -s '-screen 0 1600x1000x24' ./openfsd-client --connect ... --screenshot shot.png
  --exit-after 20`, and look at the PNG. A run covered four things: the connect form; a password
  login with 24 aircraft, DLH100 selected with its flight plan and 122.800 chatter; a second login
  with the device key alone; and an `xwd` capture of the X screen while the client ran. Rendering
  20 s of that in software took 2.7 s of CPU. On macOS the same runs open a real window.

## Limits

- An observer only; no pilot or controller roles (use [openfsd link](link.md) with a pilot or ATC
  client for those).
- No map data: no coastlines, airports or airspace, only the grid and range rings.
- ASCII and Latin-1 text: other characters show as `?` (the embedded font).
- The password field shows stars, and copying from it copies stars. The form's copy is wiped when
  the connection starts; the client core keeps one in memory (for reconnecting) until you
  disconnect.
