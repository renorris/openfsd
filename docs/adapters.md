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

## vPilot 3.12.1

### Supported builds

The launcher hashes `vPilot.exe` and starts only a build on this list. Any other build is refused
with exit code 3 and a message that points to `openfsd link`, which works with every vPilot version.

| vPilot | `vPilot.exe` SHA-256 | installer SHA-256 |
|---|---|---|
| 3.12.1 | `c743f204929309db6f49e8b543db2d661ad09c32a2a7bc71fe419c685d244bff` | `528a51bf0e71ada11103314d18a9fc0321afac94e2706f2fb13e0fbf5bb4beaa` |

### What it does

vPilot is a .NET Framework 4.7.2 program that runs as a 32-bit (x86) process. Its code is
obfuscated, so member names change from build to build. The adapter therefore finds every hook
target by **shape**: the types a member takes and returns, the framework methods it calls, and the
literals it uses. Each search must match exactly one member, or the adapter refuses to start and
names what it could not find. The hash pin above keeps it from even trying on a build it has not
been checked against.

**FSD session.** The session class is the one type with a single `Socket` field and a
`void(string, int, bool)` connect method. The adapter patches it with Harmony prefixes:

- **connect** opens a liblink client and raises vPilot's own "connected" event. No socket and no DNS.
- **raw send** (the method that calls `Socket.BeginSend`) passes the line to `olink_client_write`.
- **is-connected** (the method that reads `Socket.Connected`) reports whether liblink holds the
  client.
- **disconnect** (the method that calls `Socket.Shutdown`) closes the liblink client and raises
  "disconnected".
- **liblink's output** goes into vPilot's own receive method, the one its EndReceive callback calls,
  on vPilot's UI thread. vPilot then parses and dispatches it as if it had come from a socket.

**Network manager.** The class that holds the session is patched in three places:

- **Login token.** Its VATSIM login-token request (found by the `auth.vatsim.net` URL in it) is
  replaced. `#AP` carries the password vPilot already holds, as on a plain FSD server, and the link
  checks it against the openfsd account.
- **Server choice.** The "AUTOMATIC" server lookup is skipped.
- **Server list.** It is a single entry, `openfsd`. No status file or server list is fetched.

vPilot's client challenge runs unchanged; liblink answers it as the openfsd server does. The
adapter never reads, stores or logs VATSIM credentials or challenge keys.

**Files vPilot writes.** vPilot writes some files next to `vPilot.exe` while it runs. Under the
adapter they go to the state directory instead, so the install directory stays exactly as installed:

- its log;
- its aircraft-model scan result (`ModelScanResult-<sim>.xml`);
- updates of its model-matching data (`ModelMatchingData.bin`), which starts as a copy of the
  installed file.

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

- `tests/Openfsd.Vpilot.TestSim` replaces vPilot's SimConnect layer with a scripted flight at 5 Hz
  (`flight.txt`) and logs the aircraft vPilot asks it to create.
- The launcher loads it only with `--test-sim FILE` (or `OPENFSD_VPILOT_TEST_SIM=FILE`, for a start
  through the openfsd client's launcher) and the environment variable `OPENFSD_VPILOT_TEST=1`.
- vPilot's simulator detection needs a `UserCfg.opt` fixture that names an empty packages folder.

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

- **vPilot 3.12.1 only.** Other builds need their hook targets checked and their hash added. Until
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

## Other clients

- **VRC and vatSys.** These have no adapter yet; they use `openfsd link`.
- **xPilot.** xPilot is open source, so native v2 support belongs in xPilot itself, as an upstream
  contribution that links liblink or the v2 client core. Nothing has been sent upstream yet.
