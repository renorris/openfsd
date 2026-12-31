# Upgrades and compatibility

The servers of an openfsd network are updated one at a time while the network keeps running
(`openfsdctl fleet update`, or each server's hourly automatic update; see
[Updates](install.md#updates)). During such a rolling update two releases run side by side,
sometimes for hours, and clients keep whatever version they have. This page says how that stays
safe, and what a change to openfsd has to do to keep it so.

## What operators see

Nothing, normally. Each server restarts once; v2 clients fail over or resume within seconds, keep their sessions
and [show nothing of it](v2-server.md#restarts); classic FSD clients, which are [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported),
have to reconnect. The update from a release that does not have [quiet restarts](v2-server.md#restarts) is the last that people see:
the server that stops has to tell their programs. Clients never have to update when servers do,
with [one exception](#a-port-that-nobody-sees) for those of v2.0.0-rc.1 and older.

Behind that, every server knows its **compatibility level**, a number that goes up when a
release adds something older servers would not understand: a new kind of replicated write, a
database schema change. A network runs at the lowest level all its servers support, so new
features that need the new level stay off until the last server has the release that has them.

| Where | What it shows |
|---|---|
| `openfsd --compat` | `HIGHEST LOWEST`: the levels this binary can run at |
| `/readyz` | `version`, `compat` (this server's highest level); on a cluster member `cluster.level` |
| `openfsd cluster status` | `level` (the group's), `compat`, `version`, and each member's `compat` and `version` |
| `openfsdctl status`, the console's **This server**, **Details** | the release, and the group's level |
| metrics | `openfsd_cluster_level`, `openfsd_cluster_halted` |

| Level | What it added |
|---|---|
| 1 | the first v2 releases |
| 2 | the language of an account ([storage](storage.md#languages)) |

### Clusters

A replicated group records its level in its log. The leader raises it by one once **every**
member (voters, witnesses and spares) has said it supports the next level, and has kept saying
so for 10 minutes. A rolling update that is still going, or a member that went back to the
older release, holds it. The level never goes down.

When it rises, every member moves its copy of the database to the new level's schema at the same
point in the log, so all copies stay the same, and from then on the group accepts the new kinds
of writes.

A member whose release cannot run at the group's level (one put back on an old release after the
group moved on, or a new member installed from an old release) stops taking part instead of
misreading the group. It stays running and says why: `/readyz` is not ready with the reason,
`cluster status` shows `halted`, and the log says

```
cluster: the group runs at compatibility level 2; openfsd v2.0.3 supports up to 1: update this server
```

Update it and it catches up from the others. Nothing it held is lost: the group's data is on the
other members.

### Accounts that change while servers differ

A new password, a suspension or a deleted account [counts on every server at once](v2-server.md#accounts-that-change) when all
servers have this. Beside a server of v2.0.0-rc.1 or an older one:

| Core | Edge | What happens |
|---|---|---|
| newer | older | Whoever is online there is disconnected, with a reason in English. A resume token from before the change still works there, for up to three minutes after its session ended |
| older | newer | As before: whoever is online on an edge stays until they leave. New logins get the account as it is now |

In a [group](clustering.md) a member of the older release does not hear of accounts that are changed on the others: whoever is
online there stays until they leave.

Either release takes the other's resume tokens. There is one exception: for a day after an account changed, newer servers refuse
the tokens that an older one gives it. Its client then logs in with the password by itself, and has a new session.

### A port that nobody sees

Servers newer than v2.0.0-rc.1 [answer only programs that show that they have the server's public key](v2-server.md#a-port-that-nobody-sees).
Older ones do not show it:

| Client, or server that connects | Server | What happens |
|---|---|---|
| newer | older | they connect as before |
| older | newer, `--v2-hidden off` (the default in a network of several servers) | they connect as before |
| older | newer, `--v2-hidden on` (the default of a server on its own) | no answer, as if the server were off, until the client is updated |

This is the one case in which clients have to update with a server. To give them time, set `--v2-hidden off` before the update,
and `on` when `openfsd_v2_handshakes_dropped_total{reason="no_key"}` would only count scanners.

### Rollbacks

`openfsdctl update` keeps the previous binary, and goes back to it on its own if the new
release is not healthy within a few minutes (`openfsdctl rollback` does the same by hand).

- **One server (SQLite)**: before updating, openfsdctl copies the database
  (`/var/lib/openfsd/backups/pre-update-VERSION-TIME.db`; the newest three are kept). If the
  older release then refuses the database because the newer one migrated it, the copy goes back
  in place; the database as the newer release left it is kept beside it
  (`openfsd.db.from-TIME`), since changes made while the newer release ran are only there.
- **A cluster member**: rebuilt from the group's log at every start, so it needs no copy. Going
  back is refused once the group's level is above what the older release supports (fix forward
  with a newer release). The 10 minutes before a level rises are the window for a rollback.
- **PostgreSQL**: migrations only add (tables, columns with defaults), so the older release keeps
  working on a migrated database, and servers sharing one database migrate it once, under a lock.

### Skipping releases

A server may update from any earlier release straight to the newest. When a release
cannot run beside some older one, `deploy/release.conf` names the oldest it can update from
(`min_upgrade_from`), the release notes carry it, and openfsdctl updates in two hops: first to
the newest release at or above it, then on.

## Rules for changes

A change keeps every release a server might still run beside working, and never requires
clients to update. The parts that cross a version boundary, and what to do with each:

| Part | Rule |
|---|---|
| Replicated writes (`src/cluster/rsm.h` ops) | A new op is a new level: raise `OPENFSD_COMPAT` in `src/core/compat.h`, give the op that level in `rsm_op_level`, and keep the old way of writing for while the group is below it (`group_propose` refuses an op above the group's level). Never change what an existing op means. |
| Database schema (`src/db/db.c`) | A new migration is a new level: raise `OPENFSD_COMPAT`, bump `DB_SCHEMA_VERSION`, and append the level's schema to `level_schema[]`. Code must work with the schema of every level from `OPENFSD_COMPAT_MIN` up: a cluster member runs on the older schema until the group's level rises. |
| PostgreSQL schema (`src/store/pg.c`) | Additive only (tables, nullable columns or columns with defaults, indexes), idempotent; the previous release keeps running on it. |
| Cluster, control-plane and transport messages | Append fields; readers skip what they do not know. Never bump a strict format byte (`RSM_VERSION`, `SNAP_VERSION`, `HELLO_VERSION`, `RAFT_WIRE_VERSION`, `CTL_VERSION`): a server of the previous release would drop every peer of the new one. |
| Voice between servers (`src/ctl/vwire.h`) | Servers tell each other what they can in the hello of a link (`CTL_CAP_*` in `src/ctl/wire.h`). A server that does not announce voice is sent none, and voice goes around a relay that does not. So while a network is updated, people on servers of both kinds hear each other only once both are new; everything else goes on. Append fields to a transmission's info; a new kind of record needs a new capability. |
| Files of the sweatbox (`src/v2srv/sweatbox_lib.c`) | Rows of the settings table that every server of a group reads. Append fields to the row about a file. An older server skips a row that it cannot read and takes its place for a free one, so a new kind of file, and one that older servers must not give to everybody, gets places of its own behind theirs (`SB_NAV_SLOTS`, `SB_OWN_SLOTS`, `SB_WORLD_SLOTS`). They do not look there. |
| Killed sessions and changed accounts (`src/v2srv/killed.c`) | Rows of the settings table for each server (`v2.killed.<edge>` and `v2.killed.<edge>.<n>`; older servers read all that begin so, and write the first), and the text that a server hands over with. A server skips an entry that it cannot read, so a new kind of entry begins with a character that is no hexadecimal digit. The epoch in a resume token is where older servers have random bits: neither the length nor the version of the token changes. |
| Who is online, for the next start or the server that takes over (`src/v2srv/held.c`) | Records of fields with a tag and a length each. Give a new field a new tag; a reader skips the tags that it does not know, so an update and a step back to the older release both keep people online. A field that is missing has to have a sensible meaning. |
| v2 client protocol | New messages and fields are optional; a client that does not know them still works. Features clients may lack are negotiated through `CLIENT_INFO` / `SERVER_INFO` capabilities. |
| Classic FSD | Unchanged lines, relayed verbatim, while the server still has it: it is [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported), so nothing new is added for it and it may go away. |
| What openfsdctl reads | `make ctl-check` fails until `install.sh` follows (docs/install.md). |

`OPENFSD_COMPAT_MIN` is the lowest level a binary still runs at; it keeps the code for every
level from there up. Raise it only after a release that served the older level beside the newer
one has been out for a while, and say so with `min_upgrade_from`, because a server older than
that release can no longer update straight to it.

Tests: `test_cluster.c` runs a group through a rolling update across a level (held while one
member lacks it, raised once all have it, a member put back stops), and the state machine and
snapshot cases of a member that is too old.
