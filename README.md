# openfsd

[![license](https://img.shields.io/github/license/renorris/openfsd)](LICENSE)

Run your own network for flight simulator pilots and air traffic controllers: one shared sky,
like VATSIM, on a server you control.

- Pilots and controllers keep the clients they know: **vPilot, xPilot, swift,
  EuroScope, vatSys and VRC**.
- They **talk** to each other over the radios of those clients. It sounds like the real thing: weaker with
  distance, blocked by mountains, crackling on shortwave, and two at once spoil each other.
- Connections are **encrypted**, and survive server restarts and updates without anyone noticing.
- A **website** shows live traffic on a map, and lets you manage users and settings.
- Controllers can train on **aircraft the server flies**, steered by an instructor: the
  [sweatbox](docs/sweatbox.md) ([manual](docs/sweatbox-manual.md)).
- It **updates itself**, safely, and grows from one small server to several around the world.

**Found a bug, or have an idea for a feature?** [Open an issue](https://github.com/renorris/openfsd/issues):
every report and request is welcome, big or small, and you do not need to write any code. For a bug, say
what you did, what happened, and which versions of openfsd and of your pilot or controller client you use.

## Start a server

On a Linux server (Debian, Ubuntu, Fedora, RHEL, Rocky, Alma, Arch or openSUSE, 1 CPU and
512 MB are plenty to start), run:

```sh
curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh | sudo bash
```

A few questions follow (your server's name, how people reach it, an administrator password),
and two minutes later it is running. At the end you get:

- the **website** address, and how to sign in as the administrator;
- the **join link**, which you give to your pilots and controllers;
- the ports to open if your cloud provider has a firewall (UDP 6810 and TCP 8000, or 80 and 443
  with HTTPS).

You can come back to everything later with:

```sh
sudo openfsdctl
```

That opens the console: who is online, users, settings, updates, backups, logs and your
network of servers, all in one place.

**On Windows**, make a folder for the server, open PowerShell in it, and run
([more](docs/install.md#on-windows)):

```powershell
irm https://raw.githubusercontent.com/renorris/openfsd/beta/run-windows.bat -OutFile run-windows.bat; .\run-windows.bat
```

<details>
<summary>Prefer no questions?</summary>

```sh
curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh |
  sudo bash -s -- --yes --server-name MYNET --domain fsd.example.org
```

Every option is in [the install guide](docs/install.md).
</details>

## Get your pilots and controllers connected

Each user needs an account (create them on the website, or in `sudo openfsdctl` under
**Users**). Then:

1. They install the **openfsd client** from the
   [releases page](https://github.com/renorris/openfsd/releases), for Windows, macOS or Linux.
2. They sign in on your network's web page and press **Join this network**, or paste the join link you sent them into the client.
3. They sign in once, and press the button of the pilot or controller client they already have.

The client keeps itself and its adapters up to date. It has a live traffic map too, which works
without any other client.

These clients work on Windows, in these versions:

| Pilots | Version | Controllers | Version |
|---|---|---|---|
| vPilot | 3.12.1 | EuroScope | 3.2.14 |
| xPilot | 3.0.2 | vatSys | 1.4.20 |
| swift | 0.15.170 | VRC | 1.3.0 |

On macOS xPilot works, version 4.0.0-beta.9.

Each opens signed in to your network, without asking for an account, password or server, and with voice.
[Client adapters](docs/adapters.md) says what is different, client by client.

> **Classic FSD connections on port 6809 are officially unsupported.** They send passwords
> unencrypted, nobody helps with them or promises fixes, and they may go away in any release. The port is
> closed to the network on a new server. [What that means](docs/v2-server.md#plaintext-fsd-officially-unsupported).

## Already running an older openfsd?

Run the same command on that machine, whether the old server runs in Docker, as a service or by
hand, with SQLite, PostgreSQL or MySQL. It finds the old server, shows what it found, and moves it
over when you press Enter: every account with its number and password, and every setting. That takes
a few seconds. The old server is stopped, not deleted. If anything goes wrong it is started again,
and you can go back to it later:

```sh
sudo openfsdctl legacy-rollback
```

- **Staying with Docker Compose?** Run `git pull && docker compose up -d` in your old checkout.
- **On Windows?** Stop the old server and start the new `run-windows.bat` in its folder.

Port 6809 is [officially unsupported](docs/v2-server.md#plaintext-fsd-officially-unsupported). It stays open
after the move, so that nobody is cut off. Move your users to the openfsd client, then close it.

Everything else, such as an old server on another machine, is in
[moving from an older openfsd](docs/install.md#moving-from-an-older-openfsd).

## More than one server

When you want servers in other regions, or no single machine your network depends on:

```sh
sudo openfsdctl      # Network › Add a server
```

Give it SSH access to a fresh Linux machine and pick what it should be:

- an **edge** takes the pilots and controllers near it;
- **core members** (three, or two and a small witness) keep accounts and settings in step, so
  the network keeps working when any one of them fails.

openfsdctl installs openfsd there, exchanges the keys, and restarts what needs it, one server at
a time. The list of servers is kept on every one of them, so you can manage the network from any
server, or from your own computer. See [deployment](docs/deployment.md) for how it fits together.

## Updates

New releases are installed automatically, a day after they come out, one server at a time,
during an hour you can choose. Each server checks that it comes back healthy and goes back to
the previous version by itself if not. Administrators get a message when they log in while an
update is waiting. You can also update by hand, change the timing, or turn it off under
**Updates** in `sudo openfsdctl`.

Clients ride through updates: their sessions move to another server or resume within seconds.
A release that cannot run beside older servers says so, and openfsdctl then updates in steps
([versions and compatibility](docs/install.md#versions-and-compatibility)).

## Help

- [Install guide](docs/install.md): every installer option, openfsdctl commands, files, updates
  and networks of servers.
- [Configuration](docs/configuration.md): every server setting.
- [Operations](docs/operations.md) and [runbook](docs/runbook.md): health checks, metrics,
  backups, restore, and what to do when something fails.
- [Deployment](docs/deployment.md) and [clustering](docs/clustering.md): networks of servers.
- [AWS](docs/aws.md): a server on Amazon EC2 whose machine and address can change.
- [openfsd client](docs/client.md) and [client adapters](docs/adapters.md): how users connect.
- [Languages](docs/languages.md): how users choose theirs, and how to add one.
- Protocols and internals: [FSD](docs/protocol.md), [v2](docs/protocol-v2.md),
  [v2 server](docs/v2-server.md), [HTTP API](docs/api/openapi.yaml), [storage](docs/storage.md).

`mkdocs serve` renders the documentation as a site.

## Build from source

openfsd is one C99 program with no dependencies beyond a C compiler and make, on Linux, macOS
and Windows.

```sh
make            # ./openfsd
./openfsd       # web on :8000, v2 on UDP :6810; prints the administrator password once
make test       # unit tests; make -j8 test compiles, then runs the suites, eight at a time
make dist       # the Linux bundle the installer uses
```

A server you run by hand like this needs `curl` on the machine for [weather
reports](docs/operations.md#weather-reports); the installer and the container image bring it.

Docker works too: `docker compose up -d`. See [configuration](docs/configuration.md) for every
option and [AGENTS.md](AGENTS.md) for how the code is organised.

## Contributing

Base every new feature on the `dev` branch, and open its pull request against `dev`. It is not the
default branch on GitHub, so choose it yourself:

```sh
git fetch origin
git switch --no-track -c feat/my-feature origin/dev
```

[AGENTS.md](AGENTS.md) has the rules for changes, and the tests that must pass.

## History

FSD was written in the late 1990s by [Marty Bochane](https://github.com/kuroneko/fsd) for
SATCO, then forked closed-source by VATSIM, where it still runs the network. openfsd is an
independent implementation, written from public sources and study of the clients.

## License

[MIT](LICENSE), with no liability of any kind: you run openfsd at your own risk.

A server can download X-Plane's airport data for the sweatbox. That data is under the
[GPL 2.0](third_party/xplane-airports/COPYING), and an administrator accepts it before anything is downloaded
([more](docs/operations.md#airports-for-the-sweatbox)).

openfsd is an independent project. It is not affiliated or associated with, nor endorsed by,
VATSIM or any other flight simulation network, or Laminar Research, the maker of X-Plane. Names of networks and programs are their owners'
trademarks, used only to describe compatibility.
