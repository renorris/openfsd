# Abuse limits

Every limit openfsd puts on network input: what it bounds, its default, the flag that changes
it (most are compile-time constants), where the code enforces it, and what happens past it.
The last section lists the inputs that are **not** limited yet.

Paths are `file:function`. "const" means a constant in that file with no flag. Limits taken
per address count IPv6 addresses per /64.

## Plaintext FSD (TCP, default `127.0.0.1:6809`)

Plaintext FSD is [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported). These limits protect the server while
the port is open; they do not make it safe for its users.

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Connections in total | 1024 | `--fsd-max-clients` (`OPENFSD_FSD_MAX_CLIENTS`, 0 = none) | `src/fsd/server.c:on_accept` | `$ER` "Server full", closed; `openfsd_fsd_refused_total{reason="full"}` |
| Connections per address | 16 | `--fsd-max-per-ip` (`OPENFSD_FSD_MAX_PER_IP`, 0 = none) | `src/fsd/server.c:on_accept` | `$ER`, closed; `openfsd_fsd_refused_total{reason="per_ip"}` |
| Addresses tracked | 2 × max clients + 1024 (65536 without a limit) | derived | `src/fsd/limits.c:addr_lookup` | "Server full" when no idle entry can be reused |
| Login attempts per address | 10 a minute, burst 10; a successful login gives its attempt back | `--fsd-logins-per-min` (`OPENFSD_FSD_LOGINS_PER_MIN`, 0 = none) | `src/fsd/server.c:handle_add` → `src/fsd/limits.c:addr_login_take` | `$ER`, closed; `openfsd_fsd_login_failures_total{reason="rate_limited"}` |
| Password checks at once | 8, shared with v2 logins (and with the logins edges forward to this node as their core) | const `auth_concurrency` (`src/fsd/server.c:fsd_config_defaults`) | `src/net/gate.c:jobgate_submit` (one gate made in `src/main.c`) | wait in the queue below |
| Password checks waiting | 256, shared like the above; oldest first, a check whose session has gone is dropped unrun | `--auth-queue` (`OPENFSD_AUTH_QUEUE`) | `src/fsd/server.c:handle_add` → `src/net/gate.c:jobgate_check` | `$ER` 12 "Server busy", closed, before the address's login budget is spent; `openfsd_fsd_login_failures_total{reason="overloaded"}`; logged at info, rate-limited |
| New logins while overloaded | refused, FSD and v2 alike | `--overload-shed`, `--overload-*` thresholds ([operations](operations.md#load-shedding)) | `src/fsd/server.c:handle_add`, `src/net/gate.c:jobgate_set_shed` | `$ER` 12 "Server busy"; `openfsd_fsd_login_failures_total{reason="overloaded"}` |
| Login must finish within | 15 s | const `login_timeout_ms` | `src/fsd/server.c:fsd_server_tick` | closed "login timeout" |
| Idle connection | 300 s | const `idle_timeout_ms` | `src/fsd/server.c:fsd_server_tick` | closed "idle timeout" |
| Input bytes per client | 16 KiB/s, burst 128 KiB | const `in_rate`, `in_burst` | `src/fsd/server.c:on_readable` | reading pauses until the budget refills (no counter) |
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
| Output queued per client | 512 KiB | const `out_limit` | `src/fsd/server.c:sess_append_slow` | disconnected "output overflow"; `openfsd_fsd_output_overflows_total` |
| Output queued in total | 256 MiB | `--overload-backlog-mb` | `src/ops/health.c` | not ready, logins shed |

## v2 transport (UDP, default port 6810)

| Limit | Default | Flag / constant | Enforced at | Past the limit |
|---|---|---|---|---|
| Datagram size | 1200 bytes | const `V2_MAX_PACKET` (`src/v2/packet.h`) | `src/transport/endpoint.c:tp_endpoint_receive` | dropped |
| INITIAL size, token | exactly 1200; token ≤ 64 | const `V2_INITIAL_SIZE`, `V2_MAX_TOKEN` | `src/v2/packet.c:v2_parse_header` | dropped |
| Address check before any key work | a cookie bound to the address, secret rotated every 60 s | const `cookie_rotate_us` | `src/transport/endpoint.c:server_initial` | RETRY (smaller than the INITIAL, so no amplification); a bad cookie `openfsd_v2_handshakes_dropped_total{reason="bad_cookie"}`, replies over their budget `{reason="reply_budget"}` |
| Handshakes per address | 10/s, burst 20 | const `handshake_rate`; `--v2-logins-per-min 0` lifts it (load tests only) | `src/transport/endpoint.c:rate_ok` | dropped; `openfsd_v2_handshakes_dropped_total{reason="address_rate"}` |
| Handshakes in total | 500/s per handshake thread | `--v2-handshakes-per-s` (`OPENFSD_V2_HANDSHAKES_PER_S`, 0 = none) | `src/transport/endpoint.c:global_rate_ok` | dropped, the client retries; `openfsd_v2_handshakes_shed_total` |
| Handshakes waiting for key work | 128 per handshake thread | const | `src/transport/endpoint.c:server_initial` | dropped; `openfsd_v2_handshakes_shed_total` |
| Receive backlog | new handshakes paused for 200 ms when receive queues fill | const `BUSY_*` (`src/transport/driver.c`) | `src/transport/driver.c:rx_pressure` | INITIALs dropped; `openfsd_v2_receive_overload_total` |
| Half-open connections | 1024 | const `max_half_open` | `src/transport/endpoint.c:server_initial` | dropped; `openfsd_v2_handshakes_dropped_total{reason="limit"}` |
| Connections | `--v2-max-sessions` + 1/8 + 64 (22,564 by default); 1,048,576 with no session limit | derived (`src/v2srv/server.c:v2srv_start`) | `src/transport/endpoint.c:server_initial` | dropped; `openfsd_v2_handshakes_dropped_total{reason="limit"}` |
| Connections per address, before key work | twice `--v2-max-per-ip` sessions from the address (any state) | derived | `src/transport/endpoint.c:server_initial` → `src/v2srv/server.c:v2s_admit`; again at `on_accept` | dropped unanswered, the client retries; `openfsd_v2_refused_total{reason="per_ip_handshake"}` |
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
| Sessions online per address | 16, as FSD | `--v2-max-per-ip` (`OPENFSD_V2_MAX_PER_IP`, 0 = none; also lifted by `--v2-logins-per-min 0`) | `src/v2srv/server.c:over_session_limits` | `SERVER_FULL` "There are too many connections from your internet address.", closed; `openfsd_v2_refused_total{reason="per_ip"}`. A resume that takes over a session still online here is not counted again (it moves to the address it comes from); a resume of a session not here counts as new |
| Logins per address (resumes included) | 10 a minute, burst 10 | `--v2-logins-per-min` (`OPENFSD_V2_LOGINS_PER_MIN`, 0 = none) | `src/v2srv/server.c:login_rate_ok` | refused, closed; `openfsd_v2_login_failures_total` |
| Password checks (password, token, device logins) | 8 at once and 256 waiting, shared with FSD logins (above); none while overloaded. On an edge, where the core checks: 8 + 256 forwarded logins waiting for the core at most, and the core's own gate applies there | `--auth-queue`, `--overload-shed` | `src/v2srv/server.c:v2s_login` (`auth_busy`), `src/ctl/core.c` (`CT_AUTH`) | `LOGIN_RESULT` `UNAVAILABLE` (37), closed, before the address's login budget is spent (a core's busy answer gives the attempt back); resumes are not refused this way. Clients retry after 2 s, doubling to 8 s, ±50 %, at most 8 times (`src/client/client.c`). `openfsd_v2_logins_busy_total`, `openfsd_core_logins_total{result="busy"}` |
| Login must finish within | 15 s | const `login_timeout_ms` | `src/v2srv/server.c:housekeep` | closed |
| Password | 1–2047 bytes (device login exactly 96) | const | `src/v2srv/server.c:v2s_login` | AUTH_FAILED |
| Resume token | ≤ 96 bytes, single use per node, valid 120 s after the drop | const `V2S_TOKEN_MAX`, `resume_lifetime_s` | `src/v2srv/server.c:token_check` | RESUME_EXPIRED; `openfsd_v2_resume_failures_total` |
| Message size | 8192 bytes | const `V2_MSG_MAX` (`src/v2/msg.h`) | `src/v2srv/route.c:v2s_on_message` | refused, a strike |
| String fields | text 4096, route 2048, remarks 1024, ATIS/notice 1024, aircraft 64, label 2–10, sector 32 bytes | const tables in `src/v2/msg.c` | decoder | refused (syntax), a strike |
| Messages per session | 20/s, burst 100 | const `MSG_RATE_PER_S`, `MSG_BURST` | `src/v2srv/route.c:v2s_on_message` | RATE_LIMITED, a strike; `openfsd_v2_rate_limited_total` |
| Label searches; label changes | 1/s, burst 5; one per 5 s | const `SEARCH_*`, `LABEL_SET_MIN_MS` | `src/v2srv/route.c` | RATE_LIMITED |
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
| Navigation data of one kind | 800 points of one name, 2000 points of an airway; an airport 4000 parts of procedures, a procedure 150 of them with 1500 legs. The whole world has at most a fifth of each | const `NAV_NAMED_MAX`, `NAV_AIRWAY_MAX`, `NAV_APT_ROUTES_MAX`, `NAV_PROC_*` | `src/sweatbox/navfile.c` | the file is refused |
| Airport of a session | 10,000 points of runways and taxiways together, those where they meet included | const `SBX_APT_MAX_WAY_POINTS`, and behind it `NET_POINTS_MAX`, `NET_LINKS_MAX` | the readers of `.airport.json` and `.apt`; `src/sweatbox/net.c:net_make` | refused with a sentence |
| Taxi routes of a session | 32 MB | const `WAYS_BYTES` | `src/sweatbox/ground.c:ground_taxi` | refused |
| Past of a session (`back`) | 15 minutes, 32 MB | const `SBX_REWIND_S`, `SBX_HISTORY_BYTES` | `src/sweatbox/sim.c:snap_push` | the oldest is forgotten |
| File | 1 MB; navigation data 4 MB | const `V2_SBX_FILE_MAX`, `V2_SBX_NAVDATA_MAX` | `src/v2srv/sweatbox_view.c:on_put` | refused |
| Navigation data of somebody else | only its name and cycle in a session that uses it, unless its owner shares it | | `src/v2srv/sweatbox_lib.c:sb_lib_find`, `sb_nav_open`; `src/v2srv/sweatbox_view.c:sees` | answered as if it were not there |
| Upload pieces of one client | 40/s, burst 40, for operators only and beside the limit of messages; above it each is a message like others | const `SB_PIECES_PER_S` | `src/v2srv/sweatbox.c:v2s_sbx_piece`, `src/v2srv/sweatbox_view.c:sb_piece_take` | the upload is refused; past the limit of messages RATE_LIMITED, a strike |
| Unfinished uploads | one per client, 32 MB of all, forgotten after 30 s without a piece | const `SB_UPLOADS_BYTES`, `SB_UPLOAD_MS` | `src/v2srv/sweatbox_view.c` | refused; forgotten |
| Checking files, loading airports | one at a time on the server | the lane `reads` | `src/v2srv/sweatbox_lib.c:submit_to` | they wait |
| Library | 64 MB and 1000 files; 200 more places for navigation data; an account below rating 12 an eighth of the bytes and a quarter of the places of each sort. Navigation data counts a third more than its size, as it is stored | `--sweatbox-library-mb`; const `SB_SLOTS`, `SB_NAV_SLOTS`, `MAX_FILES_SHARE` | `src/v2srv/sweatbox_lib.c:store_file` | refused |
| Bytes an account stores, whichever of its clients sends them | 64 KB/s, burst 8 MB | const `SB_STORE_*` | `src/v2srv/sweatbox_lib.c:store_file` | refused |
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

None of these has a flag; the defaults are in `src/http/http.c:http_config_defaults` and
`src/web/internal.h`.

| Limit | Default | Enforced at | Past the limit |
|---|---|---|---|
| Request line and headers | 16 KiB | `src/http/http.c:dispatch` | `431`, closed |
| Headers | 64 | `src/http/http.c:parse_head` | `400`, closed |
| Body | 1 MiB, `Content-Length` only | `src/http/http.c:dispatch` | `413` / `411`, closed |
| Connections in total | 1024 (at most half the descriptor limit) | `src/http/http.c:on_accept` | closed unread |
| Connections per address | 64; a `--trusted-proxy` address is exempt | `src/http/http.c:on_accept` | closed unread |
| Whole request within | 10 s | `src/http/http.c:http_tick` | closed |
| Idle keep-alive, client not reading | 30 s | `src/http/http.c:http_tick` | closed |
| Handler answer within | 60 s | `src/http/http.c:http_tick` | closed |
| Output per connection; live stream backlog | 32 MiB; 1 MiB | `src/http/http.c:http_stream_write` | closed |
| Password attempts (web and API login, `/api/v1/fsd-jwt`, password change) | 10 per address, refilled at 10 a minute | `src/web/web.c:rate_allow_key` | `429` |
| Password checks in flight from the web | 16 | `src/web/web.c:start_password_job` | `503` |
| Live stream subscribers | 256, 8 per address | `src/web/data.c` | `503` |
| API tokens per user | 50 | `src/web/api.c` | refused |
| Prefiled flight plans: plans per account (within the relink window) | 32 (`WEB_PLANS_PER_ACCOUNT`) | `src/web/api.c:plan_post_work`, `src/web/pages.c` | `409` / form error |
| Client address for limits | the peer; `X-Forwarded-For` only from `--trusted-proxy` | `src/web/web.c:client_key` | — |
| `/metrics`, `/metrics/live` | loopback only, or `--metrics-token` | `src/web/ops.c:metrics_allowed` | `403` / `401` |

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

1. **Rows per account.** Web logins add a session row per success. Device key rows of an
   earlier credential epoch are not counted against the account's 16 and are not deleted, so
   each password change lets 16 more be written.
2. **FSD has no message-count limit.** Only the 16 KiB/s input budget applies. A text message
   to a frequency or a position goes to everyone in range, so one client can send up to
   16 KiB/s to each of them. Slow receivers are dropped at their 512 KiB output limit. v2 has
   the same fan-out, at 20 messages per second of up to 4 KiB each.
3. **Cluster handshakes have no total rate.** The cluster port limits handshakes per address
   (50/s) and checks the address with a cookie, but the key work runs on the group's own
   thread, and an unknown key is refused only after it. Many real addresses could slow
   heartbeats. A total rate, as on the v2 port, would let two addresses lock members out
   instead, so it was not added: keep the cluster port reachable from the members only (a
   firewall or a private network).
4. **HTTP bodies are buffered before routing.** Any request may carry up to 1 MiB, held until
   the request is complete (at most 10 s): about 1 GiB at 1024 connections. Behind a
   `--trusted-proxy` there is no per-address connection limit; the proxy must apply one.
5. **Some drops are not exported.** Pauses of the FSD input budget have no counter.
   Per-connection loss and round-trip time are not exported either.

Note for operators: v2 resumes spend the per-address login allowance like logins, and a
successful one gives nothing back. More than 10 reconnects a minute from one NAT address are
refused, resumes included; raise `--v2-logins-per-min` for events behind shared NAT.
