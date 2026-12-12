# Client adapters (designed, not started)

[`openfsd link`](link.md) lets any FSD client use a v2 network without changes: the client talks
FSD to a process on its own computer. An **adapter** would go one step further and put the link
inside the client, so users run nothing extra and the client's FSD connection never touches a
socket. This page records the design and what has to happen before work on it may start. **No
adapter code exists, and none may be written until the gates below are passed.**

## Why an adapter

- One program instead of two; nothing to start before the client.
- No loopback TCP port (some users run firewalls or other FSD tools on 6809).
- The adapter can read what the FSD protocol hides (the simulator's real velocities, the exact time
  of each frame) and give the sender filter better input than fixed-rate FSD positions.

## Design

An adapter is a small plug-in or shim per client that loads liblink and replaces the client's FSD
socket with liblink's in-process API ([liblink](link.md#liblink)):

| Client event | Adapter calls |
|---|---|
| the client opens its FSD connection | `olink_client_open(k)` |
| the client writes bytes | `olink_client_write(k, p, n)` |
| liblink has bytes for the client | `cfg.to_client(ud, p, n)`: the adapter feeds them to the client's receive path |
| the client closes the connection | `olink_client_close(k)` |
| liblink ends the session (logoff, kill, refused login) | `cfg.client_closed(ud, reason)`: the adapter reports a closed connection |

liblink runs on its own thread (`olink_start`), so the client's threads only append to its inbox and
never block on the network. Everything else, the FSD server emulation, aliases, the device key, the
sender filter and the position synthesis, is the same code `openfsd link` runs, so an adapter is
only the glue: no protocol logic of its own. The state directory (device key) goes under the
client's settings directory; the P2P question is the client's to ask, in its own UI, and the
answer goes in `cfg.p2p`.

What the glue has to hook differs per client (a .NET assembly for vPilot and vatSys, a native
plug-in API for VRC, the X-Plane plug-in for xPilot). Finding the right hook point needs each
client's code examined.

## Before starting

1. **An owner-approved test environment.** Adapters can only be tested by running the real clients,
   which this project never does on development machines (AGENTS.md). The owner provides a separate
   machine or VM with licensed copies of the clients and a test network, and approves running them
   there.
2. **A separate repository.** Adapter code, any client-specific headers or interface definitions,
   and build files for client SDKs live outside this repository, with their own licence terms. This
   repository ships liblink and its documented ABI only; it never contains client binaries,
   decompiled output or client-specific glue.

## What is needed to start

- Access to the gate 1 environment and the client versions to target.
- The new repository from gate 2, and the liblink release it builds against (`OLINK_ABI` 1).
- For each client: its plug-in or extension mechanism, or the agreed alternative, documented
  in that repository.

liblink already provides what the adapters need: the in-process API, a thread of its own, a log
callback for the host's log, status for a UI (`olink_get_status`), and Windows x64 and x86 DLLs.

## xPilot

xPilot is open source, so it needs no adapter: native v2 support belongs in xPilot itself, as an
upstream contribution. The plan is to offer its maintainers a patch that links liblink (or, better,
the v2 client core directly, which gives it the simulator's real velocities and frame times without
going through FSD), behind a setting, once the v2 protocol is stable. Until then xPilot users run
`openfsd link`. Preparing that contribution is later work; nothing has been sent upstream.
