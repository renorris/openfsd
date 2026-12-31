# Operations

Running one openfsd server reliably: health checks, metrics, supervision, shutdown, durability,
backups and restore, and what to expect when something fails.

A single server is one process on one machine. Nothing survives the loss of that machine, so
the goal is: a crashed or hung process is back within seconds with no acknowledged write lost,
and a lost disk costs at most the time since the last backup.

## Recovery targets (single server)

| Failure | What happens | Clients notice | Target | Measured |
|---|---|---|---|---|
| Process crash (`kill -9`, segfault, OOM kill) | the supervisor restarts it; SQLite recovers from its WAL | disconnect, reconnect (the clients' own retry) | back and ready < 5 s | ready ~10 ms after restart, no acknowledged write lost (`make crash-test`, macOS laptop) |
| Event loop hung | systemd's watchdog misses its ping and restarts the process (Linux); elsewhere an external `/healthz` probe must do it | as for a crash, after `WatchdogSec` | `WatchdogSec` + restart | — |
| Planned restart or upgrade (`SIGTERM`) | not ready at once, stops listening, tells every client, writes down who is online, exits; the next start has everybody online again | nothing: [restarts](v2-server.md#restarts). Plaintext FSD clients: a text message, then a disconnect | drained in ≤ 1 s, ≤ 5 s with plaintext FSD clients | no message, no jump, no text lost (`make quiet-check`) |
| Overload | not ready (load balancers stop sending), new FSD logins refused with "Server busy" | new logins wait; nobody online is affected | — | — |
| Disk lost or database destroyed | restore the newest backup | accounts and settings changed since that backup are gone | ≤ backup interval (6 h default) of changes | — |

Resuming sessions without a disconnect is not part of the plaintext FSD protocol: there a restart always drops
the connections, and clients reconnect.

## Health endpoints

Both are unauthenticated, answered on the event loop from memory (they never wait for the
database), and cheap enough to poll every second. `HEAD` works too. Each address may ask 1000 times a
second, whatever else is asked from there ([limits](abuse-limits.md#http-and-web-srchttphttpc-srcweb)). Contract:
[openapi.yaml](api/openapi.yaml).

### `GET /healthz`: alive

```json
{"status":"ok","uptime_s":3600,"loop_lag_ms":1}
```

Always `200` while the process serves HTTP (draining included). The answer comes from the
event loop itself, so **no answer within the probe's timeout means the loop is stuck**. Use it
for liveness: Docker `HEALTHCHECK`, Kubernetes `livenessProbe` with a 1–5 s timeout, or a
restart script.

### `GET /readyz`: ready for traffic

```json
{"ready":false,"status":"not ready","draining":false,"overloaded":true,"loop_lag_ms":12,
 "store_ms":2,"reasons":["worker queue 412 jobs (limit 256)"]}
```

`200` when ready, `503` with `reasons` otherwise. Not ready while any of these holds:

| Reason | Threshold (flag; `0` disables) |
|---|---|
| `starting: store not probed yet` | until the first database probe answers (a few ms after start) |
| `draining: shutting down` | from `SIGTERM` until exit |
| `store: last probe failed` | the last database probe returned an error |
| `store: no answer for N ms` / `store: last probe took N ms` | `--overload-store-ms` (2000) |
| `event loop lag N ms` | worst lag over the last 5 s above `--overload-loop-lag-ms` (500) |
| `worker queue N jobs` | more jobs waiting for a worker than `--overload-queue` (256) |
| `output backlog N bytes` | FSD output queued for all clients above `--overload-backlog-mb` (256) |
| `fsd: at the connection limit` | `--fsd-max-clients` reached |

`reasons` is for people; alert on the status code and on the metrics, not on the text. Whether the server is
ready is looked at for every answer; the numbers under `v2` and `sweatbox` may be a quarter of a second old.

### What is measured

- **Event-loop lag**: a 250 ms timer on the loop records how late it fires. Anything that holds
  the loop (a huge broadcast, a slow callback) shows up here first.
- **Store latency**: every second a trivial query is queued on the worker pool. Its time from
  submit to answer covers both the database and the wait for a worker (password hashing and
  database work share the pool).
- **Flush lag**: how late coalesced FSD broadcasts are written after their `--fsd-flush-ms`
  deadline, and how long each flush spends writing.
- **Worker queue depth**, **output backlog** (sum and largest per-client FSD queue) and
  **connection counts**, sampled every second.

### Load shedding

When the load checks (lag, store, worker queue, backlog) fail for **3 seconds in a row**, the
server logs `health: overloaded (...)` and refuses new logins before any password check runs:
FSD clients get `$ER` 12 "Server busy; try again in a minute", v2 clients `UNAVAILABLE` (they
retry after a growing delay), and on a core the logins its edges forward are answered busy.
v2 resumes still go through. Clients already online are not touched. After **5 good seconds** it logs `health: load back under the limits` and accepts
logins again. The warning repeats every minute while overloaded.
`--overload-shed off` keeps the warnings and `/readyz` but never refuses logins.

Independently of the overload state, password checks have a bounded queue: 8 run on the
workers at once, FSD and v2 logins (and a core's forwarded ones) together, and at most
`--auth-queue N` (`OPENFSD_AUTH_QUEUE`, default 256) wait. When there is one too many, the last one from the
address that has the most waiting is refused the same way at once
([who waits for a check](abuse-limits.md#who-waits-for-a-check)). Only as many run as there are [threads for checks](#threads): a
queue of 264 takes about 13 seconds with one thread and 5 with three, and longer on a slow or busy machine. Whoever has
waited for 60 seconds on plaintext FSD ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)), or for 25
on v2 (an edge waits 20 for its core), is told that the server is busy; v2 clients try again by themselves. Database jobs
on the same pool go first.
An account that has logged in within 24 hours takes no check at its next login, and does not wait for those of
others ([passwords](crypto.md#passwords)); after a restart everybody's first login does. A refused password always takes one,
also when there is no such account.

## Metrics

`GET /metrics` serves the [Prometheus text format](https://prometheus.io/docs/instrumenting/exposition_formats/).

**Access.** Without a token it is served only to loopback clients that did not come through a
proxy (no `X-Forwarded-For`, `Forwarded` or `X-Real-IP`); others get `403`. To scrape from
another machine, set a token with `--metrics-token T`, preferably through the environment
(`OPENFSD_METRICS_TOKEN`) so it stays out of `ps`:

```sh
OPENFSD_METRICS_TOKEN=$(openssl rand -hex 24) openfsd ...
```

```yaml
# prometheus.yml
scrape_configs:
  - job_name: openfsd
    scrape_interval: 15s
    authorization: { type: Bearer, credentials_file: /etc/prometheus/openfsd.token }
    static_configs: [{ targets: ["fsd.example.org:8000"] }]
```

Behind a TLS proxy, scrape through the proxy (the token is then required) or block `/metrics`
there and scrape port 8000 directly over a private network.

| Metric | Type | Meaning |
|---|---|---|
| `openfsd_build_info{version}` | gauge | always 1 |
| `process_start_time_seconds` | gauge | unix time the process started |
| `openfsd_ready` | gauge | 1 when `/readyz` would answer 200 |
| `openfsd_draining` | gauge | 1 while shutting down |
| `openfsd_overloaded` | gauge | 1 in the overload state |
| `openfsd_overload_episodes_total` | counter | times it entered the overload state |
| `openfsd_loop_lag_seconds` | histogram | event-loop timer lateness |
| `openfsd_loop_seconds_total{part}` | counter | time of the event loop's thread by what it did: `wait` (idle), `receive` (v2 packets), `interest` (who sees whom), `snapshot`, `send` (other v2 packets), `voice`, `fsd` (plaintext FSD, officially unsupported, and the bridge to it), `web`, `sweatbox` (flying the training aircraft), `other`. Together they are the time that passed, so `1 - rate(openfsd_loop_seconds_total{part="wait"}[1m])` is how busy it is |
| `openfsd_loop_passes_total` | counter | times the event loop looked for work |
| `openfsd_store_latency_seconds` | histogram | health probe query time on its worker |
| `openfsd_store_probe_seconds` | gauge | last probe, submit to answer (−1 before the first) |
| `openfsd_store_probes_total`, `openfsd_store_probe_failures_total` | counter | probes answered, failed |
| `openfsd_worker_threads`, `openfsd_worker_threads_max` | gauge | worker threads now, and at most (`--workers`); they [come and go](#threads) |
| `openfsd_worker_queue_depth` | gauge | jobs waiting for a worker |
| `openfsd_worker_jobs_running` | gauge | jobs running |
| `openfsd_worker_jobs_total` | counter | jobs finished |
| `openfsd_password_checks_total{by="bcrypt"\|"memory"}` | counter | passwords checked, at logins of every kind and on the website: with bcrypt (40 to 60 ms of CPU each), or known from an earlier login, right or wrong. A CID without an account counts as neither |
| `openfsd_passwords_remembered` | gauge | accounts whose password is known ([passwords](crypto.md#passwords)), at most 16,384 |
| `openfsd_fsd_connections`, `openfsd_fsd_max_connections` | gauge | FSD sockets open (any state), the limit |
| `openfsd_fsd_clients{type="pilot"\|"atc"}` | gauge | clients online |
| `openfsd_fsd_accepts_total` | counter | FSD connections accepted |
| `openfsd_fsd_refused_total{reason="full"\|"per_ip"}` | counter | refused at accept |
| `openfsd_fsd_made_room_total` | counter | connections closed before their login because a new one needed the place: when all are taken, or all of one address |
| `openfsd_fsd_logins_total` | counter | successful logins |
| `openfsd_fsd_login_failures_total{reason}` | counter | `credentials`, `rating`, `callsign_in_use`, `rate_limited`, `overloaded` |
| `openfsd_fsd_kicks_total` | counter | kicks and per-account disconnects |
| `openfsd_fsd_output_overflows_total` | counter | clients dropped for a full output queue (too slow) |
| `openfsd_fsd_lines_received_total` | counter | lines from clients |
| `openfsd_fsd_lines_dropped_total{kind="text"\|"other"}` | counter | lines not passed on because the client was above its rate: text messages; positions, questions and plans for many people ([limits](abuse-limits.md#plaintext-fsd-tcp-default-1270016809)). No client reaches either |
| `openfsd_fsd_floods_total` | counter | clients disconnected because they went on all the same |
| `openfsd_fsd_input_pauses_total` | counter | times the server stopped reading from a client whose input budget (16 KiB/s) was used up |
| `openfsd_fsd_lines_relayed_total` | counter | lines queued to other clients, one per recipient |
| `openfsd_fsd_received_bytes_total`, `openfsd_fsd_sent_bytes_total` | counter | FSD bytes |
| `openfsd_fsd_fast_positions_thinned_total` | counter | fast positions (`^`) not relayed to a distant pilot, one per recipient (`--fsd-tiers`) |
| `openfsd_fsd_socket_writes_total` | counter | socket sends from output flushes, one per client with output |
| `openfsd_fsd_leading_writes_total` | counter | of those, sent at once: a client's first output after a quiet spell (`--fsd-flush-leading`) |
| `openfsd_fsd_output_backlog_bytes`, `openfsd_fsd_output_backlog_max_bytes` | gauge | FSD output queued: total, largest client |
| `openfsd_fsd_shedding_logins` | gauge | 1 while new logins are refused |
| `openfsd_fsd_flush_lag_seconds` | histogram | coalesced flush lateness (leading writes have no deadline and are not in it) |
| `openfsd_fsd_flush_duration_seconds` | histogram | socket writing time per flush |
| `openfsd_write_pool_threads`, `openfsd_write_pool_threads_max` | gauge | threads sharing socket writes now, and at most (`--fsd-write-threads`) |
| `openfsd_write_pool_shared_batches_total`, `openfsd_write_pool_helper_items_total` | counter | flushes shared, writes done by helpers |
| `openfsd_v2_*` | | v2 sessions, logins, packets, ticks and pass times: see [the v2 server](v2-server.md#operations) |
| `openfsd_v2_tick_duration_seconds` | histogram | how long the snapshot ticks took, every one of them |
| `openfsd_v2_tick_period_seconds` | gauge | the time from one tick to the next, which a tick has to fit in (0.033) |
| `openfsd_v2_ticks_skipped_total` | counter | ticks left out because the server was behind: people saw aircraft move late |
| `openfsd_v2_writes_limited_total` | counter | v2 flight plans and sector claims refused by the per-session store write limit (1/s, burst 10) |
| `openfsd_v2_flight_plans_relinked_total` | counter | stored flight plans attached to a v2 session at a login, resume or label change ([flight plans](v2-server.md#flight-plans)) |
| `openfsd_v2_refused_total{reason="full"\|"per_ip"\|"per_ip_handshake"\|"per_account"}` | counter | v2 sessions refused for `--v2-max-sessions` or `--v2-max-per-ip` at login, new connections dropped before key work from an address at twice its limit, or sessions refused because the account has 16 online at that address |
| `openfsd_password_attempts_refused_total{for="address"\|"account"}` | counter | logins, of every protocol and the website, refused before the password was looked at: too many wrong ones from the address, or for the account ([password attempts](abuse-limits.md#password-attempts)). `account` rising: somebody guesses from many addresses, and the log names the CID |
| `openfsd_v2_connections_ended_total{reason="half_open"\|"no_login"}` | counter | connections that made room for newer ones, the oldest first: they never finished connecting, or did not log in. Only a flood makes it rise |
| `openfsd_v2_packets_over_limit_total` | counter | packets dropped before decryption because one connection sent over 5,000 a second |
| `openfsd_v2_waiting_dropped_total` | counter | messages to people whose program was on its way back after a [restart](v2-server.md#restarts), dropped because too many waited: 64 KB for one person, 16 MB for all |
| `openfsd_v2_logins_busy_total` | counter | v2 logins refused `UNAVAILABLE`: password checks full or shed ([load shedding](#load-shedding)) |
| `openfsd_core_logins_total{result="checked"\|"busy"}` | counter | a core: logins its edges forwarded, checked or answered busy |
| `openfsd_v2_snapshot_threads`, `openfsd_v2_snapshot_threads_max` | gauge | threads that prepare and send snapshots now, and at most, the event loop's among them |
| `openfsd_v2_handshake_threads`, `openfsd_v2_handshake_threads_max`, `openfsd_v2_handshakes_pending` | gauge | threads for new connections' key work now, and at most; connections waiting for it |
| `openfsd_v2_handshakes_shed_total` | counter | INITIALs dropped unanswered (rate, queue full, receive backlog); clients retry |
| `openfsd_v2_handshakes_dropped_total{reason="address_rate"\|"limit"\|"no_key"\|"bad_cookie"\|"reply_budget"}` | counter | INITIALs dropped for the per-address handshake rate, the connection or half-open limit (or a refused hello), no sign that the sender has the server's public key ([scanners, and clients too old](v2-server.md#a-port-that-nobody-sees)), a cookie not valid for the address; RETRY and VERSION replies not sent over their budget |
| `openfsd_v2_max_sessions` | gauge | `--v2-max-sessions` (0 = none) |
| `openfsd_v2_receive_overload_total` | counter | receive passes that found the queues filling, so new handshakes were shed for 200 ms |
| `openfsd_v2_receive_kernel_drops_total` | counter | datagrams the kernel dropped for a full receive queue (Linux) |
| `openfsd_v2_receive_sockets` | gauge | UDP sockets the v2 port is read from |
| `openfsd_v2_voice_enabled`, `openfsd_v2_voice_terrain` | gauge | 1 with [voice](v2-server.md#voice) on; 1 with a terrain file loaded. With voice off, only the first is there |
| `openfsd_v2_voice_sessions`, `openfsd_v2_voice_transmitting`, `openfsd_v2_voice_listeners` | gauge | sessions whose client has voice, transmissions on the air (recordings included), the listeners of all of them together |
| `openfsd_v2_voice_recordings`, `openfsd_v2_voice_recording_bytes` | gauge | recordings (ATIS) the server repeats, and their memory |
| `openfsd_v2_voice_transmissions_total` | counter | transmissions begun |
| `openfsd_v2_voice_received_datagrams_total`, `openfsd_v2_voice_sent_datagrams_total` | counter | voice datagrams from clients; those handed to the socket, to listeners and to other edges |
| `openfsd_v2_voice_dropped_total{reason}` | counter | dropped of those from clients: `malformed`, `rate`, `stale` (for a radio that was retuned, or from a session that is not online or has no voice), `refused` (no radio that may transmit, or no known place), `muted`, `cut` (too long), `late`, `old` (lay in this server for more than 60 ms); of those to listeners: `overload` (over the budget, the weakest signals first), `budget` (over what that client's connection may take), `path` (its new address is not validated yet), `closed` (its connection takes none), `socket` (no room in the kernel). `budget`, `path` and `closed` are added up once a second |
| `openfsd_v2_voice_rounds_total`, `openfsd_v2_voice_round_seconds_total`, `openfsd_v2_voice_round_max_seconds` | counter, counter, gauge | times that voice was sent, the loop's time for it, the longest since the last scrape |
| `openfsd_v2_voice_wait_max_seconds` | gauge | the longest a voice datagram can have waited in this server since the last scrape, from the socket to the last listener: an upper bound |
| `openfsd_v2_voice_budget_datagrams` | gauge | voice datagrams that may go out in 20 ms now ([overload](v2-server.md#voice)); it falls when frames wait |
| `openfsd_v2_voice_gather_seconds` | gauge | how long voice frames now wait in the server for others to go out with, at most 0.002; 0 while voice takes little of the loop's time ([how it keeps up](v2-server.md#voice)) |
| `openfsd_v2_voice_names_waiting` | gauge | messages about who is talking that wait for their turn; the audio goes first |
| `openfsd_v2_voice_paths_total`, `openfsd_v2_voice_radio_seconds_total`, `openfsd_v2_voice_slice_max_seconds` | counter, counter, gauge | radio paths computed, the loop's time for keeping the lists of listeners fresh, its longest slice since the last scrape |
| `openfsd_v2_voice_lists_overdue` | gauge | transmissions whose list of listeners is late; above 0 for long, the server has too little time for them |
| `openfsd_sweatbox_on` | gauge | 1 while the [sweatbox](sweatbox.md) is switched on |
| `openfsd_sweatbox_sessions`, `openfsd_sweatbox_sessions_running` | gauge | training sessions, and those that are not paused (0 while nobody is on the server: they [stand still](sweatbox.md#sessions)) |
| `openfsd_sweatbox_due` | gauge | commands and aircraft of training sessions that wait for their turn, such as the first commands of a scenario that just came: 0 again after some seconds |
| `openfsd_sweatbox_aircraft` | gauge | training aircraft on the network; they are not in `openfsd_v2_sessions` |
| `openfsd_sweatbox_clients` | gauge | v2 clients of operators that follow the sweatbox |
| `openfsd_sweatbox_files`, `openfsd_sweatbox_library_bytes` | gauge | airports, scenarios, saved sessions and navigation data in the library, and the size of all of them as they are stored |
| `openfsd_sweatbox_commands_total{result="ok"\|"refused"}` | counter | commands of operators |
| `openfsd_sweatbox_uploads_total{result="ok"\|"refused"}` | counter | files sent to the library |
| `openfsd_sweatbox_steps_total`, `openfsd_sweatbox_busy_seconds_total` | counter | steps of 200 ms done, and the event-loop time they took |
| `openfsd_sweatbox_step_seconds`, `openfsd_sweatbox_step_max_seconds` | gauge | the last tick's steps, and the longest since the last scrape |
| `openfsd_sweatbox_dropped_seconds_total` | counter | simulated time left out because the server was too busy: should stay 0 |
| `openfsd_metar_source_up` | gauge | 0 while [weather reports](#weather-reports) cannot be fetched: `curl` is missing or the last fetches failed |
| `openfsd_metar_fetches_total{result="ok"\|"unknown"\|"failed"}` | counter | reports asked of the source: got one, it has none for that station, no usable answer |
| `openfsd_metar_threads`, `openfsd_metar_threads_max` | gauge | threads that wait for the source now, and at most; they [come and go](#threads) |
| `openfsd_metar_requests_total{result="report"\|"none"}` | counter | clients' weather requests answered, from memory or after a fetch |
| `openfsd_winds_source_up` | gauge | 0 while the [winds aloft](#winds-aloft) for the sweatbox cannot be fetched: `curl` is missing or the last fetch failed |
| `openfsd_winds_forecasts_total{result="fetched"\|"disk"\|"failed"}` | counter | forecasts of the winds aloft: fetched, read again from the disk, not to be had |
| `openfsd_winds_bytes_total` | counter | bytes of forecasts fetched |
| `openfsd_airports_ready` | gauge | 1: the [airports for the sweatbox](#airports-for-the-sweatbox) are there; 0: they are on their way, or could not be fetched |
| `openfsd_airports_fetches_total{result="fetched"\|"failed"}` | counter | downloads of that file |
| `openfsd_airports_bytes_total` | counter | bytes of it downloaded |
| `openfsd_http_connections` | gauge | HTTP connections open |
| `openfsd_http_connections_accepted_total` | counter | HTTP connections accepted |
| `openfsd_http_connections_refused_total` | counter | HTTP connections closed at once: every place was taken, and none by an idle connection |
| `openfsd_http_connections_dropped_total{reason="room"\|"slow"\|"memory"}` | counter | HTTP connections the server closed: idle when somebody new needed the place, too slow to send a request or to read an answer, too much memory for bodies or answers |
| `openfsd_http_buffer_bytes{of="requests"\|"answers"}` | gauge | request bodies still coming in (at most 8 MiB), answers not read yet (at most 64 MiB) |
| `openfsd_web_refused_total{reason="rate"\|"busy"}` | counter | requests answered `429` because the address sent too many, or `503` because too many waited for a worker ([limits](abuse-limits.md#http-and-web-srchttphttpc-srcweb)) |
| `openfsd_web_work_waiting` | gauge | requests of the website and the API that wait for a worker now (at most 256) |
| `openfsd_http_requests_total{code}` | counter | HTTP responses by status code |
| `openfsd_backups_total{result="ok"\|"error"}` | counter | scheduled backups since start |
| `openfsd_backup_last_success_timestamp_seconds` | gauge | last good backup since start (0 = none) |
| `openfsd_backup_last_duration_seconds`, `openfsd_backup_last_size_bytes` | gauge | that backup's duration and size |
| `openfsd_backup_running` | gauge | 1 while a backup is written |

Suggested alerts: `openfsd_ready == 0` for 1 min; `openfsd_overloaded == 1`;
`histogram_quantile(0.99, rate(openfsd_loop_lag_seconds_bucket[5m])) > 0.1`;
`increase(openfsd_backups_total{result="error"}[1d]) > 0`;
`time() - openfsd_backup_last_success_timestamp_seconds > 2 * interval` (after the first backup);
`rate(openfsd_fsd_output_overflows_total[5m]) > 0`; for v2,
`rate(openfsd_v2_receive_kernel_drops_total[5m]) > 0` together with
`openfsd_v2_tick_max_seconds > 0.03` or `openfsd_v2_interest_pass_seconds > 0.5` (the pass is
spread over the ticks: the box is near its limit, see [capacity](v2-server.md#capacity)).
These and more are ready to load in `deploy/prometheus/openfsd-alerts.yml` (below).

### Live metrics

`GET /metrics/live` is for a program that follows the server closely, such as the
[Performance page](install.md#performance) of openfsdctl. It has the same access rule as `/metrics` and the same samples,
without the `# HELP` and `# TYPE` lines. Asking takes nothing from Prometheus: the metrics "since the last scrape"
begin again only with a request for `/metrics`.

After the samples there is a line for every snapshot tick that is over, of the last 512 (17 s). `?after=N` leaves out
the ticks up to number N, so a program that asks twice a second misses none of them. A number that is higher than the
last tick, from before a restart, gives all of them.

```
now_us 1215489098674
tick_parts other wait receive interest snapshot send voice fsd web sweatbox
tick 625 1215488949353 33198 382 111 23 9 1642 74 27411 144 57 31 97 5366 18 0 0
```

A `tick` line has the tick's number, when it began, the time until the next one began, how late it began, how long the
tick itself took, how many sessions got a snapshot, the STATE records in them, and the longest a voice packet waited in
the server. Then comes what the event loop's thread did from this tick to the next, in the order of `tick_parts`. All
times are in microseconds; `now_us` and the beginnings are of one clock, which has no relation to the date. New fields are
added to the end of a line only.

### Monitoring files

| File | What it is |
|---|---|
| `deploy/prometheus/openfsd-alerts.yml` | Prometheus alerting rules: availability, overload, store, backups, cluster, v2, P2P, weather, HTTP. Each alert's `runbook` annotation names its section in the [runbook](runbook.md). |
| `deploy/grafana/openfsd.json` | Grafana dashboard (import it; pick the Prometheus data source, then the job and instances): clients, traffic, v2 handshakes, tick and interest times, loop and store health, P2P, cluster, backups, weather. |
| `tests/ops/openfsd-alerts.test.yml` | `promtool test rules` unit tests for the alerts that combine series. |
| `tests/ops/check-metrics.sh` | Scrapes a running server and fails if a metric the rules or the dashboard use is not served. |

```yaml
# prometheus.yml
rule_files: [/etc/prometheus/openfsd-alerts.yml]
scrape_configs:
  - job_name: openfsd        # OpenfsdDown matches up{job="openfsd"}
    ...
```

Some series exist only when their feature is on, and the alerts and panels on them stay
empty otherwise:

| Series | Needs |
|---|---|
| `openfsd_v2_*` | the v2 listener (on by default; absent with `--v2-listen off`) |
| `openfsd_sweatbox_*` | an all-in-one server with the v2 listener on (`--sweatbox off` included: then `openfsd_sweatbox_on` is 0) |
| `openfsd_backup*` | `--backup-dir` (SQLite store or cluster member) |
| `openfsd_metar_*` | weather reports (on by default; absent with `--metar-url off` and on a core or relay) |
| `openfsd_winds_*` | an all-in-one server whose sweatbox can be switched on (absent with `--winds-url off` or `--sweatbox off`) |
| `openfsd_airports_*` | an all-in-one server whose sweatbox can be switched on, once the licence of the [airports](#airports-for-the-sweatbox) is accepted |
| `openfsd_cluster_*` | cluster mode (`--cluster-id` ...) |
| `openfsd_cluster_replication_lag`, `openfsd_cluster_member_last_ack_seconds` | the member that is leader at the time |

Every name the rules and dashboard use was checked against real scrapes: a single server with
`--v2-listen` and `--backup-dir` serves all but `openfsd_cluster_*`, and a one-member cluster
(`--cluster-id ops --node-id 1 --peers 1@127.0.0.1:17100#KEY --cluster-bootstrap`, plus
`--backup-dir`) serves all of them:

```sh
tests/ops/check-metrics.sh http://127.0.0.1:8000/metrics                  # cluster member, all features
tests/ops/check-metrics.sh --allow-missing openfsd_cluster_ http://127.0.0.1:8000/metrics
OPENFSD_METRICS_TOKEN=... tests/ops/check-metrics.sh https://fsd.example.org/metrics
promtool check rules deploy/prometheus/openfsd-alerts.yml
promtool test rules tests/ops/openfsd-alerts.test.yml
```

Loss and round-trip time per v2 connection are not exported yet, so no alert or panel covers
them; the server-side drops (kernel receive drops, handshakes shed, rate-limited messages) are.

## Threads

The server starts with one thread, the event loop's (a server of a [cluster](clustering.md) has one more). It starts others
only when there is too much work for those that run, one at a time, and ends them when they are not needed any more.

| Threads | At most | One more starts when | They end |
|---|---|---|---|
| Workers: password checks, the database, files | `--workers` (4) | there is a first job; later, when all are busy and a job has waited 20 ms | after a minute without need, one after the other |
| v2 handshakes | half the CPUs, up to 4; none on one CPU | the same | the same |
| Weather reports | 4 | the same | the same |
| Winds aloft for the sweatbox | 1 | the first forecast is needed | the same |
| v2 snapshots, receiving, sending, voice | the CPUs after the first, up to 7 | the event loop has worked for 60 % of the last quarter of a second, and a tenth of its time is work that one more thread could share; the next one after another 0.3 seconds | when the loop has been below 25 % for a minute, one every 5 seconds |
| Plaintext FSD writes ([officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported)) | `--fsd-write-threads` (the CPUs after the first, up to 7) | the same | the same |

- When nobody is connected, all of them end at once.
- Password checks use the CPU and wait for nothing, so they get one thread, and other work goes before them, but for a check that
  has waited for 100 ms while none runs. When some have waited for 0.5 seconds without a break they get a second thread,
  and so on, up to the CPUs there are. They lose one for every 2 seconds in which none waited. One worker is always left for the
  other work, if there is more than one. So with 4 workers there are 1 to 3, with 1 or 2 workers, or one CPU, there is one.
- On Linux the CPUs are those the server may use: the ones it is bound to (`CPUAffinity=` or `AllowedCPUs=` of systemd,
  `--cpuset-cpus` of Docker), or its quota (`CPUQuota=`, `--cpus`), rounded up, if that is less.
- If the system gives no thread, the others do the work, and the log says so. If there is no other one, the event loop
  does it, and everything else waits meanwhile. Only weather and winds are left out then, because their source may take
  long to answer.
- `openfsd_worker_threads`, `openfsd_write_pool_threads`, `openfsd_v2_snapshot_threads`, `openfsd_v2_handshake_threads` and
  `openfsd_metar_threads` say how many there are now, and the same names with `_max` how many there can be. The log has a
  line when the first one is added, and none after that.

## Supervision

### Linux: systemd (recommended)

`deploy/openfsd.service` in the repository runs openfsd as `Type=notify` with a
watchdog, restart on any exit, a private state directory and a strict sandbox.

```sh
install -m 0755 openfsd /usr/local/bin/openfsd
install -m 0644 deploy/openfsd.service /etc/systemd/system/
install -d -m 0700 /etc/openfsd     # optional: openfsd.env with OPENFSD_METRICS_TOKEN=...
systemctl daemon-reload && systemctl enable --now openfsd
journalctl -u openfsd               # the first start prints the administrator password
systemctl status openfsd            # shows openfsd's STATUS= line: clients online, ready or why not
```

openfsd speaks the `sd_notify` protocol itself (no libsystemd): `READY=1` once it listens,
`STATUS=` every 10 s, `STOPPING=1` when it drains, and `WATCHDOG=1` at half of `WatchdogSec`.
The pings come from the event loop, so a stuck loop stops them and systemd kills and restarts
the process. While [nobody is on the server](#with-nobody-on-the-server) there are none: it tells systemd a longer
period first (`WATCHDOG_USEC=`), and the one of the unit again as soon as it wakes, before it does anything else. This
needs systemd 248 or newer; with an older one it goes on pinging. `WatchdogSec=5s` leaves room for a large event's busiest second; lower it if you
want faster detection. The unit's other settings: `Restart=always`, `RestartSec=1s`,
`TimeoutStopSec=15s` (more than the 5 s drain), `LimitNOFILE=65536`, `DynamicUser=yes`,
`StateDirectory=openfsd` (`/var/lib/openfsd`, mode 0700), and hardening (`ProtectSystem=strict`,
`NoNewPrivileges`, no capabilities, `RestrictAddressFamilies`, `SystemCallFilter=@system-service`,
`MemoryDenyWriteExecute`, ...). The default ports (6809, 8000) need no privileges; to bind
below 1024 add `AmbientCapabilities=CAP_NET_BIND_SERVICE` and the same to
`CapabilityBoundingSet=`.

### macOS: launchd

`deploy/openfsd.plist` in the repository restarts openfsd whenever it exits
(`KeepAlive`), sends `SIGTERM` on stop and `SIGKILL` 15 s later.

```sh
# a service user (pick a free UniqueID below 500)
sudo dscl . -create /Users/_openfsd UniqueID 450
sudo dscl . -create /Users/_openfsd PrimaryGroupID 20
sudo dscl . -create /Users/_openfsd UserShell /usr/bin/false
sudo dscl . -create /Users/_openfsd NFSHomeDirectory /usr/local/var/openfsd
sudo install -m 0755 openfsd /usr/local/bin/openfsd
sudo install -d -m 0700 -o _openfsd /usr/local/var/openfsd
sudo install -m 0644 deploy/openfsd.plist /Library/LaunchDaemons/org.openfsd.server.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/org.openfsd.server.plist
sudo launchctl kickstart -k system/org.openfsd.server   # restart
```

launchd has no watchdog for a process that hangs without exiting. If you want one, run a
probe every 30 s (another launchd job or cron) that restarts the job when `/healthz` does not
answer:

```sh
curl -fsS -m 5 http://127.0.0.1:8000/healthz >/dev/null || launchctl kickstart -k system/org.openfsd.server
```

### Windows: service

`openfsd.exe --service` runs under the Service Control Manager: it reports *running* once it
listens, turns *Stop* (or system shutdown) into the same graceful drain as `SIGTERM`, and exits
with a nonzero code on failure so the recovery actions apply. Services start in
`C:\Windows\System32`, so give absolute paths, and log to a file (a service has no console).
From an elevated prompt:

```bat
mkdir C:\ProgramData\openfsd
sc.exe create openfsd start= auto binPath= "\"C:\Program Files\openfsd\openfsd.exe\" --service --db C:\ProgramData\openfsd\openfsd.db --backup-dir C:\ProgramData\openfsd\backups --log-file C:\ProgramData\openfsd\openfsd.log"
sc.exe description openfsd "openfsd FSD server"
rem restart after 1 s, then 5 s, then 30 s; forget failures after a day
sc.exe failure openfsd reset= 86400 actions= restart/1000/restart/5000/restart/30000
rem also restart when it exits with an error, not only when it crashes
sc.exe failureflag openfsd 1
sc.exe start openfsd
```

Restrict `C:\ProgramData\openfsd` to the service account and Administrators: the database
holds password hashes and the JWT secret. The SCM restarts a crashed or failed service but
cannot see a hung one; a scheduled task that runs every minute can:

```bat
powershell -Command "try { Invoke-WebRequest -UseBasicParsing -TimeoutSec 5 http://127.0.0.1:8000/healthz | Out-Null } catch { Restart-Service openfsd -Force }"
```

Running `openfsd.exe` in a console stays as before: Ctrl+C drains and exits.

### Docker

The image's `HEALTHCHECK` asks `/healthz` every 30 s, and once more if there is no answer within 3 s: a stuck server is
*unhealthy* within 40 s. Each check starts a process in the container, which costs more than a server with nobody on it.
On a machine with many such servers, `healthcheck: {disable: true}` in the compose file and one monitor that asks all of
them over HTTP is cheaper. `docker compose` restarts the
container (`restart: unless-stopped`) when it exits. Docker itself does not restart an
*unhealthy* container; under Swarm or Kubernetes, use `/healthz` for liveness and `/readyz`
for readiness. `docker stop` sends `SIGTERM` and waits 10 s, longer than the drain.

## With nobody on the server

An all-in-one server with nobody connected sleeps: no wakeups and no processor time, until a packet or a connection
comes or something is due. Nobody means that nobody has logged in over v2 or is about to, and that there is no plaintext
connection. Whoever connects to the v2 port and does not log in costs a few wakeups, and does not start the ticks. The
ticks go on for two seconds after the last one has gone, or for two minutes if their connection was lost: their place is
kept for so long. Whoever comes next is served at once, and from then on
everything runs as always, 30 ticks a second included.

- **The website** answers as always, and does not start the ticks. A monitor may keep its connection open.
- **What is due** still happens on time: backups, the hourly removal of expired flight plans and web sessions, the end
  of an HTTP connection that says nothing. Without any of that the server looks around once an hour.
- **[Demo traffic](v2-server.md#demo-traffic)** stands still, unless somebody has the map of the website open: then it flies,
  and the server has its ticks.
- **[Sweatbox](sweatbox.md#sessions)** sessions stand still and go on by themselves. One that nobody came back to for an
  hour is saved and closed, also in the sleep.
- **The health probe** of the database stops. A request for `/readyz` or `/metrics` starts one; its result is in the next
  answer. So a database that broke in the meantime shows from the second request on.
- **Metrics**: `openfsd_v2_tick_duration_seconds` and `openfsd_loop_lag_seconds` get no samples. The sleep is not counted
  as lag, nor as ticks that were left out.
- **`STATUS=`** for systemd stays as it was when the last one had gone.

Servers with a [role](deployment.md) and members of a [group](clustering.md) have links to keep and never sleep like this.
`make idle-check` measures it.

## Shutdown

The first `SIGTERM` or `SIGINT` (or a Windows service stop) starts a graceful shutdown:

1. `/readyz` answers `503` ("draining") and systemd gets `STOPPING=1`;
2. the FSD listener closes (no new clients) and a scheduled backup in progress is cancelled
   (its temporary file is removed);
3. every FSD client gets `#TM` from `server`: "The server is shutting down. Try to reconnect
   in a minute.", and is disconnected once its queued output is written;
4. an edge of a [network of servers](deployment.md) tells its clients to move to the other edges, which they do
   within a second or two, without a gap; a server without other edges tells them that it restarts, and they
   [go on by themselves](v2-server.md#restarts) when it is back. It waits up to a second for their answers. If it is not to come back (`SIGINT`, or `SIGUSR1` before
   `SIGTERM`), it tells them that it ends;
5. when every FSD connection is gone and nobody is left who can move, or after `--shutdown-grace-ms` (5000), the web server
   closes, worker jobs finish, who was online is written to `<database>.sessions`, and the database is closed
   (checkpointing its WAL).

A second signal skips the wait. The exit code is 0 after a clean shutdown.

## Durability

The database runs in WAL mode with `synchronous=FULL`: every committed write (accounts,
passwords, ratings, tokens, settings) is on disk before the API answers, so neither a crash nor
a power cut loses an acknowledged write. No real-time traffic touches the database (positions
and sessions live in memory), and all database work runs on worker threads, so this never
slows the event loop. Measured on an Apple-silicon laptop: an account update takes ~30 µs
instead of ~10 µs; reads are unchanged. On disks with slow `fsync` expect about one `fsync` per
write.

## Flight plans

Flight plans are kept in the store by account and callsign and attached again when the account
connects with that callsign ([details](v2-server.md#flight-plans)).

| Flag | Environment | |
|---|---|---|
| `--flight-plan-relink D` | `OPENFSD_FLIGHT_PLAN_RELINK` | `24h`; `90m`, `2d`, at least `1m`. A plan is attached within this long of its last use (filing, prefiling, amendment, the end of the session it was attached to); older plans are deleted hourly. On an edge-and-core network give every node the same value |

## Weather reports

Controllers and pilots ask the server for METARs (`$AX` in plaintext FSD, `METAR_REQUEST` in v2).
The server fetches each report from the US National Weather Service, which has them for airports
all over the world, and answers both protocols from the same memory. On a network of several
servers the all-in-one server or each edge does this for its own clients; a core and a relay never
do.

The server has no TLS code of its own: it runs `curl`. `curl` is in the container image, is
installed by `install.sh`, and comes with macOS and Windows 10 and later. Without it the server
starts as usual, says once in the log that `curl was not found`, and answers "no weather profile".

`--metar-url` (`OPENFSD_METAR_URL`) names another source, or `off`. `{station}` stands for the
airport's code:

```sh
OPENFSD_METAR_URL=https://tgftp.nws.noaa.gov/data/observations/metar/stations/{station}.TXT  # the default
OPENFSD_METAR_URL=https://aviationweather.gov/api/data/metar?ids={station}
OPENFSD_METAR_URL=off
```

A source answers with text in which one line is the report: the station, then the time
(`EIDW 092330Z ...`), with or without `METAR` or `SPECI` before it. Status 404 or 204, or an empty
answer, means that it has none for that station, and so does a redirect to the same URL with a `/`
after it (the default source does that). Other redirects are not followed and count as a failure. `http://` is accepted
for a source on your own network; anybody on the way can change those reports. The URL shows in the
machine's process list while `curl` runs, so keep passwords out of it.

What the source sees and how often it is asked:

- A request has the station's code and the user agent `openfsd`, and nothing about the server or
  its users.
- Only a station of exactly four letters or digits is asked for.
- A report is kept for 5 minutes, "no such station" for 2 and a failure for 1. Until then the
  source is not asked for that station again, and clients who ask at the same moment share one
  fetch.
- At most 4 fetches run at once, and at most 60 start per minute (after a burst of 40). Past that,
  a client gets "no weather profile" for a station that is not in memory.
- A fetch may take 10 seconds. After 3 failures in a row the server leaves the source alone for
  30 seconds, then twice as long each time up to 10 minutes, and then tries with one fetch. The log
  says when this begins and when the source works again; `openfsd_metar_source_up` is 0 in between.

`curl` runs without a shell and gets none of the server's sockets, files or (except on Windows)
environment, apart from the proxy and certificate variables `http_proxy`, `https_proxy`,
`all_proxy`, `no_proxy`, `SSL_CERT_FILE`, `SSL_CERT_DIR` and `CURL_CA_BUNDLE`.

## Winds aloft

The [sweatbox](sweatbox.md#wind) has the real wind: near the ground that of the weather reports above, and higher up a
forecast for the whole world. It comes from [NOAA's GFS model](https://registry.opendata.aws/noaa-gfs-bdp-pds/), which is in the public
domain and needs no account. Only an all-in-one server fetches it, only while a sweatbox session with real wind is open and somebody is
in it, and in a cluster each server fetches for its own sessions.

`--winds-url` (`OPENFSD_WINDS_URL`) names another source with the same files, or `off`: then sessions have no real wind, and their
weather reports are not asked for either. `{date}`, `{hour}` and `{step}` stand for the day and the hour (UTC) at which the forecast was begun,
and for how many hours later it is:

```sh
OPENFSD_WINDS_URL=https://noaa-gfs-bdp-pds.s3.amazonaws.com/gfs.{date}/{hour}/atmos/gfs.t{hour}z.pgrb2.1p00.f{step}   # the default
OPENFSD_WINDS_URL=https://storage.googleapis.com/global-forecast-system/gfs.{date}/{hour}/atmos/gfs.t{hour}z.pgrb2.1p00.f{step}
OPENFSD_WINDS_URL=https://nomads.ncep.noaa.gov/pub/data/nccf/com/gfs/prod/gfs.{date}/{hour}/atmos/gfs.t{hour}z.pgrb2.1p00.f{step}
OPENFSD_WINDS_URL=off
```

A source has to give parts of a file (HTTP ranges), and beside each file its list of contents, with `.idx` after the name. The file is
GRIB2 for the whole earth, packed simply or in groups (templates 5.0, 5.2 and 5.3), with a grid of a quarter of a degree at the finest.

- There is one forecast for each 6 hours (00, 06, 12 and 18 UTC), fetched about 6 hours before it is needed: the winds and
  temperatures at ten altitudes, 2 MB. The first session fetches two.
- A forecast is the one that was begun 12 hours before its time, or 18 or 24 hours if that is not there.
- What was fetched is kept in the directory `winds` beside the database (in the cluster directory of a cluster's server, in the working
  directory with PostgreSQL) and is there after a restart. Files more than two days old are deleted. You can delete all of it at any time.
- One fetch at a time, at most 32 MB, and 2 minutes for each request. After a failure the server leaves the source alone for 10
  minutes, then twice as long each time, up to an hour. The log says when this begins and when it is over;
  `openfsd_winds_source_up` is 0 in between.
- The source sees the address, the user agent of `curl`, and nothing about the server or its users.
- Without `curl` or without the internet, sessions have only the wind that instructors set. They are told so once, and the window and the
  command `wind` say why it is calm. So they do with `off`.

## Airports for the sweatbox

With this data, instructors can open every airport of the world in the [sweatbox](sweatbox.md), without a file of their own.
It is the airport data of the flight simulator X-Plane 12: about 39,000 airports, made by Laminar Research and by the
volunteers of the X-Plane Scenery Gateway. openfsd does not belong to Laminar Research, and Laminar Research does not
support it.

The data is under the [GNU General Public License, version 2](../third_party/xplane-airports/COPYING) (GPL 2.0). Everybody
may use it. Whoever passes it on has to keep to the licence, and a server does that when it sends an airport to an instructor.
So **nothing is downloaded before an administrator has accepted the licence**, once for a server or a cluster. There are
three ways:

- **On the website**, under **Settings**, in the section **Airports for the sweatbox**. The licence is there to read, and the
  button is **Accept the licence and download**.
- **With openfsdctl**: the setup asks, and so does `sudo openfsdctl` under **Configuration**, **Network**, **Sweatbox: X-Plane's
  airports**. Both show the licence.
- **With a setting**, for servers without either: `OPENFSD_AIRPORTS=accept-gpl-2.0` (`--airports accept-gpl-2.0`). To read
  the licence: `openfsd --airports-licence`, or `/licences/gpl-2.0.txt` on the server's website.

The database keeps who accepted it and when, and so does the audit log. The section on the website shows how far the
download is, then what the server has. There, **Delete the airports** takes the acceptance back and deletes the file.

| `OPENFSD_AIRPORTS` | |
|---|---|
| `ask` | the default: administrators accept the licence on the website, or take that back |
| `accept-gpl-2.0` | whoever runs the server accepts it here; the website shows that, and has no buttons |
| `off` | never: the website does not offer it |

With `off`, and after a change from `accept-gpl-2.0` back to `ask`, a file that is there stays on the disk and is not used. You may
delete it.

### What is downloaded

One file, `airports-1.bin`, 102 MB, from a [release of openfsd's own](https://github.com/renorris/openfsd/releases/tag/airports-1)
on GitHub that holds nothing else. It has X-Plane's data word for word, only compressed. So it is also the complete source of the
data, and the release says how to get X-Plane's own file out of it again. The server never contacts X-Plane's servers.

- The file goes into the directory `airports` beside the database (in the cluster directory of a cluster's server, in the
  working directory with PostgreSQL). Backups do not contain it. It takes no more room there than its 102 MB: the server
  reads single airports from it.
- The download needs `curl` and 200 MB of free disk space beside the file's own. It runs in the background, also while nobody
  is online. If it is interrupted, it goes on where it was, also after a restart of the server.
- The server knows the file's size and SHA-256, and uses nothing else. After a failure it tries again after a minute, then
  after twice as long each time, up to 6 hours; after a file with a wrong checksum it waits an hour at least. **Try again**
  on the website does not wait.
- A new version of openfsd may have newer airports. The server then downloads the new file by itself, since the licence is the
  same, and uses the old one until the new one is there.
- The source sees the address and the user agent of `curl`, and nothing about the server or its users.
- The list of airports takes about 7 MB of memory, only while somebody uses it and for a minute after that. An empty server
  does nothing for this data.

Only all-in-one servers with a sweatbox have it: a core, an edge or a relay does not, nor does a server with
`OPENFSD_SWEATBOX=off`. In a cluster, the acceptance counts for all servers. Each all-in-one server downloads its own copy, and
deletes it when an administrator takes the acceptance back. The setting counts only for the server that has it. Servers that
share a PostgreSQL database without being a cluster notice a change within a minute, when somebody next looks.

### Without internet access

Download `airports-1.bin` from the [release](https://github.com/renorris/openfsd/releases/tag/airports-1) on another machine and
put it into the directory `airports` described above, under the same name and readable for the server's user. Then accept the
licence as usual. The server checks the file and uses it, and downloads nothing.

Or name a web server of your own that has the same file: `OPENFSD_AIRPORTS_URL=https://files.example.org/airports-1.bin`
(`--airports-url`). It has to be `https://`, or `http://` on the same machine.

### One file for several servers

`OPENFSD_AIRPORTS_FILE=/srv/openfsd/airports-1.bin` (`--airports-file`) names a file that somebody else looks after. The server only
reads it, and puts nothing beside it. So the file and its directory can be read-only and shared by many servers. A file that is
missing or damaged is reported in the log and on the website. To replace it, put the new one beside it and rename it: the server
notices that when somebody next needs an airport.

The licence has to be accepted all the same, on the website or with `OPENFSD_AIRPORTS=accept-gpl-2.0`: the file alone turns
nothing on. With such a file there is no download, and the website has no button to delete it.

### In Docker

The image does not hold the data. Accept the licence on the website: the file goes into the data volume, `/data/airports`, and
stays there when the container is replaced. To share one file between containers, mount it read-only:

```sh
docker run ... -v /srv/openfsd/airports-1.bin:/srv/airports-1.bin:ro \
  -e OPENFSD_AIRPORTS_FILE=/srv/airports-1.bin -e OPENFSD_AIRPORTS=accept-gpl-2.0 ...
```

## Backups

Everything here is for the SQLite store. With PostgreSQL or YugabyteDB
([storage](storage.md)) use the database's own backups (`pg_dump`, point-in-time recovery,
YugabyteDB snapshots): `--backup-dir` is ignored with a warning and `openfsd backup` refuses
a PostgreSQL URL. The `/readyz` store probe works with every backend (with PostgreSQL it is
one `SELECT 1` round trip).

### Scheduled

```sh
openfsd --backup-dir /var/lib/openfsd/backups            # every 6 h, keep 12
openfsd --backup-dir D --backup-interval 1h --backup-keep 48
```

| Flag | Environment | Default |
|---|---|---|
| `--backup-dir DIR` | `OPENFSD_BACKUP_DIR` | off; created (mode 0700) if missing |
| `--backup-interval D` | `OPENFSD_BACKUP_INTERVAL` | `6h` with a directory; `90s`, `30m`, `6h`, `1d`; at least `60s`; `0` or `off` disables |
| `--backup-keep N` | `OPENFSD_BACKUP_KEEP` | `12` newest kept |

Each backup is a complete, self-contained SQLite file named `openfsd-YYYYMMDDTHHMMSSZ.db` (UTC).
It is taken with SQLite's online backup API on a worker thread, from a separate read-only
connection: the server keeps serving and writing meanwhile. The copy is written to
`NAME.tmp`, switched out of WAL mode, checked with `PRAGMA quick_check`, then renamed into
place (and the directory synced), so a file with the final name is always a good backup.
Leftover `.tmp` files from an interrupted run are removed; after each backup only the newest
`--backup-keep` are kept. The schedule survives restarts: every minute the server checks
whether the newest backup in the directory is older than the interval. Backup files are
created owner-only (0600) because they hold password hashes and the JWT secret.

The [terrain file](install.md#terrain) and the server's note that it has checked it (`terrain.checked`) are in no backup, and
need none: the file can be fetched again, and the note is written again.

Backups on the same disk do not survive that disk. Copy them off the machine, for example:

```sh
rsync -a /var/lib/openfsd/backups/ backup-host:/srv/openfsd/
```

### On demand

```sh
openfsd backup --db /var/lib/openfsd/openfsd.db /root/openfsd-before-upgrade.db
openfsd backup --check /root/openfsd-before-upgrade.db      # PRAGMA integrity_check
```

`openfsd backup` is safe while the server runs (it reads through SQLite, never copies the file
underneath it) and writes the same checked, self-contained file. Never back up with `cp` while
the server runs: the newest writes may still be in `openfsd.db-wal`.

### Restore

1. Pick the backup and check it: `openfsd backup --check openfsd-20261212T060000Z.db`.
2. Stop the server (`systemctl stop openfsd`, `launchctl bootout system/org.openfsd.server`,
   `sc.exe stop openfsd`, `docker compose stop`).
3. Move the current database and its companions aside, all three together:
   `mv openfsd.db openfsd.db-wal openfsd.db-shm /root/broken/` (the last two may not exist).
4. Copy the backup into place under the database's name, owned by the service user, mode 0600:
   `install -m 0600 -o openfsd openfsd-20261212T060000Z.db /var/lib/openfsd/openfsd.db`
   (with `DynamicUser=yes`, `chown` to the directory's owner instead).
5. Start the server and check `/readyz`.

Everything written after the backup (accounts, password changes, tokens, settings) is lost;
web sessions and API tokens created since then stop working and users sign in again. Live FSD
state is not in the database, so nothing else is affected. Restoring into a newer openfsd
release is fine: the schema is migrated on first start.

Accounts that were suspended after the backup are not suspended any more, and a password from before a change is good again:
do both again. In a network with [edge servers](deployment.md), look afterwards whether everybody whom you suspend has gone.
Somebody who was online on an edge all the time may stay, and has to be disconnected there by hand.

## Testing recovery

- `make crash-test` starts the server, creates accounts from two threads, `SIGKILL`s it in the
  middle of those writes, restarts it, and checks that every acknowledged account is there,
  `PRAGMA integrity_check` passes and `/readyz` is back in under 5 s (three rounds).
- `make idle-check` starts servers with nobody on them and checks that they use no processor time, that they answer at
  once after the sleep, and that `SIGTERM` ends them in it.
- The unit tests (`make test`) take a backup while another thread writes and check that it opens
  and passes `integrity_check`, and cover retention, cancellation, the health thresholds, login
  shedding, the drain and the `sd_notify` messages.
- On real hardware, repeat the crash test under load and with the machine's power cut, and
  restore a backup into a scratch directory now and then.

## v2 UDP transport tuning (Linux)

The v2 transport ([wire format](protocol-v2-transport.md)) runs on UDP sockets in `src/net/udp.c`.
Every option below is optional: when the kernel refuses one, the socket carries on without it.
`tests/bench/bench_udp.c` exposes each as an environment variable for measuring (`BENCH_*`,
listed at the top of that file).

| Knob | Default | What it does |
|---|---|---|
| UDP GSO (`UDP_SEGMENT`) | on when the kernel accepts it | One `sendmmsg` entry carries a run of up to 64 datagrams to the same address. Helps bulk sends to one peer; a server answering many clients rarely has such runs. Turned off for the socket for good if the kernel or NIC rejects a segmented send. `UDP_NO_GSO` disables it. |
| UDP GRO | off (`UDP_RECV_GRO` turns it on) | The kernel coalesces back-to-back datagrams of one flow into one buffer, which the driver splits again. At one client's packet rate (tens to hundreds per second) there is nothing to coalesce, and under overload it measured slower, so it stays opt-in. |
| Socket buffers (`udp_set_buffers`) | kernel default; the v2 server asks for 16 MiB per socket | Larger receive buffers absorb bursts (a tick holds the loop for up to a few tens of milliseconds at 50k clients). Tries `SO_RCVBUFFORCE` (needs `CAP_NET_ADMIN`), then `SO_RCVBUF`, which the kernel caps at `net.core.rmem_max`: raise that sysctl (for example to 64 MiB) for an unprivileged server. The kernel charges a small datagram a few KiB of buffer (more on virtual NICs), so 16 MiB holds a few thousand. `openfsd_v2_receive_kernel_drops_total` counts what overflowed. With voice on, the server also asks for 4 MiB of send buffer per socket: a frame goes to all its listeners at once, and with the 208 KiB many kernels allow, one to 1,000 listeners lost 29 %. Set `net.core.wmem_max` to at least 4194304; the log warns below 1 MiB, and `openfsd_v2_voice_dropped_total{reason="socket"}` counts what is lost. |
| NIC queues (in a VM: the hypervisor's `queues=`) | the hypervisor's, often 1 | As many as vCPUs (`ethtool -l` shows them). For [voice](v2-server.md#voice) this matters most: 8 threads sent 2.27 million packets/s over 8 queues, and 0.41 million over one. |
| Queueing discipline | the system's | `fq_codel` or `fq`. `pfifo_fast` silently dropped 35 % of a voice frame to 5,000 listeners. |
| Connection tracking | the firewall's | None for the v2 port (`notrack`): it costs a fifth to a quarter more for each packet. |
| Busy polling (`udp_set_busy_poll`) | off | `SO_BUSY_POLL` (and `SO_PREFER_BUSY_POLL`) make a receive spin on the NIC queue for up to the given microseconds. Raising it above `net.core.busy_read` needs `CAP_NET_ADMIN`. Costs a spinning core; only worth it on dedicated machines. |
| Socket groups (`SO_REUSEPORT`) | the v2 server: half the CPUs it may use, at most 8 | Several sockets on the same port; the kernel spreads clients across them by address hash. The v2 server reads those that have something, and writes them all, from its snapshot threads in parallel (`tp_driver_shard_rx`), so the system calls leave the loop thread while every datagram is still processed there. Pair with a NIC that has several receive queues (RSS) so the softirq work spreads too. |
| AF_XDP (`make XDP=1`) | not built | See below. |

Kernel settings that show up in profiles: reverse-path filtering (`net.ipv4.conf.*.rp_filter`)
costs a route lookup per received datagram (`fib_validate_source`); on a server with one
interface and a firewall in front, `rp_filter=0` or `2` saves it. Packet steering and interrupt
moderation are the NIC's and the hypervisor's business; on a VM most of the per-packet kernel
cost is the virtual NIC.

### AF_XDP (`make XDP=1`)

A Linux build with `make XDP=1` (needs `libxdp-dev` and `libbpf-dev`, for example on Debian 13)
adds `udp_xdp_attach(sock, ifname, queue, flags)`. It loads a small XDP program on the interface
that hands IPv4 UDP datagrams for the socket's port arriving on receive queue `queue` to an
AF_XDP socket, and sends replies through that socket. Everything else on the interface (other
ports, IPv6, ARP, fragments, GSO aggregates, other queues) takes the normal kernel path, and
peers whose link-layer address the path has not learned yet are answered through the kernel
socket. The program is attached by a BPF link, so it disappears when the process exits.

- Needs root, or `CAP_NET_ADMIN` and `CAP_BPF`. Without them, or without driver support,
  attaching fails and the socket stays on kernel UDP.
- Native (driver) mode is tried first. On some drivers, `virtio_net` among them, attaching an
  XDP program in native mode resets the device's queues and turns receive offloads off while it
  is attached: try it on a maintenance window, not on a live server's only interface.
  `UDP_XDP_GENERIC` forces generic mode, which needs no driver support but saves little.
- Each socket keeps 8192 frames of 2 KiB (16 MiB); 4096 of them buffer received datagrams,
  less than a large kernel receive buffer, so a long stall drops more.
- The gain depends on the NIC: with a driver that supports zero-copy (for example `ice`, `i40e`,
  `mlx5`) the kernel's per-packet receive and send work mostly disappears. On a veth pair
  (native mode, copy) the loop thread's cost per datagram measured the same as kernel UDP within
  noise, because the copy, the wakeup syscalls and the encryption remain.

