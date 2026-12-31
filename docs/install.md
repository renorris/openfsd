# Install and manage servers

`install.sh` installs openfsd on a Linux server and stays on it as **openfsdctl**: the console
and command line for that server and for every other server of the same network. It is one
bash script; it drives the `openfsd` binary, systemd, curl and SSH, and installs `jq` when it
is missing.

```sh
curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh | sudo bash
```

This always works, whatever has been released. It installs the newest release; while there is none
yet, the newest release candidate, or else the newest development build. A server that starts on one of
those moves to the first release by itself. The script downloads the release, checks it, and then
leaves the rest to the installer inside that release, so the two always fit. With no release for the
machine's processor, it offers to build from source.

To install one particular release, use the command in its
[release notes](https://github.com/renorris/openfsd/releases), or `--version`.

Supported: Linux with systemd on x86_64 or aarch64 (Debian 11+, Ubuntu 20.04+, Fedora, RHEL,
Rocky and Alma 8+, openSUSE, Arch). There is [a start file for Windows](#on-windows). On macOS, run `openfsd` directly or with
Docker ([configuration](configuration.md)). Moving from an older server: [below](#moving-from-an-older-openfsd).

## What the installer does

1. Installs curl, jq, tar and gzip if missing.
2. Downloads the newest release bundle for the machine (`openfsd-linux-ARCH.tar.gz`) and checks
   it against the release's `SHA256SUMS`. With no release for the architecture, it offers to
   build from source instead.
3. Installs `/usr/local/bin/openfsd`, `/usr/local/bin/openfsdctl` and the systemd units, and
   creates the `openfsd` system user.
4. Asks the setup questions (or takes them from flags). There are five: the name, the address, the
   administrator's password, backups, updates and the firewall, and whether you accept the licence of
   [X-Plane's airports](operations.md#airports-for-the-sweatbox) for the sweatbox. A list with all answers follows;
   choose one to change it.
5. Sets up HTTPS with Caddy if you want it, writes the settings, opens the firewall (ufw or firewalld),
   starts the server, names it and sets the administrator's password. If one of these fails, everything
   is put back as it was, and it says why.
6. Prints what to do next: the website and the sign-in, the join link, and the ports to open. The
   [terrain file](#terrain) for voice is fetched in the background.

A port that another program uses is found while you answer, with the name of that program, and another
port is offered. `Ctrl-C` ends the installer at any time; it says what it left behind. Only an update of
a server that runs goes on to its end, see [Updates](#updates).

Run again on a machine that has openfsd, it offers the console, an update or the setup again. With
options, it does what they say, and a server that runs is updated with a backup and a way back, as by
`openfsdctl update`: to the newest release of its channel, never to an older one, and not to one it went back
from. To choose the version yourself, give `--version` or `--bundle`. An older version than the one that runs
needs `openfsdctl update --version V --force`. A damaged program is replaced by the same version.

**Without internet access**, bring `openfsd-linux-ARCH.tar.gz` and `install.sh` of a
[release](https://github.com/renorris/openfsd/releases) to the machine and run
`sudo bash install.sh --bundle openfsd-linux-ARCH.tar.gz`.

### The setup again

`sudo openfsdctl setup` (in the console: **This server**, then **The setup questions again**) starts with the
list of answers as the server is set up now. **Apply** without a change only puts the service, the firewall and HTTPS right. Settings
the setup does not ask about stay as they are. The name and the address in the server list are kept in the
database, so changing them takes an administrator's sign-in. If a step fails, the server goes on with the
settings it had.

### On a private network

A server at home, or at a provider that gives machines private addresses, is behind a router or a cloud
firewall. The setup says so when it notices. Its join link works from outside only when the ports are
forwarded to the machine in the router, or opened at the provider: UDP 6810 for clients, and TCP 8000 for the
website (with HTTPS TCP 80 and 443 instead). A link with an address such as `192.168.1.5` works only in the
same network.

### Options

`sudo bash -s -- OPTIONS` after the pipe, or `sudo openfsdctl install OPTIONS`:

| Option | |
|---|---|
| `--yes` | no questions: take defaults and the options given |
| `--server-name NAME` | the name clients and the website show |
| `--host HOST` | the name or address clients connect to (default: this machine's public IP) |
| `--domain DOMAIN` | the server's domain; also sets up HTTPS with Caddy (`--no-https` to skip) |
| `--web-port N`, `--client-port N` | other ports than TCP 8000 for the website and UDP 6810 for clients |
| `--location TEXT` | the location shown in the server list |
| `--legacy-fsd` | also accept classic FSD clients on TCP 6809, unencrypted. **[Officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)** |
| `--demo N` | N demo aircraft fly around Dublin |
| `--migrate DB` | bring over the accounts and settings of this older openfsd's database (an older server on this machine is found by itself) |
| `--fresh` | leave an older server on this machine alone |
| `--no-legacy-fsd` | with an older server: close port 6809 ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)) at once |
| `--version V` | install release V instead of the newest |
| `--channel C` | `stable` (the default), `beta` or `dev`: which releases it installs and updates to (below) |
| `--bundle FILE` | install from a bundle file (`make dist`) |
| `--source DIR\|REF` | build from a source tree or a git ref of the repository |
| `--name NAME` | this server's name in a network of servers (default: the host name) |
| `--no-firewall`, `--no-auto-update`, `--no-backups` | leave those off |
| `--no-start` | install only; `sudo openfsdctl setup` later |

`OPENFSD_ADMIN_PASSWORD` sets the administrator password with `--yes`; without it, a random
one is printed. Options and values are checked first: a wrong one changes nothing.

### Files

| Path | |
|---|---|
| `/usr/local/bin/openfsd`, `/usr/local/bin/openfsdctl` | the server and this script |
| `/usr/share/bash-completion/completions/openfsdctl` | tab completion, where bash-completion is installed |
| `/usr/local/share/openfsd/` | the previous binary (for rollback), `legacy-export.sh`, `dns-route53` (the program of [`--dns route53`](aws.md)), the installed release's `VERSION` |
| `/etc/openfsd/openfsd.env` | server settings ([configuration](configuration.md)) |
| `/etc/openfsd/history/` | the last 30 versions of `openfsd.env`, for undo |
| `/etc/openfsd/openfsdctl.conf` | openfsdctl's own settings: update policy, HTTPS, [language](languages.md), status of the last check |
| `/etc/openfsd/old-server*` | how the older server was running that this one replaced, for `legacy-rollback` |
| `/etc/openfsd/fleet.conf` | the servers of the network (on every one of them); `fleet.conf.members` beside it: the highest member number given out, because none is ever used twice |
| `/var/lib/openfsd/` | the database, the v2 key, backups, the cluster directory, `update-available`, the [terrain file](#terrain) `terrain.bin` and the server's note that it has checked it, `terrain.checked`, the [winds aloft](operations.md#winds-aloft) in `winds`, the [airports for the sweatbox](operations.md#airports-for-the-sweatbox) in `airports` |
| `/etc/systemd/system/openfsd.service` (+ `.d/10-openfsdctl.conf`) | the service, as the `openfsd` user |
| `/etc/systemd/system/openfsd-update.{service,timer}` | the hourly update check |
| `/var/log/openfsdctl.log` | what openfsdctl did |

## openfsdctl

`sudo openfsdctl` opens the console. Its first screen, **Home**, says in words how the server is and
since when, and looks again every few seconds. What needs attention is at the top, and Enter does
something about it: a server that does not start (with the reason, and undoing the last change of the
settings), a new release, a disk that is nearly full, no backup for too long, a clock that is not set
from the network, port 6809 open to everyone (officially unsupported). Below that:

- **Who is online**: message one or everyone, disconnect somebody, or suspend their account.
- **Users**: find somebody, create an account, change names, ratings and passwords, suspend, delete.
  The rating before a suspension is kept in `/etc/openfsd/history/ratings.json` and offered when you lift it.
  The account you are signed in with cannot be lowered, suspended or deleted here, so that there is always an
  administrator: sign in as another one to change it.
- **Performance**: a [live page](#performance) about how the server does.
- **Join link**: what to give your users, and the ports that have to be open.
- **Name and welcome message**: also the location and the website's address. The welcome message is
  edited line by line; every line reaches people as a message of its own. **What was changed, and undo**
  has the changes made here.
- **Server settings**: every other setting, with its help, its value or its default. A change restarts
  the server and is undone by itself if the server does not come back healthy. **What was changed, and
  undo** lists the changes, and takes back one of them or everything since a day. Passwords and tokens
  are never shown.
- **Backups**: make one, go back to one, copy one to your computer or to another folder, delete one.
- **Updates**: look for a release, read what is new, install it, go back; and how automatic updates work.
- **Logs**: what the server says; `e` shows only warnings and errors, `/` finds a word.
- **Network**: the servers of the network, how they are and who is on them, also when one is off;
  add one, use three core servers, update or restart all of them, change a setting everywhere. Each
  server has a page with its details, performance and logs. See [Networks of servers](#networks-of-servers).
- **This server**: start, stop, restart, details (version, addresses, disk, memory, clock, where the
  files are), signing everyone out, and the setup questions again.

Everything is also a command. `openfsdctl help` lists them on one screen, `openfsdctl help COMMAND`
explains one, and the tab key completes commands, options and settings (with the `bash-completion`
package; elsewhere `source <(openfsdctl completion bash)`):

| Command | |
|---|---|
| `openfsdctl` or `openfsdctl console` | the menus |
| `openfsdctl status [--json]` | whether the server runs, who is online, version, updates, the join link; exit status 3 when it is not healthy |
| `openfsdctl health` | for monitoring: `healthy` and exit status 0, or what is wrong and 1 |
| `openfsdctl logs [-f] [-n LINES]` | what the server wrote, also when it writes to a file (`OPENFSD_LOG_FILE`) |
| `openfsdctl performance [SERVER]` | [how the server does](#performance), live; with a name, another server of the network |
| `openfsdctl link`, `openfsdctl key`, `openfsdctl version` | the join link and the server's public key (both only as root), its version |
| `openfsdctl start`, `openfsdctl stop`, `openfsdctl restart [--force]` | People online do [not notice a restart](v2-server.md#restarts). With `stop` they are told that the server ends. `--force`: also when the other servers of its group cannot spare it |
| `openfsdctl settings [WORD] [--changed] [--json]` | every setting with its value; with a word, those about it, explained |
| `openfsdctl get NAME` | one value; empty: not set, the default applies |
| `openfsdctl set NAME=VALUE... [--no-restart] [--stdin] [--force]` | `demo_pilots` and `OPENFSD_DEMO_PILOTS` are the same name; `--stdin` reads the lines from standard input, for a password or token; `--force` as with `restart` |
| `openfsdctl unset NAME... [--no-restart] [--force]` | back to the default |
| `openfsdctl setup` | the questions of the installation again |
| `openfsdctl backup [FILE]`, `openfsdctl backups` | copy the database; list the copies |
| `openfsdctl restore FILE [--yes]` | go back to one |
| `openfsdctl update [--check] [--version V\|--bundle FILE] [--force] [--yes]`, `openfsdctl rollback [--force] [--yes]` | [Updates](#updates) |
| `openfsdctl auto-update [on\|off] [--channel C] [--window HH-HH\|any] [--soak HOURS] [--stagger MINUTES]` | show or change automatic updates; `sudo systemctl start openfsd-update` looks for one now |
| `openfsdctl fleet COMMAND` | [several servers](#networks-of-servers): `list`, `status`, `add`, `edit`, `remove`, `restart`, `update`, `set`, `make-group`, `sync`, `push`, `connect` |
| `openfsdctl cluster ARGUMENTS` | `openfsd cluster` with this server's settings |
| `openfsdctl firewall` | open the ports in ufw or firewalld, and list them for a firewall elsewhere |
| `openfsdctl terrain` | fetch the [terrain file](#terrain) now, if this server lacks it |
| `openfsdctl bundle [FILE]` | pack what is installed here, for a machine without internet access |
| `openfsdctl install [OPTIONS]`, `openfsdctl uninstall [--purge] [--yes]` | above, and [Uninstall](#uninstall) |
| `openfsdctl migrate-legacy [DATABASE]`, `openfsdctl legacy-rollback [--yes]` | [an older openfsd](#moving-from-an-older-openfsd) |
| `openfsdctl completion bash` | prints the tab completion |

What cannot be undone, or disconnects people for more than a moment, asks first on a terminal; `--yes`
does not ask. In a script, `restore` and `uninstall` need `--yes`. A wrong option or value changes
nothing and has the exit status 2. A setting, an update, a rollback and a restore go on to their end once
the server is being changed, also after `Ctrl-C` or when the connection is lost: a server that does not come
back healthy gets back what it had. `restore`, `uninstall` and the setup wait up to a minute for an update that
is running. `backup FILE` replaces an older copy of that name only when the new one is complete; when FILE is a
folder, the copy gets a name with the date. It never replaces the database itself, a database that was
kept aside, or a file that is not a backup. Run as an ordinary user, openfsdctl asks for the password once and
goes on as root. `health`, `status`, `facts`, `link` and `key` also answer an ordinary user who cannot
become root, for monitoring for example: they leave out what only root can read. `health` never asks for
a password.

The website cannot be turned off here (`OPENFSD_HTTP_ADDR=`): openfsdctl asks it whether the server
is well. `127.0.0.1:8000` hides it from everyone else.

For other programs there are `openfsdctl status --json` and `openfsdctl facts`.
`facts` prints `key=value` lines about the node (version, role, health, cluster state, clients,
join link, update status); the console and other nodes read them.

`set` checks each value against the setting's type before writing it, keeps the old file in the
history, restarts, waits for `/readyz`, and restores the old file if the server is not healthy.

**Users**, **Name and welcome message**, and messages to people need an account on the server: a
supervisor or an administrator. The console asks for the CID and the password when it needs them, and
again when the sign-in has expired; it keeps them in memory only.

`restore` keeps the present data as a backup first (`before-restore-...`, the last three are kept). If
the server does not run with the restored data, the data from before is put back, and it says so. After a power
cut in the middle, the server starts with the data from before or with the restored data.

### Performance

`sudo openfsdctl performance`, or **Performance** on the Home screen, shows live how the server does. For another
server of the network, choose it under **Network**, or add its name to the command. The figures are read twice a second.
The keys 1 to 6 choose a view:

1. **Overview**: a sentence that says whether the server keeps up, then ticks, main thread, people online, processor,
   packets, voice and memory over the same stretch of time.
2. **Ticks**: 30 times a second the server tells every client where the aircraft around it are, and it has 33.3 ms for
   that. Each column is the time from one tick to the next, coloured by what the main thread did in it. Below it is how
   long the ticks took over the last minute. With nobody connected [there are none](operations.md#with-nobody-on-the-server).
3. **Work**: what the main thread does with its time, part by part. It cannot be spread over more cores, so its share
   of the time says how much room is left.
4. **Traffic**: packets, data, positions and messages in and out, and what was lost or refused.
5. **Voice**: who talks, the packets, and the longest that one waited in the server.
6. **Machine**: processor cores, memory, load, the database and the threads that wait for it.

Space holds the picture still, `+` and `-` change how much time the graphs show, and `?` explains what they mean. The
page uses all of a large window and works from 40 columns by 12 rows. Relays and witnesses have no figures of their
own. The page reads [`/metrics/live`](operations.md#live-metrics), so the website must not be switched off. For graphs
over days, and for alerts, use [Prometheus](operations.md#metrics).

### HTTPS

With a domain, the setup installs [Caddy](https://caddyserver.com) from the distribution (or
Caddy's own package repository), writes `/etc/caddy/openfsd.caddy`, and moves the website behind
it: `https://DOMAIN` on ports 80 and 443, with a certificate renewed by Caddy. openfsd then
listens on `127.0.0.1:8000` and trusts Caddy's `X-Forwarded-For`. v2 clients are unaffected
(they use UDP 6810 and pin the server's key).

The certificate comes when the domain leads to this machine (a DNS record of type A) and ports 80 and 443
are open to the internet. Until then the website stays on plain `http://ADDRESS:8000`, and the setup says what is
missing. Caddy goes on trying by itself. Once `https://DOMAIN` opens, run `sudo openfsdctl setup` and choose
**Apply**: the website then listens on `127.0.0.1` only, and the firewall closes port 8000.

### IPv6, and a join link without a port

The server listens on IPv4 and IPv6. When you give it a domain, the DNS can have an A record (IPv4), an AAAA record
(IPv6) or both; the setup shows the record for the address it found. A machine that has only IPv6 works as well, for
people whose network has IPv6 too.

**Port in the join link** (console: Settings, Network) set to `off` makes the link `openfsd://fsd.example.org#…`. For another
client port than 6810 the DNS then needs one more record, which the server's log shows
([details](v2-server.md#a-join-link-without-a-port)).

### Behind your own web server

When nginx, Apache or another web server has ports 80 and 443 already, let it pass the website on. Choose
"Without HTTPS" in the setup, then:

```sh
sudo openfsdctl set http_addr=127.0.0.1:8000 trusted_proxy=127.0.0.1
```

For nginx, in the `server` block of your domain, with the certificate you have there:

```nginx
location / {
    proxy_pass http://127.0.0.1:8000;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-For $remote_addr;
    proxy_set_header X-Forwarded-Proto $scheme;
}
```

In the console, under **Name and welcome message**, set the website's address to `https://` and your domain,
so that openfsdctl shows it. Clients do not go through this web server: they use UDP 6810 of this machine. For the same reason a proxy service such as
Cloudflare's has to be off for the name in the join link. The setup leaves these settings alone when you run it
again.

## On Windows

Make a folder for the server, open PowerShell in it, and run:

```powershell
irm https://raw.githubusercontent.com/renorris/openfsd/beta/run-windows.bat -OutFile run-windows.bat; .\run-windows.bat
```

The first start gets the server program, `openfsd.exe`, from the newest release, checks it, and starts it.
Windows asks whether openfsd may use the network: allow it, or nobody can connect. The window shows the
administrator's password (once) and the join link for your users; the website is at `http://localhost:8000`.

From then on, a double click on `run-windows.bat` starts the server. Everything it keeps is in that folder.
Settings go after its name, for example `run-windows.bat --http :8080` ([all of them](configuration.md)).

- **It does not update by itself.** For a newer version, stop the server, delete `openfsd.exe`, and start
  `run-windows.bat` again.
- **It is not a service.** It runs while its window is open, and does not start with Windows. Setting up a
  service is [a few commands by hand](operations.md#windows-service).

## Moving from an older openfsd

Every account comes over with its number, password, name and rating, and so do the server's settings. People
who are signed in stay signed in. The old server is stopped, not deleted, and its database is only ever read.

| Your old server | What you do | The way back |
|---|---|---|
| **on Linux**, however it runs: Docker or Podman, services, or programs started by hand; with SQLite, PostgreSQL or MySQL | [one command](#on-linux) | one command |
| **in Docker Compose**, and you want to stay with Docker (SQLite only) | [`git pull && docker compose up -d`](#staying-with-docker-compose) | put the old `docker-compose.yml` back |
| **on Windows** | [start `run-windows.bat`](#an-old-server-on-windows) in its folder | rename two files |
| **on another machine**, or you only have its database | [`openfsdctl migrate-legacy`](#from-another-machine) | the old server is not touched |

### On Linux

On the machine the old server runs on:

```sh
curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh | sudo bash
```

It looks for the old server and shows one screen: what it found, how many accounts, and the name, address and
ports it takes over from it. Press Enter to move. That is the only question; `sudo bash -s -- --yes` after the
pipe asks nothing at all. To change the name, the address or something else on the way, choose **Change
something first**.

It then

1. tries the whole move with a copy, while the old server still runs;
2. stops the old server and brings over its accounts and settings;
3. starts the new server on the same ports, and checks that it answers;
4. keeps the old server from starting again by itself.

Your users are disconnected for a few seconds, and can then connect again as before.

If a step fails, the old server is started again and everything is as it was; the reason is on the screen. The
same happens when you press Ctrl-C or the connection to the machine is lost. After a power cut, run
`sudo openfsdctl legacy-rollback`.

Useful options, after `sudo bash -s --`:

| Option | |
|---|---|
| `--migrate DATABASE` | use this database file, when there is more than one old server |
| `--fresh` | leave the old server alone and start with no accounts (stop it yourself first: both use the same ports) |
| `--no-legacy-fsd` | close port 6809 ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)) at once; nobody can connect until they have changed to the openfsd client |

**To go back** to the old server, at any time:

```sh
sudo openfsdctl legacy-rollback
```

It runs again as it did before the move. What changed since the move, such as new accounts and passwords, stays
with the new server. `sudo openfsdctl install` moves over again.

**When you are sure** you will not go back, the old server can go: its containers and volumes, its folder and
service files, and in `/var/lib/openfsd` any file with `.old-server.` in its name. openfsdctl never deletes these.

### Port 6809 (officially unsupported) after the move

Port 6809, which your users connect to today, is **[officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)**
from this version on. It stays open after the move, so that nobody is cut off, but it is unencrypted, there is no help with it, and it may go away in any release. Move your users to the
[openfsd client](client.md), then close the port:

```sh
sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809   # officially unsupported: this machine only
```

`sudo openfsdctl` shows on its first screen how many people are still connected that way.

### Version 0.1

Version 0.1 (with MySQL) had two passwords for each account: one for the website, and an "FSD password" for the
pilot or controller client. The new server has one. The FSD password is kept, so clients go on working, and it
now opens the website too. Tell your users, for example:

> Our server was updated. On its website, sign in with your CID and the password you use in your pilot or
> controller client. The separate website password no longer works. Nothing else changes for you.

### Staying with Docker Compose

In the folder you started the old server from:

```sh
git pull && docker compose up -d
```

The first start copies the accounts and settings out of the old volume into a new one, and then runs the new
server in place of the two old containers. Later starts copy nothing. When there is no image to download, Docker
builds it from the folder, which takes some minutes; the old server runs until that is done. To go back, or to
update later, see the top of
[`docker-compose.yml`](https://github.com/renorris/openfsd/blob/beta/docker-compose.yml).

If you changed the old `docker-compose.yml`, `git pull` stops and says so. Note your changes, run
`git checkout docker-compose.yml`, and try again. The old names for the ports and the timeout still work
([configuration](configuration.md#settings-of-an-older-openfsd)). With PostgreSQL or MySQL, use
[the command for Linux](#on-linux).

### An old server on Windows

1. Stop the old server: close its window.
2. Open PowerShell in its folder (the one with `openfsd.db`) and run the command under [On Windows](#on-windows).
   After a `git pull` or with a fresh download of openfsd, a double click on the new `run-windows.bat` does the same.

The new server converts `openfsd.db`, says so, and keeps the old file next to it, unchanged, as
`openfsd-old-server.db`. If the old server still runs, it stops and tells you.

Port 6809, which your users connect to today, is **[officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)**
from this version on. It stays open after the move, so that nobody is cut off, but it is unencrypted, there is no help with it, and it may go away in any release. Move your users to the
[openfsd client](client.md), then close the port with this option, from then on at every start (a shortcut to
`run-windows.bat` can hold it):

```powershell
.\run-windows.bat --fsd-legacy 127.0.0.1:6809   # officially unsupported: this machine only
```

To go back: stop the new server, move `openfsd.db` and the files that start with `openfsd.db-` somewhere else,
take `-old-server` out of the names of the old ones, and start the old server.

The server does the same on every system when `--db` names an older openfsd's database. It never does it while
the old server runs, and it never changes the old file.

### From another machine

Install the new server first, then give it the old server's data. It takes a copy of the old `openfsd.db`, the
address of a PostgreSQL database (it asks for the password), or an export:

```sh
sudo openfsdctl migrate-legacy /path/to/old/openfsd.db
sudo openfsdctl migrate-legacy postgres://USER@HOST/openfsd
sudo openfsdctl migrate-legacy export.jsonl
```

The accounts and settings replace those of the new server, which keeps its own address. Its database from before
stays in `/var/lib/openfsd` with `.before-import.` in its name. Copy an old `openfsd.db` only while the old server
is stopped, together with `openfsd.db-wal` if there is one: that file holds the latest changes.

An export can be made on any machine that reaches the old database, with a script that comes with the server:

```sh
/usr/local/share/openfsd/legacy-export.sh postgres -h HOST -U USER openfsd > export.jsonl   # version 1.0
/usr/local/share/openfsd/legacy-export.sh mysql -h HOST -u USER -p openfsd > export.jsonl   # version 0.1
/usr/local/share/openfsd/legacy-export.sh rqlite http://HOST:4001 > export.db               # development versions
```

Without openfsdctl, `openfsd migrate --db openfsd.db SOURCE` does the import (`--dry-run` only reports,
`--password web` keeps version 0.1's website passwords instead). It also copies this version's databases between
SQLite and PostgreSQL ([storage](storage.md)).

## Networks of servers

openfsdctl manages several servers over SSH, from any one of them or from your own computer
(Linux, or macOS after `brew install bash jq`). The servers need nothing extra: the managing
machine logs in with an SSH key, as root or a user with passwordless sudo, and runs openfsdctl
there.

The list of servers (`/etc/openfsd/fleet.conf`; `~/.config/openfsdctl/fleet.conf` when not
root) is copied to every server after each change, with a serial number: the newest one counts. Any
server can be lost without losing the ability to manage the others.

**From a machine that is no server**: `openfsdctl fleet connect USER@SERVER` fetches the list from
any server of the network. After that `openfsdctl` opens the Network screen there; it needs no root.
When the list has an address for a server that does not answer from this computer (one in a private
network, say), `connect` with the address that does keeps it for that server on this computer only, in
`fleet.conf.here` beside the list: no server gets it, and no `sync` replaces it.

| Command (after `openfsdctl fleet`) | |
|---|---|
| `status [--json]`, `list [--json]` | how the servers are. `status` ends with 1 when one is not healthy: for scripts and monitoring |
| `add USER@HOST [--name N] [--role R] [--host ADDRESS] [--region G] [--cluster-addr IP:PORT] [--replace] [--force]` | what is not given is found on the machine, and said. `--replace`: also when openfsd runs there already; `--force`: also while a server of the core is off (nobody can log in for the seconds that the others restart) |
| `edit NAME [--ssh USER@HOST] [--host ADDRESS] [--region G] [--name NEW]` | when a server has another address or name |
| `remove NAME [--force]` | `--force`: also when it does not answer |
| `restart [NAME...]`, `update [VERSION] [NAME...]` | one at a time; without names, all of them |
| `set NAME=VALUE... [SERVER...] [--stdin]` | [settings](configuration.md); those that belong to one server (addresses, ports, files) take the name of that one |
| `make-group USER@HOST USER@HOST [voter\|witness] [--id ID] [--addr IP:PORT] [--replace]` | use three core servers. After a try that was cut short: `make-group` alone finishes it, `make-group --cancel` goes back to one server |
| `sync [--from NAME]`, `push` | the newest list, and what a server missed while it was off |
| `connect USER@HOST` | manage the network of that server from here |

They ask first where people who are online notice something; `--yes` answers. A server that does not
answer never stops the rest: it is left out and named at the end (exit status 1), and `sync` brings it
up to date when it is back.

**Add a server** (Network, Add a server; or `openfsdctl fleet add`). openfsdctl logs in, looks what is
there, and fills in name and addresses; every line can be changed before anything happens. A machine
where openfsd runs already is taken only after a question of its own (`--replace`): it uses the accounts
of this network then.

| Role | What it is for | What openfsdctl does |
|---|---|---|
| edge | takes clients: more room, or closer to people | installs the same version as this server, creates its key, adds the key to `OPENFSD_EDGE_KEYS` on every core server (they restart one at a time), starts the edge with every core link, the next free edge number and the shared settings of the network, opens its firewall, waits until the core knows it |
| relay | passes traffic on between regions | the same, as a relay |
| voter, witness, spare | another full core server; one that only votes; one that takes over for a core server that stays off | (once the core is a group) installs it, opens the cluster port between members, starts it, adds it to the group with `openfsd cluster add`, waits until it has caught up |

When a step fails, or you press Ctrl-C, or the connection is lost, the running step ends and the server
is taken back out: a server that ran there before runs again with its old settings and data, and the
same command can be tried again. (What was there is kept in `/etc/openfsd/before-network.DATE` and
`/var/lib/openfsd/cluster.before-network.DATE`.) A new member of the core that cannot be taken out
again, because the core has lost its majority meanwhile, keeps running, since its vote counts;
`fleet status` says so, and adding it again finishes it. When an edge
cannot reach the core, openfsdctl says so after 25 seconds, with the port that has to be opened.

**Use three core servers** (Network, or `openfsdctl fleet make-group`) turns a single server
into a group of three (or two and a witness), keeping its data:

1. installs openfsd on the two new machines, creates their cluster keys, and opens UDP 7100 between
   the members;
2. backs up this server's database and seeds the group from it (`openfsd cluster seed`);
3. restarts this server as member 1, starts the other two, and waits until all three agree;
4. records the group, and gives every edge all core links.

If any of this fails, this server is a single server again with all its data, and the other two
are as they were. The one exception: two of the three are a core also without this server. So it goes
back only when one of the other two is stopped for certain (also after a reboot) and has nothing that
is missing here. When they do not answer, everything stays as it is, and openfsdctl says why. After
that, or when the power went in the middle, `fleet status` and the Network screen say that it was cut short:

- `make-group` without servers finishes it. When the group works with all three servers, that is only
  what was left to do (firewall, list, edges); when it does not, it begins with the way back and makes
  the group again.
- `make-group --cancel` goes back to one server, also days later. The accounts are the ones the group has
  then: its store becomes the database of this server, and the database from before is kept as
  `openfsd.db.before-group.DATE`. Settings that were changed since then stay. The other two servers are
  stopped, or run again what they ran before. The same rule holds here: this server has to reach one of them
  over SSH, and that one may not have newer accounts. Otherwise nothing is changed. It also refuses when
  the accounts were in PostgreSQL before (finish the group then). Two servers that are gone for good:
  [runbook](runbook.md#a-group-that-was-never-finished-and-whose-other-servers-are-gone).

**A restart never takes the majority of the core away**: `restart`, `set`, `update`, `rollback`, the setup
and what the network commands do on a core server are refused while another one is off, unless `--force` is
given (the setup has none). Only a server that answers at that moment counts, so one that stopped a second ago is off too.
The one that leads hands over first. `fleet restart`, `fleet set` and `fleet update` ask the core before
they change the first server, so the edges are not changed when the core would refuse.

**Remove a server** says first what it means for the people on it and for the core. It stops the server
and disables its service (its files stay), takes its key off the core, or takes it out of the group
first if it is a member. The core accepts the key of a removed edge or relay until it restarts the next
time, which openfsdctl says. With `--force`, for one that does not answer, the servers of a redundant
core restart one at a time, so that the key opens nothing any more.

The only server with the accounts cannot be removed, and neither can a member of the core that the others
need for their majority. When one of three is off, that one has to come back or be taken out first;
`--force` does not change this, because nobody could log in afterwards. With two core servers left, nobody
can log in while either of them is off or restarts.

**Two people changed the list at the same time**: `sync` shows what the two lists do not agree on and asks
which one counts (`--from NAME`). `status` and the Network screen say when this, or two servers with
the same edge number, needs a `sync`.

All servers of a network should be able to reach each other on their v2 port (UDP 6810) and,
for core members, the cluster port (UDP 7100). SSH is needed only from where you manage them.

## Updates

The `openfsd-update.timer` runs `openfsdctl auto-update` every hour (15 minutes after boot,
then hourly, with up to 15 minutes of random delay). Each run:

1. asks GitHub for releases (one request), and writes the newest release this server may move
   to into `/var/lib/openfsd/update-available`, or removes the file when there is none. The
   server tells **administrators** (accounts holding the Administrator rating) about it when
   they log in, as a server message after the welcome text:

   ```
   Administrators: openfsd v2.1.0 is available (this server runs v2.0.3). Update with: sudo openfsdctl
   ```

2. with automatic updates on (the default), installs that release when all of these hold:
   - it was published at least `SOAK_HOURS` ago (24), so problems found elsewhere stop it first;
   - the hour is inside `WINDOW` (`any`, or `HH-HH` local time, such as `02-05`);
   - this server's turn has come: `STAGGER_MIN` (30) minutes per place in the network's update
     order (relays, edges, core members, the cluster leader last), so servers of a network never
     update together;
   - this server is healthy, and (in a group) every member is caught up and the others form a
     majority without it.

What the last look found is in `openfsdctl status` and under **Updates**: that this is the newest
release, or what is out and why it is not installed yet, or why GitHub could not be asked. "The
newest release" is only said when GitHub answered.

An update keeps the previous binary, hands cluster leadership away first, installs, restarts,
and waits until the server is healthy and (in a group) caught up. If it is not, the previous
binary goes back, and the release is recorded in `BAD_VERSIONS` so it is not tried again.
`openfsdctl status` then says which version was taken back, when and why, until an update works.

While an update is going on, `/usr/local/share/openfsd/update-unfinished` says from which version to which. If
a power cut or a shutdown ends it in the middle, the next run of the timer (up to half an hour after the
start, else within the hour) finishes it:

- The server is healthy with the new version: it stays.
- The new version never ran: the previous one comes back as above. When that one does not run either, the new
  version and its database are put in place again.
- The new version ran, and has a problem now: nothing goes back by itself, because people may have worked with
  its database since. `openfsdctl status` says what is wrong; `sudo openfsdctl rollback` goes back.
- Somebody stopped the server, or it does not reach its core: the next run looks again. It does not start a server
  that was stopped with `openfsdctl stop`.

`openfsdctl update`, or **Updates** in the console, does the same at once.

`openfsdctl update` does the same by hand, at once; `openfsdctl update --check` only looks.
`openfsdctl rollback` goes back to the previous binary (with `--force` also while another core server is off), and the version it leaves is recorded in
`BAD_VERSIONS` too, or the next automatic update would bring it back. When the older version cannot read the
database any more, the copy from before the update takes its place, without what changed since then; the
newer database is kept beside it. If the older version does not run with that copy either, the newer one comes
back with its own database.
`openfsdctl update --version V` installs that version all the same, and forgets the mark when it
works. Without `--force` it refuses a version older than the one that runs, and one that needs
another release first (`min_upgrade_from`). `openfsdctl fleet update [VERSION] [NAME...]` brings every
server to VERSION, or to the newest release their channel offers, one at a time in the same order. A
server where openfsd is down goes first (it costs nothing to restart, and a core member that comes back
restores the majority the others' restarts need); one that cannot be reached is left out. The next
server waits until the last one has been healthy for 20 seconds. When the version does not work on
one, that server goes back to what it ran, and the rest is not touched. It never installs a version
older than what a server runs, and it looks first whether every server is new enough for VERSION
(`min_upgrade_from`: in `release.json` in the bundle, or else in the release notes).

Settings in `/etc/openfsd/openfsdctl.conf` (`openfsdctl auto-update`, or **Updates** in
the console): `AUTO_UPDATE` (`on`/`off`), `CHANNEL`, `WINDOW`, `SOAK_HOURS`, `STAGGER_MIN`. A
value there that cannot be understood counts as the default, and `openfsdctl status` says so.
The channel says which releases a server takes:

| Channel | Takes |
|---|---|
| `stable` (default) | releases (`v2.1.0`) |
| `beta` | also release candidates, one for every green build of the `beta` branch (`v2.1.0-rc.1`) |
| `dev` | also development builds, one for every green build of the `dev` branch (`v2.1.0-dev.42`) |

A server takes the highest version its channel offers. A development build sorts above the
release before it and below the next release candidate or release, so a server on `dev` moves on
to the next release like any other. Before the first release of a version line, the installer
takes the newest pre-release or development build there is (and says so); the server stays on
its channel and moves to the first release on it. With automatic updates off the hourly check still runs, so
administrators still hear about new releases.

What clients see: a v2 client whose server restarts fails over to another server of the network
or resumes on the same one within seconds, keeping its session. Measured on a four-server
network updated with `fleet update` (an edge, two core members and a witness): no session lost,
the longest pause in deliveries 3 to 5 s per restarted server.
Classic FSD clients ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)) reconnect.

## Terrain

With a terrain file, which holds the heights of the whole earth, hills block radio in the
[voice system](v2-server.md#voice). Without one, voice works as if the earth were smooth.

The file is the same for every release. It is fetched once, from a
[release of its own](https://github.com/renorris/openfsd/releases/tag/terrain-1), and updates leave it alone:
[`openfsd-terrain.bin.gz`](https://github.com/renorris/openfsd/releases/download/terrain-1/openfsd-terrain.bin.gz),
76 MB, which unpacks to 102 MB. The server reads from it only what it needs, so it costs little memory.

The server looks for `terrain.bin` beside its program, then beside its database, and looks again every 30 seconds.
A new file counts within about a minute, without a restart. The log then says `voice: terrain from …`. Never write
into a file that is in use: put the new one beside it and rename it, as the commands below do. If it happens all the
same, by a `cp` over it for example, the server drops the file, and the earth is smooth until there is a good one. The
log then says `voice: terrain file … was written to while it was in use` or `… was cut short while it was in use`. Put
a good file in its place, or run `sudo openfsdctl terrain`; the server takes it within about a minute.

Before the server uses a file, it reads all of it once and checks it, which takes about half a second of processor time.
It notes a good check in `terrain.checked` in its data directory: beside the database, or in the cluster directory on a
member of a group. The next start finds the note and does not read the whole file again, as long as it is the same file:
the same size, times of change, place on the disk and header, which holds the SHA-256 of the rest. If any of that is
different, or the note is missing or damaged, the file is checked again. The log then says
`checked at an earlier start`. A disk that damages the file without changing its times is not noticed in this way: if
you doubt the disk, delete the note, and the next start checks the file again. You may delete it at any time. A server
without a data directory, as with PostgreSQL, checks the file at every start.

### On a server with openfsdctl

There is nothing to do. The file is fetched in the background after the setup, and by an update when it is missing or
not the right one, once the new server is running. It is checked before it is used. When it cannot be fetched, openfsdctl
says so and goes on, and tries again a day later. `sudo openfsdctl terrain` tries at once. A server that is added to a
[network](#networks-of-servers) or updated in one, and does not reach GitHub, gets the file from the machine that manages it.

The file needs about 400 MB of free disk space while it is fetched. With less, nothing is downloaded, and openfsdctl
says how much is needed.

Do you want no terrain? Then nothing is fetched, and the earth is smooth:

```sh
sudo openfsdctl set OPENFSD_TERRAIN=off
```

A file that is there already stays; you may delete `/var/lib/openfsd/terrain.bin` then.

openfsdctl replaces any other file at `/var/lib/openfsd/terrain.bin`. Keep a file of your own somewhere else, and
name it with `OPENFSD_TERRAIN`: then openfsdctl fetches none.

### In Docker

The image does not hold the file. Fetch it into the data volume, once, while the server runs. It stays there when
the container is replaced. With Docker Compose:

```sh
docker compose exec fsd sh -c 'cd /data &&
  curl -fL https://github.com/renorris/openfsd/releases/download/terrain-1/openfsd-terrain.bin.gz | gunzip >terrain.part &&
  echo "c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc  terrain.part" | sha256sum -c &&
  mv terrain.part terrain.bin'
```

Without Compose it is `docker exec CONTAINER sh -c '…'`. Or mount a file you have, which several containers can
share: `-v /srv/openfsd/terrain.bin:/usr/local/bin/terrain.bin:ro`.

### Several servers on one machine

Servers on one machine can share one file. Then it takes the space on the disk once, and what the servers read of it is
in memory once, however many they are. Put it where every server may read it and none may write to it, and name it with
`OPENFSD_TERRAIN` in the settings of each server:

```sh
sudo mkdir -p /srv/openfsd && cd /srv/openfsd &&
  curl -fL https://github.com/renorris/openfsd/releases/download/terrain-1/openfsd-terrain.bin.gz | gunzip | sudo tee terrain.part >/dev/null &&
  echo "c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc  terrain.part" | sha256sum -c &&
  sudo chmod 0444 terrain.part && sudo mv terrain.part terrain.bin
```

```sh
OPENFSD_TERRAIN=/srv/openfsd/terrain.bin
```

With that setting openfsdctl fetches no file of its own (`sudo openfsdctl set OPENFSD_TERRAIN=/srv/openfsd/terrain.bin`),
and you may delete a `terrain.bin` that is beside the database. Each server checks the shared file once and keeps its own
note of that in its own data directory, so nothing is ever written beside the file. To replace it, put the new one beside it
and rename it: every server takes it within about a minute. In Docker, give each container the folder, not the file alone,
or it keeps the old file until it is started again: `-v /srv/openfsd:/terrain:ro -e OPENFSD_TERRAIN=/terrain/terrain.bin`.

### On Windows and macOS

Put the file beside the server program, under the name `terrain.bin`. On Windows, open PowerShell in the folder of
`openfsd.exe` and run:

```powershell
$ProgressPreference = 'SilentlyContinue'
iwr -UseBasicParsing https://github.com/renorris/openfsd/releases/download/terrain-1/openfsd-terrain.bin.gz -OutFile terrain.gz
$in = New-Object IO.Compression.GZipStream([IO.File]::OpenRead("$PWD\terrain.gz"), [IO.Compression.CompressionMode]::Decompress)
$out = [IO.File]::Create("$PWD\terrain.part"); $in.CopyTo($out); $out.Close(); $in.Close(); del terrain.gz
if ((Get-FileHash terrain.part).Hash -eq 'c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc') { move terrain.part terrain.bin } else { 'The file is damaged. Try again.' }
```

To replace a `terrain.bin` that is there already, stop the server first. On macOS, in the folder of `openfsd`:

```sh
curl -fL https://github.com/renorris/openfsd/releases/download/terrain-1/openfsd-terrain.bin.gz | gunzip >terrain.part &&
  echo "c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc  terrain.part" | shasum -a 256 -c &&
  mv terrain.part terrain.bin
```

## Releases

The release `terrain-1` holds only [terrain](#terrain) and is no version of openfsd; `tools/terrain-pack.sh` makes its
files. In the same way, `airports-1` holds only the [airports for the sweatbox](operations.md#airports-for-the-sweatbox), and
`tools/airports-pack.sh` makes its files. The others are versions:

`.github/workflows/release.yml` builds static Linux bundles for x86_64 and aarch64 (musl, in
Alpine) and the Windows server, and once the tests have passed publishes a GitHub release with the bundles,
`install.sh` (stamped with the version), `SHA256SUMS` and `release.json`. A change goes through
three branches, and each publishes for its own channel:

| Branch | Publishes | When |
|---|---|---|
| `dev` | a development build (`v2.1.0-dev.N`, or `v2.1.0-rc.1.dev.N` after a candidate; `N` is CI's run number). The newest 20 are kept | every push whose CI passes |
| `beta` | the next release candidate (`v2.1.0-rc.1`, `-rc.2`, …) | every push whose CI passes |
| `main` | a release (`v2.1.0`) | a tag on it, made by hand |

A push that a newer one has overtaken by the time its CI is done publishes nothing. To make a release
candidate of what is on `dev`, and later a release of what is on `beta`:

```sh
git push origin origin/dev:beta

git push origin origin/beta:main
git tag -s v2.1.0 origin/beta && git push origin v2.1.0
```

Development builds and candidates are of the version in progress, `version` in `deploy/release.conf`.
Once that is released, nothing more is published until `version` names the next one. The pre-push hook
(`make hooks`, once per clone) asks for it before a push to `dev` or `beta` and commits the answer.
`tools/next-version.sh` works out the names.

The bundle (`make dist`) holds `openfsd`, `install.sh`, `openfsd.service`, `legacy-export.sh`, `dns-route53`,
`LICENSE`, `VERSION` and `release.json` (the version, and `min_upgrade_from` of `deploy/release.conf`).

## Versions and compatibility

During a rolling update the servers of a network run two versions side by side, and clients keep
their own version for as long as they like. The rule for every change is that this keeps working:
wire protocols, the replicated store and the database schema stay readable by the previous
releases, and clients are never required to update along with servers.

Servers tell each other their release and **compatibility level**, and a network runs at the
lowest level all its servers support: a cluster raises its level, and with it the database schema
and the kinds of writes it accepts, only once every member has the release that brings it.
A member too old for its group stops with a message saying to update it, instead of misreading
the group. Before an update of a single server openfsdctl copies its database, and puts the copy
back if a rollback finds the older release cannot read what the newer one migrated.
[Upgrades and compatibility](upgrades.md) has the details, and the rules a change must keep.

When a release cannot run beside some older version, `deploy/release.conf` names the oldest
version it can update from (`min_upgrade_from`). The release notes carry it, and openfsdctl never
updates past it in one step: a server older than that first moves to the newest release it can
reach, and goes on from there at the next check.

openfsdctl talks to the openfsdctl on other servers through its node commands, versioned by
`CTL_PROTO`. It installs its own version on a server before giving it commands and refuses to
manage a server whose openfsdctl is newer than itself.

`make ctl-check` fails when the server changes something openfsdctl relies on: a setting, an API
path or field, a log line, a CLI command or a file in the bundle. Update `install.sh` in the same
change.

## Uninstall

```sh
sudo openfsdctl uninstall            # stops and removes openfsd; keeps /var/lib/openfsd and /etc/openfsd
sudo openfsdctl uninstall --purge    # also deletes the data, settings and backups
```

Both say first what goes and what stays, and ask. Both close the ports openfsdctl opened in the firewall (not
rules you made yourself) and take the website out of Caddy. Caddy itself stays installed. What belongs to an
older server is never deleted. `--purge` cannot be undone: `sudo openfsdctl backup FILE` keeps a copy of the accounts.
