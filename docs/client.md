# openfsd client

`openfsd-client` is the desktop program for using a [v2](protocol-v2.md) network. You click the
network's join link, sign in once, and start the pilot or controller client you already have from it
([which ones work](adapters.md#which-clients-work)). It also has a live traffic map: as an observer you
can watch the network, chat by private message and on frequencies, read flight plans and find anyone
by callsign. The map needs no simulator. It is a native program, written in C like the server: a
launcher for your networks and accounts, and a map window for each network you open. It uses
[Nuklear](https://github.com/Immediate-Mode-UI/Nuklear) for the interface and
[GLFW](https://www.glfw.org/) with OpenGL to draw it, and both are vendored under `third_party/`.
The map's coastlines and borders come from [Natural Earth](https://www.naturalearthdata.com/)
(public domain), and its fonts are [Inter](https://rsms.me/inter/) and
[JetBrains Mono](https://www.jetbrains.com/lp/mono/) (SIL Open Font License), both compiled into
the client. Voice is coded with [Opus](https://opus-codec.org/), and
[miniaudio](https://miniaud.io/) talks to the sound devices. The licences of all of these are in the
client (`openfsd-client --licenses`) and, as `third-party-licenses.txt`, in its packages.

```text
openfsd-client ──UDP, Noise──▶ openfsd v2 server
```

The client connects only to the server named in the join link you give it, and it pins that
server's key. The password is used for the first login only, to register this computer's device
key. Later logins sign with the key, and the password is never written anywhere.

## Installing

Download the client from the [releases page](https://github.com/renorris/openfsd/releases). The notes
of each release list the files it has for each system. None of them needs an administrator, and each
updates itself afterwards (see *Updates*).

| System | Download | Then |
|---|---|---|
| Windows 10 or 11 (64-bit) | `openfsd-client-setup-windows-x86_64.exe` | Run it and press *Install*, then *Finish*. It installs for you alone, in `%LOCALAPPDATA%\Programs\openfsd-client`, with a Start menu entry and an entry in *Apps & features* to remove it. Windows may warn about an unknown publisher: choose *More info*, then *Run anyway* |
| Linux (x86_64 or aarch64, X11 or XWayland) | `openfsd-client-linux-ARCH.tar.gz` | Unpack it and run `sh install.sh` inside: the client goes in `~/.local/lib/openfsd-client`, the command `openfsd-client` in `~/.local/bin`, and an entry in your applications menu. `sh install.sh --remove` takes it away |
| macOS 11 or later (Apple silicon or Intel) | `openfsd-client-macos.dmg` | Open it and drag *openfsd client* to *Applications*. The app is not notarized by Apple, so the first time macOS refuses to open it: go to *System Settings*, *Privacy & Security*, and press *Open Anyway* there (up to macOS 14 you can also right-click the app and choose *Open*) |

The bare program (`openfsd-client-windows-x86_64.exe`, `openfsd-client-linux-ARCH`) is there too, and
runs from anywhere. Installed as in the table, the client also opens join links (*Join links* below). Uninstalling keeps your settings and
device key (see *Settings and keys*).

## Building

The client has its own build target. The default `make` and the server binary do not change: they
need no graphics library.

| Command | Builds | Needs |
|---|---|---|
| `make client` | `./openfsd-client` (macOS, Linux and the BSDs) | macOS: Xcode command line tools. Linux: the X11 and OpenGL headers (Debian: `libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev libgl-dev`) |
| `make client-windows` | `openfsd-client.exe`, cross-built with mingw-w64 like `make windows` | `x86_64-w64-mingw32-gcc` |
| `make client-macos` | `openfsd-client` for macOS, Apple silicon and Intel in one, cross-built on Linux | `python3`, `curl`; it downloads its compiler and signing tool, about 120 MB, into `build/macos-tools` |
| `make gui-demo` | `build/gui-demo`, a demo network on loopback | nothing more |

The icon is drawn at build time (`tools/icon.c`): the ring beside the name in the app, as an `.ico`
in the Windows program and its installer and as an `.icns` in the macOS app. On Linux the window has
none of its own.

Releases have the macOS app from `make client-macos`, so that no Mac is needed to make one. The
compiler is zig's clang, which has macOS' C library headers. Of Apple's frameworks it uses our own
declarations of just what the client calls (`tools/macos/include/`, `stubs.txt`), nothing of Apple's SDK.
`make macos-check`, on a Mac, compiles the code that uses them against both and compares the
instructions: run it after changing them, after using something new of macOS in the client, and after an
update of GLFW or miniaudio. `tools/client-dist.sh` packages the app on Linux too.

GLFW, Nuklear, Opus and miniaudio are compiled with their own flags, without the project's warnings, the way
SQLite and Monocypher are. miniaudio opens the system's sound libraries when they are needed (Core Audio,
WASAPI; PulseAudio or ALSA on Linux), so the client starts without them. Project code is built with `-Werror`. GLFW's Wayland backend is not vendored.
On Linux the client runs under X11, or under XWayland on a Wayland desktop. OpenGL 1.1 is enough:
the client draws with the fixed-function pipeline, so Mesa's software renderer (llvmpipe) works too, and
so does Windows without a graphics driver, on a virtual machine say. There the processor draws, and
the client spends at most half its time on it. When a map frame takes more than 0.2 s, the map window
says that the map is too slow on this computer instead of showing it, and leaves the network; the
launcher and your clients work as always.

## Running

```sh
./openfsd-client                                               # the launcher
./openfsd-client --map --link 'openfsd://fsd.example.net:6810#k1Qm...' --cid 123456 --label OBS1
```

### The launcher

The client opens on its **launcher**: one place for every network you use, your account on each,
and what you start on it. It is a small window of its own; each map it opens is another process
and another window (*Two processes* under *How it works*), so the launcher stays out of the way
while you watch, and closing it leaves the maps running.

Every window's title says which one it is. The launcher is *openfsd client*. A map has its callsign and its network:
*EIN123 — Traffic map — Dublin*. A [sweatbox window](#the-sweatbox-window) has what it shows: the session and its airport, as in
*Morning at Dublin (EIDW) — Sweatbox — Dublin*, or the file in the editor, with a `*` while it has changes that are not saved.

On the left are your saved networks, each with a dot while its map is open (green online, amber
connecting, red failed), *+ Add a network*, and at the bottom [*Voice*](#voice), *Updates and adapters* and the
client's version. On the right is the selected network:

**Account.** Your CID, your password and, if you like, a name shown to others. *Sign in* checks them
with the server once. Then the account folds into one line with *Change*. The first login with the
password registers this computer's device key (`DEVICE_KEY_REGISTER`), and later ones sign with the
key. *Remember the password* keeps it in the operating system's key store: the Windows Credential
Manager, the macOS Keychain, or the Secret Service on Linux (GNOME Keyring, KWallet). It is saved once
a login with it works, used for every later start on this network, and dropped when you untick this,
press *Forget password* or remove the network. It is never in a file of the client's. Without a key
store the box is not offered. A server that cannot be reached says nothing about your account: the
sign-in stays as it was.

**Your clients.** The pilot and controller clients found on this computer, each with one button
(*Fly with vPilot*, *Control with VRC*). *Show all* lists the others too, and *Enter folder…* finds
one that is installed somewhere unusual. The button installs the client's
[adapter](adapters.md) if it is not here yet, then starts the client with this network and account.
A line under the client follows it: getting the adapter, starting, a set-up of the client's own that
you have to finish first, open and waiting for you to connect, online with its callsign (and
how it stands with [voice](#voice)), reconnecting, or what went wrong. It also says when openfsd does not work with a client, or with its
version, yet. On Windows, "starting" lasts until the client has a window (a minute at most), which
then comes to the front, once, unless you have gone to another program meanwhile. The launcher looks for a client only where its
installer puts it: Windows' list of installed programs and the usual folders, on macOS the two *Applications* folders. Each adapter keeps its
state (its own device key, resume state, log and `status.json`) in a folder with its id in the settings
directory.

**Traffic map.** Press *Open map*: the map opens in its own window, connected as an observer (*The map*
below). The callsign is `OBS` and digits of your CID unless you type another (letters, digits, `_` and
`-`). While it is open the row has *Show* (brings its window to the front) and *Close*, and a line
follows it as for the clients. Each network can have its own map open at the same time.

**Sweatbox.** Press *Open sweatbox*: the window from which an instructor steers simulated aircraft for
controllers in training opens beside the launcher, connected with a callsign of its own (`SBX` and digits
of your CID). *Show* and *Close* work as for the map, and both can be open at once. Whether you may use it
is the network's choice; the window says so if you may not. Where the last login found a network without a sweatbox
the line says that, and the button opens the window's editors. *The sweatbox window* below has the rest.

**Connection.** Folded into one line with *Change*:

| Field | |
|---|---|
| Join link | `openfsd://host:port#key` or `openfsd://host#key`, as the network's staff or its web page gives it to you. The key in it is the server's static key; the connection fails if the server cannot prove it holds it |
| Name | what the launcher, the maps and the clients started from it call the network (*A network's name* below). Type your own, or leave it empty for the network's |
| Direct connections | *Off*, *Group* (with a group code) or *Nearby*: [peer to peer](p2p.md). It works only where the network offers it. The launcher learns that at the first login and says so at the choice when the network does not; the choice is kept. With *Group* or *Nearby* the client also asks a few public STUN servers for its address and the home router for a port ([what choosing it sends](p2p.md#the-users-choice)) |

*Remove network* is at the bottom; it closes the network's map and sweatbox and forgets its password.

#### A network's name

A network you have just added has its address for a name. Once your account has worked there, the
launcher calls it what its server calls itself (the network name in the server's settings), and
follows when that changes: it hears it at a sign-in, from a map, and beside each client it starts
(it asks the server then, without logging in). A name you typed stays. The address is always under the
name on the network's page.

The name is a stranger's text. It is cut to 48 bytes and one line, and control characters, invisible
ones and those that turn the direction of the text around are left out. Anybody can give a server any
name, also one that is taken, so where two of your networks have the same name each is shown with its
address, in the list and in the windows of maps and clients: `OPENFSD (fsd.example.org)`. The page of a
clicked join link never shows a name: nobody has checked anything by then.

#### Join links

A network's web page has a **Join this network** button for people who are signed in there. It opens the client with that network filled
in: the Windows installer, the macOS app and the Linux package register `openfsd://` links for you.
A client that updated itself from a version without them adds them at its next start (Windows and Linux). If the client runs already, that
one comes to the front; there is only ever one launcher per settings directory.

A link can come from anywhere, so the client does not trust it:

- It must be exactly a join link. Only its host, port and key are used, written out again from the
  parsed values. Anything else in it is refused, and nothing in it can become an option of the program.
- A network you have not saved is shown with its server and the beginning of its key, and nothing
  is saved or sent until you press *Join* or *Join and sign in*.
- A link with the key of a saved network at another address asks before the address changes.

**Windows adapters on macOS and Linux (for testing).** With `OPENFSD_CLIENT_WINE` set to a command
that runs a Windows program (Wine, or a script around a CrossOver bottle), the client counts the
Windows adapters as this computer's and starts them as `COMMAND PROGRAM ARGUMENTS`.
`OPENFSD_CLIENT_ADAPTERS=DIR` says where installed adapters are, in place of the usual folder, and
`OPENFSD_CLIENT_FIND=FILE` which clients there are (lines `ID DIRECTORY|VERSION`, with what the program
file says for a version, or `#` and its size in bytes).
`OPENFSD_CLIENT_KEYSTORE=off` leaves the key store alone. `OPENFSD_CLIENT_DRAW_MS=N` pretends that
the processor draws, N ms a frame. `OPENFSD_CLIENT_AUDIO=test` opens no sound device: the microphone and the
headset are silence, and `voice.conf` may name a WAV file as one (`file:PATH`). `test:mic`, `test:headset`,
`test:speaker` and `test:key` also press that button of the voice page, with `--screenshot`.

Options (`openfsd-client --help`):

| Option | Meaning |
|---|---|
| `--link URL`, `--cid N`, `--label CALLSIGN`, `--name TEXT` | fill in the form (they override the saved settings) |
| `--password-env VAR` | take the password from environment variable `VAR`, never from the command line |
| `--password-stdin` | take it from the first line of standard input (how the launcher hands it to a map) |
| `--p2p off\|group\|nearby`, `--group CODE` | peer-to-peer choice |
| `--programs` | open the launcher on *Updates and adapters* |
| `--voice` | open it on *Voice* |
| `--all-clients` | show the clients that are not on this computer too |
| `--launch CLIENT` | press that client's button: `vpilot`, `xpilot`, `swift`, `euroscope`, `vatsys` or `vrc`; or *Open map* (`map`) or *Open sweatbox* (`sweatbox`) |
| `--url LINK` | a join link the user clicked. It must come last |
| `--config DIR` | settings directory (default `~/.openfsd-client`, `%APPDATA%\openfsd-client` on Windows) |
| `--size WxH`, `--scale F` | window size in screen units (launcher `920x680`, map `1280x800`); interface scale (default: the screen's, 2 on a Retina display) |
| `--screenshot FILE --exit-after S` | after `S` seconds, write a PNG of the window to `FILE` and exit |
| `--exit-after S` | exit after `S` seconds |
| `--press TEXT` | for tests of the launcher: click on this text half way to `--exit-after`; `2:TEXT` is the second one on the screen |
| `--quiet` | no log on stderr (the map's *Log* tab still shows it) |
| `--version` | print the version and exit |
| `--licenses` | print the licences of what is built into the client and exit |

With `--map` the client opens a map window instead of the launcher, as the launcher does for
*Open map*. It needs `--link` and `--cid`; `--connect` is the same (the option of clients before
the launcher). The map's own options:

| Option | Meaning |
|---|---|
| `--title TEXT` | the network's name, in the window's title and in the top bar (default: the saved network's, else the server's address) |
| `--center LAT,LON`, `--range NM` | where the map looks, and its range from the centre to the nearer edge (0.5 to 25000; past about 5400 nm the whole globe is in view and larger values make it smaller) |
| `--select CALLSIGN` | select that aircraft once it is in view (and ask for its flight plan) |
| `--tune FREQ` | open a frequency channel, e.g. `122.800` |

### Voice

*Voice*, at the bottom left, is where you choose your microphone, your headset and the key you talk with.
The settings are for this computer, the same on every network. A change counts at once, also in a client
that is already open.

EuroScope, VRC and xPilot, started from here, take all of it from this page. vPilot, vatSys and swift have
settings of their own for sound and keys: set them there. Of this page, only *Voices sound as over a radio*
is for them too.

**Microphone.** Choose it, or leave it at the system's default, which follows when you change that.
*Keep my voice at an even volume* evens out quiet and loud, so *Volume* seldom needs a change.
*Test microphone* records you for four seconds and then plays it in your headset the way others hear
you. The recording stays in memory and is gone after the test. The microphone is open only during those
seconds, never because the page is.

If your system asks whether openfsd may use the microphone, allow it. If it was refused earlier, the page
says so, and where to allow it:

| System | Where |
|---|---|
| Windows | *Settings*, *Privacy & security*, *Microphone*: microphone access on, also for desktop apps |
| macOS | *System Settings*, *Privacy & Security*, *Microphone*: openfsd on. Then close openfsd and open it again |

**Push to talk.** Press *Add key or button*, then the key, or the button of your mouse or joystick, that
you want to talk with. *Escape* cancels. The left and right mouse buttons cannot be used. You can have up
to 16. Each works for the radios you talk on, or only for radio 1 or 2 (COM 1 or COM 2 in an aircraft).
The dot beside the button turns green while you hold one of them, so you can try it on the page.

- On Windows your keys work whichever window is in front, the simulator's too. There is one exception:
  while a program that was started as administrator is in front, Windows shows your keys to no other
  program. Start such a program without administrator rights if you can.
- On macOS and Linux, keys and mouse buttons work only while an openfsd window is in front.

**Headset and speaker.** Each has a device, a volume and a *Test* that plays two notes. *My own voice* is
how loud you hear yourself while you talk. The lists follow what you plug in and out. A device you chose
stays chosen while it is not connected, and is used again when it is back.

**Sound.**

| Setting | |
|---|---|
| *Voices sound as over a radio* | noise and the narrow sound of a radio, more of it the weaker the signal is. Off: clear voices |
| *No noise on shortwave (HF) while nobody talks* | off, you hear HF hiss all the time, as on a real set |
| *Silent while you use another program* | you hear nothing while you use another program |
| *Delay* | *Normal* suits most computers. *Long* helps when the sound breaks up or crackles, *Short* saves about a hundredth of a second |

In EuroScope, VRC and xPilot your microphone is open only while you are connected to a network with voice and at
least one of your radios is set to transmit, and it closes a few seconds after that ends. Speak a moment after you
set a radio to transmit for the first time: some microphones, above all Bluetooth ones, need a second or two to
start, and what you say before is not heard.

The line under a client in the launcher says how it stands with voice once it is online: *Voice is on*, that
the network has none, that a supervisor has muted you, or that your microphone is not connected.

The settings are in `voice.conf` (below). On Linux you can set and test everything, but no client there uses it
yet; on macOS xPilot does. The traffic map has no voice.

### Language

The client is in the language of your account on the network you signed in to last, or else in your computer's. To choose
another one, open **Language** in the bar on the left. The adapters and the servers' messages follow the choice. The page
is there only when openfsd has more than one language. [Languages](languages.md) has the whole order.

### Settings and keys

The settings directory holds these files, all owner-only:

- `device.key`: this computer's Ed25519 device key. It is created on first
  start.
- `client.conf`: one setting per line. The launcher writes it when you change networks, open a
  map, start a program and when it closes. A map writes only its own lines (the device
  registrations and its view, read afresh from the file and written back), and the launcher takes
  those lines from the file before each save of its own, so neither loses the other's. It holds the launcher's networks (`net N KEY VALUE`: `title`, `title-own on|off` for whether you typed it, `link`, `cid`, `name`,
  `label`, `p2p`, `p2p-group`, `remember on|off`, `saved on` while the key store has its password,
  `signed on|off` for how the last login went, and `p2p-offered on|off` and `sweatbox on|off` for what the server said then;
  `net-selected N`), the language you chose (`language TAG`) and the last one a server gave for your account
  (`language-account TAG`), folders you chose for clients (`client-dir ID PATH`), where each adapter's own key
  is registered (`adapter-key ID NETWORK CID`), the map's centre and range, and the networks and accounts this device
  key is registered for, as `device <network key in hex> <cid>`. The selected network is also
  written as the single lines `link`, `cid`, `label`, `name`, `p2p` and `p2p-group` that clients
  before the launcher used; a file with only those (from such a client) becomes network 1. There is
  no line for a password. A file the client cannot read (another user's, or readable by others) is
  left as it is and nothing is saved over it.
- `voice.conf`: the settings for [voice](#voice), one per line, once you have changed one. Only the launcher
  writes it, a moment after a change and whole each time; the clients that use it read it again when it
  changes. A line it does not know stays, and a value that makes no sense counts as the default. Without
  the file everything is at its default.

  | Line | Is |
  |---|---|
  | `input ID NAME`, `headset ID NAME`, `speaker ID NAME` | a device; without the line, the system's |
  | `microphone-volume 0..400`, `microphone-auto on\|off` | per cent (100); evened out by itself (on) |
  | `headset-volume 0..200`, `speaker-volume 0..200`, `side-tone 0..100` | per cent (100, 100, 0) |
  | `radio-effects on\|off`, `hf-squelch on\|off`, `mute-unfocused on\|off` | the page's boxes (on, on, off) |
  | `latency normal\|low\|safe` | the delay: *Normal*, *Short*, *Long* |
  | `push-to-talk LIST` | the keys: `tx key LeftCtrl; radio2 joy 044f:b10a 5 T.16000M` |
- `sweatbox.conf`: how you left the sweatbox window: its size, the parts of its editors, and the files you opened last. With
  two of them open each writes only what was changed in it.

A remembered password is in the key store under the account `<network key in hex>:<cid>`: service
`openfsd-client` in the Keychain and the Secret Service (schema `org.openfsd.Client`), target
`openfsd-client:<account>` in the Credential Manager.

While a map runs it keeps a status file, `run/map-<first 16 hex digits of the network key>-<cid>.json`,
owner-only and rewritten every second:

```json
{"state":"online","callsign":"OBS1","auth":"device","traffic":20,"reason":""}
```

`state` is `connecting`, `online`, `reconnecting`, `failed` or `closed`; `auth` is how it logged
in (`device`, `password`, or empty before a login); `traffic` is how many sessions are in view; and
`reason` says why it failed or is reconnecting. `p2p_offered` (true or false) is there once the server
has said whether it offers peer to peer, `sweatbox` likewise for a sweatbox, and `network` is what it calls itself, if it does. The map removes the file when it closes. The
launcher reads it to show the map's state, and counts a file older than 4 s as a map that has gone.
To ask a map to come to the front or close, the launcher writes `show` or `close` to the
same name with `.cmd`; the map reads and removes it. A sweatbox window does the same with
`run/sbx-<network>-<cid>`.

If the server stops accepting the key (for example, you removed the device on the web), the next
login without a password stops with *The network does not accept this computer without a password any
more. Enter your password once.* That `device` line is then dropped.

### Updates

A released client checks GitHub for a newer release 20 s after it starts and then every 6 hours.
Only the launcher updates; maps never do. It downloads one in the background and says so at the
top of the launcher:

> openfsd client v2.1.0 is ready  [Restart] [Install on exit] [Skip version]

- **Restart** closes the launcher, puts the new version in place and starts it again. Maps
  that are open keep running the version they started with; the next map you open is the new
  one.
- **Install on exit** hides the banner. The new version goes in place when you close the launcher, and
  starts next time. Closing the launcher without choosing does the same.
- **Skip version** keeps this version and does not offer that release again. A newer one is still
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
a release candidate takes release candidates and releases (beta), and a development build
takes development builds too (dev). Builds made with `make client` have no release version
and never update. Settings in `client.conf`:

| Line | Means |
|---|---|
| `updates off` | do not look for updates (default `on`) |
| `update-channel stable\|beta\|dev` | which releases to take (default: as above) |
| `update-skip VERSION` | the release *Skip version* was chosen for |

The release key's secret half is the release workflow's `OPENFSD_RELEASE_SIGNING_KEY` secret.
`tools/release-sign.c` makes keys, writes manifests and signs them (`make build/release-sign`), and
`tools/client-dist.sh` packages a client for a release. To try updates against a local release
server, a test sets `OPENFSD_CLIENT_UPDATE_URL` (a base URL serving `/releases` like GitHub's API
and `/download/TAG/FILE`) and `OPENFSD_CLIENT_UPDATE_KEY` (a base64 public key); the client then
also checks in `--exit-after` runs.

### Adapters

An [adapter](adapters.md) comes when you first press its client's button. Every openfsd release has the
adapters that were built and tested with it, and a client takes those of **its own release**: when the
client has updated itself, it brings the installed adapters up to date in the background. *Updates and
adapters*, at the bottom of the launcher's left bar (or `openfsd-client --programs`), lists the installed
ones with *Remove*.

The client fetches the **list of adapters** shortly after it starts and then every hour. The list is a file
of the release, `openfsd-adapters.manifest`, signed with the same release key as the client's own manifests.
It names the release, each adapter's file, size and SHA-256, the client versions it works with and, where the
client's program file does not say its version, how to tell them. It is used only if the signature holds and it
names this client's own release, so the list of another release cannot take its place. A new version is
downloaded, checked and unpacked beside the one in use, and the next start of the client takes it.

A client built from source has no release to take adapters from, and says so. `make VERSION=v2.1.0 client`
builds one that takes those of that release.

| Path | Holds |
|---|---|
| `adapters/ID/VERSION/` | the adapter's files, one directory per version |
| `adapters/ID/current` | the version in use |
| `adapters/ID/old` | versions to remove once nothing runs them |

The `adapters` folder is beside the client on Windows and in the settings directory elsewhere. A zip is
unpacked only if every entry is stored, unencrypted, matches its CRC-32 and has a plain relative name
(no `..`, no absolute path, no drive, no backslash).

### The adapters of a release

What is specific to a client is in `adapters/clients/ID/`. An adapter has no version of its own: it is built
with every release and has the release's version.

`tools/adapters-build.sh VERSION DIR [ID...]` builds the packages, for Windows and macOS, from a copy of the tracked files and checks
each one (`tools/adapter-check.py`): only files an adapter may have, no debug symbols, nothing named like a file
of the client's own, no path in anyone's home directory, no test build, and the licence texts of openfsd and of
each library that is inside. It writes the list, and signs it when it has the release key.

- **Every release** (`release.yml`), development builds included, builds and signs all of them and has them beside
  the client: `openfsd-adapter-ID-windows-x86_64.zip`, `openfsd-adapter-xpilot-macos.zip`, `openfsd-adapters.manifest`
  and its `.sig`. Without them nothing is published.
- **Every CI run**, also of a pull request, has the packages on its page as `openfsd-adapters`, to test with
  the real clients.

To publish a fix of an adapter, make a release.

### Trying it without a network

`build/gui-demo` starts a v2 server on `127.0.0.1:6810` (`--listen ADDR` for another) with an in-memory database. Simulated pilots
fly circles around Dublin Airport (EIDW), file flight plans, and with `--chatter` talk on 122.800. The demo prints
the join link, and any CID logs in with the password `demo`.

```sh
make client gui-demo
build/gui-demo --pilots 24 --chatter --link-file demo.link     # in one terminal; prints the link
./openfsd-client --link "$(cat demo.link)" --cid 2001 --label OBS1   # in another: the launcher
DEMO_PW=demo ./openfsd-client --map --link "$(cat demo.link)" --cid 2001 --label OBS1 \
    --password-env DEMO_PW --tune 122.800                      # or a map on its own
```

## The map

The map fills the window. Above it is a bar with the connection, at the right the traffic list,
and below it chat; a thin footer under everything has the connection's numbers. Screenshots of the
demo network show:

- **Top bar**: a dot and the state (*Connecting…*, *Connected*, *Reconnecting…*, *Not connected*),
  the callsign, and the network's name and server. At the right: *Find a callsign*, which filters
  the traffic list as you type, and on Enter selects the one aircraft that matches or searches the
  whole network (`LABEL_SEARCH`); the peer-to-peer choice; and *Disconnect*, which closes the window.
- **Map**: the earth is a globe seen from far away (an orthographic projection), dark blue-black
  on darker space, with its edge outlined once you zoom out far enough to see it. Coastlines and
  land borders are drawn at a level of detail that follows the zoom: Natural Earth's 1:110m for
  the whole globe, 1:50m for a continent and 1:10m for a region (see *How it works*). The map
  has a lat/lon grid labelled in degrees and minutes, and range rings around the centre cross
  labelled in nautical miles. A chip at the top reads the range, or *whole globe*, and the centre,
  and the position under the mouse when it is on the globe, with its distance and bearing from the
  centre. Airborne aircraft are green diamonds and aircraft on the ground are grey squares. The
  selected aircraft is amber. Each airborne aircraft has a line showing where it will be in one
  minute. Each aircraft has a three-line data block in a monospaced face: callsign; altitude
  (`A045` below 18,000 ft, `FL350` above, `GND` on the ground) with a climb `↑` or descent `↓` mark
  and the ground speed in knots; and the aircraft type from its flight plan. Data blocks sit in one
  of eight places around their symbol, chosen so they overlap little and do not jump between
  frames. A leader line joins block and symbol. *+* and *−* at the lower right zoom.
- **Selected aircraft**: a card over the map's upper left, with × to close it. Its callsign, role,
  type and name; *Centre*, *Follow* (keeps the map on it until you drag) and *Message*; altitude,
  vertical speed, ground speed, track and heading, squawk and transponder mode, position, and CID
  and rating. For controllers it shows facility, frequencies and range. Then the flight plan,
  asked for once when you select a pilot (*Refresh* asks again, `FLIGHT_PLAN_QUERY`): departure
  → destination and alternate, rules, aircraft, cruise level and TAS, times and fuel, the route
  and remarks.
- **Traffic**: callsign, type, altitude and ground speed for everything in view, in callsign order,
  with a dot for airborne or on the ground. Network search results show above it with their
  distance; clicking one selects it if it is in view, and otherwise opens a private chat with it.
- **Chat**: one tab per channel, with unread counts, and a *Log* tab. The channels are *Server*
  (notices and errors, read-only), one per private conversation, one per frequency, and Broadcast,
  ATC and Nearby when such text arrives. Type in the field at the bottom and press Enter or *Send*;
  the field says where the text goes. The frequency field and *Tune* open a frequency channel. The
  server gives a frequency message to everyone who can see the sender ([v2 server](v2-server.md)),
  so the observer sees frequency text from the traffic on its map. ▼ folds the panel to its tabs.
- **Footer**: how you logged in (password or device key), the round-trip time and packet loss of
  the transport, the drops, resumes and failovers, peer-to-peer peers (and how many are direct),
  and how many aircraft are on the map.
- **A server that restarts** or moves to another machine shows nowhere: the aircraft fly on, and what you write in that moment
  arrives a little later ([restarts](v2-server.md#restarts)). Only if it is gone for longer than it said, the map says that it reconnects.
- **Could not connect**: when a login fails for good (a wrong password, say), a card over the map
  says why, with *Try again* and *Close window*.

Mouse: drag to pan, scroll to zoom about the pointer, right-click to centre the map there, and click
an aircraft or its data block to select it.

## The sweatbox window

*Open sweatbox* in the launcher opens the window from which an instructor steers the
[sweatbox](sweatbox.md)'s aircraft. What the sweatbox is, and all of its commands, are described there;
this is about the window. [The manual](sweatbox-manual.md) shows it step by step.

The window is for the instructor: a session with its [airports](#the-airports-of-a-session) and aircraft. *Session*, at the top right, has
everything that you do not need all the time, and in it are the two editors:

- **Edit a scenario**: an editor for scenarios, the lists of aircraft an exercise starts with.
- **Edit an airport**: an editor for airports: runways, taxiways, stands. You rarely need it, because the airports of X-Plane 12 are good as
  they are.

[The airport and scenario editors](sweatbox-editors.md) has a guide to them. *Control*, at the top left, leads back. They work without a network too:
`openfsd-client --sweatbox` opens the window with them alone, and files named
on the command line, or dropped on the window, are opened: `.airport.json`, `.scenario.json`, `.apt` and `.air`
([sweatbox files](sweatbox-files.md)).

### Control

- **The row at the top** has *Pause* or *Continue* and the session's time over the list, the airport that the map is at and the
  [active runway](sweatbox.md#the-active-runway) and [wind](sweatbox.md#wind), such as `28L · 270/15G25`, over the map, and *Back 30 s*, *Add* and *Session* over the right side. The arrow
  beside *Back 30 s* has other times, and forward. While the session is paused the time and the edge of the map are amber. The dot is the
  network: rest the pointer on it for its name. Rest it on the airport's button for the name of the session. In a small window that
  button has only the airport's code, and the pointer shows its name, too, and beside it is the wind alone.
- **The active runway** is at the top of the panel that this button opens. *Automatic* follows the wind, and says which runway that is now. A
  click on a runway sets it, and then it stays, whatever the wind does. The line below says why it is this one. The names of runways, the
  buttons and the taxi routes [go by it](sweatbox.md#the-active-runway).
- **The wind** is below that, with a row for the ground and one for each of the usual altitudes from 3000 ft to FL390.
  What is grey there is the real wind. Type over it, direction and speed, and for the ground gusts too, and press Enter or *Set*. That sets this row alone,
  and all others stay real.
  - Tab and the arrow keys go from field to field. A field that you leave empty keeps what stands there grey.
  - A green edge marks what somebody has set. The cross at its end gives the real wind back. *Real wind* does that for all rows, and *No wind* makes it
    calm everywhere.
  - The last line says how old the forecast and the airport's weather report are, or why there is no real wind.
  - In a session at [several airports](#the-airports-of-a-session) it is the wind at the airport that the map is at. What you set for the ground is for
    that airport alone, and what you set at an altitude is for all of them.
  - All instructors in the session see the same, and each change is a [command](sweatbox-commands.md#simulation) that appears among the messages.
- **The list** at the left has the aircraft in three groups: *Waiting for you*, *Moving* and *Parked*.
  - Who waits is on top, the longest first, with what for and since when. A button there gives the instruction that comes next, such as
    *Cleared for take-off 28L*, when nothing has to be added to it. The aircraft does not have to be selected for that.
  - A click on an aircraft selects it and moves the map once, so that the aircraft is in the middle of what you see of it. The zoom stays. Click
    it again to go back to it. The button on its row leaves the map alone.
  - Nine or more that are parked are folded away. A click on *Parked* shows them.
  - While the pointer is on the list, no row moves. The number behind a heading is always the one of now.
  - The button beside the search has other orders: by callsign, altitude, speed or type, and by airport when the session has several. The
    search takes a callsign, the code of an airport, or words such as `waiting`, `ifr` or `ground`.
  - As soon as one aircraft has an [IFR clearance](#the-ifr-clearance), the others on the ground that still need one say *no clearance*. The
    word `clearance` in the search shows only these.
- **The map** shows the airport to scale with the aircraft on it ([more about it](#the-map-of-the-sweatbox)). The aircraft move and turn
  evenly, although the server says only once a second where they are: it also says how fast each turns, climbs and gets faster. With an
  older server, which does not, they turn in steps of a second. The way that the aircraft selected was told to taxi is drawn in
  green from the moment you send it until it is there ([routes on the ground](#routes-on-the-ground)).
- **The right side** is there while an aircraft is selected, on the list or on the map, or while you add some. It lies over the map, which
  does not move for it, unless the aircraft you select on the map or with the keys would be under it. It has what the aircraft does, what it was told, and what you
  can say to it now. [More about it](#the-aircraft-selected) below.
- **The messages** under the map are the last three that pilots reported. The arrow at their end, or dragging their upper edge, opens all of
  them: your commands, the answers and the reports, together or one kind.
- **The line at the bottom** takes commands. It completes them and says what comes next.

Rest the pointer on a button, and it shows the command that it stands for. The messages have it afterwards. So you can begin with the mouse and
type what you do often. A button that is grey says why when the pointer rests on it.

**What is refused** is said once, over the line at the bottom. The command is back in the line, marked: correct it, or type another. If it
was for an aircraft that is not selected, or something else is in the line, *Edit again* brings it back. The aircraft has a red dot on the
list until it gets its next instruction.

**A line belongs to the aircraft it was begun for.** When you select another one it is put away, and comes back with the first. So nothing
that was begun for one aircraft is ever sent to another.

**Who waits for you** is the server's word: an aircraft that holds short, lined up or stopped without a clearance, that is on final and not cleared to land, that is ready to taxi or
off the runway without a route, that stands nose to nose with another, that gives way to one that has not moved for 90 seconds, that is far out on
downwind because it is to land behind another, or that has nothing left to fly by, for example at the end of its arrival. One that stands behind another, or that you told to hold, does not count. An
older server does not say it, nor since when: then the window goes by what the aircraft does, and nobody on final counts.

#### The airports of a session

A session begins with one airport and can have many. The first page asks where you want to start: type the code of an airport, or a part of
its name, and press Enter. Below it are the sessions that run already, and what is stored on the server.

**The button with the airport's name**, at the top, says where the map is. Click it, or press Ctrl+K, for the list of all airports of this session.
At each one is how many aircraft it has and how many of them wait for you.

- **To go to one**, click it, or type and press Enter. One that the session did not have is loaded, and you *work* it: its aircraft wait for
  your clearances.
- **To look only**, press Shift+Enter. Nobody works that airport then. It *runs by itself*: aircraft land there, taxi in and park without
  you. *Work here*, beside the button, takes it over.
- **At the foot of the list** are *Let ... run by itself*, for the airport that the map is at, and *Whole session*, which shows all of them at once.
- F3 goes to the next airport that you work. Dragging the map to another airport of the session changes the button, too.

What the window has is for all airports together:

- **The list** has who waits on top, at whatever airport, with the airport's code at the right of each aircraft.
- **An aircraft's own airport** is what its buttons, its runways and the names in its commands are about, wherever the map is.
- **A new aircraft** begins at the airport that the map is at. *Airport*, at the top of the form, has the others, and the map goes with it.
- **In a command**, the code stands in front of a name at another airport: `eick/16`, `@eick/12`. The window writes it where it is
  needed.

**While something is loaded**, the window says so. The button that you pressed shows a circle that goes round, and below the field or on the map is
what is loaded and how much of it is here. Most airports are there at once. One that the server has to fetch first can take up to a minute.
Until a session has begun, the other buttons that begin one are grey.

**Where airports come from.** The server has them, and you need no other program. The files on the server come first, and of several for one airport
your own. For all others there are the airports of the world from X-Plane 12, which an administrator adds to the server once. While there
are none, or while the server is fetching them, the list says so.

- **They come by themselves** when an aircraft is less than 40 NM away, and they go when nothing has happened there for a while.
- **What a tip on the airport's name says** is who made the airport. X-Plane's airports are under the GNU General Public License, version 2. The names of their
  authors stay with them in every file that you save.

A server of an older release has one airport in each session. The window shows that one, and going to another one replaces it, which
the server refuses while there are aircraft.

#### The aircraft selected

The right side has, from the top:

- **What it does**, in bold, and amber when it waits for you. Below that is what it was told, and your last instruction with its time. Click that to put
  it into the command line again. A click on the squawk code begins a new one.
- **IFR clearance**, on the ground before an IFR flight: a button while the aircraft has none, then one line with what it is cleared for. A click on it
  opens [the form](#the-ifr-clearance).
- **Heading, altitude and speed**, while it flies. The large number is what it is, the green one what you assigned. The small cross takes that back:
  to its flight plan, to the altitudes of its procedure, or to normal speed. The speed is the indicated airspeed. When it is another one over
  the ground, by ten knots or more, that is beside it (**GS**), and so is the track (**TRK**) when the [wind](sweatbox.md#wind) takes the aircraft to
  the side.
- **What you can say now**: a few buttons for this moment, the likeliest one blue. Only what the aircraft can do is there. A button with dots needs one more
  thing, such as a click on the map.
- **Go around**, always at the same place, while it is coming in to land.
- **More...** has every other instruction for the aircraft, in groups, with its command. Type a word or a command to find one, for example `slow` or
  `hfix`. Up, Down and Enter choose, Esc closes.
- **Flight plan**: the route as text, for every aircraft. Click it to change it. Below are its procedures and points, when the session has
  [navigation data](#navigation-data). A click on its title closes and opens it.

**To say several things together**, click a number and type the new one. Tab goes to the next number, Up, Down and the wheel change it in steps, and Esc
empties all three. The buttons then say what they would send: with 250 and 3000 filled in, *Cleared ILS 28L* becomes *Heading 250, 3000 ft, cleared
ILS 28L*. Enter sends the numbers alone. An aircraft at its runway has one field, *Heading after take-off*. It goes along with the take-off, and Enter there
clears it for take-off on that heading.

**To change the flight plan**, click its text, or press Ctrl+E, and write in it as in any other text: `EIDW NEVRI UL975 LIFFF EGLL`. The first
airport is the departure and the last one the destination. Without them the aircraft keeps those it has. The cruising level, the
type and IFR or VFR are below the text while you write. The map shows the new route in blue. A line in amber names the words that the
navigation data does not have: the aircraft leaves them out. Enter or *File plan* files it. An aircraft that follows its flight plan then flies the new one,
and goes on to the same fix if that is still in it. One that has a heading from you keeps that until *On course*. Esc drops your
changes. If you select another aircraft before you file it, your changes are still there when you come back. After you gave an aircraft another
route with a command, such as `star` or `rte`, the text is that route, from where the aircraft is.

**To give it its IFR clearance**, press *IFR clearance...* or Ctrl+L: see [the IFR clearance](#the-ifr-clearance).

**The runway** in a button is the one in the aircraft's flight plan, the one it is on its way to, or the [active runway](sweatbox.md#the-active-runway).

**An aircraft that flies by sight** has the traffic circuit: the blue button is the nearest way into it, and *Enter the circuit...* asks for the
runway, the side and where it begins. In the circuit, and on its way into it, the rows under *Traffic circuit* show all about it. What holds now is lit, and one
click changes it:

- **The runway:** a click on another one takes the aircraft over [into the circuit of that one](sweatbox-commands.md#another-runway-in-the-circuit). Runways that it
  cannot go to from where it is are not there.
- **The side:** *Left circuit* or *Right circuit*.
- **The approach:** *Normal approach*, or *Short approach*: beside the threshold it turns at once, in one tight turn, to a very short final. That is for this round.
- **The size:** how far beside the runway the downwind is. A low window has no room for this row; the command is `ps 1.5`.
- **The landing:** *Full stop*, *Touch and go*, *Stop and go* or *Low approach*.

Above these are what it can do now: *Turn crosswind*, *Extend downwind*, *Turn base*, *Turn by a 270*, a *360* away from the runway, *Follow...*
and *Go around*. With a server of an older release there are fewer of these rows, and buttons for the rest.

**To taxi**, select an aircraft, press *Taxi* and click where it is to go: a runway, a stand, or taxiways one
after the other. A taxiway clicked right before the runway is where it enters that. What you leave out, it finds: the runway
alone is enough.

- While the mouse moves, a light line shows what a click there adds, up to the mouse and no farther. Beside it are the taxiways and
  the distance.
- The route ends where you clicked, and the aircraft stops there. Click on to continue it.
- **A click on a runway** ends the route with the aircraft lined up for take-off, wherever on the runway you click, also where a taxiway crosses it. It is the
  direction [in use](sweatbox.md#the-active-runway). For the other one, click near the other end. The aircraft still holds short of the runway
  and waits for you: the route is only where it will go.
- **To draw it**, press the button on the aircraft, on a taxiway or on the end of the route, and drag along the taxiways. The route
  goes the way the mouse went. Dragging anywhere else moves the map.
- Drag a point you clicked to move it. Backspace, or a right-click on a point or beside the taxiways, takes back what you did last.
- A click on the aircraft itself, or on the same place again, changes nothing.
- When there is no taxi route to a place, or none that also passes every point you clicked, the note at the mouse says so. A click
  there changes nothing.
- The route is drawn with a bar across it at every place where the aircraft holds short. It does so before every runway on its way by
  itself. A right-click on a taxiway adds a place. The bars stay on the route after you sent it, until the aircraft may go on there.
- Nothing happens until you press Enter or *Send*, or double-click the last point.

What is sent is what is drawn. The line has the taxiways by name, and where the route ends on a taxiway the place, as `LAT/LON`:
`taxi f1 e1 53.42122/-6.24813`. The place goes when the route goes on: `taxi f1 e1 28l`. A place in between stays only when the names
alone would give another route. A line that you type is as [the commands](sweatbox-commands.md) say: `taxi f1 e1` goes to the end of E1.

**To taxi to any point**, for an aircraft that is stuck, stands in the grass or has another one in front of it, press *Taxi*,
hold Shift and click. It goes straight from point to point, on a taxiway or not. A right-click with Shift takes the last point back. Without
Shift a click is the taxiway, runway or stand there again, so that a way can begin with points and end at a runway.

**To push back**, select an aircraft that stands and press *Push back*. The map shows where the tug takes it by itself, with an outline of
the aircraft as it will stand. Enter sends that. To change it:

- **The nose:** click beside the outline, on the side where the nose will point. That does not have to be exactly on the taxiway. Farther
  away, where there is no taxiway, the text beside the mouse says so.
- **The way:** click a taxiway farther on, or several one after the other, or draw along them with the button held, as for a taxi route. The
  tail goes there first. A tug stays on taxiways, never goes over a runway, and moves an aircraft 5000 ft at most. When a place cannot be
  reached, the text beside the mouse says why.
- **The nose at the end of such a way:** drag from the end to where it will point. When it cannot stand like that otherwise, the tug pushes
  it past the place and pulls it forward to it.

A right-click and Backspace take back one step, and a double-click sends. What is sent is what is drawn:
`push f1 e1 53.42122/-6.24813 facing 046`. *Taxi* already works while it is pushed back: the route begins where the push ends. Places
clicked for a push need a server that knows them: an older one refuses the command. The nearest taxiway and the side of the nose
work with all of them.

**To say where an arrival leaves the runway**, select it on final or on the landing roll, press *Exit at* and click one of
the blue rings: they are where it can leave the runway. Or type the taxiway: with its first letter, or Tab, the line at the bottom offers
those that lead off the runway. If it is too fast for the one you chose, the answer says which ones it can still take.

**To let an arrival taxi on without a stop**, press *Then taxi* and click where it is to go. That works on final, when the landing is a
full stop, on the landing roll and while it leaves the runway. The route begins at the taxiway where it leaves the runway. As long as it
has not chosen one and you have not told it one, the route is drawn from the part of the runway where it will be slow enough to turn off.
It can then still leave the runway somewhere else. The route is drawn again from there, to the same places.

**To fly by fixes and procedures**, the server needs [navigation data](sweatbox.md#navigation-data). See
[navigation data](#navigation-data) and [routes on the map](#routes-on-the-map) below.

**To add aircraft**, press *Add*. Choose where it begins: *On a stand*, *On final*, *Inbound*, which is anywhere in the air, or
[*On a route*](#aircraft-in-the-middle-of-a-flight). Most of the time that is all, because the rest has values that fit: the runway that the traffic uses now, a stand that is free, and a place behind the
last aircraft on that final. While nobody lands yet, it is the runway where most arrivals of the scenario will land.

- *Aircraft* has kinds such as *Airliner*, *Regional* and *Light*. For an exact type, open the list and type it, such as `A320`.
- *How many* adds several at once, and *Spacing* is the distance between two of them in the air. *More* has the flight rules and the altitude.
- In each list you can type to search. Up, Down and Enter choose, and Esc closes the list.
- The blue button adds what you chose, selects the first new aircraft and closes the form. If the server refuses it, the form stays open.
- **To add one after the other**, click free stands, finals or places on the map while the form is open. It stays open until you close it.

**Session** opens a menu with the pages behind the map, the briefing of the scenario, the two editors and the help. Esc, or *Back to the
map*, closes a page.

- *Sessions* has your session, and the others on this server to join. Without a session it is [the first page](#the-airports-of-a-session). A
  scenario brings its aircraft, and a saved session goes on where it was.
- *Scenarios* and *Saved sessions* are the library on the server. A file from your computer is sent and used in one step.
  *Edit* and *Delete* are on a row while the pointer is on it. *Save the session* is the page of saved sessions, ready for a name.
- *Edit an airport* opens the airport that the map is at. In its *File* menu are the airports on the server, *Use in the session*, and *Delete
  on the server*.
- *Navigation data* is described [below](#navigation-data).
- *Settings* has what counts for the session, for example how fast aircraft taxi, and who else may give commands. Administrators also switch
  the sweatbox on and off there.
- *Commands* has all commands, in the order of a flight, with a search. A click puts one in the line at the bottom.

**The briefing** of a scenario opens at the right of the map when you load it, while the session is paused. It closes when you press *Continue*,
or with *x*. Selecting an aircraft hides it until you let go of the aircraft. *Session > Briefing* opens it again.

| Keys | |
|---|---|
| just type | a command for the aircraft selected. `EIN123,` in front makes it one for another |
| Enter, Tab, Up and Down | send, complete, and choose or bring back earlier commands |
| Esc | close what is open, clear the line, then let go of the aircraft. Every press does one of these |
| Ctrl+Up, Ctrl+Down | the aircraft before or after on the list |
| F2 | the next aircraft that waits for you, beginning with the one that waits longest, at whatever airport |
| Ctrl+K | go to an airport: type its code, then Enter. Shift+Enter only looks at it |
| F3 | the next airport that you work |
| Ctrl+P or Pause | pause, go on |
| Ctrl+T | taxi |
| Ctrl+L | the form for the IFR clearance |
| Ctrl+E | change the flight plan as text |
| Shift+click | while you choose the way to taxi: exactly this point |
| Backspace | while you choose the way to taxi or to push back: take back what you did last |
| Ctrl+N or Insert | add aircraft |
| Ctrl+F | search the list |
| Ctrl+D | sessions, files and settings |
| Ctrl+G | the map goes to the aircraft selected |
| Ctrl+0, Ctrl+9 | show the airport, or all aircraft |
| + and - | the map closer or farther, while nothing is typed |
| Ctrl+1, 2, 3 | control, edit a scenario, edit an airport |
| Ctrl+O | open an airport or scenario file |
| F1 | the keys |

On a Mac it is Cmd in place of Ctrl. On keyboards with other letters (Cyrillic, Greek, Hebrew, Arabic) the
shortcuts are on the keys where these letters are on a US keyboard.

#### The IFR clearance

When the trainee clears an IFR aircraft, you fill in what they say, while they say it, and the aircraft flies it. Select the aircraft and press *IFR
clearance...* or Ctrl+L. The form takes the place of the buttons.

- **It is filled in already** with the departure of the flight plan, and with the squawk code and the temporary altitude that the trainee has entered for this
  aircraft in their own client. So "cleared as filed, climb via SID, squawk 4321" takes few keys:

  | The trainee said | Keys | Clicks |
  |---|---|---|
  | as filed, climb via SID, squawk 4321 | Ctrl+L, Tab, `4321`, Enter: 7 | 3, with *Free code* |
  | the same, and the code is in their client already | Ctrl+L, Enter: 2 | 2 |
  | as filed, climb via SID except maintain 10000, squawk 4321 | Ctrl+L, `100`, Tab, `4321`, Enter: 10 | |

  In the order of the USA the squawk code is three Tabs further.

- **What you leave empty** stays as it is filed or published. What stands there grey is that.
- **Tab** goes from field to field in the order in which a clearance is spoken, and Shift+Tab back. **Enter** gives the clearance, **Esc** closes the form. What you
  have begun is still there when you open it again, also after you have looked at another aircraft.
- ***ICAO*** and ***US*** choose the words of the read-back and the order of the fields: with *US* the squawk code is the last one, after the frequency. It takes the
  one that is usual at the airport of departure until you choose.

| Field | What goes in |
|---|---|
| **Cleared to** | empty for the destination, or a fix: the aircraft holds there. Then *Further at* is the time for the further clearance, in UTC. An aircraft that has no destination yet gets the airport that you write here |
| **Runway** | the departure runway, when the clearance names one. When nobody has named a runway yet, the SID decides |
| ***SID*** | the departure, and behind a dot the transition: `LUMI1A.LUMIX`. The arrow, and Up and Down, have those for the runway |
| ***Vectors*** | empty for radar vectors, `RWY` for the runway heading, or a heading: `270`, `270L` for a left turn |
| ***Direct*** | a fix, or empty for its own navigation |
| **Route** | empty for the filed one. A new beginning, such as `KUGAN UX14 BANOR`, goes over into the filed route at the first point that both have |
| ***Via SID*** | it climbs with the altitude and speed restrictions of the SID, to its top altitude, or to the **altitude** that you write: "climb via SID except maintain 10000", "climb via SID to flight level 80" |
| ***Maintain*** | it climbs straight to the altitude. The altitude restrictions of the SID are cancelled, its speed restrictions stay |
| ***Unrestricted*** | straight to the altitude, without any restriction of the SID |
| **Squawk** | the aircraft sets the code at once. *Free code* suggests one that no aircraft has |
| **Expect**, **After, min** | for example FL350 after 10 minutes: the read-back has it, and it changes nothing in the flight |
| **Frequency** | the departure frequency. `contact` without a frequency then changes to it |
| ***Cancel restrictions*** | the points of the SID where its altitudes or speeds do not count: their names, or `all` |

Altitudes go in as people say them: `10000`, `100`, `A050`, `FL80`, `900m`.

Below the buttons stand what the aircraft will do, such as *Climbs to FL100, with the restrictions of LUMI1A*, and the read-back for you to speak as the pilot.
A field with a red edge is wrong, and the reason is below. A SID that is not for the runway you wrote, or for the one it taxies to, is wrong too. Nothing is given then: a clearance counts as a
whole or not at all.

**Afterwards** the panel has one line, for example *Cleared: LUMI1A, via SID to FL100, 4321*. Click it to amend the clearance: only what you change is said. An
amber line below it says when the trainee has entered something else for this aircraft. A click on it in the form takes that over. In the
air, the form is under *More...* and Ctrl+L.

You do not have to give a clearance: an aircraft taxis and takes off without one, and flies its plan as before. Without
[navigation data](#navigation-data) the form works too, but the aircraft cannot fly a SID then. An older server has no clearances, and the form is not there.
Everything here is one command, [`clr`](sweatbox-commands.md#the-ifr-clearance).

#### Aircraft in the middle of a flight

*On a route*, in the form for new aircraft, is for center and approach sessions. The aircraft are on their way already: on the climb, at
their cruise altitude or on the descent, as their flight plan has it at that place. It needs [navigation data](#navigation-data).

1. Paste the route, or type it, as it is filed: `EGLL LUMIX X7 DUB EIDW`. Speeds and levels in it, such as `N0450F350`, count as well.
2. The map shows the route, and in blue who will be there, with callsign, altitude and type. Nothing is added yet.
3. Press *Add*, or Enter in the route.

- **Begins** is where the first one is. It suggests a place: before the first fix of the arrival, or where the flight comes into the area
  of the session. To choose another one, click the route on the map, or choose a fix from the list. In the list you can also type
  `DUB-20` for 20 miles before DUB, `DUB+5` for 5 miles after it, or `40%` of the way.
- **Altitude** shows what the flight plan gives it there. When you write another one, the aircraft keeps that until you change it.
- **Aircraft** is *Any that fits*: type, airline and callsign go with the route. **How many** and **Spacing** put several one behind the other.
- **Used before** has your last six routes.
- Below the route it says which names the navigation data does not have, and when somebody else is in the way. The new aircraft then begins
  further back.

#### The map of the sweatbox

The wheel, or + and - while nothing is typed, zooms. Dragging moves the map. At its upper right corner *Airport* shows the airport,
*All aircraft* everything that flies, too, and *Layers* the [airports of the world](#all-airports-on-the-map) and what is
[known of the airspace](#routes-on-the-map).

- <a id="all-airports-on-the-map"></a>**All airports of the world** are small circles. The brightest are large airports, then those with a
  tower, then those with taxiways. The faintest have only a runway. Where circles would lie on each other the larger airport stays: zoom in,
  and the others come. The pointer on a circle shows the airport's code. **Double-click it to go there:** you only look at it then, and nobody
  works it. *Layers*, then *Airports*, switches the circles off and on. They are on at first, and the window remembers what you chose. The
  server sends where they are, so there are none on a server that has only the airports of its library, or one that is older. The line below
  *Airports* says so.
- **Zoom in on an airport** and its runways and taxiways are loaded. From then on until they are there the map says *Loading KSFO...*, and
  something goes round at its circle. What you zoom in on with the wheel is what the pointer is on, else the airport in the middle of the
  map. If the server has no layout of it, or does not give it to you, the window says so.
- **A session at several airports** has all of them on one map. From far away each is a small ring with its code. Below the code is how many
  aircraft are there, in amber how many of them wait for you, or *runs by itself*. A ring without a dot has no layout yet. Aircraft on the
  ground are counted at the ring, those in the air are on the map. An airport where nobody is has no ring where there is no room for its
  code, and a small one shows only on a map that is less than 150 NM across. **Double-click a ring** to go there. From near, every airport
  in view is drawn to scale, and what you click belongs to the airport that it is part of.
- **The airport that the map is at** has the names of stands, taxiways and runways, the others in view only their code. The
  button at the top says [which one that is](#the-airports-of-a-session), and *Airport* on the map shows all of it. It changes when that
  airport is out of view and another one is in the middle, or when you look at an approach to another one. Routes on the ground are always
  over the airport where the selected aircraft is.
- **Labels.** In the air an aircraft has its altitude in hundreds of feet, an arrow to the altitude it was told while that is another one,
  and its speed: `025→050 210`. One that waits for you says what for, in amber. The others on the ground have only their callsign, and
  the rest under the pointer or when they are selected.
- **Colours.** Green is what was told, blue what is being chosen, amber what waits for you or holds short, red what was refused. The
  number of the runway that the selected aircraft was told is green, too.
- **Names.** Stands are dots. Their outlines and names show from near, under the pointer, and while you choose a route, a push back or a
  place for a new aircraft. The names of holding points do the same. A taxiway has its name once on each stretch in view.
  No name is half behind the banner, the buttons or the scale, and only the names of its own taxiways are on the route that you see.
- **A click** on an aircraft or on its label selects it. Where several are on top of each other it takes the nearest, and another click
  at the same place the next one. The ring under the pointer shows which one it will be. A right-click on an aircraft is for that one, whatever is
  selected.
- **When a click is for something else**, such as a taxi route or a fix, a banner at the top says what to click and how long the route
  is or why it cannot be. *Send* there is the same as Enter, *Cancel* the same as Esc.
- **An instruction that names another aircraft**, such as *Give way to…* and *Follow…*: click that aircraft, its label or its row in the
  list. It gets a blue ring, a thin line leads to it, and the selection does not change. Another click chooses another one, a double-click
  sends. Those that cannot be meant are faint: parked ones, and those in the air for one on the ground. Behind the callsign can be a
  route: type `taxi`, and click it as always.
- **An aircraft that waits behind another one** has a thin green line to that one while it is selected.

#### Navigation data

One instructor does this once, and the server has it: for every airport, for all instructors, until somebody imports a newer cycle.
Press *Session*, then *Navigation data*. No session has to be open for it. Where a session has none, *Layers* on the map leads there, too.

**From Navigraph** you need one file: **`xplane12-native-2613-r1.zip`**, the zip file for X-Plane 12. The numbers in its name are the cycle and
change with it. You do not need X-Plane for this, and you do not have to unpack the file.

1. Press *Choose file...*. The dialog begins in your folder *Downloads*. The right file is at the top, marked *choose this one*: press Enter.
2. That is all. The data of the whole world is imported at once and goes to the server, and the sessions use it. That takes one to two
   minutes, and the page shows how far it is.

- **You have the zip files for all programs in one folder?** Drop that folder on the window. It finds the right one.
- **You chose another one of them?** The page says so, and has a button to import the right one if it is in the same folder.
- **Your browser has unpacked it?** Choose the file `earth_fix.dat` in the folder `xplane12-native-2613-r1`, which the dialog marks as well.
- **It came in one large file that ends in `.7z`?** Unpack that one first.
- `xplane11-native-2613-r1.zip` works, too. The files for other programs do not.

**From X-Plane on this computer:** the page lists its installations of version 11 and 12, with the data that you added to them first. Press
*Import* beside the one to use. A click on its row only reads it, and says what is in it.

**From another source:** *Choose file...* also takes a zip or a file in ARINC 424 format, such as the free one of the FAA. You can drop any of these
files and folders on the window, too. It says what it found, and you press *Import* beside it.

The page says until when the data is valid. Expired data works too. For the next cycle, download the new file and choose it in the same way.
It takes the place of the one on the server.

- **All instructors on the server can use it.** Whether you may pass your data on to them is for you to check
  ([the licence](sweatbox.md#navigation-data)).
- **On this computer** the sets are in the folder `navdata` beside `sweatbox.conf`, readable by you alone. There are at most 24 of them and
  64 MB: the one that was used longest ago goes first. *Remove* deletes one here. *Use* sends it to the server, if that does not have it. *Delete*
  deletes the file on the server, for all: whoever imported it and administrators can do that.
- **What your map shows** is your own set, if it is of the session's cycle. Otherwise the window gets the file from the server, once, and has it until it
  is closed.
- **A server of an older release** cannot take it: the page says that it needs an update.

#### Routes on the ground

Select an aircraft on the ground, or one that lands, and the map shows the way it was told:

| Line | Meaning |
|---|---|
| green | the way it is on now |
| green, dashed | what it does after that: the taxi route behind a push back, or behind the landing |
| two thin lines | tail first: a tug pushes it there. Its outline shows how it will stand |
| blue | what a command would do, before you give it |
| white | what a click here would add |

A bar across a line is where it will hold short. After *Send* the blue line stays until the server has the route, and then it is green. It
is there while the session is paused, while the aircraft holds, and for every operator. What a new route replaces fades while you choose
it. An arrival that has not chosen yet where to leave the runway can turn off somewhere else: then the dashed line changes to begin
there. An older server says nothing about the way behind a push back or a landing: there the window shows the routes that you sent
yourself, and not those of other operators.

#### Routes on the map

Select an aircraft in the air, and the map shows the way it will fly, as the server works it out: with its turns, arcs and holds.

| Line | Meaning |
|---|---|
| green, wide and bright | what it flies now |
| green, thinner | what comes after that |
| long dashes | an approach that it expects and is not cleared for, or a flight plan that it does not follow now |
| short dashes, faint | the missed approach. It shows within 10 miles of the runway, and when you point at it in the list |
| amber dots | a gap in the flight plan: you have to give a heading or *Direct to* |
| blue | what a command would do, before you give it. What it replaces fades, and what stays the same stays green |

The symbols are those of charts: a star with four points for a waypoint, the same in a circle when it has to be flown over, a triangle for other
fixes, a hexagon for a VOR, a dotted ring for an NDB, a cross with wide arms for the final approach fix. The next one is filled. Under a name
are its limits: a line under an altitude means at or above, a line over it at or below, both mean exactly that or between the two. `250K` is
a speed of 250 knots. The next fixes have all of it, those farther on only their names. Zoom in or point at one to see the rest.

*Layers*, over the map, switches on what else there is: *Fixes*, *Navaids*, *Airways* and *Procedures*. These four are off at first.

- **Direct to a fix:** drag from the aircraft to the fix. Or press *Direct to...* and click the fix. A double-click also sends it. From
  the fix it goes on along its flight plan, also when the fix is not in it. The blue line shows where.
- **A right-click on a fix** has more: hold there, cross at an altitude, report there, end the route there. *Direct
  only* flies to the fix and no farther: then it stays on its heading, and the list keeps the rest of the plan, faint, for *On course*.
- A click where there is no fix sends nothing.

*Flight plan*, at the right below the buttons, has everything about the route:

- **The route as text**, which you can change at any time.
- **Departure, arrival and approach** are buttons that read like the clearance, such as *LUMI2R from LUMIX*. Press one to choose
  another. Resting the pointer on a choice draws it on the map. For an approach choose the runway, the kind, and where it begins, or *Vectors*.
  Before the departure they are there too, for the destination: file a route that ends with it, then choose. *Automatic* begins the approach where
  that fits the route best. What you chose stays when the route or the SID changes.
- **Top altitude**, in the list of departures, is how high aircraft climb on the departure that this one has, and where that number is
  from. Another number and Enter set it for all aircraft on that departure (`topalt lumi 14000`); an empty field and Enter take that back.
- **The legs**, with limits, miles and minutes. Point at one to find it on the map. Click it for *Direct to*, *Hold there*, *Cross at* and the
  others. A click on the name of a part, such as *Missed approach*, closes or opens it.

When an aircraft is off its flight plan, *On course* brings it back. Rest the pointer on it: the map shows in blue the way to the fix
where it joins, and fades what it leaves out. *As filed* also gives it the altitudes and speeds of its plan. An aircraft on final to
land follows its plan, so there it is not offered. The line at the bottom completes the names of fixes,
airways and procedures.

When the connection breaks, the session goes on, on the server. The window shows what it knew, greyed, and takes no commands until it is
connected again, which it does by itself. Before it closes, the window asks about files you have not saved.

| Option of `--sweatbox` | Meaning |
|---|---|
| `--link URL`, `--cid N` and the others for an account | the network, as for a map. Without `--link` there are only the editors |
| `--tab control\|scenario\|airport` | what to begin with: the session, or one of the editors |
| `FILE...` | airports and scenarios to open, up to eight |

## The sweatbox in a terminal

`openfsd-client --sweatbox-cli` is the sweatbox without a window, for people who like a terminal and for scripts. It
takes the same commands ([all of them](sweatbox-commands.md)). Without options it uses the network and account chosen in the launcher.

```text
$ openfsd-client --sweatbox-cli                        type commands; Tab completes, Up brings back
$ openfsd-client --sweatbox-cli -c 'scenario EIDW morning; un'
$ openfsd-client --sweatbox-cli exercise.txt           one command a line
$ echo 'list' | openfsd-client --sweatbox-cli --json
```

A few words are the terminal's own:

| Word | Does |
|---|---|
| `put FILE [as NAME]` | sends an airport, a scenario or navigation data to the server (also `upload` and `send`). An X-Plane folder, a zip or an ARINC 424 file is read, and the server gets the [navigation data](#navigation-data) in it, for all instructors |
| `use FILE [as NAME]` | sends it and loads it into the session (also `load`) |
| `get airport\|scenario\|saved\|navdata NAME [as FILE]` | fetches a file from the server (also `download`). It is written as `.apt` or `.air` when `FILE` ends so |
| `watch [WORD\|off]` | shows the aircraft live, all of them or those with this word. Who waits for you is on top, the longest first |
| `wait SECONDS [for WORD]` | waits, at most until an aircraft has all these words, as in `wait 90 for EIN123 holding short`. `for no WORD`: until none has |
| `run FILE` | gives the commands in a file |
| `quit` | ends the terminal (also `exit` with nothing behind it). The session goes on |

`EIN123,` alone chooses an aircraft, and what follows is for it until you choose another. `wait` counts real seconds, also
while the session is paused.

| Option | Meaning |
|---|---|
| `-c 'CMD; CMD'` | give these commands and end |
| `-k` | go on with the next line after a refused command. Without it a script ends there. The rest of the same line, after a `;`, is never done |
| `--json` | every event as one line of JSON |
| `--network TITLE` | another of the launcher's networks |
| `--link URL`, `--cid N` | a network and account that the launcher does not have |
| `--label CALLSIGN` | the callsign shown to others |
| `--password-env VAR`, `--password-stdin` | the password, needed once. This computer's key signs in from then on |
| `--config DIR` | the settings directory |
| `--verbose` | the log on standard error |

| Exit code | |
|---|---|
| 0 | done |
| 1 | a command was refused, or a file has errors |
| 2 | the program was not called as it should be |
| 3 | this account may not use the sweatbox, or it is off, or the server has none |
| 4 | no connection |
| 130 | interrupted |

A server takes only so many logins a minute from one address, so give a script many commands rather than starting the
program for each.

**With `--json`** each line is an object with an `event`:

| `event` | |
|---|---|
| `ready` | signed in, and commands are taken. In its place `off`, `forbidden` or `unsupported`, when the sweatbox cannot be used |
| `sent` | a command as it went out, with its number in `id` |
| `reply`, `done`, `error` | a line of its answer, its end, or why it was refused. `id` is the number of the command. In a script `source` and `line` say where that is |
| `report`, `command`, `notice` | what a pilot reports, what another operator commands, what the server says |
| `aircraft`, `gone` | an aircraft that is new or has changed, while `watch` is on, and one that has left. `speed_kt` is its speed over the ground, `airspeed_kt` the indicated one, in the air. `clearance` is its IFR clearance in the words of `clr`. `waits` is true for one that waits for you, and `behind` is whom one stands behind, or is to land behind |
| `session` | the session you are in. `"id":0` is none: you have not joined one. `wind` is that on the ground, such as `270/15G25` |
| `sessions`, `files` | what there is on the server |
| `written` | a file from `get` is on the disk |
| `lost` | the connection broke. It is tried again |
| `note` | which word of its own the terminal took another one for |

**Without a network** it works on files:

| Command | Does |
|---|---|
| `check FILE...` | says what is wrong in airports and scenarios, with the line. Exit code 1 when there are errors |
| `convert IN OUT [AIRPORT]` | from openfsd's formats to TWRTrainer's and back |
| `route AIRPORT FROM PATH` | where `taxi PATH` leads from a stand, a runway or a position, and where it holds short |
| `airport CODE --aptdat FILE -o OUT` | makes an airport from X-Plane's `apt.dat` |

**On Windows** `openfsd-client.exe` is a window program, so a Command Prompt does not wait for it: started there without commands,
the terminal opens a console window of its own. To give commands and wait for the end, write
`start /wait "" openfsd-client.exe --sweatbox-cli -c "list"`; then `%ERRORLEVEL%` has the exit code.

## How it works

The code is in three layers under `src/gui/`. Only the window layer knows about windows or OpenGL.

**A process for each window.** `openfsd-client` is one program. By itself it runs the launcher
(`launcher.c`); with `--map` it runs a map window (`mapwin.c`), and with `--sweatbox` a sweatbox window
(`sbxwin.c`), which the launcher starts and follows in the same way. *Open map* starts the program again
with `--map`, the network's settings on the command line and the password on its standard input
(never on a command line or in the environment). The launcher then follows the map through its
status file and sends it `show` and `close` (*Settings and keys*). A map that crashes takes only
its own window; the launcher, other maps and your clients go on. Passwords stay the launcher's
business: when a map reports that a login with a typed password worked, the launcher keeps the
password in the key store if the network says so.

| File | Does | Tested by |
|---|---|---|
| `model.c` | The view model: everything the window shows, built from client core events. That covers status, traffic and shown positions, controller frequencies, selection, flight plans, search results, chat channels and the log. It also holds the map's math: an orthographic (globe) projection centred on the view, pan and zoom, picking, data block placement and redraw pacing. No I/O, clock or threads | `tests/unit/test_gui_model.c` |
| `geo.c`, `geo_data.c` | the base map: coastlines and land borders at three levels of detail, which chunks are in view, projecting, cutting lines at the horizon and the viewport's edges, thinning. `geo_data.c` holds the data, compiled in from `third_party/naturalearth/geo.bin`. No I/O, clock or threads | `tests/unit/test_gui_geo.c` |
| `settings.c`, `png.c` | the settings file and the device key; a PNG writer for `--screenshot` (no zlib) | `test_gui_model.c` |
| `session.c` | One client core (`src/client`) on a UDP socket and an event loop. It logs in as an observer, feeds events and each frame's positions into the model, and does the window's actions | `tests/unit/test_gui_session.c`, against a real server |
| `scope.c` | which part of the world the map asks the server for (*The observer's view*). No I/O; time passed in | `tests/unit/test_gui_scope.c` |
| `mapstat.c` | the map's status and command files: paths, the status as JSON and back, commands. No I/O | `tests/unit/test_gui_mapstat.c` |
| `widgets.c` | the look: colours, the Nuklear style, and the widgets both windows use (buttons, fields with hints, a password field, tabs, rows, cards, pills) | the screenshots |
| `ui_launcher.c`, `ui_map.c` | the two windows' screens, in Nuklear: they read the model and the launcher's state, and ask for what the user does | the screenshots |
| `fonts.c` | the fonts, compiled in from `third_party/fonts/` | |
| `backend_glfw.c` | the window, input, HiDPI, fonts and OpenGL drawing; the only file with platform or GL code | the smoke test below |
| `main.c` | options; runs the launcher or a map | |
| `launcher.c` | the launcher: settings, the key store, starting maps and clients and following them, updates | `tests/gui/launcher.sh` |
| `request.c` | join links and requests from a second start, and how a link stands to the saved networks. No I/O | `tests/unit/test_gui_clients.c` |
| `signin.c` | one login to check an account, in a process of its own (`--sign-in`) | `tests/gui/launcher.sh` |
| `adapters.c`, `clistat.c` | the six clients and how each is found; a client's row: its state, words and button. No I/O | `tests/unit/test_gui_clients.c` |
| `clients.c` | finds the clients, starts their adapters and reads what they say | `make clients-check` |
| `adchan.c`, `fetch.c` | the release's list of adapters and the adapters on this computer; downloads with `curl` | `make clients-check`, `make adapters-check` |
| `voiceset.c` | the voice page without its drawing: `voice.conf`, the sound devices, the tests, the push-to-talk keys. Devices are opened, listed and closed on a thread of their own (`src/audio/`), so nothing waits for a sound driver while the window draws | `tests/unit/test_gui_voice.c`, with files in place of devices |
| `ui_voice.c` | that page, in Nuklear | the screenshots |
| `mapwin.c` | a map window: its session, its status file, the main loop | |
| `sbxwin.c`, `ui_sbx.c` | the sweatbox window: the process, and what the session and the editors share: the row at the top, status line, questions, opening files and settings | `make sbx-check` |
| `ui_sbxctl.c`, `ui_sbxbar.c`, `ui_sbxmap.c`, `ui_sbxlist.c`, `ui_sbxpanel.c`, `ui_sbxclear.c`, `ui_sbxmenu.c`, `ui_sbxadd.c`, `ui_sbxlog.c`, `ui_sbxside.c`, `ui_sbxdesk.c` | the session with its command line, the row at the top and its menus, its map, its list, the aircraft selected, the menu with all instructions for it, adding aircraft, the messages, what those share, its pages for sessions and files | `make sbx-check` (`sbxui_frame.c`: how it is laid out), `tests/gui/live.sh` |
| `sbxctl.c`, `sbxview.c`, `sbxroute.c`, `sbxadd.c` | what they and the terminal work out: the list, completion; the map's view; the taxi route by clicks and by drawing; what is likely in the form for new aircraft, and its commands. No I/O | `tests/unit/test_gui_sbxctl.c`, `test_gui_sbxview.c`, `test_gui_sbxadd.c` |
| `sbxclear.c` | the form for the IFR clearance: what it begins with, the command that comes of it, what the aircraft does with that. No I/O | `tests/unit/test_gui_sbxclear.c`, and `make sbx-check` |
| `sbxact.c` | what can be said to an aircraft now: the buttons, the menu, numbers and instructions in one line. Never what the simulation refuses. No I/O | `tests/unit/test_gui_sbxact.c`, and `make sbx-check`, which says all of it to the real simulation |
| `sbxpose.c` | where the map draws each aircraft: the motion contract's model from its newest record, blended from the one before. No I/O | `tests/unit/test_sbx_motion.c`: flights of the real simulation at 60 frames a second, compared with the simulation |
| `sbxplace.c` | finds airports by code or name, in the session and in what the server found; and which one somebody looks at. No I/O | `tests/unit/test_gui_sbxplace.c` |
| `ui_sbxplace.c`, `sbxground.c`, `ui_sbxground.c` | the airport's button, its list and the field of the first page; the session's airports, read as they come; the aircraft's own one, and going to one with the map | `make sbx-check` (`sbxui_world.c`: sessions of one and of five airports, and how many clicks each task takes) |
| `sbxdots.c` | all airports of the world: which of them have room at a scale, and which one somebody looks at. No I/O | `tests/unit/test_gui_sbxdots.c` |
| `ui_sbxdots.c` | the same as circles on the map, and the layer's switch | `make sbx-check` (`sbxui_places.c`) |
| `ui_sbxwait.c` | what was asked of the server and is not here yet, and how that looks: on the button, below the field, on the map | `make sbx-check` (`sbxui_busy.c`: a server that is slow, that refuses, that is silent) |
| `sbxcanvas.c` | a map to scale of all airports of a session, or of one for the editors | `make sbx-check` (`sbxui_places.c`: several airports) |
| `ui_sbxair*.c`, `airedit.c`, `ui_sbxapt.c`, `aptedit.c`, `edkit.c`, `eddoc.c`, `edsave.c` | the editors: their screens, the documents with undo (`airedit.c`, `aptedit.c`: no I/O), and what both share | `make sbx-check`, `test_gui_airedit.c`, `test_gui_aptedit.c` |
| `filebox.c`, `filelist.c` | the dialog to open and save files, and its lists | `make sbx-check`, `test_gui_filelist.c` |
| `sbxcli.c`, `sbxterm.c`, `sbxfiles.c`, `lineedit.c` | the terminal: its loop, what it prints, its work on files alone, the line being typed | `tests/gui/cli.py`, `test_gui_sbxterm.c` |
| `update.c` | updates, the pure half: version order, channels, picking the release from GitHub's list, reading and checking a signed manifest | `tests/unit/test_gui_update.c` |
| `updater.c`, `platform.c` | updates, the rest: runs `curl` as a child process polled from the main loop (no threads), checks the download, swaps the program; `platform.c` has the processes, files and paths for POSIX and Win32 | the update drills below |

**One thread.** The client core has no threads, so the window's thread runs it. (The launcher has one more
while the voice page is used, for the sound devices.) Each pass of the
main loop does three things. It waits for window events for at most 15 ms. It runs the network loop
without blocking. Then it draws, but only if something changed. A change is input, something the
model shows (a message, a login, traffic entering or leaving), or motion. The motion interval is how
long the fastest aircraft on the screen takes to move half a pixel, between 16 ms and 1 s. Frames
are capped at 60 a second. With traffic moving at normal zoom the client draws a few frames a
second. With nothing moving it draws once a second for the footer. On the development Mac it
used about 1.5 % of one core while watching 24 aircraft.

**Smooth motion.** The model does not extrapolate on its own. Each frame, `session.c` asks the
client core for every aircraft's blended pose at that instant (`v2c_pose`): the motion contract's
model ([v2 motion](protocol-v2-motion.md)) run forward from the newest state, blended from the
previous one. So aircraft glide between the server's snapshots rather than jump.

**The observer's view.** An observer has no aircraft, so the map tells the server which part of the world it
wants: a circle, with its radius in `ATC_CONFIG` (facility OBS) and its centre in `VIS_CENTER` (index 0). One
rule holds for it (`scope.c`): *the circle holds everything that the map shows, at every moment, on the server
too*. What the server drops from the circle goes from the map, and it comes back only with the server's next
round, so a circle that is too small for a moment makes aircraft vanish.

- **At rest** the circle reaches about a tenth past the map's corners, and no message is sent.
- **When the map no longer fits**, zoomed out or moved, the client asks for a new circle at once, around the
  map's centre and twice as wide as the map. So most steps of the wheel and most of a drag need no message,
  and there are at most four changes a second.
- **Smaller** it gets only when the map has not been zoomed for 3 s. While the map still moves, by dragging or
  by following an aircraft, the circle stays twice as wide.
- **The order**: larger first and then moved, or moved first and then smaller. Both messages are in the
  reliable stream, which keeps their order.

The session also keeps its own position at the circle's centre, standing still. That goes by datagram, and a
session that nobody looks at may send one only about every ten seconds, so the map does not rely on it.
Servers of one network do share their aircraft by it, so the circle gets smaller only as far as it holds the
map from there too. The server limits the radius to 1500 nm: on a map with a radius of more than 1364 nm,
aircraft farther from the centre than that can be missing. The server refreshes what is within 100 nm of
the centre at least every 12 s, and what is farther away every 60 s, or sooner when it turns or climbs
([demand and tiers](protocol-v2-motion.md#demand-and-tiers)). The blended poses keep the map moving in
between.

**The globe.** The map is an orthographic projection: the earth as seen from far away, so
zooming out ends with the whole globe in view, round, with only its near side drawn. Distances
from the centre are true near the centre and shrink toward the globe's edge (a point *d* nm away
is *R* sin(*d*/*R*) out, *R* the earth's radius), so range rings bunch up near the edge. The range
in the corner and in `--range` is the great-circle distance to the nearer edge of the map. Zooming
holds the point under the pointer still; off the globe, or near its edge, it zooms about the centre
instead, so the globe does not spin.

**Coastlines and borders.** `tools/naturalearth.py` packs Natural Earth 5.1.2's coastlines and land
borders at 1:110m, 1:50m and 1:10m (about 29,000, 90,000 and 490,000 points, with long segments
split every 0.25°) into 2.6 MB of delta-coded varints, `third_party/naturalearth/geo.bin`. The
build compiles it into the client with `tools/embed.c`. At start the client turns the points into
unit vectors and cuts the lines into chunks of at most 64 points. Each chunk has a cap on the
sphere, the circle that holds it. Each frame:

1. **Pick the level** by scale: 1:110m below 0.15 pixels per nm, 1:50m below 1.5, 1:10m above
   that.
2. **Skip chunks out of view.** A chunk is skipped when its cap misses the view's cap: the circle
   out to the farthest corner, at most the horizon.
3. **Draw the rest.** The client projects the points and cuts the lines at the horizon and at the
   map's edges. It drops any point within a pixel of the last one kept.

Zoomed out on the whole globe it draws about 10,000 points; zoomed in it draws only what is on
the screen.

**HiDPI and fonts.** The interface works in logical units, which are framebuffer pixels divided by
the window's scale. The fonts (Inter for text, JetBrains Mono for data blocks and routes, from
`third_party/fonts/`) are baked at the real pixel density, so text is sharp on Retina and on scaled
Windows screens. Windows can be resized, down to 760×520 (the launcher) and 800×520 (a map).

## Tests

- `test_gui_model.c` (`make test`, `make asan`) checks the following:
  - Projection round trips for six centres (the pole, the date line, the equator), 24 bearings
    and six distances out to the horizon. Screen distances (*R* sin(*d*/*R*)) and north-up are
    checked too, and the far side has no position.
  - Ranges round-trip up to the horizon and past it (the whole globe in view). A point off the
    globe unprojects to its edge and says so.
  - Zooming with the pointer off the globe keeps the centre.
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
- `test_gui_geo.c` (`make test`, `make asan`) checks the following:
  - A small data set loads into the expected chunks and levels.
  - Every truncation of the data, a trailing byte, bad magic, level or kind, a line of one point
    and a latitude past the pole are refused.
  - The packed Natural Earth data loads, with each level finer than the one before.
  - Lines show where they should: coast at the Strait of Dover at every level, coast and no border at
    Dublin Airport, borders and no coast at Basel, and nothing in the middle of Ireland at 15 nm
    or in the middle of the Pacific.
  - Every point drawn is inside the viewport, and on the globe's near side when it is whole or
    seen edge on.
  - Thinning keeps a 300 nm view far under the level's points, and the level never gets coarser
    as the map zooms in.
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
- `test_gui_scope.c` (`make test`, `make asan`) runs a real server and the client core on the simulated
  network, without loss and with 80 ms delay and 2 % loss, and draws 60 frames a second. It checks the following:
  - No aircraft inside the map vanishes while the wheel zooms in and out, while the map is dragged, and on a
    jump to an aircraft. Those that come into view are there within a bound.
  - There are fewer messages than steps of the wheel, none at rest, and the server refuses none.
  - An aircraft that logs off during a zoom goes at once.
- `test_gui_mapstat.c` (`make test`, `make asan`) checks the status file's path, a status round
  trip (quotes and newlines in the reason, no login yet), what is refused (not JSON, no state, an
  unknown state), and the commands.
- `test_gui_update.c` (`make test`) checks version order (the same as openfsdctl's), channel
  choice, picking a release (drafts, channels, skipped versions, missing manifests), manifest
  signatures (a changed byte, the wrong key, a different version or platform) and the update lines
  of `client.conf`.
- `test_gui_lang.c` (`make test`) checks which language the client is in, and its lines in `client.conf`.
- `test_gui_clients.c` (`make test`, `make asan`) checks finding each client (registry, installed
  programs, usual folders, none), every state and wording of a client's row, also over the seconds of
  a start, status files, join links and command lines (quotes, extra arguments, control characters,
  near misses), requests between two starts, and the settings for all of it.
- `test_voice_conf.c` and `test_gui_voice.c` (`make test`, `make asan`) check `voice.conf` (every line, bad values,
  lines from later versions, a file that cannot be read) and the voice page without its window: devices that
  come and go, a refused, silent, quiet and distorting microphone, the recording and what is played back,
  and binding keys, mouse and joystick buttons. No test opens a sound device.
- `make clients-check` runs the code that starts adapters against one that follows the contract with
  no client behind it, with and without voice. `make adapters-check` tests how the adapters of a release are built: packages that must be refused,
  signatures and changed files, and the client installing them from a release server on
  loopback. CI runs both.
- `make sbx-check` drives the sweatbox window's real screens without a display: real fonts and widgets,
  scripted mouse and keys, a stand-in for the server. It checks what is sent and what is shown, that no text
  is cut or written over another, and that nothing is lost at a low frame rate, at several sizes and scales.
  `build/sbxui DIR` leaves the pictures in `DIR`. `tests/gui/live.sh [DIR]` does an instructor's work in the
  same window against a real server on this computer: an airport and a scenario from files, an aircraft from
  its stand into the air, the session saved, closed and resumed. `tests/gui/cli.py` does the same for the terminal: scripts,
  pipes, exit codes, `--json`, and a person at a keyboard, on a terminal of its own. `make clients-check` runs all three.
- `tests/gui/console-pack.sh DIR` makes a folder that tries the terminal on Windows's own consoles (`console.ps1`, by hand).
- `tests/gui/launcher.sh DIR` (by hand: it opens windows) walks through the launcher against a real
  server and leaves a screenshot of each step in `DIR/shots`. It presses *Show*, *Close* and *Remove network* and checks which
  window is in front and which processes are gone.
- `tests/gui/windows.ps1` (by hand, on a Windows desktop, as an ordinary user) is the whole way in with
  the real mouse and keyboard: the installer, *Join this network* in a browser, signing in, the
  map, a client's button, a download that breaks off and the button pressed again, a second click on
  a link, the client closed and started again without a download, and the uninstaller. `times.txt`,
  beside the pictures, says when each step showed.
  `tests/gui/windows-pack.sh DIR [ID=DIRECTORY]` makes what it needs, with stand-ins for the adapters
  or with built ones; `DIR --from DIRECTORY` takes exactly the zips that `tools/adapters-build.sh`
  left in `DIRECTORY`, or those of a CI run or a release.
- `make pixelformat-check` compares the choice the vendored GLFW makes on Windows with the original's
  (`third_party/glfw/README.md`).
- **Update drills** (by hand, with a local release server and a test key): a `v8.0.0` client finds
  `v9.0.0`, downloads and checks it, shows the banner and installs it when it closes, on macOS (the
  `.app`) and on Linux (after the tarball's `install.sh`, under Xvfb). A download changed after
  signing, and a manifest signed with another key, are refused and the client stays as it was. On
  Windows (Wine) the installer installs and uninstalls per user, and `platform.c` runs a child
  process, renames the running program aside and starts the new one.
- **Headless smoke test** (Linux, by hand): on Debian 13 with Xvfb and Mesa's llvmpipe, build
  `make client gui-demo`. Run `build/gui-demo --chatter`, then
  `xvfb-run -s '-screen 0 1600x1000x24' ./openfsd-client --map ... --screenshot shot.png
  --exit-after 20`, and look at the PNG. A run covered four things: the connect form; a password
  login with 24 aircraft, EIN100 selected with its flight plan and 122.800 chatter; a second login
  with the device key alone; and an `xwd` capture of the X screen while the client ran. Rendering
  20 s of that in software took 2.7 s of CPU. On macOS the same runs open a real window.

## Limits

- The map is an observer only. To fly or control, start a pilot or controller client
  ([adapters](adapters.md)). It has no voice.
- On macOS and Linux, push-to-talk keys work only while an openfsd window is in front.
- The base map has coastlines and land borders only: no airports, airspace, lakes or rivers.
- Natural Earth draws borders as the line of control in force, which some countries dispute.
- Latin, Greek and Cyrillic text, and a few symbols (dashes, arrows, quotes): other characters show as `?`
  (the glyphs baked from the fonts).
- The password field shows stars, and copying from it copies stars. The launcher's copy is wiped when
  it starts the map (or once it is in the key store); the map's client core keeps one in memory (for
  reconnecting) until it logs off.
