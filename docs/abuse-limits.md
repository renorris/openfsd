# Abuse limits

Every limit openfsd puts on network input: what it bounds, its default, the flag that changes
it (most are compile-time constants), where the code enforces it, and what happens past it.
The last section lists the inputs that are **not** limited yet.

Paths are `file:function`. "const" means a constant in that file with no flag. Limits taken
per address count IPv6 addresses per /64; some have a second, larger one per /48.

## Plaintext FSD (TCP, default `127.0.0.1:6809`)

Plaintext FSD is [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported). These limits protect the server while
the port is open; they do not make it safe for its users.

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Connections in total | 1024 | `--fsd-max-clients` (`OPENFSD_FSD_MAX_CLIENTS`, 0 = none) | `src/fsd/server.c:on_accept` | a connection that has not logged in gives way: of the address with the most of them (first the IPv6 /48 with the most, then the /64 in it), the one that has waited for longest; never one whose password is being checked (`openfsd_fsd_made_room_total`). If there is none: `$ER` "Server full", closed; `openfsd_fsd_refused_total{reason="full"}`. Nobody who is logged in is ever closed for it |
| Connections per address; per IPv6 /48 | 512; 512 (four times the flag, but at most half of `--fsd-max-clients`, and never less than the flag) | `--fsd-max-per-ip` (`OPENFSD_FSD_MAX_PER_IP`, 0 = none), const `FSD_PER_48` | `src/fsd/server.c:on_accept`, `make_room` | one of its own that has not logged in gives way: the oldest that has not for 2 s (a login takes well under one), or else the oldest that has sent nothing yet. If there is none: `$ER`, closed; `openfsd_fsd_refused_total{reason="per_ip"}`. One person has one or two connections, so an event of 300 people behind one address has room |
| Addresses tracked (an IPv6 /48 is one more) | 2 × max clients + 1024 (65536 without a limit) | derived | `src/fsd/limits.c:addr_lookup` | "Server full" when no idle entry can be reused |
| Wrong logins per address | 10 a minute, burst 10. Only wrong ones count: [password attempts](#password-attempts) | `--fsd-logins-per-min` (`OPENFSD_FSD_LOGINS_PER_MIN`, 0 = none) | `src/fsd/server.c:handle_add` → `src/net/pwguard.c:pwg_ask` | `$ER`, closed; `openfsd_fsd_login_failures_total{reason="rate_limited"}`, `openfsd_password_attempts_refused_total{for="address"}` |
| Password checks handed to the workers | 8, shared with v2 logins (and with the logins edges forward to this node as their core). At once run only as many as there are [threads for checks](operations.md#threads) | const `auth_concurrency` (`src/fsd/server.c:fsd_config_defaults`) | `src/net/gate.c:jobgate_submit` (one gate made in `src/main.c`) | wait in the queue below |
| Password checks waiting | 256, shared like the above; [who comes first, and who gives way](#who-waits-for-a-check) when all are taken. A check whose session has gone is dropped unrun. A password that is remembered needs none | `--auth-queue` (`OPENFSD_AUTH_QUEUE`) | `src/fsd/server.c:handle_add` → `src/net/gate.c` | `$ER` 12 "Server busy", closed; the attempt does not count for the address or the account; `openfsd_fsd_login_failures_total{reason="overloaded"}`; logged at info, rate-limited |
| Logins looking at their account | 4 at once, shared like the above; the others wait, and with 264 waiting it is full. What needs no check is answered there ([why](crypto.md#passwords)) | const `JOBGATE_PLAIN_MAX` (`src/net/gate.h`) | `src/net/gate.c:jobgate_submit` | as when the queue is full |
| Passwords tried, all addresses together | about 20 a second for each thread that does checks ([how many](operations.md#threads)). A refusal takes the time of a bcrypt there, also without an account | derived | `src/app/pwpace.c` | wait in the queue above |
| Passwords remembered | 16,384 accounts, about 100 bytes each, taken as they come; for 24 h after bcrypt checked the password | const `PWMEM_MAX`, `PWMEM_KEEP_MS` (`src/app/pwmem.h`) | `src/app/pwmem.c:pwmem_verify` | whoever has not logged in for the longest time is forgotten: their next login takes a bcrypt; `openfsd_passwords_remembered` |
| New logins while overloaded | refused, FSD and v2 alike | `--overload-shed`, `--overload-*` thresholds ([operations](operations.md#load-shedding)) | `src/fsd/server.c:handle_add`, `src/net/gate.c:jobgate_set_shed` | `$ER` 12 "Server busy"; `openfsd_fsd_login_failures_total{reason="overloaded"}` |
| Login must be sent within | 15 s | const `login_timeout_ms` | `src/fsd/server.c:fsd_server_tick` | closed "login timeout"; sooner when somebody else needs the place (above) |
| Wait for the password check | 60 s; the 15 s above do not run meanwhile | const `auth_timeout_ms` | `src/fsd/server.c:fsd_server_tick` | as when the queue is full |
| Idle connection | 300 s | const `idle_timeout_ms` | `src/fsd/server.c:fsd_server_tick` | closed "idle timeout" |
| Input bytes per client | 16 KiB/s, burst 128 KiB | const `in_rate`, `in_burst` | `src/fsd/server.c:on_readable` | reading pauses until the budget refills; `openfsd_fsd_input_pauses_total` |
| Text messages per client, to a frequency, to everybody or to one person | 20/s, burst 100, as on v2 | const `fan_limits` (`src/fsd/limits.c`) | `src/fsd/server.c:fan_ok` | dropped, and the sender is told, at most every 10 s; `openfsd_fsd_lines_dropped_total{kind="text"}`. Somebody who types sends one in a few seconds, and an ATIS or an alias a few lines at once |
| Other lines for many people, per client: positions, questions to everybody in range, flight plans | 100/s, burst 1000 | const `fan_limits` | `src/fsd/server.c:fan_ok` | dropped; `openfsd_fsd_lines_dropped_total{kind="other"}`. A client sends 5 or 6 a second; the burst is three minutes of them, which arrive at once after a connection hung |
| Lines dropped before the client is cut off | 600 of the first kind, 1000 of the second, more than 20 and 100 a second forgive | const `fan_limits` | `src/fsd/limits.c:fan_take` | `$ER`, closed; `openfsd_fsd_floods_total`; logged, rate-limited. A client at twice the rate is never cut off; one that sends hundreds of texts a second is within a few seconds |
| Line length | 4096 bytes | const `FSD_MAX_LINE` (`src/proto/fsd.h`) | `src/proto/fsd.c:fsd_next_line`, `src/fsd/server.c:process_lines` | `$ER` "Line too long", closed |
| Unfinished line buffered | 16 KiB | const `IN_LIMIT` (`src/fsd/server.c`) | `src/fsd/server.c:on_readable` | `$ER` "Line too long", closed |
| Fields per packet | 48 kept | const `FSD_MAX_FIELDS` | `src/proto/fsd.c:fsd_parse` | further fields ignored; too few is a syntax `$ER` |
| Callsign, real name, password | 10, 95 (truncated), under 512 bytes | const | `src/fsd/server.c:handle_add` | `$ER` "Callsign invalid" / "Invalid CID/password" |
| Flight plan | one line (4096 bytes); one plan per session, replaced | via `FSD_MAX_LINE` | `src/fsd/handle_atc.c:store_plan` | — |
| Stored flight plan writes per plaintext pilot (filed or amended) | 1/s, burst 10; the lines are relayed regardless, the store gets the latest when the limit allows and at logoff; plans over 1023 bytes are relayed but not stored | const `FSD_PLAN_WRITES_PER_S`, `FSD_PLAN_WRITES_BURST` (`src/fsd/internal.h`) | `src/fsd/plans.c:plan_flush` | — |
| Weather lookups | 8 per client, 32 in total | const `METAR_MAX_PER_CLIENT`, `METAR_MAX_TOTAL` | `src/fsd/handle.c:handle_metar` | `$ER` "no weather profile" |
| Weather reports fetched from the source, both protocols together | one fetch per station in 5 min (no report: 2 min, failure: 1 min); 60/min, burst 40; 4 at once; none for 30 s to 10 min after 3 failures in a row | const `METAR_*` (`src/app/metar.h`); `--metar-url off` | `src/app/metar.c:metar_lookup` | "no weather profile" for a station not in memory; `openfsd_metar_requests_total{result="none"}` |
| Forecasts of the winds aloft fetched for the sweatbox | only while a session has real wind; one for each 6 hours (2 MB), one at a time; none for 10 to 60 min after a failure | const `WINDS_*` (`src/app/winds.h`); `--winds-url off` | `src/app/winds.c:winds_get` | no wind aloft; `openfsd_winds_forecasts_total{result="failed"}` |
| One such fetch | 120 s for the index and for the pieces, 1 MiB and 32 MiB | const (`src/app/winds.h`) | `src/net/child.c:child_run`, `src/sweatbox/windgrib.c` | the same |
| X-Plane's airports fetched for the sweatbox | only after an administrator accepted the licence; one file of a known size and SHA-256 (102 MB), one download at a time; after a failure none for 1 min to 6 h, after a wrong checksum for at least 1 h | const `AIRPORTS_*` (`src/app/airports.h`); `--airports off` | `src/app/airports.c` | no airports, or those from before; `openfsd_airports_fetches_total{result="failed"}` |
| Airports read from that file at once | 4, each at most 16 MiB; the list is given back 60 s after its last use | const `AIRPORTS_TEXTS`, `AIRPORTS_KEEP_MS` (`src/app/airports.h`), `MAX_AIRPORT` (`src/sweatbox/aptpack.c`) | `src/app/airports.c:airports_text` | asked again later |
| Weather reports for a sweatbox session | one request at a time, each airport every 10 min, 32 airports | const `WX_AGAIN_MS` | `src/v2srv/sweatbox.c:wx_ask` | the last report stays |
| One fetch | 10 s, 16 KiB; the report cut to 500 characters of printable ASCII without colons | const (`src/app/metar.h`) | `src/net/child.c:child_run`, `src/app/metar.c:metar_parse` | "no weather profile"; `openfsd_metar_fetches_total{result="failed"}` |
| Log lines about logins that were right | 20 a minute for each account, then one line with the count of the rest, when the minute is over (on a server that nobody is connected to: with the next login, or within the hour) | const `LOG_EACH_*` (`src/core/log.h`) | `src/fsd/server.c:auth_done` | nobody else's line is lost. More than 4096 accounts within a minute: every line is logged |
| Output queued per client | 512 KiB | const `out_limit` | `src/fsd/server.c:sess_append_slow` | disconnected "output overflow"; `openfsd_fsd_output_overflows_total` |
| Output queued in total | 256 MiB | `--overload-backlog-mb` | `src/ops/health.c` | not ready, logins shed |

## v2 transport (UDP, default port 6810)

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Datagram size | 1200 bytes | const `V2_MAX_PACKET` (`src/v2/packet.h`) | `src/transport/endpoint.c:tp_endpoint_receive` | dropped |
| INITIAL size, token | exactly 1200; token ≤ 64 | const `V2_INITIAL_SIZE`, `V2_MAX_TOKEN` | `src/v2/packet.c:v2_parse_header` | dropped |
| Who gets an answer at all | whoever has the server's public key (the [knock](protocol-v2-transport.md#the-knock) in the first packet), or a cookie or connection ID that this server gave out | `--v2-hidden` (`OPENFSD_V2_HIDDEN`; on, in a network of several servers off) | `src/transport/endpoint.c:server_no_cookie`, `src/transport/knock.c` | nothing is sent; `openfsd_v2_handshakes_dropped_total{reason="no_key"}`. It costs the server one BLAKE2b |
| Address check before any key work | a cookie bound to the address, secret rotated every 60 s | const `cookie_rotate_us` | `src/transport/endpoint.c:server_initial` | RETRY (smaller than the INITIAL, so no amplification); a bad cookie `openfsd_v2_handshakes_dropped_total{reason="bad_cookie"}`, replies over their budget `{reason="reply_budget"}` |
| Answers to packets of a connection that this server does not know (it was restarted, or gave the client up) | 20,000 a second, and none while half of the queue for RETRY is in use | const `unknown_per_s` | `src/transport/endpoint.c:send_unknown` | 9 bytes, always fewer than the packet had, so no amplification; over the limit nothing is said, and the client finds out by itself after 3 s |
| Handshakes per address | 10/s, burst twice `--v2-max-per-ip` (2,048). A client makes one when it connects, and one more every 0.3 to 2 s while nothing answers; a whole club that comes back in the same second fits in the burst | const `handshake_rate`; `--v2-max-per-ip`, and 0 for it or for `--v2-logins-per-min` lifts it | `src/transport/endpoint.c:handshake_ok` | what goes beyond it comes [last](#who-comes-first-in-a-flood): it is served while the server has plenty, else dropped, and the client retries; `openfsd_v2_handshakes_dropped_total{reason="address_rate"}`. With `--v2-handshakes-per-s 0` nobody can be put last, and all of it is dropped |
| The same for an IPv6 /48 | 16 times what an address may: handshakes, connections, sessions, silent connections. A provider gives one customer a /56 or /48, so somebody with 65,536 /64s is 16 addresses, not 65,536 | const `TP_NET_TIMES` (`src/transport/transport.h`), `NET_TIMES` (`src/v2srv/server.c`) | `src/transport/endpoint.c:handshake_ok`, `src/v2srv/server.c:addr_full` | as for an address |
| Handshakes in total | 500/s for each handshake thread there can be, and one second's worth at once: a quarter of what a thread can do | `--v2-handshakes-per-s` (`OPENFSD_V2_HANDSHAKES_PER_S`, 0 = none) | `src/transport/endpoint.c:global_rate_ok` | dropped, the client retries; `openfsd_v2_handshakes_shed_total`. Who comes first: [below](#who-comes-first-in-a-flood) |
| Handshakes waiting for key work | 128 for each handshake thread there can be, the last quarter for addresses people log in from, and half of them closed to an address with too many | const | `src/transport/endpoint.c:handshake_ok` | dropped; `openfsd_v2_handshakes_shed_total` |
| Receive backlog | new handshakes paused for 200 ms when receive queues fill, except from addresses people log in from | const `BUSY_*` (`src/transport/driver.c`) | `src/transport/driver.c:rx_pressure` | INITIALs dropped; `openfsd_v2_receive_overload_total` |
| Half-open connections | 2 s of the handshakes in total, at least 1024. A client's is half open for one round trip | derived (`src/v2srv/server.c:v2srv_start`) | `src/transport/endpoint.c:half_open_room` | the oldest goes, the new one gets in; `openfsd_v2_connections_ended_total{reason="half_open"}`. About 6 KB each |
| Connections | `--v2-max-sessions` + 1/8 + 64, and room for the half-open and the silent ones besides (24,612 by default with one handshake thread); 1,048,576 with no session limit | derived (`src/v2srv/server.c:v2srv_start`) | `src/transport/endpoint.c:server_initial` | dropped; `openfsd_v2_handshakes_dropped_total{reason="limit"}` |
| Connections that have not logged in | 2 s of the handshakes in total, at least 1024, and `--v2-max-per-ip` from one address. A client logs in one round trip after it connected, or leaves | derived (`src/v2srv/server.c:v2srv_start`) | `src/v2srv/server.c:quiet_add` | the one that has said nothing for the longest time goes, the new one stays; `openfsd_v2_connections_ended_total{reason="no_login"}`. About 4 KB each |
| Reliable bytes before the login | 8 KiB. A login has at most 2.3 KB | const `LOGIN_STREAM_MAX` (`src/v2srv/server.c`) | `src/transport/conn.c:process_payload` | the packet is not acknowledged |
| Packets of one connection | 5,000/s, and one second's worth at once. Who flies and talks sends under 100/s, a sweatbox upload about 260 and never more than 450. Only packets that the client really sent count | const `CLIENT_PPS` (`src/v2srv/server.c`) | `src/transport/conn.c:rx_rate_ok` | dropped before they are decrypted; closed after 10 s of it. `openfsd_v2_packets_over_limit_total` |
| Packets that somebody else forged for a connection | 1,000/s of them are looked at, and one second's worth at once | const `TP_RX_JUNK_PER_S` (`src/transport/transport.h`) | `src/transport/conn.c:rx_rate_ok` | dropped before they are decrypted, except from the address where the client is now. They never close the connection. `openfsd_v2_packets_over_limit_total` |
| Connections per address, before key work | twice `--v2-max-per-ip` sessions from the address (2,048), those that have not logged in left out | derived | `src/transport/endpoint.c:server_initial` → `src/v2srv/server.c:v2s_admit`; again at `on_accept` | dropped unanswered, the client retries; `openfsd_v2_refused_total{reason="per_ip_handshake"}` |
| Handshake payload, resume blob | 600, 128 bytes | const `TP_MAX_HELLO`, `TP_MAX_RESUME` | `src/transport/endpoint.c:tp_hs_job_run` | connection killed |
| Handshake must finish within; idle | 5 s; 10 s | const | `src/transport/conn.c:conn_on_timer` | closed |
| One reliable message | 16384 bytes | const `TP_MAX_MESSAGE` | `src/transport/conn.c:msg_feed` | closed "The other side sent a message that is too large." |
| Reliable bytes ahead of delivery | 32 KiB, 64 out-of-order ranges | const `TP_STREAM_WINDOW`, `TP_RECV_RANGES` | `src/transport/conn.c:process_payload` | closed (beyond the window) or packet dropped (too fragmented) |
| Reliable bytes queued to send | 256 KiB per connection | const `stream_send_max` | `src/transport/conn.c:tp_conn_send_message` | the session is closed "the connection was too slow: send buffer full" |
| Sending on an unvalidated new path | 3 × the bytes received | const | `src/transport/conn.c:amp_blocked` | sending waits |
| Kernel send buffer, with voice | 4 MiB per socket asked for (capped by `net.core.wmem_max`) | const `V2SRV_SNDBUF` | `src/v2srv/server.c:v2srv_start` | the frame is lost for the listeners it had no room for; `openfsd_v2_voice_dropped_total{reason="socket"}` |
| Kernel receive buffer | 16 MiB per socket asked for (capped by `net.core.rmem_max`) | const `V2SRV_RCVBUF` | `src/v2srv/server.c:v2srv_start` | kernel drops; `openfsd_v2_receive_kernel_drops_total` |

## v2 server (`src/v2srv/`)

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Sessions online in total | 20,000 | `--v2-max-sessions` (`OPENFSD_V2_MAX_SESSIONS`, 0 = none) | `src/v2srv/server.c:over_session_limits` (at LOGIN, again when the check answers) | `LOGIN_RESULT` `SERVER_FULL` "This server is full. Try again later.", closed; `openfsd_v2_refused_total{reason="full"}` |
| Sessions online per address | 1,024: a school, a large event or a mobile network behind one address. A person has one to three | `--v2-max-per-ip` (`OPENFSD_V2_MAX_PER_IP`, 0 = none; also lifted by `--v2-logins-per-min 0`) | `src/v2srv/server.c:over_session_limits` | `UNAVAILABLE` "There are too many connections from your internet address.", closed; the client tries again by itself, after 2 s, then up to 8 s, 8 times; `openfsd_v2_refused_total{reason="per_ip"}`. A resume that takes over a session still online here is not counted again (it moves to the address it comes from); a resume of a session not here counts as new |
| Sessions online of one account at one address | 16; no such limit when `--v2-max-per-ip` is given, whose number then holds alone | const `V2SRV_MAX_PER_ACCOUNT_DEFAULT` | `src/v2srv/server.c:over_session_limits` | `SERVER_FULL`, closed; `openfsd_v2_refused_total{reason="per_account"}` |
| Wrong passwords per address | 10 a minute, burst 10, and the first attempt of each account there apart from that. Only wrong ones count: [password attempts](#password-attempts). Device keys, login tokens and resumes have no such limit: nobody can guess them | `--v2-logins-per-min` (`OPENFSD_V2_LOGINS_PER_MIN`, 0 = none) | `src/v2srv/server.c:v2s_login` → `src/net/pwguard.c:pwg_ask` | refused, closed; `openfsd_v2_login_failures_total`, `openfsd_password_attempts_refused_total{for="address"}` |
| Password checks (password, token, device logins) | 8 at once and 256 waiting, shared with FSD logins (above); none while overloaded. On an edge, where the core checks: 528 forwarded logins waiting for the core at most (twice 8 + 256: the core has as many that look at their account as wait for a check), and the core's own gate applies there | `--auth-queue`, `--overload-shed` | `src/v2srv/server.c:v2s_login` (`auth_busy`), `src/ctl/core.c` (`CT_AUTH`) | `LOGIN_RESULT` `UNAVAILABLE` (37), closed; the attempt does not count for the address or the account; resumes are not refused this way. Clients retry after 2 s, doubling to 8 s, ±50 %, at most 8 times (`src/client/client.c`). `openfsd_v2_logins_busy_total`, `openfsd_core_logins_total{result="busy"}` |
| Wait for the password check | 25 s; an edge waits 20 s for its core. The openfsd client waits as long as it takes, the adapters 30 s | const `auth_timeout_ms`, `CTL_AUTH_TIMEOUT_MS` (`src/ctl/internal.h`) | `src/v2srv/server.c:housekeep`, `src/ctl/edge.c` | `UNAVAILABLE` as in the row above: clients try again by themselves. The core drops a check that its edge no longer waits for |
| Login must be sent within | 15 s | const `login_timeout_ms` | `src/v2srv/server.c:housekeep` | closed. Whoever connects and does not log in does not wake a server that [nobody is on](operations.md#with-nobody-on-the-server) |
| Log lines about logins and resumes that were right, and about the end of those sessions | 20 logins a minute for each account, then one line with the count of the rest, when the minute is over (on a server that nobody is connected to: with the next login) | const `LOG_EACH_*` (`src/core/log.h`) | `src/v2srv/server.c:go_online` | nobody else's line is lost. More than 4096 accounts within a minute: every line is logged |
| Logins of one account | 100 at once, then one a second, by any means | const `PWG_LOGINS` (`src/net/pwguard.h`) | `src/net/pwguard.c:account_take`, `pwg_again` | `UNAVAILABLE` "This account logs in too often.", closed; the client tries again by itself |
| Password | 1–2047 bytes (device login exactly 96) | const | `src/v2srv/server.c:v2s_login` | AUTH_FAILED |
| Resume token | ≤ 96 bytes, single use per node, valid 120 s after the drop; for a [planned restart](v2-server.md#restarts) `--restart-quiet` and 180 s more | const `V2S_TOKEN_MAX`, `resume_lifetime_s` | `src/v2srv/server.c:token_check` | RESUME_EXPIRED; `openfsd_v2_resume_failures_total` |
| Messages that wait for somebody whose client comes back after a restart | 64 KB for one session, 16 MB for all | const `LATER_MAX`, `LATER_ALL` | `src/v2srv/held.c:later_put` | dropped; `openfsd_v2_waiting_dropped_total` |
| Sessions held for the clients of the server before | 20 s, with `--dns` as long as `--restart-quiet`, and not above the limits for sessions in this table; a list older than `--restart-quiet` and 180 s is not used, and none is larger than 64 MB | const `held_ms` (`src/v2srv/server.c`), `SESSIONS_MAX` (`src/main.c`) | `src/v2srv/held.c` | the session ends |
| Message size | 8192 bytes | const `V2_MSG_MAX` (`src/v2/msg.h`) | `src/v2srv/route.c:v2s_on_message` | refused, a strike |
| String fields | text 4096, route 2048, remarks 1024, ATIS/notice 1024, aircraft 64, label 2–10, sector 32 bytes | const tables in `src/v2/msg.c` | decoder | refused (syntax), a strike |
| Messages per session | 20/s, burst 100 | const `MSG_RATE_PER_S`, `MSG_BURST` | `src/v2srv/route.c:v2s_on_message` | RATE_LIMITED, a strike; `openfsd_v2_rate_limited_total` |
| Label searches; label changes | 1/s, burst 5; one per 5 s | const `SEARCH_*`, `LABEL_SET_MIN_MS` | `src/v2srv/route.c` | RATE_LIMITED |
| Moves of a scope (range, visibility centres, own position by more than 10 nm) that are looked at out of turn | 2/s, burst 4 for each scope; for all together about 16,000 aircraft looked at in one tick, but at least one scope | const `WORLD_MOVE_*` (`src/world/internal.h`) | `src/world/interest.c:move_now` | the last one counts, up to half a second later |
| Pressure altitude passed on | a change of 20 ft or more, one per 3 s per aircraft, ±10,000 ft | const `V2_PDELTA_*` (`src/v2/msg.h`) | `src/v2srv/snap.c:v2s_pdelta_set`; range in the decoder | the newest value waits its turn; out of range: refused (syntax), a strike |
| Ground elevation passed on | a change of 2 ft or more, one per second per aircraft (the interest pass), ±30,000 ft | const `V2_GROUND_*` (`src/v2/msg.h`) | `src/v2srv/snap.c:v2s_ground_set`, `src/world/interest.c`; range in the decoder | the newest value goes out; out of range: refused (syntax), a strike |
| Aircraft configurations from plaintext pilots | 2,048 bytes, 128 values of JSON; into the world as fast as the sender filter lets any state | const `V2_ACC_JSON_MAX`, `V2_ACC_TOKENS` | `src/v2/acconfig.c`, `src/v2srv/acconfig.c` | ignored; relayed to FSD clients as ever |
| Aircraft configurations for plaintext clients | changes: 1 line in 2 s per aircraft; answers: 1 per tick (33 ms) for the same question, 512 different ones | const `CHANGE_MS`, `V2S_ACC_JOBS` | `src/v2srv/acconfig.c` | the newest state goes out later; the question is dropped |
| Names of sessions out of view | 64 remembered per client, 1024 per server for other edges | const `V2_SESSION_NAMES`, `V2S_NAMES` | `src/v2srv/names.c` | the oldest is forgotten and told again |
| Store writes per session: flight plans filed or amended (here or on another edge), sector claims | 1/s, burst 10 (a controller amends a handful of plans in a row; vatSys also creates plans with amendments) | const `V2S_WRITE_PER_S`, `V2S_WRITE_BURST` (`src/v2srv/internal.h`) | `src/v2srv/route.c:v2s_write_ok` ← `on_flight_plan`, `src/v2srv/sector.c:v2s_sector_claim` | ERROR RATE_LIMITED "Too many changes came in a short time, so this one was refused.", a strike: only a sustained flood ends the session. `openfsd_v2_writes_limited_total`. Releases need a claim first, blocks and device keys have their own limits |
| Strikes before disconnect | 50 (one forgiven per second) | const `BAD_LIMIT` | `src/v2srv/route.c:strike` | closed `RATE_LIMITED`; `openfsd_v2_abuse_disconnects_total` |
| Before login | only CLIENT_INFO and LOGIN | — | `src/v2srv/route.c:v2s_on_message` | other messages are strikes |
| STATE records | at most the rate the receivers demand (60 Hz ceiling), burst 2; 255 per datagram; time and position plausibility | const `V2_CEILING_MAX_MHZ`, `V2_STATE_MAX_RECORDS`, `V2_T0_*`, `V2_JUMP_*` | `src/v2/filter.c:v2_validate` ← `src/v2srv/snap.c:v2s_on_state` | record dropped; `openfsd_v2_states_rejected_total`; repeated → closed |
| Weather lookups | 8 per session, 32 in total | const `V2S_METAR_PER_SESSION`, `V2S_METAR_TOTAL` | `src/v2srv/route.c:on_metar_request` | NO_WEATHER |
| Sectors per session | 4 | const `V2S_MAX_SECTORS` | `src/v2srv/sector.c:v2s_sector_claim` | DENIED |
| Device keys registered per session | 4 | const `DEVKEY_PER_SESSION` | `src/v2srv/devkey.c:v2s_devkey_register` | RATE_LIMITED |
| Device keys per account | 16 of the account's current credential epoch (registering one it holds again is an update) | const `V2SRV_DEVKEYS_PER_ACCOUNT` (`src/v2srv/v2srv.h`) | `src/v2srv/devkey.c:v2srv_devkey_store` (all-in-one, and the core for its edges), counted with `store_config_prefix` | `DEVICE_KEY_RESULT` `SERVER_FULL` (12), logged at info; the client logs in with its password. A password change retires the keys (their rows stay, uncounted) |

## Voice (`src/v2srv/voice.c`)

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Voice at all | on | `--voice on\|off` (`OPENFSD_VOICE`) | `src/v2srv/voice.c:v2s_voice_init` | the capability is not announced |
| Datagrams from a session | 60/s, burst 10 | const `RATE_US`, `RATE_BURST` | `v2s_voice_frame` | dropped; `openfsd_v2_voice_dropped_total{reason="rate"}` |
| Opus packet | 160 bytes, one mono frame of 20 ms, well formed; never decoded | const `V2_VOICE_FRAME_MAX` (`src/v2/voice.h`) | `v2s_voice_frame` → `src/v2/opus.c:v2_opus_check` | dropped; `{reason="malformed"}` |
| Length of a transmission | 60 s, controllers 180 s | const `PILOT_MAX_S`, `ATC_MAX_S` | `v2s_voice_frame` | cut until the key is released, `VOICE_STATE` 4; `{reason="cut"}` |
| Silence | 500 ms | const `SILENCE_US` | `beat` | the transmission is over |
| Transmissions begun | one per 400 ms, burst 8 | const `KEY_US`, `KEY_BURST` | `v2s_voice_frame` | dropped until there is allowance again; `{reason="rate"}` |
| Changes of radios, sites, frequencies | one per 200 ms, burst 20 | const `TUNE_US`, `TUNE_BURST` | `retune` | the last one counts a little later; until then audio for it is dropped (`{reason="stale"}`) |
| Radios, sites of a session | 32, 64 | const (`src/v2/msg.h`) | decoder | refused (syntax), a strike |
| Recordings | 4 per controller, 256 KiB each; 64 MiB per server; not on 121.500 | config `voice_loop_bytes` | `loop_put` | refused with a reason |
| Accounts muted at once | 4,096, in the whole network | const `MUTES_MAX` | `mute_put` | the mute that would end first is forgotten |
| Transmissions of other edges | 8,192 | const `REMOTE_MAX` | `v2srv_voice_in` | not taken |
| Datagrams to listeners | what two thirds of the loop's time are enough for, at most 6,000 in 20 ms for each sending thread; less while frames wait for more than 20 ms | const `BUDGET_US`, `BUDGET_PER_THREAD`, `WAIT_US` | `set_budget`, `flush` → `cut_items` | the weakest signals are dropped, but each transmission keeps its best ones; `{reason="overload"}` |
| Age of a frame in the server | 60 ms | const `OLD_US` | `tx_audio`, `drop_old` | dropped; `{reason="old"}` |
| Messages about who is talking | 500 in 20 ms from the whole server, down to 50 while frames wait; 4 to one listener, then the next | const `TALK_FRAME`, `TALK_BEHIND`, `TALK_TURN` | `talk_drain` | they go out later; `openfsd_v2_voice_names_waiting` |
| Transmissions a listener is told of | 64 at a time, waiting ones included | const `NAMES_MAX` | `name_on`, `names_again` | told when there is room; one that is over before it was told is not told |
| Radio paths computed | 512 when a transmission begins, 256 for new radios; the rest in slices of about 1 ms | const `ROUTER_BEGIN_PATHS`, `ROUTER_TUNE_PATHS` (`src/radio/router.h`); config `voice_slice_us` | `src/radio/router.c`, `refresh` | the farther listeners follow later; `openfsd_v2_voice_lists_overdue` |

## Voice between edges (`src/ctl/voice.c`)

Only edges and relays that the core has registered are taken as peers, by the key of their link. A client that sends
these frames is dropped like one that sends any malformed voice. The limits hold for a broken or hostile edge.

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Datagrams from one edge | 40,000/s, burst 4,000 | const `PEER_RATE_US`, `PEER_BURST` | `h_voice_rx` | dropped; `openfsd_edge_voice_dropped_total{reason="limit"}` |
| Transmissions of one edge at once | 4,096 | const `TX_MAX` | `in_new` | dropped; `{reason="limit"}` |
| Transmissions that one edge begins | 1,000/s, burst 1,024 | const `BEGIN_RATE_US`, `BEGIN_BURST` | `on_info` | dropped; `{reason="limit"}` |
| Frames of one transmission | 60/s, burst 30 | const `TX_RATE_US`, `TX_BURST` | `on_tail` | dropped; `{reason="limit"}` |
| New places of one transmission | one per 250 ms | const `PLACE_MS` | `on_tail` | they count a little later |
| Radios, places of a transmission | 32, 64; longer lists are refused | const `VW_RADIOS`, `VW_PLACES` (`src/ctl/vwire.h`) | `vw_radios_get` | dropped; `{reason="malformed"}` |
| Interest of one edge | 32,768 cells, 1,024 of one channel | const `CELLS_MAX`, `CELLS_PER_CHANNEL` | `own_say`, `on_subs` | the channel, or all of them, count as heard anywhere: the edge gets more voice than it needs, nobody misses any |
| Looking for the edges where somebody may hear a transmission | 131,072 pairs of places at once (about 0.3 ms), 8 million a second; 32,768 for one transmission. Twice: once for what begins or moves, once for what is looked at again because receivers changed | const `WORK_BURST`, `WORK_PER_US`, `WORK_MATCH` | `match` | not looked at any further: it goes to all of those edges, and a second later it is looked at again; `openfsd_edge_voice_unsure_total` |
| Stations that couple radios | 256 of one edge, 4,096 in all | const `COUPLERS_EDGE`, `COUPLERS_MAX` | `coupler_new` | not coupled across edges |
| Their radios taken over in 33 ms | 16,384 places of radios (eight of the largest stations) | const `COUPLE_WORK` | `couplers_apply` | the others follow in the next 33 ms |
| Muted accounts known from other edges | 4,096, with those whose mute was lifted early | const `MUTES_MAX` | `mute_new` | not taken over; `{reason="limit"}` |
| Interest, stations and places waiting for one edge | 64 KiB | const `BACKLOG_MAX` | `behind` | told when the edge has caught up |
| Sending to one edge or relay | 16 MiB/s for everything together | const `LINK_BUDGET` (`src/ctl/link.c`) | transport | the frame is dropped |
| Voice waiting in a relay | 256 datagrams, until the end of the receive round | const `VOICE_QUEUE` (`src/ctl/relay.c`) | `ctl_tp_voice` | sent at once, then the next are taken |

A session with many receivers in many places can bring its edge to the limit of a channel, and many sessions together to
that of the edge. That costs bandwidth between the servers, at most a copy of everything that is said, and ends
some minutes after they are gone.

## Sweatbox

The [sweatbox](sweatbox.md) takes commands and files from operators only: accounts with the rating an administrator chose. Everybody else
can only ask whether it is on, and for `help`.

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Rating to operate it | 8 (I1); switching it on and off takes 12 | `--sweatbox-min-rating`, `sweatbox rating` | `src/v2srv/sweatbox_cmd.c:one`, `src/v2srv/sweatbox_view.c:sb_on_file` | refused with a sentence |
| Sessions | 16; 4 of one account below rating 11 | `--sweatbox-sessions`; const `OWN_SESSIONS` | `src/v2srv/sweatbox.c:sb_sess_open`, `src/v2srv/sweatbox_cmd.c` | refused |
| Aircraft | 200 in a session, 500 in all | `--sweatbox-aircraft`, `--sweatbox-total` | the simulation, `src/v2srv/sweatbox.c:sb_room` | not added |
| Command line | 1024 bytes | const `V2_SBX_LINE_MAX` | the decoder | malformed, a strike |
| Commands of one account, whichever of its clients sends them | 30/s, burst 120; 60 ms of the event loop per second, burst 250 ms; 64 lines waiting for each client | const `SB_CMDS_*`, `SB_CMD_US_*`, `SB_MAX_QUEUED` (`src/v2srv/sweatbox.h`) | `src/v2srv/sweatbox_cmd.c:sb_commands` | they wait; past 64 lines refused "Too much at once." |
| Commands of all clients | 8 ms of a tick, in turn | const `SB_CMD_BUDGET_US` | `src/v2srv/sweatbox_cmd.c:sb_commands` | the rest at the next tick |
| Simulations | 12 ms of a tick, and 14 ms together with the commands before them, but at least 2 ms; 3 steps of a session in one | const `SB_STEP_BUDGET_US`, `SB_TICK_BUDGET_US`, `SB_STEP_LEAST_US` | `src/v2srv/sweatbox.c:v2s_sbx_step` | simulated time falls behind; more than 1 s is dropped, `openfsd_sweatbox_dropped_seconds_total` |
| First commands of a scenario, commands of `in` | in the time of the simulations: each session has an equal share of it for them, and they take turns when there are many | const `SB_STEP_BUDGET_US` | `src/v2srv/sweatbox.c:sess_run`, `src/sweatbox/sim.c:sim_advance` | the time of that session stands still until they are done |
| Notices of the simulation | 12 different ones of a session at a time; the same for other aircraft is counted and told in one line | const `SB_KINDS` | `src/v2srv/sweatbox.c:on_sim_say` | counted: "N more messages were left out." |
| Commands that wait | 16 first ones for each aircraft, 1000 of `in` in a session | const `SBX_AIR_MAX_DO`, `SIM_MAX_LATER` | `src/sweatbox/sim.c:sim_later` | refused |
| Aircraft that come later | 4000 in a session, with 2 MB of commands | const `SBX_AIR_MAX_ENTRIES`, `WAIT_TEXT_MAX` | `src/sweatbox/gen.c:sbx_sim_add_scenario` | not added, with a sentence |
| How long a session runs | 34 days of its own time | const `MS_MAX` | `src/sweatbox/sim.c:sim_advance` | it pauses for good, with a notice |
| Work for one command | 300,000 pieces of taxiway and the like looked at: about 2 ms | const `WAY_WORK_MAX` | `src/sweatbox/way.c`, `src/sweatbox/gen.c:gen_departures` | refused with a sentence |
| Navigation data looked through for one command, aircraft of a scenario, or flight plan from the network | 1,000,000 points, legs and the like: 2 to 4 ms | const `NAV_WORK_MAX` | `src/sweatbox/fmsplan.c:nav_spend`, `src/sweatbox/obey.c:too_much` | refused with a sentence, and nothing has changed; an aircraft of a scenario comes without its plan |
| Navigation data of one kind | 5000 points of one name, 2000 points of an airway; an airport 4000 parts of procedures, a procedure 150 of them with 1500 legs. The whole world has at most a quarter of each | const `NAV_NAMED_MAX`, `NAV_AIRWAY_MAX`, `NAV_APT_ROUTES_MAX`, `NAV_PROC_*` | `src/sweatbox/navfile.c` | the file is refused |
| Airport of a session | 10,000 points of runways and taxiways together, those where they meet included | const `SBX_APT_MAX_WAY_POINTS`, and behind it `NET_POINTS_MAX`, `NET_LINKS_MAX` | the readers of `.airport.json` and `.apt`; `src/sweatbox/net.c:net_make` | refused with a sentence |
| Taxi routes of a session | 32 MB | const `WAYS_BYTES` | `src/sweatbox/ground.c:ground_taxi` | refused |
| Past of a session (`back`) | 15 minutes, 32 MB | const `SBX_REWIND_S`, `SBX_HISTORY_BYTES` | `src/sweatbox/sim.c:snap_push` | the oldest is forgotten |
| File | 1 MB; navigation data 32 MB | const `V2_SBX_FILE_MAX`, `V2_SBX_NAVDATA_MAX` | `src/v2srv/sweatbox_view.c:on_put` | refused |
| Navigation data of the world, replaced by an older cycle | only by whoever stored the newer one, or an administrator | | `src/v2srv/sweatbox_lib.c:store_file` | refused, with whose it is |
| Upload pieces of one client | 40/s, burst 40, for operators only and beside the limit of messages; above it each is a message like others | const `SB_PIECES_PER_S` | `src/v2srv/sweatbox.c:v2s_sbx_piece`, `src/v2srv/sweatbox_view.c:sb_piece_take` | the upload is refused; past the limit of messages RATE_LIMITED, a strike |
| Unfinished uploads | one per client, 64 MB of all, forgotten after 30 s without a piece | const `SB_UPLOADS_BYTES`, `SB_UPLOAD_MS` | `src/v2srv/sweatbox_view.c` | refused; forgotten |
| Checking files, loading airports | one at a time on the server | the lane `reads` | `src/v2srv/sweatbox_lib.c:submit_to` | they wait |
| Library | 64 MB and 1000 files; 200 more places for navigation data of one airport, and one file for that of the world, which counts for no account; an account below rating 12 an eighth of the bytes and a quarter of the places of each sort. Navigation data counts a third more than its size, as it is stored | `--sweatbox-library-mb`; const `SB_SLOTS`, `SB_NAV_SLOTS`, `SB_WORLD_SLOTS`, `MAX_FILES_SHARE` | `src/v2srv/sweatbox_lib.c:store_file` | refused |
| Bytes an account stores, whichever of its clients sends them | 64 KB/s, burst 8 MB. The navigation data of the world counts as 2 MB | const `SB_STORE_*` | `src/v2srv/sweatbox_lib.c:store_file` | refused |
| Files and records to a client | as fast as it takes them: 48 KB under way | const `SB_STREAM_FILL` | `src/v2srv/sweatbox_view.c` | they wait; other messages go on |

Names of files are checked and never become keys of the store: a file has a numbered place there. No command or file
request reaches another setting.

## Peer to peer (`src/v2srv/p2p.c`)

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| P2P at all | on | `--p2p on\|off` | `src/v2srv/p2p.c` | refused; `openfsd_v2_p2p_refused_total` |
| Peering range | 5 nm (0.5–50); revoked beyond 120% | `--p2p-range-nm`; const `RANGE_HYST_PCT` | `src/v2srv/p2p.c:pair_ok_new` | no ticket / revoked |
| Direct peers per pilot | 8 (1–16) | `--p2p-peers`; hard cap `V2S_P2P_MAX_PEERS` | `src/v2srv/p2p.c:issue` | no ticket |
| Ticket lifetime | 300 s, renewed with under 60 s left | const `p2p_ticket_s`, `RENEW_LEFT_S` | `src/v2srv/p2p.c` | expires |
| New tickets per session per pass | 4 | const `NEW_PER_PASS` | `src/v2srv/p2p.c` | next pass |
| Ticket requests | 2/s, burst 8 | const | `src/v2srv/p2p.c:on_ticket_request` | RATE_LIMITED |
| Rendezvous reports | one per 5 s, burst 3; 3 public addresses kept | const `V2S_P2P_MAX_LOCAL` | `src/v2srv/p2p.c:on_rendezvous` | RATE_LIMITED |
| Spot-check samples | one per 2 s, burst 4 | const `SAMPLE_PER_S`, `SAMPLE_BURST` | `src/v2srv/p2p.c:on_sample` | dropped |
| Blocks | 1/s, burst 5; 256 per session | const `V2S_P2P_MAX_BLOCKS` | `src/v2srv/p2p.c:on_block` | RATE_LIMITED |
| Good standing for tickets | fewer than 5 strikes | const `BAD_LIMIT` (p2p.c) | `src/v2srv/p2p.c` | no tickets |

All P2P messages also count against the 20 messages per second above.

## HTTP and web (`src/http/http.c`, `src/web/`)

None of these has a flag; the defaults are in `src/http/http.c:http_config_defaults`,
`src/web/internal.h` and `src/web/limits.c`. Requests from the server's own machine are not counted.

What people do, to compare: a page is one request, its stylesheet and script two more the first time.
Somebody who clicks as fast as they can asks for five pages a second, for a moment. An open overview is
one request, whose answer goes on. A program that polls the data feed asks once in 15 s, a hasty one
once a second.

| Limit | Default | Enforced at | Past the limit |
|---|---|---|---|
| Requests per address | four allowances, each of 1000 units a second and 10,000 at once: for pages and the API; for what a page loads by itself (styles, script, live stream); for the feeds and the list of who is online; for `/healthz` and `/readyz`. A page or an API call is 5 units (so 200 a second, 2000 at once), anything else 1, a long list 1 more for each 32 KiB, the overview 1 more for each 64 people online | `src/web/limits.c:web_admit`, `web_charge` | `429`, `Retry-After`, a sentence (an API error on the API); nothing was done. The connection is not read from for a second. `openfsd_web_refused_total{reason="rate"}`. Forty times what the fastest clicker does; 300 people behind one address can each open six pages at once. A program that asks for a feed without a pause takes no page, no style and no monitor's answer from the others at its address |
| Requests per IPv6 /48 | 8 times as many | `src/web/limits.c:web_charge` | the same |
| Addresses remembered for that | 8192 for each of the four, and as many /48: at most 256 KiB for each table, 2 MiB in all, taken as they come, given back when nobody has asked for ten seconds | `src/net/ipbudget.c` | those that asked for the least are forgotten; a new address always has its whole allowance |
| Requests with the workers at once | one fewer than there may be worker threads: one is always left for logins, flight plans and the health probe | `src/web/limits.c:wreq_submit` | they wait below. Pages that need nothing from the database, seen by somebody who is not signed in, take no worker |
| Requests waiting for a worker | 512, each up to 64 KiB. Addresses take turns, an IPv6 /48 as one, and in it the /64s: whoever asks for one page waits for one of each of the others, not for the hundreds that one of them asked for | `src/web/limits.c:wreq_submit` | the one whose turn would be last: `503`, `Retry-After: 2`; `openfsd_web_refused_total{reason="busy"}`. A worker does some thousands of pages a second. One address may have all places while nobody else asks: 300 people behind one open a page in the same moment |
| Request line and headers | 16 KiB | `src/http/http.c:dispatch` | `431`, closed |
| Headers | 64 | `src/http/http.c:parse_head` | `400`, closed |
| Body, `Content-Length` only | 16 KiB; 64 KiB for a flight plan or the settings; 1 KiB for a request that has no use for one. Known from the head, before any of the body is read | `src/web/limits.c:web_body_max`, `src/http/http.c:dispatch` | `413` / `411`, closed. The longest form (a flight plan) has under 10 KB |
| Bodies still coming in, together | 8 MiB | `src/http/http.c:body_room` | the largest unfinished one gives way: `503`, closed; `openfsd_http_connections_dropped_total{reason="memory"}` |
| Connections in total | 4096 (at most half the descriptor limit) | `src/http/http.c:on_accept` | the one that has been idle or unfinished for longest gives way, one of a signed-in person last (`reason="room"`); never one whose answer is being made, nor a live stream. If there is none, the new one is closed unread; `openfsd_http_connections_refused_total` |
| Connections per address; per IPv6 /48 | 1024; 1024 (at most half of all). A `--trusted-proxy` address is exempt | `src/http/http.c:on_accept` | the same, among its own. A browser opens at most 6 for a moment, and keeps one for each open overview: 300 people behind one address have three each |
| Whole request within | 10 s, and 1 s more for each 8 KiB of it that has come | `src/http/http.c:http_tick` | closed (`reason="slow"`) |
| Idle keep-alive | 30 s | `src/http/http.c:http_tick` | closed |
| Client not reading its answer | 30 s without taking any of it, or 30 s and 1 s more for each KiB taken (a live stream: 30 s to catch up) | `src/http/http.c:http_tick` | closed (`reason="slow"`). The slowest modem took 3 KiB a second |
| Requests sent ahead on one connection | answered one after the other, at most 256 in one pass of the main loop | `src/http/http.c` | the rest in the next pass |
| Handler answer within | 60 s | `src/http/http.c:http_tick` | closed |
| Output per connection; live stream backlog | 32 MiB; 1 MiB | `src/http/http.c:http_stream_write` | closed |
| Output that nobody has read yet, together | 64 MiB. An answer that many get (the feeds, the live stream's first list) is in memory once and counts once, from the first who is sent it until the last has read it; an old version that somebody still reads counts too | `src/http/http.c:shed_out` | the address with the most (first the /48, then the /64 in it; those who read the same answer share it) loses what has waited for longest (`reason="memory"`); `openfsd_http_buffer_bytes` |
| Wrong password attempts (web and API login, `/api/v1/fsd-jwt`, password change) | 10 per address, refilled at 10 a minute. Only wrong ones count: [password attempts](#password-attempts) | `src/web/web.c:start_password_job` → `src/net/pwguard.c:pwg_ask` | `429`; `openfsd_password_attempts_refused_total` |
| Password checks from the web | 4 handed to the workers, 256 more wait, [in the same order](#who-waits-for-a-check) as logins, but not shared with them. A password that is remembered needs none | `MAX_PASSWORD_JOBS`, `MAX_PASSWORD_WAITING` (`src/web/internal.h`) | `503` |
| Body of a request with a password | 8 KiB | `src/web/limits.c:web_body_max` | `413` |
| Live stream subscribers | 1024 (at most half of the connections). One address may have them all while nobody else wants one | `src/web/data.c:live_place` | when all places are taken, whoever has the most gives up their oldest: first the IPv6 /48 with the most, in it the /64. Not if the newcomer has as many: `503`, `Retry-After: 5`; the page stays as it is and asks again by itself |
| Work for the feeds | the data feed is made at most every 5 s, the list of who is online, the live stream's changes and (from 100 people online) the overview's tables every second, however many ask | `src/web/data.c`, `src/web/pages.c:online_tables` | everybody gets the same answer |
| Web sessions per account | 100, and 30 days each | `src/web/pages.c:login_post_work` → `src/store/store.c:store_session_trim` | the oldest are signed out by the next sign-in. A person has one for each browser |
| API tokens per user | 50 | `src/web/api.c` | refused |
| Prefiled flight plans: plans per account (within the relink window) | 32 (`WEB_PLANS_PER_ACCOUNT`) | `src/web/api.c:plan_post_work`, `src/web/pages.c` | `409` / form error |
| Client address for limits | the peer; the last address of `X-Forwarded-For` only from `--trusted-proxy`, also when the proxy writes the port with it (`192.0.2.1:5678`, `[2001:db8::1]:5678`) | `src/web/web.c:client_ip` | what is no address counts as the proxy's own |
| `/healthz`, `/readyz` | the allowance above, for each address, which nothing else uses. The numbers in `/readyz` that take a walk over all sessions are counted at most four times a second; whether the server is ready is looked at for every answer | `src/web/ops.c:put_ops_stats` | `429` |
| `/metrics`, `/metrics/live` | loopback only, or `--metrics-token` | `src/web/ops.c:metrics_allowed` | `403` / `401`, counted like other requests |
| Log lines about any of these | 10 in 10 s of a kind, then a count of the rest | `src/core/log.c:log_limited` | — |

Behind a web server that passes the website on, set `--trusted-proxy`. Without it everybody who comes through
the proxy is one client. If the proxy is on the same machine, their requests are not counted, but they share the
rest of what an address may have: 10 wrong passwords a minute, so one person who guesses can keep others from
signing in, and 1024 connections. When all live streams are taken, nobody new gets one. If it is on another machine, they
share the allowance of requests as well.

## Password attempts

`src/net/pwguard.c` decides which attempts are checked at all. It is one for every way to log in with a password:
plaintext FSD, v2, the website, `/api/v1/fsd-jwt`, a password change, and the logins that edges forward to their core.
Only wrong attempts count. What an attempt took is given back when it was right, and when it was never checked (the
server was busy, or the store did not answer).

**For each address**, and for each protocol apart, there are three allowances. None of them takes from another:

| Which attempts | Wrong ones |
|---|---|
| the first one of each account there in a day | 100 at once, and 30 more every minute |
| those from a known place of the account (below) | 10 at once, and 10 more every minute, for each account |
| all others | 10 at once, and 10 more every minute, for all of them together |

So somebody at a shared address who guesses at one account does not keep the other people there from logging in. An
attempt that comes while others of its address are being checked and the allowance is used up waits for them: 300
people behind one address who come back in the same second all get in, and of 300 wrong passwords for one account 10 are
checked. Each account that logs in there for the first time in a day lets one more wrong attempt pass at that address
for 5 minutes. All /64s of an IPv6 /48 together have 16 times the first and the third allowance.

**For each account**, from wherever the attempts come:

| Where the attempt comes from | Limit for the account |
|---|---|
| a known place: this account logged in from there in the last 30 days, by any means | none, only the allowance in the table above |
| any other address (IPv6: per /48) | the first 3 in a day are always checked, whoever else is guessing |
| what goes beyond these 3 | 20 at once for all such addresses together, then one every 20 s. After that attempts are refused without a check, also a right one |

| Limit | Default | Constant (`src/net/pwguard.h`) | Past the limit |
|---|---|---|---|
| Wrong attempts from an address that is new to the account | 3 a day | `PWG_FREE` | they draw from the account's allowance |
| The account's allowance | 20, then one every 20 s | `PWG_BURST`, `PWG_EACH_S` | "Too many wrong passwords came in for this CID, so this one was not checked." and what to do; `openfsd_password_attempts_refused_total{for="account"}`; the log names the CID once an hour, at most 8 of them |
| Known places of an account | the last 4, for 30 days | `PWG_KNOWN_PLACES`, `PWG_KNOWN_DAYS` | the one not used for the longest time is forgotten |
| Attempts that wait for others of their address | 1024 of one address, 4096 in all; the website 256 of one address | `PWG_WAIT_MAX`, `PWG_WAIT_ALL` | refused as too many |
| Logins that are right | 100 of one account at once, and one more every second, by any means, resumes included. That is a program that went wrong | `PWG_LOGINS` | "This account logs in too often."; the client of v2 tries again by itself; counted `for="account"` |
| Memory | 32,768 accounts of 72 bytes; of 8 bytes each 262,144 pairs of account and address, 65,536 accounts under attack, 32,768 accounts that logged in just now, and 32,768 addresses that people log in from; 32,768 addresses that owe something | `PWG_*_MAX` | room is made by forgetting whoever owes least. When more than half of the addresses that owe something are taken, new IPv6 addresses are counted by their /48. All limits hold in a full table too |

- **Somebody who mistypes** has 3 attempts from a place where they never logged in, whatever happens to their account,
  and 20 more unless others are guessing at it. At home they have 10 a minute of their own.
- **Somebody who guesses** from 10,000 addresses gets 3 attempts from each of them, every day, and 4,320 more in all.
  That is 34,000 a day at one account, for which there was no limit of its own before.
- The refusal says the same for a number that has no account, and it says nothing about the password, because nobody
  looked at it.
- **Somebody who tries one password at many accounts** from one address gets 30 a minute, 100 at once at first. Before the
  first attempts had an allowance of their own it was 10. That is the price for letting in everybody else there.
- Device keys, login tokens and resumes meet none of these limits but the one for right logins, and never wait. Nobody
  can guess them.
- **What a neighbour can still do.** Whoever is at the same address as somebody else, knows their CID, and keeps sending wrong
  passwords for it, uses up what that account has there: its own allowance where it is known, its 3 attempts of the day where
  it is new. While that goes on its owner can log in with a device key (openfsd's client has one after the first login) or
  resume, but not with the password. The same goes for somebody who tries many accounts there without a pause: they use up
  the first attempts of that address. Nobody at another address notices any of it.
- Nothing is written to the store. The tables hold keyed hashes, no addresses. They start empty, and whenever the
  server empties they shrink to what still counts. No timer belongs to them.
- **After a restart** no place is known. During an attack that means: an account's owner still has the first 3
  attempts from where they are, and that place is known again as soon as one of them is right, or as soon as their
  client resumes or uses its device key.
- An edge of an older release does not tell its core where a login came from. Such a login has no limit for the
  account, because its owner could not be told from everybody else. The edge's own limit for each address holds.

### Who waits for a check

At most 256 attempts wait for their check (`--auth-queue`), and the website has 256 places of its own. Those that need no
check, because the password is [remembered](crypto.md#passwords) or it is a token or a device key, do not wait here
(`src/net/gate.c`).

- **Whoever comes from an address where people logged in before goes first**, but never alone: every fourth check is for the
  one of the others who has waited for longest, and a quarter of the places is theirs as soon as they want it.
- **When all places are taken, somebody gives way.** It is the last one of the address that has the most waiting: first the
  IPv6 /48 with the most, then the /64 in it. So whoever sends many passwords from a few addresses takes the
  places from themselves, not from others. If no address has more than one waiting, it is the newcomer.
- **Nobody is left without an answer.** After 60 s on plaintext FSD and 25 s on v2, or when somebody has to give way, they
  hear that the server is busy, and that was no attempt.

**What is left.** Somebody who attacks from more addresses than there are places can still fill all of them, with one
password from each. Then a newcomer finds a place only when a check has ended and nobody else was faster: in a test with
400 addresses and one thread for checks, 3 of 11 did at their first try. v2 clients try again by themselves, up to 8
times, and whoever logged in within 24 hours needs no check and does not notice any of this. Attackers gain nothing by
logging in from all those addresses with an account of their own first: then 58 of 58 newcomers got in, each within half a
second, because of the turns and places that are kept for the others.

## Who comes first in a flood

The v2 port checks an address with a cookie before it does any key work (about 0.3 µs for the answer, 0.2 to 0.5 ms
for the key work). Somebody who has many real addresses gets past that. The handshakes in total are limited then, and
they are given in this order:

| Who | What is there for them |
|---|---|
| known: an address from which somebody logged in or resumed in the last 30 days, and other servers of the network | a quarter that is only for them, and the half for everybody |
| new: an address with at most 2 handshakes in the last minute | another quarter that is only for them, and the half for everybody, until a quarter of that is left |
| any other address | the half for everybody, while half of all is left |
| an address with more handshakes than [one may have](#v2-transport-udp-default-port-6810) | the same, while three quarters of all are left |

What one part does not need goes to the others. So a flood from known addresses leaves the quarter for new ones, and the
other way round. One account can make 16 addresses known in a day (an IPv6 /48 is one), so nobody makes a whole botnet
known with it. A known address with many handshakes in the last minute leaves a quarter of its part to the others.

An address that has too many is often shared, and only one of the people there is the reason. When most of its handshakes
come from one port, only that port comes last, and the others there are treated like any other address.

Which client will resume, the server can only see after the handshake. So the order goes by the address, which the
cookie has proven. Addresses are kept as keyed hashes, 4,096 of them, and up to 32,768 (1 MB) while more come. After
a restart none is known, and everybody is new for their first two handshakes.

In the unit test `v2srv_rush`, with one handshake thread's 500 a second and a restart, so that no address is known:

| 2,000 people with an address each and 256 behind one come back in the same second | All are back after |
|---|---|
| nobody disturbs them | 6 s, of which 3 s pass until a client notices |
| everything they send is lost for 5 s | 9.5 s |
| 5,000 handshakes a second from 500 other addresses | 8 s |
| the same from 2,000 addresses | 14 s |
| the same from 5,000 addresses | 25 s |
| the same from 20,000 addresses | 122 s |

And 30 people who come one after the other while the flood goes on, and are online after 0.2 s each:

- 5,000 handshakes a second from 60 addresses, whether anybody logged in from those before or not;
- 1,000 a second from somebody at the address that these 30 people share.

What remains:

- A resume token is good for 120 s, and after a planned restart for five minutes. A flood from many more addresses than people come from, right after a restart, can
  keep some of them out for longer than that; they then log in again.
- Somebody at a shared address who uses a new port for every handshake looks like many people there. Then everybody who
  connects from there comes last, and waits while the server has fewer than three quarters of its handshakes free.
- Whoever can send packets with somebody else's address (it needs a network that lets them, and the number of the
  connection, which is only seen on the way) costs the server the time to look at each. The connection stays.
- No limit in the server helps against a flood that fills the line. That is for the provider or a filter in front of the
  server.

Sessions that are online do not notice: the key work of all handshakes together is at most a quarter of each handshake
thread, or of the loop on a machine with one CPU, and a packet of nobody's connection costs less than 0.02 µs after
the system handed it over.

## Cluster (`src/cluster/`)

| Limit | Default | Constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Who may connect | keys of members listed in the directory (and `--peers`) | — | `src/cluster/group.c:on_accept` | refused after the handshake |
| Connections, half-open, handshakes per address | 256, 64, 50/s burst 100 | `src/cluster/group.c:group_start` | transport | dropped |
| One cluster message | 17 MiB reassembled per connection | `CNET_MAX_MSG` (`src/cluster/cnet.h`) | `src/cluster/cnet.c:cnet_rx_feed` | closed |
| Raft entry, entries per append, snapshot chunk, message | 4 MiB, 4096, 1 MiB, 16 MiB | `RAFT_MAX_*` (`src/cluster/raft.h`) | `src/cluster/raft_wire.c:raft_msg_decode` | dropped |
| Appends in flight per follower; pending reads | 256; 4096 | `RAFT_MAX_INFLIGHT`, `RAFT_MAX_PENDING_READS` | `src/cluster/raft.c` | busy |
| Members | 16 per configuration | `RAFT_MAX_MEMBERS` | `src/cluster/raft.c` | refused |

## Gaps

Inputs that are not limited, or only loosely, at the time of writing:

1. **Device key rows.** Device key rows of an earlier credential epoch are not counted against
   the account's 16 and are not deleted, so each password change lets 16 more be written. A
   cluster has no operation that deletes a setting, and servers of the previous release would not
   know one.
2. **Many FSD clients in one place.** One plaintext client can send 20 texts and 100 other lines a
   second to everybody in range, so the server's work grows with the number of clients that do
   (each needs an account's password). Slow receivers are dropped at their 512 KiB output limit.
   v2 has the same fan-out, at 20 messages per second of up to 4 KiB each.
3. **Cluster handshakes have no total rate.** The cluster port limits handshakes per address
   (50/s) and checks the address with a cookie, but the key work runs on the group's own
   thread, and an unknown key is refused only after it. Many real addresses could slow
   heartbeats. A total rate, as on the v2 port, would let two addresses lock members out
   instead, so it was not added: keep the cluster port reachable from the members only (a
   firewall or a private network).
4. **New HTTP and FSD connections have no rate of their own.** Each costs the server a few system
   calls, also one that is closed at once. A flood of them is a job for the machine's firewall or
   the provider. For the connections of a `--trusted-proxy` only the total counts; the proxy must
   limit its clients.
5. **A neighbour who floods on purpose.** Whoever shares an address with somebody who asks for 200 pages a second
   without a pause gets `429` on some of their own; whoever shares it with somebody who has 512 plaintext FSD
   sessions online, or keeps 512 half-finished logins there, gets "Too many connections from your address". The
   server cannot tell the two apart. Other addresses notice nothing.
6. **Many addresses at once.** Whoever has more real addresses than there are people, with one connection, one live
   stream or one page each, is to every limit here a crowd. 1024 streams from 1024 addresses (or IPv6 /48s) keep the
   next one out until one ends; the overview then shows what it had when it was opened. The same goes for 4096
   connections that each send a request slowly; one lasts 10 s.
7. **Memory at the limits.** They are counted one by one: 4096 half-sent request heads (64 MiB), 512 requests that
   wait for a worker (32 MiB), 64 MiB of answers that nobody has read, 8 MiB of bodies. Somebody with
   some thousand connections from several addresses can fill them all at the same time. A small machine must have
   that room.
8. **One account, many sessions.** Plaintext FSD has no limit for how often one account is online, so somebody with
   a right password can take 512 of the 1024 places from one address, and all of them from two.
9. **Some drops are not exported.** Per-connection loss and round-trip time have no metrics.
