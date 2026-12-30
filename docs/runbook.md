# Runbook

What to do when an openfsd alert fires, and the procedures around it: restoring a backup,
replacing a cluster member, rotating keys, overload and upgrades.

The alerts are in `deploy/prometheus/openfsd-alerts.yml` and the dashboard in
`deploy/grafana/openfsd.json` ([monitoring](operations.md#monitoring-files)). Every alert
carries a `runbook` annotation that names its section below (the alert name in lower case).
Health endpoints, metrics, supervision and backups are described in
[operations](operations.md); the cluster in [clustering](clustering.md); every limit in
[abuse limits](abuse-limits.md).

## First checks

On the server (the metrics are served to loopback without a token):

```sh
curl -s http://127.0.0.1:8000/readyz          # ready, and if not, "reasons"
curl -s http://127.0.0.1:8000/healthz         # no answer within a few seconds: the loop is stuck
curl -s http://127.0.0.1:8000/metrics | grep -E '^openfsd_(ready|overloaded|v2_tick|cluster_writable)'
journalctl -u openfsd --since -15min          # systemd; elsewhere the --log-file
systemctl status openfsd                      # its STATUS= line: clients online, ready or why not
```

In a cluster, from any member's host, with the same flags or environment as the server
(the command reads `OPENFSD_CLUSTER_ID`, `OPENFSD_CLUSTER_PEERS` and `OPENFSD_CLUSTER_DIR`
like the server does):

```sh
set -a; . /etc/openfsd/openfsd.env; set +a
openfsd cluster status              # the group as the first member that answers sees it
openfsd cluster status --node 2     # as member 2 sees it
```

The status is JSON: `state` (leader, follower...), `term`, `leader`, `writable`, `commit`,
`applied`, and per member `connected`, `match` (its log position) and `last_ack_ms`.

## Alerts

### OpenfsdDown

**Meaning.** Prometheus cannot scrape `/metrics`: the process is down or hung, the host or
network is down, or the scrape is refused (`401`/`403`: token).

**Check.** `systemctl status openfsd` (restarting? failed after `StartLimitBurst`?);
`curl -s -m 5 http://127.0.0.1:8000/healthz` on the host; the log's last lines; from the
Prometheus host, `curl -H "Authorization: Bearer $TOKEN" http://HOST:8000/metrics`.

**Act.** A process that will not start logs why on its last lines (port in use, database or key
file unreadable, bad flag). A hung process is restarted by the systemd watchdog; elsewhere
restart it by hand (`launchctl kickstart -k system/org.openfsd.server`,
`Restart-Service openfsd`). A token mismatch: put the same token in the server's
`OPENFSD_METRICS_TOKEN` and Prometheus's `credentials_file`. A database that fails to open:
[restore a backup](#restore-from-a-backup).

### OpenfsdNotReady

**Meaning.** `/readyz` has answered `503` for a minute, not because of a shutdown.

**Check.** `curl -s http://127.0.0.1:8000/readyz` and read `reasons`:

| Reason | Go to |
|---|---|
| `store: ...` | [OpenfsdStoreProbeFailing](#openfsdstoreprobefailing), [OpenfsdStoreSlow](#openfsdstoreslow) |
| `event loop lag ...`, `worker queue ...`, `output backlog ...` | [Overload](#overload) |
| `fsd: at the connection limit` | [OpenfsdFsdConnectionsNearLimit](#openfsdfsdconnectionsnearlimit) |
| `cluster: no leader known (read-only)` | [OpenfsdClusterReadOnly](#openfsdclusterreadonly) |
| `starting: ...` that stays | the first store probe never answered: the store is stuck; check the log |

**Act.** Per reason, above. Load balancers stop sending new clients while it lasts; clients
already connected are not affected.

### OpenfsdRestarting

**Meaning.** `process_start_time_seconds` changed 3 times in 30 minutes: a crash loop,
watchdog kills, or an OOM killer.

**Check.** `journalctl -u openfsd -b | grep -E 'watchdog|Main process exited|Killed'`;
`dmesg | grep -i oom`; the log lines just before each start.

**Act.** Watchdog kills (`Watchdog timeout`) mean the event loop stopped for longer than
`WatchdogSec` (5 s): see [overload](#overload), and raise `WatchdogSec` only to keep the server
up while you investigate. OOM: give the machine more memory or lower `--fsd-max-clients`. A crash
(segfault, assertion) is a bug: keep the log lines and a core file if you have one, and report it.

### OpenfsdEventLoopLag

**Meaning.** The loop's 250 ms timer fires more than 100 ms late at the 99th percentile. All
FSD relay, v2 ticks and HTTP on this server wait that long.

**Check.** Dashboard: v2 tick and interest times, FSD flush duration, worker queue, CPU of the
host (`top -H -p $(pidof openfsd)`: is the main thread at 100%?). A VM that is paused or
starved by its host shows the same.

**Act.** See [overload](#overload).

### OpenfsdOverloaded

**Meaning.** A load threshold (`--overload-loop-lag-ms`, `--overload-store-ms`,
`--overload-queue`, `--overload-backlog-mb`) has failed for 2 minutes. With `--overload-shed on`
(the default) new FSD logins are refused.

**Act.** See [overload](#overload).

### OpenfsdSheddingLogins

**Meaning.** New FSD logins have been refused ("Server busy") for 5 minutes. Users notice.

**Act.** See [overload](#overload). If the server is healthy for the users already online and
the threshold is simply too low for this machine, raise the threshold that `/readyz` names
and restart.

### OpenfsdFsdConnectionsNearLimit

**Meaning.** FSD connections are above 90% of `--fsd-max-clients`; at the limit new ones get
"Server full".

**Check.** `openfsd_fsd_connections` against `openfsd_fsd_clients` (connections that never log
in point at scanners or abuse); `openfsd_fsd_refused_total`.

**Act.** If the load is real and the machine has headroom (loop lag, CPU), raise
`--fsd-max-clients` and restart. Otherwise point users at the
[openfsd client](client.md), which connects over v2, or at another server.

### OpenfsdFsdOutputOverflows

**Meaning.** More than 5 FSD clients in 10 minutes were dropped because their output queue
(512 KiB) filled: they did not read fast enough.

**Check.** The log's `output queue full, disconnecting` lines: one callsign again and again is
a broken client or link; many at once means the server's uplink is saturated or a broadcast storm
(`openfsd_fsd_sent_bytes_total` rate, `openfsd_fsd_lines_relayed_total`).

**Act.** Uplink: check the host's interface and its provider's limits. A storm from one client:
kick or ban it in the web interface. One broken client: nothing to do on the server.

### OpenfsdFsdPerIpRefusals

**Meaning.** Many FSD connections were refused for the per-address limit (`--fsd-max-per-ip`,
512).

**Check.** The log's `fsd: refused ADDRESS: too many connections from this address` lines (info,
at most 10 every 10 s, then a count of the rest) name the addresses; count connections per
address on the host (`ss -tn state established '( sport = :6809 )'`). Is it an event venue or a
club behind NAT, or one host opening connections in a loop?

**Act.** Shared NAT: raise `--fsd-max-per-ip` for the event. Abuse: block the address in the
firewall.

### OpenfsdStoreProbeFailing

**Meaning.** The database health query failed. Logins, web sign-ins and every write fail or are
about to.

**Check.** The log's `store:` and `db:` lines. Disk: `df -h /var/lib/openfsd`, `dmesg` for I/O
errors. PostgreSQL: is the server reachable, are connections exhausted? Cluster: see
[OpenfsdClusterReadOnly](#openfsdclusterreadonly) (the replicated store refuses writes without
a majority).

**Act.** Free disk space or fix the database server; the probe recovers by itself. A corrupt
SQLite file (`database disk image is malformed`): stop the server, check it with
`openfsd backup --check /var/lib/openfsd/openfsd.db`, and if it fails,
[restore a backup](#restore-from-a-backup).

### OpenfsdStoreSlow

**Meaning.** The probe query's 99th percentile is above 250 ms.

**Check.** Disk latency (`iostat -x 1`), another process filling the disk, a backup running
(`openfsd_backup_running`), PostgreSQL load.

**Act.** Move the database to faster storage, or stop what competes for the disk.

### OpenfsdBackupFailed

**Meaning.** A scheduled backup failed in the last day.

**Check.** `journalctl -u openfsd | grep backup:` gives the reason (disk full, permissions,
the check of the copy failed).

**Act.** Fix the cause, then take one by hand to confirm:
`openfsd backup --db /var/lib/openfsd/openfsd.db /var/lib/openfsd/backups/manual.db` and
`openfsd backup --check /var/lib/openfsd/backups/manual.db`. If the copy's check fails, the
database itself may be damaged: check it too.

### OpenfsdBackupStale

**Meaning.** No successful backup for over 13 hours (two default intervals): either the newest
is that old, or none has succeeded since the process started 13 hours ago. With another
`--backup-interval`, adjust the rule's thresholds.

**Check.** `ls -lt /var/lib/openfsd/backups | head`; `openfsd_backups_total`; the log.

**Act.** As for [OpenfsdBackupFailed](#openfsdbackupfailed). A backup directory on a full or
read-only disk fails every time.

### OpenfsdBackupStuck

**Meaning.** A backup has been running for over an hour.

**Check.** Disk throughput, database size (`openfsd_backup_last_size_bytes` of the last good
one).

**Act.** A restart cancels it (the temporary file is removed); the next one starts within a
minute if the newest backup is older than the interval.

### OpenfsdClusterNoLeader

**Meaning.** This member has known no leader for 15 s. Elections normally finish in 1–2 s.

**Check.** `openfsd cluster status` on several members: do they agree on the term? Which
members are `connected`? Can the members reach each other on the cluster port (UDP)?

**Act.** Most often a majority of voters is down or cut off: bring members back or heal the
network. See [OpenfsdClusterReadOnly](#openfsdclusterreadonly).

### OpenfsdClusterReadOnly

**Meaning.** This member cannot reach a leader with a majority. It keeps serving the clients it
has, but refuses new FSD and API logins, sector claims, API writes and settings changes.

**Check.** `openfsd cluster status` on each member. Count the voters (and witnesses) that are up
and connected: fewer than a majority means quorum is lost. If the others have a leader and
this one does not, this member is cut off (firewall, routing, its own network).

**Act.**

- Members down: start them (`systemctl start openfsd`); the group elects a leader as soon as a
  majority is back, and writes resume with no restart of the others.
- A member that lost its disk cannot come back under its old id:
  [replace it](#replace-a-cluster-member).
- Only one member cut off: fix its network; its clients can reconnect to another member
  meanwhile.
- There is no command to force a minority to take writes. If a majority is gone for good,
  found a new group from the newest backup or a surviving member's copy, or run it as a
  single server ([restore](#restore-from-a-backup)).

### OpenfsdClusterTermChurn

**Meaning.** More than 3 term changes in 15 minutes on this member: repeated elections.

**Check.** `openfsd_cluster_member_last_ack_seconds` on the leader (which member drops out),
packet loss between members (`ping`, `mtr`), loop lag and CPU on each member, VM pauses
(steal time). A member under heavy load answers heartbeats late.

**Act.** Fix the link or the overloaded member. Raising `--cluster-election-ms` (default 1000)
on every member trades slower failover for fewer elections on a lossy link.

### OpenfsdClusterLeaderChurn

Same as [OpenfsdClusterTermChurn](#openfsdclustertermchurn), counted in leader changes.

### OpenfsdClusterMemberUnreachable

**Meaning.** On the leader, a member has not answered for over 5 s for a minute. The group runs
with one vote fewer; one more failure may cost the majority.

**Check.** The member `node` label names it: `systemctl status openfsd` on its host,
`openfsd cluster status --node N`.

**Act.** Restart it if it is down; it catches up from the log or a snapshot. If its host or
disk is gone, [replace it](#replace-a-cluster-member). With a spare configured, the leader
promotes the spare after `--cluster-spare-after` (5 min) by itself.

### OpenfsdClusterReplicationLag

**Meaning.** On the leader, a member is more than 1000 log entries behind for 2 minutes.

**Check.** That member's disk (`iostat`), CPU, and whether it is receiving a snapshot
(`openfsd_cluster_snapshot_chunks_sent_total` rising on the leader,
`openfsd_cluster_snapshots_restored_total` on the member).

**Act.** A member catching up from a snapshot clears by itself. One that stays behind needs a
faster disk or less load; while it lags it still votes, but it cannot help a write commit.

### OpenfsdClusterApplyLag

**Meaning.** This member has over 1000 committed entries it has not applied to its copy.

**Check.** Its disk and CPU; the log for store errors.

**Act.** As for replication lag. A member whose log write or fsync failed stops taking part
until it is restarted: fix the disk and restart it.

### OpenfsdClusterWritesFailing

**Meaning.** Writes made on this member were refused or timed out in the last 5 minutes.

**Check.** Whether the group was read-only or electing at the time
(`openfsd_cluster_writable`, term changes).

**Act.** A blip during an election needs nothing (writes in flight are retried once). A steady
rate: see [OpenfsdClusterReadOnly](#openfsdclusterreadonly) and
[OpenfsdClusterTermChurn](#openfsdclustertermchurn).

### OpenfsdV2HandshakesShed

**Meaning.** For 10 minutes more than 5 new v2 connections per second were dropped unanswered:
over `--v2-handshakes-per-s`, the handshake queue full, or the receive path behind. Clients
retry, so a short burst after a restart is normal.

**Check.** `openfsd_v2_handshakes_pending` and the handshake threads
(`openfsd_v2_handshake_threads` below `openfsd_v2_handshake_threads_max` means that more were
not needed): idle threads with shedding means the rate limit is the cause; `openfsd_v2_receive_overload_total` rising means the
receive path is the cause. Does the number of sessions grow (real users) or not (a flood)?

**Act.** Real users and idle handshake threads: raise `--v2-handshakes-per-s`. A flood from
spoofed addresses is stopped by the cookie and costs little; from real addresses, block them in
the firewall. Receive path: see [OpenfsdV2ReceiveDrops](#openfsdv2receivedrops).

### OpenfsdV2SessionsNearLimit

**Meaning.** v2 sessions online have been above 90 % of `--v2-max-sessions` (20000) for 5
minutes. At the limit new logins get `SERVER_FULL`; resumes of sessions still online go through.

**Check.** Is it real load (`openfsd_v2_sessions` by role, a scheduled event) or many sessions
from few addresses (`openfsd_v2_refused_total{reason="per_ip"}`)? Loop lag and the tick time
(`openfsd_v2_tick_seconds`) say whether the machine has room.

**Act.** If the machine has headroom, raise `--v2-max-sessions` and restart (one 8-CPU server
held 33-57k in the capacity tests, see docs/v2-server.md). Otherwise add an edge.

### OpenfsdV2PerIpRefusals

**Meaning.** More than 50 v2 logins or new connections in 10 minutes were refused for the
per-address session limit (`--v2-max-per-ip`, 1024): `reason="per_ip"` at login,
`reason="per_ip_handshake"` for new connections dropped before key work while an address
already had twice the limit.

**Check.** The log's `v2: login from ADDRESS ... refused: UNAVAILABLE (There are too many
connections from your internet address. …)` lines name the addresses. An event venue or club behind NAT, or one host opening
sessions in a loop?

**Act.** Shared NAT: raise `--v2-max-per-ip` for the event. Abuse: block the address in the
firewall.

### OpenfsdV2ReceiveDrops

**Meaning.** The kernel dropped v2 datagrams because a UDP receive queue was full (Linux).

**Check.** Loop lag and v2 tick times (the loop reads late), and the receive buffer the server
got: an unprivileged server is capped at `net.core.rmem_max`.

**Act.** `sysctl -w net.core.rmem_max=67108864` (and in `/etc/sysctl.d/` to keep it) and restart;
see [v2 UDP tuning](operations.md#v2-udp-transport-tuning-linux). If the loop is the cause, see
[overload](#overload).

### OpenfsdV2VoiceDrops

**Meaning.** Listeners miss parts of what is said. `reason` says why: `socket`, the kernel's send buffer had no room
for a frame to all its listeners; `overload`, there was more voice than the server has time to send, so it left out the
weakest signals ([voice](v2-server.md#voice)).

**Check.** For `socket`: does the log have `voice: the kernel gives the v2 socket a send buffer of only ... KiB` at the
start? For `overload`: `openfsd_v2_voice_listeners` (many people on one frequency?), `openfsd_v2_voice_budget_datagrams`,
and in a VM the number of NIC queues (`ethtool -l`).

**Act.** For `socket`: `sysctl -w net.core.wmem_max=4194304` (and in `/etc/sysctl.d/` to keep it) and restart. For
`overload`: more CPUs and as many NIC queues, or another edge. See
[v2 UDP tuning](operations.md#v2-udp-transport-tuning-linux).

### OpenfsdV2ResumeFailures

**Meaning.** Over 15 minutes, more than half of the resume tokens presented were refused and
more than one every 20 s.

**Check.** Expected after: a v2 key change on a single server (tokens are signed with a key
derived from it), an outage longer than the 2-minute token lifetime, or more than two
`openfsd cluster rotate-key` in a few minutes. In a cluster a token is single use per member;
clients presenting it twice are refused.

**Act.** Usually nothing: refused clients log in again. If it continues with no such cause,
look for clock jumps on the server (token lifetimes use wall time).

### OpenfsdV2AbuseDisconnects

**Meaning.** v2 sessions are being closed for breaking the rate or validity rules.

**Check.** The log's `dropped: too many refused messages` lines name the label, session id and
address. One user again and again: a modified or broken client. Many at once after a client
release: a client bug.

**Act.** Contact or ban the account in the web interface. Do not loosen the limits for one client.

### OpenfsdV2LoginFailures

**Meaning.** More than one refused v2 login per second for 10 minutes.

**Check.** The log's `v2: login from ADDRESS (cid N) refused: CODE (message)` lines (info, at
most 10 every 10 s, then a count of the rest) name the addresses, accounts and reasons
(`AUTH_FAILED`: wrong password; `SERVER_FULL`: a limit). Per-address limiting
(`--v2-logins-per-min`, 10) already applies, and one for each account
([password attempts](abuse-limits.md#password-attempts)): `openfsd_password_attempts_refused_total` counts
what both refused, and a `login: too many wrong passwords for CID` line names an account that is being guessed at.
Its owner still gets in, from where they logged in before and from anywhere new with their first three attempts.

**Act.** Block the addresses in the firewall if they are guessing. Password checks, FSD and v2
together, are bounded (8 at once, `--auth-queue` waiting): past that, logins are refused as busy
(`openfsd_v2_logins_busy_total`) rather than queued, so the database work on the same pool keeps
going.

### OpenfsdFsdLoginsRateLimited

**Meaning.** FSD logins are being refused by the per-address limit (`--fsd-logins-per-min`, 10)
at more than one every 2 s.

**Check.** The log's `fsd: login from ADDRESS (CALLSIGN) refused: too many attempts from this
address` and `too many wrong passwords for this CID` lines (info, at most 10 every 10 s) name them. Only
wrong attempts count.

**Act.** Block an address that is guessing; behind shared NAT at an event, raise
`--fsd-logins-per-min`.

### OpenfsdV2TickSlow

**Meaning.** The longest v2 snapshot tick between scrapes stays above 30 ms: the server is near
its capacity.

**Act.** See [overload](#overload) and the [v2 capacity notes](v2-server.md#capacity).

### OpenfsdV2InterestStepSlow

**Meaning.** One step of the tier (interest) pass holds the loop for more than 30 ms.

**Act.** As for [OpenfsdV2TickSlow](#openfsdv2tickslow).

### OpenfsdV2InterestPassSlow

**Meaning.** The interest pass, its steps together, takes more than half of its 1 s period.

**Act.** As for [OpenfsdV2TickSlow](#openfsdv2tickslow).

### OpenfsdV2P2PMostlyRelayed

**Meaning.** With 20 or more live peering tickets, more than half the peer directions are not
direct, so the server carries their traffic. Informational.

**Check.** Expected where both clients are behind a symmetric NAT and neither has IPv6 or a router
that forwards a port, and with older clients where one has a symmetric NAT
([NAT matrix](p2p.md#nat-matrix)). A sudden change at one time points at a client release or a
network change.

**Act.** Nothing on the server; it relays as it would without P2P.

### OpenfsdV2P2PMismatches

**Meaning.** A spot check found a state received peer to peer that differed from what its
sender sent the server: a modified client, or a bug.

**Check.** The log names the sender. P2P is suspended for a sender that two different peers
report.

**Act.** Look at the account; report it as a bug if it is a stock client.

### OpenfsdMetarSourceFailing

**Meaning.** Clients ask for METARs and get "no weather profile", because the server cannot fetch
them: `curl` is missing, or the last fetches failed. Everything else works.

**Check.** The log's `metar:` lines: `curl was not found` at the start, or `the source of weather
reports is failing (REASON)`. Then the source itself, on the server's host:
`curl -sS https://tgftp.nws.noaa.gov/data/observations/metar/stations/EIDW.TXT`.

**Act.** Install `curl` and restart; let the server reach the source (HTTPS and DNS out, a proxy
through `https_proxy`); or name another source, or `off`, with `OPENFSD_METAR_URL`
([weather reports](operations.md#weather-reports)). The server tries a failing source again by
itself, at most 10 minutes after the last try, when a client asks.

### OpenfsdHttpErrors

**Meaning.** More than 5% of HTTP responses are `500`.

**Check.** The log around the errors; usually a store error (see
[OpenfsdStoreProbeFailing](#openfsdstoreprobefailing)).

**Act.** Fix the cause; report unexplained `500`s with the log lines.

### OpenfsdWebRefusals

**Meaning.** More than 1000 requests to the website or the API in 10 minutes were answered `429`
(`reason="rate"`: one address asked for more than 200 pages a second) or `503` (`reason="busy"`: more
than 512 waited for a worker). No person and no program that polls comes near
([limits](abuse-limits.md#http-and-web-srchttphttpc-srcweb)).

**Check.** Is the website behind a reverse proxy on another machine? Then `--trusted-proxy` must name
it: otherwise everybody counts as one address. If not, count connections per address on the host
(`ss -tn state established '( sport = :8000 )'`), or look into the proxy's log. The live server is not
in danger: logins, flight plans and the probes do not wait behind these requests.

**Act.** Set `--trusted-proxy`. Abuse: block the address in the firewall.

## Overload

The server marks itself not ready and, with `--overload-shed on`, refuses new FSD logins when one
of these holds for 3 s; it recovers after 5 good seconds by itself. Find which from `/readyz`:

| Reason | Usual cause | Action |
|---|---|---|
| `event loop lag` | CPU: too many clients for the box, a huge broadcast, v2 ticks or interest steps too long | Check `top -H`; v2 tick/step times; move users to another server or a bigger machine |
| `worker queue` | password checks (a login storm, above all after a restart, or guessing; `openfsd_password_checks_total{by="bcrypt"}`) or slow database work | `--workers N` (more threads for bcrypt and the database) if `openfsd_worker_threads` is at `openfsd_worker_threads_max` and CPUs are idle; block guessing addresses |
| `store` | slow or failing disk or database | see [OpenfsdStoreSlow](#openfsdstoreslow) |
| `output backlog` | slow FSD clients, or the uplink is full | check the uplink; slow clients are dropped at 512 KiB each |

Thresholds are flags (`--overload-loop-lag-ms`, `--overload-store-ms`, `--overload-queue`,
`--overload-backlog-mb`; `0` disables one). `--overload-shed off` keeps the warnings and
`/readyz` but never refuses logins: use it only if you would rather let everyone in slowly.

Users already online are never disconnected for overload. v2 sessions keep flying; the v2 server
sheds new handshakes when its receive path fills (`openfsd_v2_handshakes_shed_total`).

## Restore from a backup

**Single server (SQLite).** As in [operations](operations.md#restore):

```sh
openfsd backup --check /var/lib/openfsd/backups/openfsd-20261212T060000Z.db
systemctl stop openfsd
mkdir -p /root/broken && mv /var/lib/openfsd/openfsd.db* /root/broken/
install -m 0600 /var/lib/openfsd/backups/openfsd-20261212T060000Z.db /var/lib/openfsd/openfsd.db
systemctl start openfsd && curl -s http://127.0.0.1:8000/readyz
```

With `DynamicUser=yes`, give the file the owner of `/var/lib/openfsd` (`stat -c %U`). Keep the
v2 key file (`openfsd-v2.key`): it is not in the backup, and a new key means new join links
for every user.

**PostgreSQL / YugabyteDB.** Restore with the database's own tools; openfsd needs nothing more.

**Cluster.** A member's backup (`--backup-dir` on a member, or by hand
`openfsd backup --db /var/lib/openfsd/cluster/store.db FILE` while it runs) is a complete
SQLite database. It runs as a single server with `--db`, and it can found a new group. A
running group never loads a backup: it is recovered by its members.

- One member lost: [replace it](#replace-a-cluster-member); it gets the data from the others.
- A majority lost for good: found a **new** group from the newest backup, or from a surviving
  member's copy. Writes committed after that backup are lost.

  1. If a member survived, take its copy: with it running (read-only, not ready), wait until
     `openfsd cluster status --node N` shows `applied` equal to `commit` (a member rebuilds
     its copy from its own log at start, up to the last commit it knew of), then
     `openfsd backup --db /var/lib/openfsd/cluster/store.db /root/survivor.db` and
     `openfsd backup --check /root/survivor.db`. Writes the survivor never learned were
     committed are not in it. Then stop every surviving member.
  2. Choose a new `--cluster-id` (for example `net-2`) and the members of the new group. A
     surviving host may be reused, but with an **empty** `--cluster-dir` (move the old one
     aside; never start it again under the old id). Copy the old `node.key` into the new
     directory to keep the member's key, or run `openfsd cluster key` for a new one, and write
     the new group's `--peers` from those keys. Node ids are the new group's own.
  3. On the first member: `openfsd cluster seed /root/survivor.db --cluster-id net-2
     --node-id 1 --peers "$PEERS" --cluster-dir /var/lib/openfsd/cluster`, then start it;
     then start the others with empty directories and without `--cluster-bootstrap`
     ([clustering](clustering.md#founding-a-group-from-an-existing-database)).
  4. Update the environment file of every member (`OPENFSD_CLUSTER_ID`,
     `OPENFSD_CLUSTER_PEERS`), and the edges' `--core` links for members on new hosts or with
     new v2 keys.

  Accounts, settings, web sessions, API tokens, flight plans and bans come back as they were
  in the backup. The group's
  token-signing key is new, so v2 resume tokens of the old group are refused (clients log in
  again); a member started with its old `--v2-key` keeps its join link.
- Or run the backup as a single server: `openfsd --db FILE`.
- Never copy a member's `cluster` directory to another member or restore an old copy of it:
  its log and votes would no longer match what it promised the others.

## A group that was never finished, and whose other servers are gone

`openfsdctl fleet make-group` was cut short, and `make-group --cancel` refuses, because the other two
servers do not answer. They can be a core without this one, so go on only when they never run again: they
do not exist any more, or `sudo systemctl disable --now openfsd` was done on both (`openfsdctl stop` is not
enough: openfsd starts again with the machine). Accounts that were made there in the meantime are lost.
On the first server:

```sh
sudo openfsdctl backup /root/group.db
sudo systemctl stop openfsd
sudo cp /etc/openfsd/openfsd.env.before-group /etc/openfsd/openfsd.env
sudo openfsdctl restore /root/group.db
sudo openfsdctl fleet make-group --cancel
```

It is a single server again, with the accounts it knew last and the settings from before the group.

## Replace a cluster member

For a member whose host or disk is gone, or to move a member to a new host. The new member
always gets a **new id**: ids are never reused.

1. On the new host, create its key and note the public key:

   ```sh
   openfsd cluster key --cluster-dir /var/lib/openfsd/cluster
   ```

2. Configure it like the others with its own entry added to `--peers`
   (`5@10.0.0.5:7100#<key5>`) and `--node-id 5`, without `--cluster-bootstrap`, and start it. It
   waits to be added.
3. From any member's host, take the old member out, then add the new one:

   ```sh
   openfsd cluster remove 2
   openfsd cluster add 5@10.0.0.5:7100#<key5>/voter
   ```

   Remove before add so the group never counts a dead voter in a larger majority. Raft takes
   out one member at a time; if the one leaving is the leader, it hands leadership away first.
4. Watch it catch up: `openfsd cluster status` shows member 5 `connected` with `match` reaching
   the leader's `commit`, and on the leader `openfsd_cluster_replication_lag{node="5"}` falls to 0.
   It becomes a voter once caught up.
5. Update `--peers` on every member's configuration to the new list (the group's directory is
   already right; `--peers` is what a member uses to find the others when it starts).

A spare (`/spare`) does steps 3 and 4 by itself when a voter is silent for
`--cluster-spare-after`: the spare becomes a voter and the dead voter a spare. Replace the dead
one afterwards to get the spare back.

To hand leadership away before maintenance on the leader: `openfsd cluster transfer ID`.

## Key rotation

| Key | Where | Rotation |
|---|---|---|
| v2 server key | `openfsd-v2.key` beside the database, on a cluster member in `--cluster-dir` (`--v2-key`) | **Not supported as a rotation.** Clients pin the key through the join link, and a single server also signs resume tokens with a key derived from it. Replacing it is a new identity: stop the server, move the file away, start it (a new key is created and the new join link logged), and give every user the new link. Sessions in flight cannot resume. Do this only if the key leaked. |
| Cluster member key | `--cluster-key` (default `DIR/node.key`) | **No in-place rotation.** Replace the member under a new id with a new key ([above](#replace-a-cluster-member)). |
| Token-signing keys (cluster) | replicated in the group | `openfsd cluster rotate-key` adds a new key. Every member and edge accepts it at once and signs with it a minute later. The group keeps the 3 newest; tokens signed with older ones stop verifying. Resume tokens live 2 minutes and peering tickets 5 minutes, so rotate at most once every few minutes. A single server has no separate token key (see the v2 server key). |
| Web and FSD JWT secret | in the database | `POST /api/v1/config/resetsecretkey` as an administrator ([API](api/openapi.yaml)): a new random secret; every JWT and web session stops working, opaque API tokens keep working. |
| API tokens | in the database | Delete them in the web interface (API tokens page) or with the API, and create new ones. |
| `/metrics` token | `OPENFSD_METRICS_TOKEN` | Change it in the environment file and restart, then in Prometheus's `credentials_file`. |

Back up `openfsd-v2.key` and each member's `node.key` with the same care as the database: they
are not in the database backups.

## Upgrade

**Single server.**

1. Take a backup and check it:
   `openfsd backup --db /var/lib/openfsd/openfsd.db /root/openfsd-before-upgrade.db` and
   `openfsd backup --check /root/openfsd-before-upgrade.db`.
2. Install the new binary (`install -m 0755 openfsd /usr/local/bin/openfsd`) and restart
   (`systemctl restart openfsd`). The restart drains: FSD clients get a message and reconnect;
   v2 clients resume with their tokens.
3. Check `/readyz` and `openfsd_build_info{version}`. The schema is migrated on first start;
   to go back, restore the backup from step 1 with the old binary.

**Cluster: one member at a time.**

1. Check the group is healthy: `openfsd cluster status` shows every member connected and
   `writable: true`.
2. For each follower in turn: install the new binary, `systemctl restart openfsd`, wait until it
   is ready and its `applied` matches the leader's `commit` in `openfsd cluster status`.
3. Last, the leader: `openfsd cluster transfer ID` to a member already upgraded, then upgrade
   and restart it as above.
4. The dashboard's Version panel shows each version's count during the upgrade.

Members do not negotiate versions. Mixed versions are safe only while no member writes an
operation record the older ones do not know, which a release that adds one must say in its
notes. When in doubt, upgrade in a quiet hour so that the mixed period is short, and take a
backup on a member first.
