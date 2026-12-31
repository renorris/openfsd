# Moving a running server

A server can move to another machine while people are online. The new machine takes the old one's place:
it gets the whole database, and everybody online goes over with their session, without logging in again. Their programs do not say
or show anything of it.

| | |
|---|---|
| Nothing can be saved for | the time the new server needs to start: 0.1 to 0.2 seconds in the drill below. If a client does not answer, up to 0.7 seconds more, and with very many people online the list of them takes its time too, 3 seconds at most |
| A client is without a server for | one connection setup, a few round trips. It resumes its session: same callsign, same flight plan. The program [shows nothing of it](v2-server.md#restarts), and what somebody writes in that moment arrives |
| What is lost | no confirmed write, whichever of the two servers crashes at whatever moment |

These do not go over:

- **Plaintext FSD clients** (`--fsd-legacy`, [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported))
  are disconnected. Their users connect again, to the new address.
- **A [sweatbox](sweatbox.md) session that cannot be saved**, because it is too large or there is no room for another. The log of
  the old server names it. The others go on running at the new one.
- **Files beside the database** that are not part of it: the server's key, which has to be there before (below), the
  terrain file, backups.
- **The website.** Its address is up to you: DNS, or a reverse proxy.

It works for a server that runs alone: role `all`, a SQLite file, no `--edge-keys`, v2 on. A
[cluster](clustering.md) does not need it, and neither do edge servers.

## Do it

On the server that runs now, allow it once. It can stay on:

```
openfsd --handoff on ...
```

On the new machine, put a copy of the server's key (`openfsd-v2.key`) where the database will be, and start the same
version of openfsd, or a newer one, with no database there:

```
openfsd --db /var/lib/openfsd/openfsd.db --handoff on \
    --take-over 198.51.100.4:6810 --take-over-as 203.0.113.7:6810
```

- `--take-over` is the old server's v2 address: a name or an IP address, and the port.
- `--take-over-as` is where clients reach the new one. It takes IP addresses only. With IPv4 and IPv6, give one of each
  and a comma between them: `203.0.113.7:6810,[2001:db8::7]:6810`. Each client then stays with the kind of address
  that it uses. Without it, openfsd takes `--v2-public-host` if that is an IP address.
- `--take-over-as auto` is for a machine that does not know its public address beforehand. The new server asks the
  program of [`--dns`](v2-server.md#a-name-that-follows-the-server) for it, before it connects to the old one. If the
  program has no answer yet, it asks again until there is one.

That is all. The new server logs `handoff: this is the server now`, its `/readyz` answers 200, and the old one logs
`handoff: this server was handed over`. Then point the DNS name of the join link at the new address. With
[`--dns`](v2-server.md#a-name-that-follows-the-server) the new server does that itself, and the old one does not touch the name
any more. Both options can stay: once it has taken over, the server knows, and starts as usual. When it has handed over itself later, it only sends
clients on, and does not take the server back because of an option that is still there.

Until it is the server, the new one answers nobody: no client can log in, `/readyz` says 503, and its website and API
refuse every change with 503.

**Leave the old server running until the DNS change is everywhere**, for the time to live (TTL) of the record and a few
minutes more. It has no doors and no website any more, but whoever still comes to the old address is sent on.
The same join link works at both.

The two servers do not have to be on different machines. Two processes on one machine need two ports.

### Settings

| Flag | Environment | Default | |
|---|---|---|---|
| `--handoff on\|off` | `OPENFSD_HANDOFF` | `off` | another server with the same key may take this one's place |
| `--take-over HOST:PORT` | `OPENFSD_TAKE_OVER` | | start by taking the place of the server at this address |
| `--take-over-as IP:PORT[,IP:PORT]` | `OPENFSD_TAKE_OVER_AS` | `--v2-public-host`, if it is an IP address | where clients reach this server; `auto`: the program of `--dns` says it |

**The key is the permission.** While `--handoff` is on, whoever has the server's private key can get the whole database
and all clients. The key alone is enough to pose as the server in any case, so keep it as safe as the database.

## What happens

1. The new server connects to the old one's v2 port. Both prove that they have the key, and the connection is
   encrypted like a client's.
2. The old server sends a copy of the database. It works as usual meanwhile.
3. It saves the sweatbox sessions, and stops all writes to the database. Logins, positions, voice and messages go on;
   what would write waits.
4. It sends only the pages that have changed since the copy, and a hash of the whole file. The new server checks it,
   starts on it with its doors closed, and says that it is ready.
5. The old server tells its clients that another one goes on in its place
   ([`SERVER_AWAY`](protocol-v2.md#a-server-that-restarts-or-moves)), and gives the new one the list of who is online, with
   the messages that wait for them. It decides: it notes in a file that it has handed over, on the disk, and says so. From here on it never
   serves this database again, also after a crash.
6. The new server opens. Everybody is online there already, and their programs only have to come. The old one tells them where to go, with the message that networks of
   several servers use ([`EDGE_LIST`](protocol-v2.md#0x0a-edge_list)), and after three seconds closes the connections
   that are left. Whoever was thrown out in the last minutes stays out, and so does everybody whose
   [account changed](v2-server.md#accounts-that-change), also if that happens in these three seconds: the list goes over as well.

## When something goes wrong

Until step 5 the old server is the server. If the new one crashes, is too slow (10 seconds) or loses the connection,
the old one lets writes go on, and clients notice nothing. The new one starts over by itself.

From step 5 on the new server is the server. If it crashes, or did not hear the decision, it asks the old one again
when it starts.

| What you see | What to do |
|---|---|
| `handoff: cannot take over from …: …` | It says why: `--handoff` is off there, that server is of a kind that cannot, or it is newer than this one |
| `the addresses of this machine are not known yet: …` | With `--take-over-as auto`: the program of `--dns` failed, for the reason in the line. The old server goes on as if nothing had happened. On EC2, [what to check](aws.md#when-it-does-not-work) |
| It stays at `connecting to …` | The address, the firewall (UDP), or another key: a server does not answer a client that has the wrong key for it |
| `there is a database at … already` | If it is this server's own database, start without `--take-over`. If not, move it away, together with the files beside it that have its name and `-wal` or `-journal` at the end: they can hold its last changes |
| `…-wal is still here from an earlier database` | The database was moved away without this file. Put it where the database is now |
| `this server already took over from …` | `--take-over` names another address than it did when the server took over. Its database is the current one: leave it where it is, and take the option out |
| `it is not known here whether that server has handed over` | The server was started without `--take-over` while the copy was still waiting for the decision. Start it with that option again |
| `this server was about to take over from …` | The same, and there is no copy yet |
| `the database … was handed over to the server at …` | It was started as another kind of server (a role, a cluster, edge keys, v2 off). This database is not the server's any more |
| `could not read ….handoff` | The file is damaged. Find out which of the two servers has the newest accounts, and that no other one runs with them. Then delete the file on that machine, and start it without `--take-over` |
| The old machine is gone for good in the middle of it, and the new one keeps asking | If `openfsd.db` is there, it is the whole database, at least as it was at step 4. Delete `openfsd.db.handoff` and start without `--take-over` |

### Going back

Move the server again, the other way: start openfsd on the first machine with `--take-over` and the second one's
address. The database that is still there from before is kept as `openfsd.db.moved`.

To move it to a machine that has been the new one before, and still has the same `--take-over`, first move its
`openfsd.db` and `openfsd.db.handoff` away. Otherwise it only sends clients on, as it did.

To use the old copy instead, without what was written since:

1. Stop the new server. **Never have both running**: then there are two servers, each with half of the changes.
2. On the old machine, look for the database. If there is no `openfsd.db`, it is `openfsd.db.moved`: give it its name
   back, and the same to `openfsd.db.moved-wal` and `openfsd.db.moved-journal`, if they are there.
3. Delete `openfsd.db.handoff`, and start the old server without `--take-over`.

## Files

Beside the database, with its name in front:

| File | |
|---|---|
| `.handoff` | what became of a handoff: handed over (and to where), waiting for the decision, or taken over |
| `.incoming` | the copy, while it comes in |
| `.handoff-1`, `.handoff-2` | copies that the old server makes to send them; gone afterwards |
| `.moved` | the database of a server that handed over once and took over again, or tried to |

The old server needs free space for two copies of its database.

## Tests

`make handoff-check` runs the drill (`tests/handoff/drill.py`): servers that move while accounts are created without a
pause, where either server or both are killed at random moments, and servers that move back. Every confirmed account
must be on the server in the end, and the two may never be ready at the same time. The unit tests (`handoff`) move
clients between two servers on real sockets, with IPv4 and IPv6, and go through every way in which it can fail.
