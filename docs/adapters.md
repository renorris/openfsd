# Client adapters

[`openfsd link`](link.md) lets any FSD client use a v2 network without changes: the client talks
FSD to a process on its own computer. An **adapter** puts the link inside the client instead. Users
then run one program, and the client's FSD traffic never touches a socket: the client's own FSD
session code hands its lines to liblink in the same process, and liblink speaks v2 (UDP) to the
network.

There is one adapter, for **vPilot 3.12.1**, in [`adapters/vpilot/`](../adapters/vpilot). It is
built and tested by CI and published with every release of the openfsd client, which installs,
updates, removes and starts it ([client.md](client.md#programs-and-adapters)). Pilots get it from the
Windows installer (the *vPilot adapter* component) or the client's *Updates and adapters* page.

## How an adapter works

The glue is the same for every client. Only the hook points differ.

| Client event | Adapter calls |
|---|---|
| the client opens its FSD connection | `olink_client_open(k)` |
| the client writes a line | `olink_client_write(k, p, n)` |
| liblink has bytes for the client | `cfg.to_client(ud, p, n)`: the adapter feeds them to the client's receive path |
| the client closes the connection | `olink_client_close(k)` |
| liblink ends the session (logoff, kill, refused login) | `cfg.client_closed(ud, reason)`: the adapter reports a closed connection |

liblink runs on its own thread (`olink_start`), so the client's threads only append to its inbox and
never wait on the network. The adapters do not reimplement anything liblink does: FSD server
emulation, aliases for duplicate labels, the device key, the sender filter, position synthesis,
resume, hold and P2P are all the same code as `openfsd link` ([link.md](link.md)).

## The adapter library

`src/adapter/` is a library for programs that are not openfsd's own: a v2 session in typed calls and
events, without FSD text. Its C interface is one header,
[`adapter.h`](../src/adapter/adapter.h) (the `oa_*` functions). The comment at its top says what a client
can rely on: the order of events, reconnects, callsigns and threads. Ship an adapter with the library it was
built for: `oa_new` refuses an adapter that was built with an incompatible `adapter.h`.

The library runs the session on a thread of its own and does what every client needs:

- login with the password once, then with a device key; resume after a restart; failover;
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

### Building it

| Command | Result |
|---|---|
| `make adapter-lib` | `build/adapter/`: static and shared library for this computer |
| `make adapter-windows` | `build/adapter-win32/` and `build/adapter-win64/`: `openfsd_adapter.dll` for x86 and x64, each with its import library `libopenfsd_adapter.dll.a` |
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

## vPilot 3.12.1

### Supported builds

The launcher hashes `vPilot.exe` and starts only a build on this list. Any other build is refused
with exit code 3 and a message that points to `openfsd link`, which works with every vPilot version.

| vPilot | `vPilot.exe` SHA-256 | installer SHA-256 |
|---|---|---|
| 3.12.1 | `c743f204929309db6f49e8b543db2d661ad09c32a2a7bc71fe419c685d244bff` | `528a51bf0e71ada11103314d18a9fc0321afac94e2706f2fb13e0fbf5bb4beaa` |

### What it does

The adapter runs vPilot with liblink in place of its FSD connection: vPilot's FSD traffic goes to
liblink in memory and never touches a socket. vPilot goes online on the openfsd network instead of
VATSIM; its server list has a single entry, `openfsd`, and `#AP` carries the password vPilot
already holds, which the link checks against the openfsd account. The adapter never reads, stores
or logs VATSIM credentials.

Files vPilot would write next to `vPilot.exe` while it runs (its log, its aircraft-model scan,
updates of its model-matching data) go to the state directory instead, so the install directory
stays exactly as installed.

### The launcher

`OpenfsdVpilot.exe` runs as a normal user, with no elevation, and changes no file of vPilot's. It:

1. finds vPilot (from the installer's registry key, or `%LOCALAPPDATA%\vPilot`) and checks its hash;
2. creates an AppDomain with vPilot's directory as its base and `vPilot.exe.config` as its
   configuration, so vPilot sees the environment it always runs in;
3. loads the adapter into that domain, installs the hooks, and loads `link.dll`;
4. runs vPilot's entry point in that domain with `-novoice -cfg <state>\vPilotConfig.xml`.

The config is a copy of vPilot's, made on first start. Voice is off because AFV is VATSIM's service.

Most pilots never see this program: the openfsd client's launcher starts it
([client.md](client.md#the-launcher)) with *Fly with vPilot*, with `--headless` and the network and
account they saved there, and vPilot comes up at once.

Started by itself, its window asks for the network's join link (`openfsd://host:port#key`) and the
peer-to-peer choice, and shows the link's state and counters. The CID, password and callsign are
then vPilot's own fields; set them in vPilot's settings and Connect dialog as usual. The server to
pick is `openfsd`.

```
OpenfsdVpilot.exe [--join openfsd://host:port#key] [--p2p off|group|nearby] [--p2p-group CODE]
                  [--start] [--vpilot DIR] [--state DIR] [--hold SECONDS] [--no-dialogs]
                  [--headless] [--cid CID [--name NAME] [--password-stdin]] [-- vPilot options]
```

- `--headless` starts vPilot at once with no window of the launcher's own (it needs `--join`).
- `--cid` logs in as that account whatever vPilot's own settings say (liblink's `login_cid`,
  [link.md](link.md)), with the real name `--name`; `--password-stdin` reads its password from the
  first line of standard input. An empty password lets the adapter's device key log in, once it is
  registered. vPilot still picks the callsign and aircraft.
- The state directory, by default `%APPDATA%\openfsd-vpilot` (the openfsd client passes its own
  `vpilot` folder), holds the device key, the resume token, the config copy, `adapter.log`, vPilot's
  log and `status.json`: the link's status, written every second while vPilot runs, and once more
  with `"stopped": true` (and `"error"` if it failed) when it ends. Only one vPilot runs per state
  directory: a second start says so and exits (`running.lock`).
- `--hold` is as for `openfsd link`.
- vPilot's `-voice`, `-host`, `-remote`, `-cfg` and `-serveraddressoverride` are refused.

### Building

The build needs the .NET SDK (8 or later) and PowerShell 7 (`pwsh`), on Windows or Linux; no Visual
Studio. The default `make` never builds the adapter. CI builds it on Linux in every run (the
`adapter-vpilot` job of `c.yml`, with `-Test`) and for every release (`client-windows` in
`release.yml`, which packages it with the client).

```
make liblink-windows                    # on any machine with mingw-w64: build/liblink-win32/link.dll
.\adapters\vpilot\build.ps1 -LinkDll build\liblink-win32\link.dll [-Out DIR] [-Test]
```

- The projects name their runtime (`win7-x86`) so a Linux build restores the same lock files as a
  Windows one.
- `tools/client-dist.sh windows-x86_64 VERSION openfsd-client.exe DIST ADAPTERS` packages
  `ADAPTERS/vpilot` (a build without `-Test`) as `openfsd-adapter-vpilot-windows-x86_64.zip`, puts it
  in the installer and names it in the signed manifest.

- NuGet packages are pinned to exact versions and restored in locked mode from the checked-in
  `packages.lock.json` files: Lib.Harmony 2.3.3 (MIT) and Microsoft.NETFramework.ReferenceAssemblies
  1.0.3 (MIT, build only).
- `-UpdateLock` rewrites the lock files after a deliberate version change.
- Nothing from vPilot is needed to build, and nothing from vPilot is in the repository.

### Testing

vPilot runs only in the dedicated Windows test VM on the test host, and only against
openfsd test servers in that VM (AGENTS.md).

The VM runs Windows Server 2022 (evaluation). Its outbound firewall rules let `vPilot.exe` and
the launcher reach loopback only, and its hosts file sends the VATSIM and vPilot update hostnames
nowhere.

vPilot needs a simulator to go online. The tests use a **synthetic simulator** instead:

- `tests/Openfsd.Vpilot.TestSim` stands in for the simulator with a scripted flight at 5 Hz
  (`flight.txt`) and logs the aircraft vPilot asks it to create.
- The launcher loads it only with `--test-sim FILE` (or `OPENFSD_VPILOT_TEST_SIM=FILE`, for a start
  through the openfsd client's launcher) and the environment variable `OPENFSD_VPILOT_TEST=1`.

`tests/e2e.ps1` is one full run, as the VM's desktop user:

1. Starts an openfsd server on loopback with the plaintext FSD listener off.
2. Prefiles a flight plan through the API.
3. Starts vPilot with the synthetic simulator, and connects it through its own Connect dialog with
   UI Automation (`tests/Openfsd.Vpilot.TestDriver`).
4. Joins three other sessions through `openfsd link` (on ports 7001–7003) with scripted FSD clients:
   a pilot, a controller, and a second pilot under vPilot's own callsign.
5. Exchanges text and has the controller amend the flight plan.
6. Kills and restarts the server.
7. Logs off from vPilot's UI.

`tests/e2e-check.py RUN_DIR` evaluates a run:

- vPilot is online, with no TCP on port 6809 anywhere and only UDP from vPilot's process.
- The others see its flight where the synthetic simulator flew it, moving smoothly, also in the
  minute after the server restart (within 2 nm while the outage is extrapolated, then 0.5 nm).
- Traffic appears in vPilot.
- Text goes both ways, private and on frequency.
- The prefiled plan reaches the controller, and the amendment is stored.
- The duplicate label is shown as `VPT123_2` on both sides, and text to the alias arrives.
- The session resumes after the server restart, with vPilot staying connected.
- The logoff is clean.

The install directory is hashed before and after; it must not change. An unknown build (a copy of
`vPilot.exe` with one byte changed) must be refused with exit code 3.

### Limitations

- **vPilot 3.12.1 only.** Other builds need checking and their hash added. Until
  then they work through `openfsd link`.
- **No voice.** AFV is VATSIM's service, and the launcher starts vPilot with `-novoice`.
- **Flight plans.** vPilot 3.12.1 cannot file flight plans: its Flight Plan button opens VATSIM's
  website, and it ignores received plans. Prefile through the openfsd API or web UI. Controllers see
  and amend the plan as usual.
- vPilot's update check and model-matching download fail, by design, in the test VM. Elsewhere they
  reach vPilot's own servers as they always do.
- Peer-to-peer is the launcher's choice, as for `openfsd link`.
- vPilot's host/remote (shared cockpit) modes are not supported.

### Dependencies

The adapter's own dependencies are MIT-licensed (Harmony, the .NET reference assemblies).

## Native Windows clients: the generic part

[`adapters/native/`](../adapters/native) is what every adapter for a native Windows program (x86 or
x64) has in common. It knows no client. A client's own part (which builds it supports, what to hook,
and the code that connects the client to the [adapter library](../src/adapter/adapter.h)) is kept
outside this repository and is compiled in by the build script. [`client.h`](../adapters/native/client.h)
is the interface between the two, [`ui.h`](../adapters/native/ui.h) the helpers for the client's windows.

An adapter is three files in one directory: the launcher `openfsd-ID.exe`, the adapter `openfsd-ID.dll`
and the library `openfsd_adapter.dll`. The launcher:

1. finds the client and compares the SHA-256 of its files with the supported builds. If the client has
   a program of its own that must run once first (its set-up), the launcher runs that now, without the
   adapter, and waits for its end; `status.json` then has `"preparing": true` and a sentence for the user in
   `"message"`. This happens with `--headless` too; `--no-prepare` leaves it out;
2. creates its process suspended, with nothing inherited but two pipe ends;
3. loads the library and the adapter into it by full path, and hands over the settings on a pipe. The
   password is never on a command line, in the environment or on disk;
4. waits until every hook target is found exactly once, holds the bytes expected there, and every hook is
   installed. If not, it ends the process before the client's first instruction and names the target;
5. lets the client run, and writes `status.json` in the state directory until it ends.

It runs as a normal user, changes no file of the client's and writes nothing in its directory.

| Exit code | |
|---|---|
| 0 | the client ran and ended |
| 2 | wrong options |
| 3 | not a supported build; the message names the supported versions |
| 4 | the adapter could not be loaded, a target was not found, or the adapter had a fault while the client ran |
| 5 | the client crashed |

A fault in the adapter's own code does not take the client down. The adapter turns itself off for good and
the session ends, but the client does not become the original program again: the user started it for openfsd,
and its own Connect button would log in to another network with the account saved there. So nothing connects
any more in that window, the saved account is neither read nor written, and the client's own window for
connecting does not open, so that nobody types a password into it; who tries is told to close the window and
start again from the openfsd app. Everything else in the client goes on, the log file and
`status.json` say what happened, and the exit code is 4 when the client ends. Each hook therefore has to say
whether it is a *gate* (stays closed) or a *pass* (may go back to the original function); there is no default.
A change to a window that does not fit what is found there is logged and skipped.

```bash
make adapters-native                                              # the generic part, x86 and x64
OPENFSD_ADAPTERS_PRIVATE=DIR adapters/native/build.sh ID OUTDIR VERSION   # one adapter (after make adapter-windows)
adapters/native/ci.sh                                             # all that can be tested without Windows
```

`ci.sh` also builds the tests for Windows, in `build/adapters-native/tests/`: a sample client of our own, an
adapter for it, and `run.exe`, which goes through starts, hooks, faults, refusals, dialogs and ways to end. Copy
the directory of one architecture to a Windows computer and start `run.exe` there. These tests use a stand-in for
the adapter library and need no network.

## Other clients

- **VRC and vatSys.** These have no adapter yet; they use `openfsd link`.
- **xPilot.** xPilot is open source, so native v2 support belongs in xPilot itself, as an upstream
  contribution that links liblink or the v2 client core. Nothing has been sent upstream yet.
