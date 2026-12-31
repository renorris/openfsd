# Client adapters

An **adapter** lets a pilot or controller client you already have use an openfsd network. You start
the client from the [openfsd client](client.md): one button, and it opens signed in to your network.
The adapter goes beside the openfsd client, never into your client's own folder.

## Which clients work

| Client | For | On Windows | On macOS |
|---|---|---|---|
| vPilot | pilots: MSFS, Prepar3D, FSX | Yes, version 3.12.1 | |
| xPilot | pilots: X-Plane | Yes, version 3.0.2 | Yes, version 4.0.0-beta.9 |
| swift | pilots: MSFS, X-Plane, Prepar3D, FlightGear | Yes, version 0.15.170 | Not yet |
| EuroScope | controllers | Yes, version 3.2.14 | |
| vatSys | controllers | Yes, version 1.4.20 | |
| VRC | controllers | Yes, version 1.3.0 | |

An adapter works with the client version in the table and no other. When a
client publishes a new version, the launcher says that it is not supported yet, and the new adapter
installs by itself once there is one.

On Linux, and on macOS for the other clients, the openfsd client has the live traffic map, but there is no
supported way to connect a pilot or controller client. Some networks still open the classic FSD port, 6809. Connecting
there is **[officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)**: your password
crosses the internet unencrypted, nobody helps when it does not work, and it may go away in any
release.

## What is different in your client

Every adapter keeps to this:

- It opens signed in as your account on the network you chose. You are not asked for a CID, password
  or server, and it shows the network's name instead. To use another network or account, change it in
  the openfsd client.
- Pilots connect as they always do. Controllers choose their callsign and position in their own
  client.
- The CID, password and server saved in the client's own settings are not read, sent or changed.
- Started the usual way, without the openfsd client, it is the same as ever, and not on your
  openfsd network. Nothing in its folder is changed.
- Voice works in all of them, on networks that have it: with other people on your network, whichever of these clients
  they use. VATSIM's voice servers are never used.

Only the original program is started. A copy that was patched for an older openfsd server is refused,
and the launcher says to install the client again from its own website.

## What to know about each client

All of this is about a start from the openfsd client. A normal start is the same as ever.

Two simulators often have the same runway at slightly different altitudes. So in all three pilot clients an aircraft near
the ground is shown as high above the ground in your simulator as it is above the ground in its own, and higher up at its true
altitude. In between, one goes over into the other: in vPilot from 450 ft down to 100 ft above the ground, in swift from
500 ft down to the ground, and in xPilot within about two seconds: in version 3.0.2 at 150 ft, or at 30 ft without the landing
gear down, and in version 4.0.0-beta.9 below 100 ft.

- Right after a slope or a cliff in front of the runway an aircraft can still be some feet too high or too low when it
  touches down.
- The other pilot's client has to say how high the ground is there. Where it does not, the aircraft is moved onto your runway
  after it has touched down.

### vPilot

- you connect with a callsign and an aircraft type, and file your flight plan on your network's website;
- loading another flight does not disconnect you. In the simulator's main menu you stay online for a minute;
- when the simulator crashes, vPilot closes as it always does. Others stop seeing you about ten seconds later.
  Be online again within two minutes, with the same callsign, and your session goes on;
- while vPilot says *Reconnecting*, your session is kept: aircraft nearby fly on for 15 seconds, then stand still
  until the connection is back;
- an aircraft whose client does not say what type it is appears after about three seconds, as the model
  you have chosen for unknown types, and changes when its type comes later;
- settings are kept apart from those of a normal start. The first start copies yours, without the account;
- vPilot does not look for a new version of itself. To update it, start it the usual way. The openfsd client
  says so when the new version is not supported yet;
- voice, on networks that have it, uses vPilot's own microphone, output, volumes and push-to-talk: choose them on the
  *Audio* and *Push-To-Talk (PTT)* pages of its settings. COM1 and COM2 follow your radios in the simulator. The sound
  of a radio comes from openfsd in place of vPilot's: *Disable realistic ATC audio effects* turns the radio effects
  off, whatever the openfsd client's *Voice* page says. Without a microphone you can still listen. On a network
  without voice vPilot says so in its messages, and the microphone is closed. When voice comes back, or a supervisor's
  mute ends, while you hold the push-to-talk key, press it again to talk.

On a PC without a sound device vPilot saves no settings in a normal start, until its voice is switched off. In a
start from the openfsd client it has no voice there, and saves them.

### xPilot

- you connect with a callsign and an aircraft type, and file your flight plan on your network's website;
- settings are kept apart from those of a normal start. The first start copies your sound, window and
  simulator settings, without the account;
- xPilot does not look for a new version of itself. To update it, start it the usual way, but only when the
  table above names the new version;
- aircraft models are installed in a normal start;
- voice works on networks that have it. Choose the microphone, headset, speaker, volumes and HF squelch on xPilot's
  own *Audio* page in its settings: they win over what you set in the openfsd client. The push-to-talk key is the one
  you gave xPilot in X-Plane; keys set in the openfsd client do not count. COM1 and COM2 follow the radios of your
  aircraft. The sound of a radio comes from openfsd in place of xPilot's: *Disable Realistic Radio Effects* turns it
  off. *Split Output Audio Channels* is not available with openfsd's voice: you hear each radio in both ears. Without
  a microphone you can still listen. On a network without voice the line under the buttons says so;
- while the line under the buttons says *Reconnecting*, your session is kept: aircraft nearby fly on for
  15 seconds, then stand still until the connection is back;
- when X-Plane closes, others see your aircraft standing for up to a minute. Connect again within it to go on;
- if xPilot ends unexpectedly, start it again from the openfsd client and connect with the same callsign within
  two minutes: your session goes on;
- an aircraft whose client does not say what type it is appears after about three seconds, as xPilot's
  default model.

**On macOS** the adapter is for xPilot 4.0.0-beta.9, on Apple silicon and Intel. xPilot 3 for macOS lets no adapter in.
All of the above is the same, and:

- start xPilot once the usual way first. It installs its plug-in in X-Plane then, and aircraft models;
- *Connect in Shared Cockpit/Observer mode* and `.towerview` work. Nobody sees you then, and you see the aircraft within 100 nautical
  miles of yours in the simulator;
- on the *Audio* page, *Default device* is the one you chose in the openfsd client, or else the one of macOS. Besides
  *Split output audio channels*, *Enable automatic gain control* changes nothing: openfsd's voice brings everybody to
  one loudness by itself;
- macOS may ask whether openfsd or xPilot may use the microphone. Allow it. If it was refused earlier:
  [where to allow it](client.md#voice).

### swift

- if you have never set swift up, its own set-up opens first. swift itself opens when you are done;
- start your simulator before you connect. The aircraft type then fills itself in, and you only enter a callsign;
- you file your flight plan in swift itself. All settings are the same as in a normal start;
- voice, on networks that have it, uses swift's own microphone, output, volumes and push-to-talk. Choose the devices
  and volumes on swift's *Audio setup* page and the push-to-talk key under *Hotkeys* in its settings. COM1 and COM2
  follow your radios in swift, and you transmit on one of them at a time. The sound of a radio comes from openfsd in
  place of swift's: *Disable realistic audio simulation* turns it off, whatever the openfsd client's settings say.
  When voice stops, a supervisor mutes you or you choose another device while you hold the push-to-talk key, press it
  again to go on. On a network without voice the login page says so;
- while the login page says *Reconnecting*, your session is kept: aircraft nearby fly on for 15 seconds, then
  stand still until the connection is back;
- when you close the simulator, swift logs you off after about 20 seconds;
- if swift ends unexpectedly, start it again from the openfsd client and connect with the same callsign within
  two minutes: your session goes on;
- swift does not look for a new version of itself. To update it, start it the usual way, but only when the table
  above names the new version. Its aircraft data is updated as ever;
- this version of swift is 64-bit and does not work with FSX or FS2004.

### EuroScope

- open a sector file, or a profile that names one, before you connect. Without one EuroScope does not know where
  you are: you see no traffic and nobody sees you. When you open one later, the rest follows by itself;
- choose your facility and rating the first time. The callsign, facility, rating, range and INFO lines you last used
  with openfsd are kept apart from those of a normal start. All other settings are the same in both;
- your INFO lines are your ATIS: whoever asks for it gets them. A separate connection for an ATIS station is not
  available;
- voice: on a network that has it, a small window of openfsd's, *Voice (openfsd)*, opens when you connect. *PRIM*,
  *RCV* and *XMT* in *Voice Communication Setup* switch text and voice together; the window switches voice alone. In
  it you receive, transmit and cross-couple each frequency, choose headset or speaker and the volume, see who is
  talking, add a frequency, and run a recording (WAV) as your ATIS. Choose the devices and the push-to-talk key in the
  openfsd client, on its page [*Voice*](client.md#voice). You need a primary frequency to be heard. No antenna sites
  are sent: the network estimates them from your position. On a network without voice the window does not open;
- EuroScope does not look for a new version of itself. Install a new one only when the table above names it;
- when the connection is lost, the *Message* tab says so and your session is kept: aircraft fly on for 15 seconds,
  then stand still until the connection is back. The picture in the toolbar goes on saying *Connected*;
- simulator sessions, several windows that share one connection (proxy) and shift changes are not available.

### vatSys

- settings are kept apart from those of a normal start. The first start copies yours, without the account;
- when the profile has no position for your callsign, open your position from the *Position* menu before you
  connect;
- text and text ATIS work. The ATIS goes out when you press *Broadcast*;
- voice, on networks that have it, uses vatSys's own microphone, headset, speaker, volumes and push-to-talk key. You
  get the frequencies of your sector in the profile, and receive, transmit and cross-couple them in vatSys as always.
  The network places their antennas by your position. The sound of a radio comes from openfsd in place of vatSys's. An
  ATIS with sound is repeated by the network. Without a microphone you can still listen. The lines between controllers
  are not available. On a network without voice the audio window says so, and the microphone is closed. As in vPilot,
  a key held while voice comes back has to be pressed again;
- plug-ins work as always. openfsd does not control what they contact;
- vatSys does not look for a new version of itself. To update it, start it the usual way, but only when the
  table above names the new version. Profile updates work.

### VRC

- install VRC once for each Windows user. Without its settings file it says *Could not read INI file!* and offers
  no profile;
- traffic appears once a sector file is open (*File > Open Sector*), because VRC takes your place from it;
- tick *PRIM* for your frequency in the Communications panel before you send text on the radio;
- voice: on a network that has it, a small window of openfsd's, *Voice (openfsd)*, opens when you connect. *PRIM*,
  *TX* and *RX* in the Communications panel switch text and voice together, and its title shows who is talking; the
  window switches voice alone. In it you receive, transmit and cross-couple each frequency, choose headset or speaker
  and the volume, add a frequency, and run a recording (WAV) as your ATIS. Choose the devices and the push-to-talk key
  in the openfsd client, on its page [*Voice*](client.md#voice). You need a primary frequency to be heard. No antenna
  sites are sent: the network estimates them from your position. On a network without voice the window does not open;
- VRC does not look for a new version of itself;
- while the title says *Reconnecting*, your session is kept: aircraft fly on for 15 seconds, then stand still until
  the connection is back.

## Training aircraft in a controller client

On a network with a [sweatbox](sweatbox.md), EuroScope, vatSys and VRC have a window for it: an instructor opens
airports and scenarios and tells the training aircraft what to do, without another program. To open it:

| Client | What opens it |
|---|---|
| EuroScope | the button **SWEATBOX** at the right of the bar at the top; one row further down if the window is narrow |
| vatSys | **openfsd sweatbox** at the end of the menu bar. If it is not there, make the window wider |
| VRC | **openfsd sweatbox** at the end of the menu bar |

The entry is there while you are connected to a server that has a sweatbox, also when it is switched off or your account may
not use it: the window says so. If you may use it, or switch it on, a message in the client tells you about it once.

From top to bottom the window has:

- **the state of the sweatbox**, with *Turn on* and *Turn off* for administrators, and *Keep on top*;
- **the sessions**: join one, open a new one, leave or close yours, pause it and go on, 30 seconds back or ahead;
- **the files**: load an airport or a scenario from the server, or upload one from this computer (`.airport.json`, `.apt`,
  `.scenario.json`, `.air`, up to 1 MB). What the server found wrong in a file is in the conversation. The small arrow
  saves a file on this computer or deletes it from the server. *Save...* and *Resume* are for whole sessions;
- **the aircraft**, with what each one does and what it was told. Click a heading to sort;
- **buttons for the chosen aircraft**, those that fit what it is doing now. A click with the right mouse button on an
  aircraft has the same;
- **the conversation**, and a line for [commands](sweatbox.md#commands). It offers what can come next: Tab takes it,
  and the arrow keys bring back earlier lines. A command is for the chosen aircraft unless you name another one.

The window can stay open beside the client while you work, and comes back where it was. It closes with the client.
EuroScope fills the screen, so Windows' taskbar covers its command line while another window is in front. Tick
*Keep on top* and click into EuroScope to see both.
Commands as text, on the session's frequency or in a private message, work too ([ways in](sweatbox.md#ways-in)). vatSys tunes
only frequencies of its profile: give the session one of them with `freq`, or write to `SWEATBOX` (*Messages*, *Send*).

## The launch contract

The openfsd client knows nothing about a client's inside, and an adapter nothing about the launcher.
Between them is this contract, the same for all of them. Each adapter has one program, `openfsd-ID.exe`
(vPilot's is `OpenfsdVpilot.exe`), on macOS `openfsd-ID`:

```text
openfsd-ID.exe --join LINK --cid N [--name NAME] [--password-stdin]
               [--p2p off|group|nearby] [--p2p-group CODE] [--network NAME]
               [--state DIR] [--client DIR] [--voice FILE] [--language TAG]
               [--hold SECONDS] [--headless] [--no-dialogs] [-- client options]
```

| Option | Meaning |
|---|---|
| `--join LINK` | the network, as `openfsd://host:port#key` or `openfsd://host#key` |
| `--cid N`, `--name NAME` | the account, and the real name shown to others |
| `--password-stdin` | the password is the first line of standard input, never on the command line. An empty line: none, the adapter's device key signs in |
| `--p2p`, `--p2p-group` | the [peer-to-peer](p2p.md) choice |
| `--network NAME` | what to call the network in the client. It may come from a server or a link, so it is untrusted: plain text, limited in length, no control characters |
| `--state DIR` | the adapter's own directory: its device key, resume state, log and `status.json` |
| `--client DIR` | where the client is installed. On macOS: its app, `/Applications/xPilot.app` |
| `--voice FILE` | the user's settings for voice, [`voice.conf`](client.md#settings-and-keys). The file may not be there yet: then they are the defaults. When it is there and cannot be read, or its folder is missing, the defaults count too, and `voice_error` says so. It is replaced whole when the user changes something, and the adapter follows it. The openfsd client passes this only to adapters of its own release: older ones refuse options they do not know |
| `--language TAG` | the [language](languages.md) that the user chose in the openfsd client, as a BCP 47 tag (`de`, `pt-BR`). Without it the user chose none: the adapter uses the language of their account once it is known, and until then the one of the computer. Like `--voice`, only adapters of the same release get it |
| `--hold SECONDS` | how long the session outlives a client that went away |
| `--headless`, `--no-dialogs` | no window or message box of the adapter's own. The openfsd client always passes both |

`DIR/status.json` is rewritten every second while the client runs:

```json
{"client_connected":true,"online":true,"reconnecting":false,"callsign":"EIN123","stopped":false,"error":"",
 "voice":"ready","voice_error":""}
```

`client_connected` is true once the user has connected in the client, and `online` once the network
has accepted the session. The last write has `"stopped":true`, with the reason in `error` when it did
not end well. Before that, while the client is open and offline, `error` is the reason why, such as a
refused login or an adapter that has stopped working. It is empty again once the network has accepted
a session. An adapter may add fields.

`voice` says how the client stands with voice, and `voice_error` is a sentence for the user when a sound device
that the adapter opens is missing or refused, or the user's settings cannot be read, else empty. The openfsd client shows both while `online` is true:

| `voice` | Meaning |
|---|---|
| `off` | the client has no voice, or runs without it. No fault, and the same as no such field |
| `offline` | it waits for a session |
| `none` | this network has no voice |
| `elsewhere` | another program on this computer has voice for the same account |
| `listen` | the user hears others, and can talk once the position is known |
| `ready` | voice works |
| `muted` | by a supervisor: the user hears others, and is not heard |
| `cut` | the user talked for too long: nothing goes out until the key is let go |

For clients without sound of their own the library opens the devices, and only while they are needed:

| Device | Open while | Closed |
|---|---|---|
| microphone | the session is connected and has voice, and at least one radio transmits | 3 s after the last radio stopped transmitting, so that a change of frequency or from one radio to the other does not close it |
| headset, speaker | the session is connected and has voice | see below |
| all | the user tests the microphone | when the test ends |

When the connection is lost, they close after 10 s, and open again with the next one. When voice is gone (logged off,
a network without voice, another program has it, the adapter stopped), they close at once. The microphone opens when
a radio is set to transmit, not when the key is pressed. Until it gives sound, which takes some microphones a second
or two, a pressed key transmits nothing. What is said in that time is lost, and nothing from before is sent later.

Some clients have a program of their own to run once, such as a first set-up. While that is open and
the client waits for it, the file has `"preparing":true` and a sentence for the user in `message`; at
all other times both are absent. There is no time limit on this.

The openfsd client shows `error` and `message` as one line of plain text, up to about 500 bytes. It
starts nothing while a client is open or being prepared.

`error` and `message` are in the user's [language](languages.md), for the user only: the client never looks for words in
them. When `error` says that a version of a client is not supported, and also that a newer adapter comes by itself, the
optional `"updates_told":true` keeps the openfsd client from saying that a second time.

| Exit code | Meaning |
|---|---|
| 0 | the client ran and closed |
| 2 | wrong usage, the client is not installed, or it runs already |
| 3 | this build of the client is not supported. Nothing was started |
| 4 | the adapter could not start in the client, or had to end it |
| 5 | the client crashed |

The openfsd client removes an old `status.json` before it starts an adapter, so whatever is there
afterwards is from this start.

## Building

The adapters are built from this repository, and every release has them
([The adapters of a release](client.md#the-adapters-of-a-release)):

| Path | Is |
|---|---|
| `src/adapter/` | [the adapter library](#the-adapter-library): a v2 session in typed calls and events |
| `adapters/native/` | the launcher and glue for native Windows clients |
| `adapters/managed/` | the same for .NET clients on Windows |
| `adapters/coreclr/` | the same for .NET clients on macOS |
| `adapters/clients/ID/` | what is specific to one client; `macos/` in it is its adapter for macOS |

`tools/adapters-build.sh VERSION DIR [ID...]` builds the packages into `DIR` on Linux or macOS. `ID` stands for all
that a client has, `ID/windows` and `ID/macos` for one of them. It needs mingw-w64, python3 and the .NET SDK 10 or
later, on Linux also the compiler and signing tool for macOS (`eval "$(tools/macos/tools.sh DIR)"` gets them), and
nothing of the clients. `adapters/clients/ci.sh` runs the tests that
need no client. Each folder in `adapters/clients/`, and `macos/` in it, has:

| File | Is |
|---|---|
| `package.sh OUTDIR VERSION` | builds the adapter's files into `OUTDIR` |
| `supports` | the client versions it works with, separated by spaces |
| `builds` | optional, for a client whose program file does not say the version its users know: `VERSION=WHAT` for each, where `WHAT` is the version the file says, or `#` and the file's size in bytes when it says none. The launcher shows `VERSION` |
| `ships` | optional: further file names the package may have |

## The adapter library

`src/adapter/` is a library for programs that are not openfsd's own: a v2 session in typed calls and
events, without FSD text. Its C interface is one header,
[`adapter.h`](../src/adapter/adapter.h) (the `oa_*` functions). The comment at its top says what a client
can rely on: the order of events, reconnects, callsigns and threads. Ship an adapter with the library it was
built for: `oa_new` refuses an adapter that was built with an incompatible `adapter.h`.

The library runs the session on a thread of its own and does what every client needs:

- login with the password once, then with a device key; resume after a restart; failover. A [planned restart or move](v2-server.md#restarts) of the
  server is no event at all: the adapter stays online, and messages sent meanwhile go out afterwards;
- one unique callsign per peer (a second `BAW123` is `BAW123_2`);
- smooth positions at any frame rate from the motion model, with corrections blended in;
- messages to someone out of view, by callsign;
- peer to peer, if the user chose it.

A client polls it from its own thread:

```c
oa_config cfg;
oa_login lg;
oa_event ev;
char err[128];
oa *k;

oa_config_init(&cfg);
cfg.join_link = "openfsd://host:port#key";
cfg.state_dir = "/path/of/a/private/directory";
cfg.client_name = "Example 1.0";
cfg.wake = on_wake;                /* posts to this thread; calls nothing of the library */
k = oa_new(&cfg, err, sizeof err); /* NULL: err says why */

memset(&lg, 0, sizeof lg);
lg.size = sizeof lg;
lg.role = OA_PILOT;
lg.callsign = "EIN123";
lg.cid = 1000001;
lg.password = "...";
lg.real_name = "Example Pilot";
lg.rating = 1;
oa_connect(k, &lg);

/* after every wake */
memset(&ev, 0, sizeof ev);
ev.size = sizeof ev;
while (oa_next(k, &ev)) {
    switch (ev.type) {
    case OA_EV_PEER_APPEAR: /* ev.peer, ev.pose */ break;
    case OA_EV_PEER_LEAVE: /* ev.session */ break;
    case OA_EV_MESSAGE: /* ev.msg */ break;
    case OA_EV_OFFLINE: /* exactly one for each oa_connect: ev.code, ev.text */ break;
    default: break;
    }
}
```

A pilot client gives its own aircraft to `oa_set_own` with every frame and asks `oa_pose_now` right
before it draws another one. A controller client gives its position and frequencies to
`oa_set_controller`, and sets `cfg.position_ms` to get an `OA_EV_POSITION` for each aircraft that often.
Give the speeds as the simulator has them, from the same frame as the position. The library compares them with
where the aircraft really goes and corrects them, so others see it follow its positions even if the simulator's
earth or axes differ from the network's, or it runs slower or faster than the clock.
Say both again for every login: a new session starts without what was said in the last one. They can be
given before `oa_connect`.

### The language

`cfg.language` is the language that the user reads, as a BCP 47 tag, and `cfg.language_chosen` is 1 when they chose it in the
openfsd client (`--language`). Without a choice, give the computer's language and 0. The library's own texts, such as the
reason in `OA_EV_OFFLINE`, and what the server sends are then in that language. When the user chose none and their account
has another language, the library changes to that one after the login, and says so with `OA_EV_LANGUAGE`: `ev.text` is
the tag of the language of everything from then on, for the adapter's own texts too. Without `cfg.language` all of it is in English.

A client that has a window for the server's [sweatbox](sweatbox.md) says so once with `oa_sweatbox_enable`; without
that, nothing about it is sent. The window then asks for what it shows, from any thread and as often as it likes:
`oa_sweatbox_status` has a number for each list that changes with it, and the others copy the sessions, aircraft,
files and lines of the conversation, or send a command or a file.

### Building it

| Command | Result |
|---|---|
| `make adapter-lib` | `build/adapter/`: static and shared library for this computer |
| `make adapter-windows` | `build/adapter-win32/` and `build/adapter-win64/`: `openfsd_adapter.dll` for x86 and x64, each with its import library `libopenfsd_adapter.dll.a`; the same library with its symbols is in `symbols/` |
| `make adapter-probe` | `build/adapter-probe` |
| `make adapter-probe-windows` | `build/adapter-win64/adapter-probe.exe` |

The DLLs need nothing but Windows' own libraries.

### Another pilot or controller from the command line

`adapter-probe` is a small program on the library that plays another user in tests: commands on standard
input, one JSON object for each event on standard output. All commands are listed at the top of
[`probe.c`](../tests/adapter/probe.c). This one flies at Dublin and writes to the tower:

```
build/adapter-probe --join 'openfsd://host:port#key' <<'END'
connect pilot EIN123 1000001 PASSWORD Example Pilot
wait online
pos 53.42 -6.27 3000 280 180
text EIDW_TWR hello tower
wait text EIDW_TWR 30
disconnect
wait offline
END
```

`make gui-demo` builds `build/gui-demo`, a loopback server with simulated traffic around Dublin to try it
on. It prints its join link; the password of its accounts is `demo`.

## Native Windows clients: the generic part

[`adapters/native/`](../adapters/native) is what every adapter for a native Windows program (x86 or
x64) has in common. It knows no client. A client's own part (which builds it supports, what to hook,
and the code that connects the client to the [adapter library](../src/adapter/adapter.h)) is in
`adapters/clients/ID/native/` and is compiled in by the build script. [`client.h`](../adapters/native/client.h)
is the interface between the two, [`ui.h`](../adapters/native/ui.h) the helpers for the client's windows.

An adapter is one directory: the launcher `openfsd-ID.exe`, the adapter `openfsd-ID.dll`, the library
`openfsd_adapter.dll` and the licence texts. The launcher:

1. finds the client and compares the SHA-256 of its files with the supported builds. If the client has
   a program of its own that must run once first (its set-up), the launcher runs that now, without the
   adapter, and waits for its end; `status.json` then has `"preparing": true` and a sentence for the user in
   `"message"`. This happens with `--headless` too; `--no-prepare` leaves it out;
2. creates its process suspended, with nothing inherited but two pipe ends. It starts in the install directory, or
   in the folder that the client's own shortcut uses, if the client's part names one (`start_in`) and it is there;
3. loads the library and the adapter into it by full path, and hands over the settings on a pipe. The
   password is never on a command line, in the environment or on disk;
4. waits until every hook target is found exactly once, holds the bytes expected there, and every hook is
   installed. If not, it ends the process before the client's first instruction and names the target;
5. lets the client run, and writes `status.json` in the state directory once a second until it ends.

It runs as a normal user, changes no file of the client's and writes nothing in its directory.

| Exit code | |
|---|---|
| 0 | the client ran and ended |
| 2 | wrong options |
| 3 | not a supported build; the message names the supported versions |
| 4 | the adapter could not be loaded, a target was not found, or the adapter had to stop while the client ran |
| 5 | the client crashed |

### Hooks, and what happens when the adapter stops

Every hook has to say what it is. There is no default: a hook that does not say it stops the start.

| Hook | For | Once the adapter is off |
|---|---|---|
| `OAN_GATE` | what connects, logs in, contacts the client's own servers, or reads or writes the account saved in the client | stays closed: calls go to a refusal, never to the client's own function |
| `OAN_PASS` | everything else | back to the original function |
| a dialog with `gate` set (`ui.h`) | windows in which someone could type an account | does not open; an open one closes |

A fault in the adapter's own code does not take the client down. The adapter turns itself off for good and
the session ends, but the client does not become the original program again: the user started it for openfsd,
and its own Connect button would log in to another network with the account saved there. Who tries to connect
is told to close the window and start again from the openfsd client. Everything else in the client goes on, the
log file and `status.json` say what happened, and the exit code is 4 when the client ends.

Something else in the client, such as a plug-in, can take a hook out again without any error. The adapter
looks once a second:

| Found | The adapter |
|---|---|
| the client's own function in the place of a gate | ends the client at once |
| the client's own function in the place of a pass | turns itself off |
| another hook over ours, which may well go on to it | writes one line to the log, and goes on looking |

In the first two cases the log file and what the user reads name the hook, so a report from a user says which
one. Give hooks names that a user can read, such as "connect". Up to a second can pass before the look, and a
pointer hooked at run time in memory of the client's own is not looked at.

A change to a window that does not fit what is found there is logged and skipped.

### The sweatbox's window

[`sweatbox.h`](../adapters/native/sweatbox.h) is a complete window for
[training aircraft](#training-aircraft-in-a-controller-client). A client's own part says that it wants it and which of
the client's menus gets the entry, or where a button for it goes in a client without menus of Windows'. The window runs on a thread of its own and touches nothing of the client, so the
client goes on while a file dialog is open. A fault in it closes this window and nothing else.

### Building and testing one

A client's own part is a directory `ID/native/` with an `adapter.conf`, a `product.c` (the supported builds and
where the client is installed) and the hooks with their code; the top of
[`build.sh`](../adapters/native/build.sh) says what goes where.
[`tests/sample/native`](../adapters/native/tests/sample/native) is a complete one, for a small client of our own.

For a client without voice of its own, `WITH=voice` in `adapter.conf` adds the small voice window. The client's part
gives it the client's list of frequencies and passes the events on; the top of
[`voice.h`](../adapters/native/voice.h) says how. `adapters/native/tests/voicedemo.sh` builds a program that shows the
window with made-up data on Windows.

The adapter library has threads of its own in the client. A fault on one of them, or inside the library on any thread,
turns the adapter off, and from then on a call to the library ends at the `OAN_TRY` it is in. So call the library inside
one, on threads of your own too.

```bash
make adapters-native                                              # the generic part, x86 and x64
adapters/native/build.sh ID OUTDIR VERSION   # one adapter (after make adapter-windows)
adapters/native/ci.sh                                             # all that can be tested without Windows
```

`ci.sh` also builds the tests for Windows, in `build/adapters-native/tests/`: a sample client of our own, an
adapter for it, and `run.exe`, which goes through starts, hooks, faults, refusals, dialogs and ways to end. Copy
the directory of one architecture to a Windows computer and start `run.exe` there, on the desktop of a user who is
signed in: without one, Windows handles windows in another order, and a fault can stay unseen. These tests use a
stand-in for the adapter library and need no network.

To see how a client behaves when its adapter fails, build with `build.sh --test-faults` and set
`OPENFSD_TEST_FAULT` to `before-ready`, `online` or `after-logoff`; or to `library` or `library-locked`, for a fault
on a thread of the adapter library right after the login, the second time while it holds one of the library's locks;
or to `library-voice`, for the same when somebody is heard or the user talks for the first time, so with the sound
devices open; or to `library-late`, where the library fails only when the adapter is already off. With the voice window
(`WITH=voice`) there are also `voice-window`, where the window fails again and again from the first time the user talks
on, `voice-no-window`, where there is none and voice fails without it, `voice-hang`, where voice fails and the sound
devices take 5 s to close, and `library-voice-late`, where the library fails as it is told to close them, with the
adapter already off. Such a build, and one with the stand-in (`--stub`), is marked, and `tools/adapter-check.py` refuses
it for a release.

## .NET clients: the generic part

[`adapters/managed/`](../adapters/managed) is the same for clients written for the .NET Framework: a binding of
the [adapter library](../src/adapter/adapter.h) in C#, the launcher, and what a client's own part needs to hook and
call the client. It knows no client either. A client's own part is one assembly with two classes: `ClientInfo` says
which builds are supported, `ClientGlue` installs the hooks and handles the events.
[`tests/SampleGlue`](../adapters/managed/tests/SampleGlue/Glue.cs) is a complete one, for a small client of our own.

The launcher compares the SHA-256 of the client's program with the supported builds, and runs the original
program in its own process, in a .NET application domain whose base is the client's directory. The hooks are
installed there before the client's first instruction. No file of the client's is changed, and its settings from
openfsd starts are kept apart from those of its normal starts.

Each hook says what it is (`AdapterHost`):

| Hook | For | After a fault in the adapter |
|---|---|---|
| `Gate`, `GateInside` | the client's own ways to a network: its code never runs, whatever the adapter does | refuses, with one sentence if the user clicked |
| `GateWindow`, `AccountWindow` | windows in which someone could type an account | do not open; an open one closes |
| `Pass` | everything else | back to the original |

A gate that cannot be placed means that the client does not start. Once a second the adapter also looks whether
all gates are still in place: a plug-in that uses the same hook library can take everyone's hooks away. The client
is then closed at once, and the user is told why.

The hook library is [Harmony](https://github.com/pardeike/Harmony), in a copy with a name of its own
(`Openfsd.Harmony.dll`, made by [`harmony/`](../adapters/managed/harmony/Program.cs)). A plug-in of the client that
brings a Harmony gets the one it brings, and the two work side by side, also on the same method. That is tested
with Harmony 2.0.4 to 2.4.3. A plug-in with Harmony 1 cannot hook a method that the adapter hooks; it gets an
exception, and the adapter's hook stays.

```bash
adapters/managed/ci.sh        # build it and run what can be tested without Windows
```

The rest needs Windows: copy `build/managed/ci` there and run `run-windows.ps1` in it.

`host.Sweatbox` is the [sweatbox's window](#the-sweatboxs-window) again, with the same rules, for a client with a
`ToolStrip` for a menu bar. A change to one of the two belongs in the other.

## .NET clients on macOS: the generic part

[`adapters/coreclr/`](../adapters/coreclr) is for clients made with today's .NET on macOS. An adapter has four files:
the launcher, a library that the client's own .NET runtime loads before any code of the client runs, the glue in C#, and
the [adapter library](../src/adapter/adapter.h). Each is for Apple silicon and Intel in one. The top of
[`coreclr.h`](../adapters/coreclr/coreclr.h) says how they work together and what a client's own part gives them.

The launcher starts the client only if its program has the SHA-256 of a supported build. No file of the client is
changed, and nothing is switched off in macOS: a client works with this only if it was itself signed so that it may
load the libraries of others.

A client's own part has a list of methods, and for each a method of the glue that runs in its place. Nothing leads back
to the client's own code. So whatever connects, logs in, downloads or contacts the client's own servers is in the list,
and stays closed whatever happens to the adapter. A method that is not found, or cannot be replaced, ends the client
before its first line has run.

Such a client can be one file that has only the parts of .NET that it uses itself. A glue that calls something else
would fail when it gets there, so there are two checks: `tools/members` compares the glue with the client, and
`uses.txt` keeps what was compared, for every build after that.

```bash
adapters/coreclr/build.sh      # one adapter: its top says which options it takes
adapters/coreclr/tests/run.sh  # on a Mac: a sample client of our own, its adapter, and ways to go wrong
```

With xPilot itself, on a Mac that has it (nothing of it is in this repository):

```bash
X=adapters/clients/xpilot/macos
$X/package.sh DIR v0.0.0                                    # the adapter
$X/package.sh DIR2 v0.0.0 --driver $X/tests/Driver.cs       # the same with somebody at its windows, for tests
$X/tests/fits.sh DIR DIR2                                   # does it fit this xPilot? Runs nothing of it
make all adapter-probe
$X/tests/real.py DIR2 --part main                           # also: edges, start, many, launcher
```

`real.py` runs xPilot in a sandbox that reaches nothing but this computer and cannot read or change your xPilot
settings. It has a server of its own, `sim.py` in place of X-Plane, and other pilots and controllers.

## Testing

- `adapter-probe` is another pilot or controller for a test
  ([above](#another-pilot-or-controller-from-the-command-line)).
- `make clients-check` runs the openfsd client's side of the contract against
  `tests/gui/fake-adapter.sh`, an adapter with no client behind it: a flight, a
  refused account, an adapter that refuses at once, and one that fails without a word.
- `tests/adapter/sweatbox-pack.sh DIR` builds what it takes to try the sweatbox's windows on a Windows desktop.
  `sweatbox.ps1` there opens them in the sample clients, presses their buttons, also with a server of its own on
  127.0.0.1, and takes pictures.
- `tests/gui/windows.ps1` goes the whole way on a Windows desktop, from the installer to an open
  client ([client.md](client.md#tests)).
