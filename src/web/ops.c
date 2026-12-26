/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Operations endpoints: /healthz (alive), /readyz (ready for traffic) and
 * /metrics (Prometheus text format). Unauthenticated except /metrics, cheap,
 * and answered on the loop thread without touching the store. */
#include <string.h>

#include "core/compat.h"
#include "core/json.h"
#include "core/metrics.h"
#include "crypto/crypto.h"
#include "web/internal.h"

#define OPS_HEADERS "Cache-Control: no-store\r\n" NOSNIFF
#define METRICS_TYPE "text/plain; version=0.0.4; charset=utf-8"

static void put_bool(buf *b, int v) { buf_puts(b, v ? "true" : "false"); }

static void serve_healthz(web *w, http_req *r)
{
    buf b;
    health_report rep;
    buf_init(&b, 4096);
    buf_puts(&b, "{\"status\":\"ok\",\"uptime_s\":");
    buf_put_i64(&b, now_unix() - w->started_unix);
    if (w->dep.health) {
        health_check(w->dep.health, loop_now_ms(), &rep);
        buf_puts(&b, ",\"loop_lag_ms\":");
        buf_put_i64(&b, rep.loop_lag_ms);
    }
    buf_puts(&b, "}");
    http_respond_buf(r, 200, "application/json", OPS_HEADERS, &b);
    buf_free(&b);
}

static void serve_readyz(web *w, http_req *r)
{
    buf b;
    health_report rep;
    int i;
    if (w->dep.health) {
        health_check(w->dep.health, loop_now_ms(), &rep);
    } else {
        memset(&rep, 0, sizeof rep);
        rep.ready = 1;
        rep.store_ms = -1;
    }
    buf_init(&b, 4096);
    buf_puts(&b, "{\"ready\":");
    put_bool(&b, rep.ready);
    buf_puts(&b, ",\"status\":");
    buf_puts(&b, rep.ready ? "\"ready\"" : rep.draining ? "\"draining\"" : "\"not ready\"");
    buf_puts(&b, ",\"draining\":");
    put_bool(&b, rep.draining);
    buf_puts(&b, ",\"overloaded\":");
    put_bool(&b, rep.overloaded);
    buf_puts(&b, ",\"loop_lag_ms\":");
    buf_put_i64(&b, rep.loop_lag_ms);
    buf_puts(&b, ",\"store_ms\":");
    if (rep.store_ms >= 0)
        buf_put_i64(&b, rep.store_ms);
    else
        buf_puts(&b, "null");
    buf_puts(&b, ",\"version\":");
    json_put_string(&b, OPENFSD_VERSION);
    buf_puts(&b, ",\"compat\":");
    buf_put_i64(&b, OPENFSD_COMPAT);
    if (w->dep.cluster_json) {
        buf_puts(&b, ",\"cluster\":");
        w->dep.cluster_json(w->dep.cluster_ctx, &b);
    }
    if (w->dep.roles_json) {
        buf_puts(&b, ",\"roles\":");
        w->dep.roles_json(w->dep.roles_ctx, &b);
    }
    buf_puts(&b, ",\"reasons\":[");
    for (i = 0; i < rep.n_reasons; i++) {
        if (i)
            buf_putc(&b, ',');
        json_put_string(&b, rep.reasons[i]);
    }
    buf_putc(&b, ']');
    if (w->dep.v2) {
        v2srv_stats vs;
        v2srv_sweatbox_stats sb;
        v2srv_get_stats(w->dep.v2, &vs);
        buf_puts(&b, ",\"v2\":{\"port\":");
        buf_put_u64(&b, v2srv_port(w->dep.v2));
        buf_puts(&b, ",\"sessions\":");
        buf_put_u64(&b, vs.sessions);
        buf_puts(&b, ",\"connections\":");
        buf_put_u64(&b, vs.connections);
        buf_puts(&b, ",\"rx_pps\":");
        buf_put_fixed(&b, vs.rx_pps, 1);
        buf_puts(&b, ",\"tx_pps\":");
        buf_put_fixed(&b, vs.tx_pps, 1);
        buf_puts(&b, ",\"rx_bytes_per_s\":");
        buf_put_fixed(&b, vs.rx_bytes_per_s, 0);
        buf_puts(&b, ",\"tx_bytes_per_s\":");
        buf_put_fixed(&b, vs.tx_bytes_per_s, 0);
        buf_puts(&b, ",\"snapshot_build_ms\":");
        buf_put_fixed(&b, vs.build_ms, 3);
        buf_puts(&b, ",\"tick_ms\":");
        buf_put_fixed(&b, vs.tick_ms, 3);
        buf_puts(&b, ",\"resumes\":");
        buf_put_u64(&b, vs.resumes);
        buf_putc(&b, '}');
        v2srv_get_sweatbox(w->dep.v2, 0, &sb);
        if (sb.have) {
            buf_puts(&b, ",\"sweatbox\":{\"enabled\":");
            put_bool(&b, sb.on);
            buf_puts(&b, ",\"sessions\":");
            buf_put_u64(&b, sb.sessions);
            buf_puts(&b, ",\"aircraft\":");
            buf_put_u64(&b, sb.aircraft);
            buf_putc(&b, '}');
        }
    }
    buf_putc(&b, '}');
    http_respond_buf(r, rep.ready ? 200 : 503, "application/json", OPS_HEADERS, &b);
    buf_free(&b);
}

/* ---- /metrics ---- */

static int is_loopback(const char *ip)
{
    return strncmp(ip, "127.", 4) == 0 || strcmp(ip, "::1") == 0;
}

/* With a token: the bearer must match it. Without: loopback peers only,
 * and not through a proxy (a proxy on the same host would otherwise make
 * every visitor look local). */
static int metrics_allowed(web *w, http_req *r, int *status)
{
    const char *tok = w->dep.metrics_token;
    if (tok && *tok) {
        slice h = http_header(r, "Authorization");
        size_t n = strlen(tok);
        if (slice_has_prefix(h, "Bearer ") && h.n - 7 == n && crypto_equal(h.p + 7, tok, n))
            return 1;
        *status = 401;
        return 0;
    }
    if (is_loopback(http_peer_ip(r)) && http_header(r, "X-Forwarded-For").n == 0 &&
        http_header(r, "Forwarded").n == 0 && http_header(r, "X-Real-IP").n == 0)
        return 1;
    *status = 403;
    return 0;
}

static void labeled(buf *b, const char *name, const char *key, const char *val, unsigned long long v)
{
    buf l;
    buf_init(&l, 256);
    buf_puts(&l, key);
    buf_putc(&l, '=');
    prom_label_value(&l, val);
    buf_putc(&l, '\0');
    prom_u64(b, name, l.err ? "" : l.p, v);
    buf_free(&l);
}

static void render_health(web *w, buf *b)
{
    health_stats hs;
    health_report rep;
    if (w->dep.health == NULL)
        return;
    health_get_stats(w->dep.health, &hs);
    health_check(w->dep.health, loop_now_ms(), &rep);
    prom_gauge1(b, "openfsd_ready", "1 when /readyz would answer 200.", rep.ready);
    prom_gauge1(b, "openfsd_draining", "1 while shutting down.", rep.draining);
    prom_gauge1(b, "openfsd_overloaded", "1 while over a load threshold (new FSD logins refused if shedding is on).",
                hs.overloaded);
    prom_counter1(b, "openfsd_overload_episodes_total", "Times the server entered the overloaded state.",
                  hs.overload_episodes);
    prom_hist(b, "openfsd_loop_lag_seconds", "How late the event loop's 250 ms timer fired.", &hs.loop_lag);
    prom_hist(b, "openfsd_store_latency_seconds", "Store health probe query time on a worker.", &hs.store_latency);
    prom_gauge1(b, "openfsd_store_probe_seconds",
                "Last store probe from submit to answer, worker queue included (-1 before the first).",
                rep.store_ms < 0 ? -1.0 : (double)rep.store_ms / 1000.0);
    prom_counter1(b, "openfsd_store_probes_total", "Store health probes answered.", hs.probes);
    prom_counter1(b, "openfsd_store_probe_failures_total", "Store health probes that failed.", hs.probe_failures);
}

static void render_fsd(web *w, buf *b)
{
    fsd_stats f;
    fsd_get_stats(w->dep.fsd, &f);
    prom_gauge1(b, "openfsd_fsd_connections", "FSD sockets open, logged in or not.", (double)f.connections);
    prom_gauge1(b, "openfsd_fsd_max_connections", "Configured FSD connection limit (0 = none).",
                (double)f.max_clients);
    prom_head(b, "openfsd_fsd_clients", "gauge", "FSD clients online.");
    labeled(b, "openfsd_fsd_clients", "type", "pilot", f.pilots);
    labeled(b, "openfsd_fsd_clients", "type", "atc", f.controllers);
    prom_counter1(b, "openfsd_fsd_accepts_total", "FSD connections accepted.", f.accepts);
    prom_head(b, "openfsd_fsd_refused_total", "counter", "FSD connections refused at accept.");
    labeled(b, "openfsd_fsd_refused_total", "reason", "full", f.refused_full);
    labeled(b, "openfsd_fsd_refused_total", "reason", "per_ip", f.refused_per_ip);
    prom_counter1(b, "openfsd_fsd_logins_total", "Successful FSD logins.", f.logins);
    prom_head(b, "openfsd_fsd_login_failures_total", "counter", "Refused FSD logins.");
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "credentials", f.login_fail_credentials);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "rating", f.login_fail_rating);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "callsign_in_use", f.login_fail_callsign);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "rate_limited", f.login_rate_limited);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "overloaded", f.login_shed);
    prom_counter1(b, "openfsd_fsd_kicks_total", "Clients kicked or disconnected by an administrator.", f.kicks);
    prom_counter1(b, "openfsd_fsd_output_overflows_total", "Clients dropped for a full output queue.", f.overflows);
    prom_counter1(b, "openfsd_fsd_lines_received_total", "FSD lines received from clients.", f.lines_in);
    prom_counter1(b, "openfsd_fsd_lines_relayed_total", "Lines queued to other clients (one per recipient).",
                  f.relayed);
    prom_counter1(b, "openfsd_fsd_received_bytes_total", "FSD bytes received.", f.bytes_in);
    prom_counter1(b, "openfsd_fsd_sent_bytes_total", "FSD bytes sent.", f.bytes_out);
    prom_counter1(b, "openfsd_fsd_fast_positions_thinned_total",
                  "Fast positions not relayed to a distant pilot (one per recipient, --fsd-tiers).", f.thinned);
    prom_counter1(b, "openfsd_fsd_socket_writes_total", "Socket sends from FSD output flushes.", f.writes);
    prom_counter1(b, "openfsd_fsd_leading_writes_total",
                  "Flush sends that went at once: a client's first output after a quiet spell.", f.lead_writes);
    prom_gauge1(b, "openfsd_fsd_output_backlog_bytes", "FSD output queued for all clients (at the last tick).",
                (double)f.backlog_bytes);
    prom_gauge1(b, "openfsd_fsd_output_backlog_max_bytes", "Largest single client output queue (at the last tick).",
                (double)f.backlog_max_bytes);
    prom_gauge1(b, "openfsd_fsd_shedding_logins", "1 while new FSD logins are refused for overload.", f.shedding);
    prom_hist(b, "openfsd_fsd_flush_lag_seconds", "How late coalesced broadcast flushes ran after their deadline.",
              &f.flush_lag);
    prom_hist(b, "openfsd_fsd_flush_duration_seconds", "Time spent writing to sockets per flush.", &f.flush_time);
    prom_gauge1(b, "openfsd_write_pool_threads", "Threads sharing socket writes with the event loop.",
                f.write_threads);
    prom_counter1(b, "openfsd_write_pool_shared_batches_total", "Flushes shared with the write threads.",
                  f.write_shared_batches);
    prom_counter1(b, "openfsd_write_pool_helper_items_total", "Socket writes done by the write threads.",
                  f.write_helper_items);
}

static void render_voice(buf *b, const v2srv_stats *v)
{
    unsigned i;
    prom_gauge1(b, "openfsd_v2_voice_enabled", "1 with voice on (--voice).", v->voice);
    if (!v->voice)
        return;
    prom_gauge1(b, "openfsd_v2_voice_terrain", "1 with a terrain file loaded; 0: a smooth earth.", v->voice_terrain);
    prom_gauge1(b, "openfsd_v2_voice_sessions", "Sessions whose client has voice.", (double)v->voice_sessions);
    prom_gauge1(b, "openfsd_v2_voice_transmitting", "Transmissions on the air, recordings included.",
                (double)v->voice_transmitting);
    prom_gauge1(b, "openfsd_v2_voice_listeners", "Listeners of all transmissions on the air, together.",
                (double)v->voice_listeners);
    prom_gauge1(b, "openfsd_v2_voice_recordings", "Recordings (ATIS) the server repeats.",
                (double)v->voice_recordings);
    prom_gauge1(b, "openfsd_v2_voice_recording_bytes", "Memory for recordings.", (double)v->voice_recording_bytes);
    prom_counter1(b, "openfsd_v2_voice_transmissions_total", "Transmissions begun.", v->voice_transmissions);
    prom_counter1(b, "openfsd_v2_voice_received_datagrams_total", "Voice datagrams from clients.", v->voice_frames_in);
    prom_counter1(b, "openfsd_v2_voice_sent_datagrams_total",
                  "Voice datagrams handed to the socket, to listeners and other edges.", v->voice_frames_out);
    prom_head(b, "openfsd_v2_voice_dropped_total", "counter",
              "Voice datagrams dropped. overload (over the budget, the weakest signals first), budget, path and closed "
              "(the listener's connection) and socket (no room in the kernel) count datagrams to listeners, the "
              "others those of clients.");
    for (i = 0; i < V2SRV_VDROP_N; i++)
        labeled(b, "openfsd_v2_voice_dropped_total", "reason", v2srv_voice_drop_name(i), v->voice_dropped[i]);
    prom_counter1(b, "openfsd_v2_voice_rounds_total", "Times that voice was sent.", v->voice_rounds);
    prom_head(b, "openfsd_v2_voice_round_seconds_total", "counter", "Loop time of sending voice.");
    prom_f64(b, "openfsd_v2_voice_round_seconds_total", "", v->voice_round_s);
    prom_gauge1(b, "openfsd_v2_voice_round_max_seconds", "Longest time of sending voice once since the last scrape.",
                v->voice_round_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_voice_budget_datagrams",
                "Voice datagrams that may go out in 20 ms now, by what they cost and how long frames waited lately.",
                v->voice_budget_now);
    prom_gauge1(b, "openfsd_v2_voice_gather_seconds",
                "How long voice frames wait for others to go out with now: 0 while voice takes little of the loop's time.",
                (double)v->voice_gather_us / 1e6);
    prom_gauge1(b, "openfsd_v2_voice_names_waiting", "Messages about who is talking that wait for their turn.",
                (double)v->voice_talk_waiting);
    prom_gauge1(b, "openfsd_v2_voice_wait_max_seconds",
                "Longest a voice datagram can have waited in this server since the last scrape.",
                v->voice_wait_ms_max / 1000.0);
    prom_counter1(b, "openfsd_v2_voice_paths_total", "Radio paths computed.", v->voice_paths);
    prom_head(b, "openfsd_v2_voice_radio_seconds_total", "counter",
              "Loop time of keeping the lists of listeners fresh.");
    prom_f64(b, "openfsd_v2_voice_radio_seconds_total", "", v->voice_radio_s);
    prom_gauge1(b, "openfsd_v2_voice_slice_max_seconds", "Longest slice of that since the last scrape.",
                v->voice_slice_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_voice_lists_overdue", "Transmissions whose list of listeners is over a second late.",
                (double)v->voice_overdue);
}

static void render_v2(web *w, buf *b)
{
    v2srv_stats v;
    if (w->dep.v2 == NULL)
        return;
    v2srv_get_stats(w->dep.v2, &v);
    prom_gauge1(b, "openfsd_v2_connections", "v2 transport connections, logged in or not.", (double)v.connections);
    prom_head(b, "openfsd_v2_sessions", "gauge", "v2 sessions online.");
    labeled(b, "openfsd_v2_sessions", "role", "pilot", v.pilots);
    labeled(b, "openfsd_v2_sessions", "role", "atc", v.controllers);
    labeled(b, "openfsd_v2_sessions", "role", "observer", v.observers);
    prom_counter1(b, "openfsd_v2_logins_total", "Successful v2 logins (resumes included).", v.logins);
    prom_counter1(b, "openfsd_v2_login_failures_total", "Refused v2 logins.", v.login_failures);
    prom_counter1(b, "openfsd_v2_logins_busy_total",
                  "v2 logins refused UNAVAILABLE because the password checks were full or shed (included in "
                  "the failures); clients retry later.",
                  v.login_busy);
    prom_head(b, "openfsd_v2_refused_total", "counter",
              "v2 sessions refused for a session limit: full (--v2-max-sessions) and per_ip (--v2-max-per-ip) "
              "at login, per_ip_handshake: new connections dropped before key work (twice the per-address limit).");
    labeled(b, "openfsd_v2_refused_total", "reason", "full", v.refused_full);
    labeled(b, "openfsd_v2_refused_total", "reason", "per_ip", v.refused_per_ip);
    labeled(b, "openfsd_v2_refused_total", "reason", "per_ip_handshake", v.refused_per_ip_hs);
    prom_counter1(b, "openfsd_v2_resumes_total", "Sessions resumed with a resume token.", v.resumes);
    prom_counter1(b, "openfsd_v2_resume_failures_total", "Resume tokens refused (expired, replayed, bad).",
                  v.resume_failures);
    prom_counter1(b, "openfsd_v2_kicks_total", "v2 sessions killed by a supervisor or administrator.", v.kicks);
    prom_counter1(b, "openfsd_v2_abuse_disconnects_total", "v2 sessions closed for abuse (rates, invalid input).",
                  v.abuse_closes);
    prom_counter1(b, "openfsd_v2_rate_limited_total", "v2 messages refused by a rate limit.", v.rate_limited);
    prom_counter1(b, "openfsd_v2_writes_limited_total",
                  "v2 flight plans and sector claims refused by the per-session store write limit (also in "
                  "openfsd_v2_rate_limited_total).",
                  v.writes_limited);
    prom_counter1(b, "openfsd_v2_flight_plans_relinked_total",
                  "Stored flight plans attached to a v2 session at login, resume or label change.", v.fp_relinked);
    prom_counter1(b, "openfsd_v2_received_packets_total", "UDP packets received by the v2 transport.", v.rx_packets);
    prom_counter1(b, "openfsd_v2_sent_packets_total", "UDP packets sent by the v2 transport.", v.tx_packets);
    prom_counter1(b, "openfsd_v2_received_bytes_total", "UDP bytes received by the v2 transport.", v.rx_bytes);
    prom_counter1(b, "openfsd_v2_sent_bytes_total", "UDP bytes sent by the v2 transport.", v.tx_bytes);
    prom_counter1(b, "openfsd_v2_states_received_total", "STATE records accepted.", v.states_in);
    prom_counter1(b, "openfsd_v2_states_rejected_total", "STATE records the validator refused.", v.states_rejected);
    prom_counter1(b, "openfsd_v2_state_records_sent_total", "STATE records sent in snapshots.", v.state_records_out);
    prom_counter1(b, "openfsd_v2_demands_sent_total", "DEMAND datagrams sent.", v.demands_out);
    prom_counter1(b, "openfsd_v2_messages_received_total", "Reliable messages received.", v.messages_in);
    prom_counter1(b, "openfsd_v2_messages_sent_total", "Reliable messages sent.", v.messages_out);
    prom_gauge1(b, "openfsd_v2_snapshot_threads", "Threads building snapshots (the loop thread included).",
                v.build_threads);
    prom_gauge1(b, "openfsd_v2_tick_seconds", "Last snapshot tick, end to end.", v.tick_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_snapshot_build_seconds", "Last snapshot build and send step.", v.build_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_interest_pass_seconds", "Loop time of the last interest (tier) pass, its steps together.", v.pass_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_interest_step_seconds", "Longest step of the last interest pass (it is spread over the ticks).",
                v.pass_step_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_tick_max_seconds", "Longest tick since the last scrape.", v.tick_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_visible_pairs", "Observer-aircraft pairs in visible tables.", (double)v.visible_pairs);
    prom_gauge1(b, "openfsd_v2_p2p_tickets", "Live peering tickets.", (double)v.p2p_tickets);
    prom_gauge1(b, "openfsd_v2_p2p_direct", "Peer directions reported direct (each pair counts up to twice).",
                (double)v.p2p_direct);
    prom_counter1(b, "openfsd_v2_p2p_tickets_issued_total", "Peering tickets issued.", v.p2p_issued);
    prom_counter1(b, "openfsd_v2_p2p_tickets_renewed_total", "Peering tickets renewed.", v.p2p_renewed);
    prom_counter1(b, "openfsd_v2_p2p_tickets_revoked_total", "Peering tickets ended (revoked or expired).",
                  v.p2p_revoked);
    prom_counter1(b, "openfsd_v2_p2p_refused_total", "Peer to peer requests refused.", v.p2p_refused);
    prom_counter1(b, "openfsd_v2_p2p_rendezvous_total", "Address lists released to ticketed peers.",
                  v.p2p_rendezvous);
    prom_counter1(b, "openfsd_v2_p2p_samples_total", "Spot-check samples compared with the uplink.", v.p2p_samples);
    prom_counter1(b, "openfsd_v2_p2p_mismatches_total", "Spot-check samples that did not match the sender's uplink.",
                  v.p2p_mismatches);
    prom_counter1(b, "openfsd_v2_p2p_device_keys_total", "Device keys registered (proof checked).",
                  v.p2p_device_keys);
    render_voice(b, &v);
    prom_gauge1(b, "openfsd_v2_handshake_threads", "Threads for the key work of new connections.", v.hs_threads);
    prom_gauge1(b, "openfsd_v2_handshakes_pending", "New connections waiting for their key work.", (double)v.hs_pending);
    prom_counter1(b, "openfsd_v2_handshakes_shed_total",
                  "INITIALs dropped unanswered: handshake rate, queue full, or receive backlog.", v.hs_shed);
    prom_head(b, "openfsd_v2_handshakes_dropped_total", "counter",
              "INITIALs dropped unanswered, by reason: address_rate (the per-address handshake rate), limit (the "
              "connection or half-open limit, or the hello refused), bad_cookie (a cookie not valid for the source "
              "address), reply_budget (RETRY and VERSION replies over their budget). Total-rate and overload drops are "
              "openfsd_v2_handshakes_shed_total; per-address session limits openfsd_v2_refused_total.");
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "address_rate", v.hs_address_rate);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "limit", v.hs_refused);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "bad_cookie", v.hs_bad_cookie);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "reply_budget", v.hs_replies_dropped);
    prom_gauge1(b, "openfsd_v2_max_sessions", "Configured limit of v2 sessions online (0 = none).",
                (double)v.max_sessions);
    prom_counter1(b, "openfsd_v2_receive_overload_total",
                  "Receive passes that found the queues filling (new handshakes shed for a while).", v.rx_busy);
    prom_counter1(b, "openfsd_v2_receive_kernel_drops_total",
                  "Datagrams the kernel dropped because a receive queue was full (Linux).", v.rx_kernel_drops);
    prom_gauge1(b, "openfsd_v2_receive_sockets", "UDP sockets the v2 port is read from.", v.rx_sockets);
}

static void render_sweatbox(web *w, buf *b)
{
    v2srv_sweatbox_stats s;
    if (w->dep.v2 == NULL)
        return;
    v2srv_get_sweatbox(w->dep.v2, 1, &s);
    if (!s.have)
        return;
    prom_gauge1(b, "openfsd_sweatbox_on", "1 while the sweatbox (training aircraft) is switched on.", s.on);
    prom_gauge1(b, "openfsd_sweatbox_sessions", "Training sessions.", (double)s.sessions);
    prom_gauge1(b, "openfsd_sweatbox_sessions_running", "Training sessions that are not paused.", (double)s.running);
    prom_gauge1(b, "openfsd_sweatbox_due", "Commands and aircraft of training sessions waiting for their turn.",
                (double)s.due);
    prom_gauge1(b, "openfsd_sweatbox_aircraft", "Training aircraft on the network (not in openfsd_v2_sessions).",
                (double)s.aircraft);
    prom_gauge1(b, "openfsd_sweatbox_clients", "v2 clients of operators that follow the sweatbox.", (double)s.clients);
    prom_gauge1(b, "openfsd_sweatbox_files", "Airports, scenarios and saved sessions in the library.", (double)s.files);
    prom_gauge1(b, "openfsd_sweatbox_library_bytes", "Their size together.", (double)s.file_bytes);
    prom_head(b, "openfsd_sweatbox_commands_total", "counter", "Commands of operators, by result.");
    labeled(b, "openfsd_sweatbox_commands_total", "result", "ok", s.commands);
    labeled(b, "openfsd_sweatbox_commands_total", "result", "refused", s.refused);
    prom_head(b, "openfsd_sweatbox_uploads_total", "counter", "Files sent to the library, by result.");
    labeled(b, "openfsd_sweatbox_uploads_total", "result", "ok", s.uploads);
    labeled(b, "openfsd_sweatbox_uploads_total", "result", "refused", s.uploads_refused);
    prom_counter1(b, "openfsd_sweatbox_steps_total", "Steps of 200 ms done, all sessions together.", s.steps);
    prom_head(b, "openfsd_sweatbox_dropped_seconds_total", "counter",
              "Simulated time left out because the server was too busy to keep up.");
    prom_f64(b, "openfsd_sweatbox_dropped_seconds_total", NULL, (double)s.late_ms / 1000.0);
    prom_head(b, "openfsd_sweatbox_busy_seconds_total", "counter", "Loop time of all steps so far.");
    prom_f64(b, "openfsd_sweatbox_busy_seconds_total", NULL, s.busy_ms / 1000.0);
    prom_gauge1(b, "openfsd_sweatbox_step_seconds", "Loop time of the last tick's steps, all sessions together.",
                s.step_ms / 1000.0);
    prom_gauge1(b, "openfsd_sweatbox_step_max_seconds", "Longest since the last scrape.", s.step_ms_max / 1000.0);
}

static void render_http(web *w, buf *b)
{
    http_stats hs;
    int code;
    if (w->http == NULL)
        return;
    http_get_stats(w->http, &hs);
    prom_gauge1(b, "openfsd_http_connections", "HTTP connections open.", (double)hs.connections);
    prom_counter1(b, "openfsd_http_connections_accepted_total", "HTTP connections accepted.", hs.accepted);
    prom_head(b, "openfsd_http_requests_total", "counter", "HTTP responses by status code.");
    for (code = 100; code < 600; code++) {
        unsigned long long n = http_status_count(w->http, code);
        if (n) {
            char c[4];
            c[0] = (char)('0' + code / 100);
            c[1] = (char)('0' + code / 10 % 10);
            c[2] = (char)('0' + code % 10);
            c[3] = '\0';
            labeled(b, "openfsd_http_requests_total", "code", c, n);
        }
    }
}

static void render_backup(web *w, buf *b)
{
    backup_stats bs;
    if (w->dep.backup == NULL)
        return;
    backup_get_stats(w->dep.backup, &bs);
    prom_head(b, "openfsd_backups_total", "counter", "Scheduled backups since start.");
    labeled(b, "openfsd_backups_total", "result", "ok", bs.ok);
    labeled(b, "openfsd_backups_total", "result", "error", bs.failed);
    prom_gauge1(b, "openfsd_backup_last_success_timestamp_seconds",
                "Unix time of the last successful backup since start (0 = none).", (double)bs.last_ok_unix);
    prom_gauge1(b, "openfsd_backup_last_duration_seconds", "Duration of the last successful backup.",
                bs.last_seconds);
    prom_gauge1(b, "openfsd_backup_last_size_bytes", "Size of the last successful backup.", (double)bs.last_bytes);
    prom_gauge1(b, "openfsd_backup_running", "1 while a backup is being written.", bs.running);
}

static void serve_metrics(web *w, http_req *r)
{
    buf b;
    workers_stats ws;
    int status = 0;
    if (!metrics_allowed(w, r, &status)) {
        if (status == 401)
            http_respond(r, 401, "text/plain; charset=utf-8", "WWW-Authenticate: Bearer\r\n" NOSNIFF,
                         "metrics token required\n", 23);
        else
            respond_text(r, 403, "metrics are served to loopback only; start with --metrics-token to allow others\n");
        return;
    }
    buf_init(&b, 1024u * 1024u);
    prom_head(&b, "openfsd_build_info", "gauge", "Always 1; the version is a label.");
    labeled(&b, "openfsd_build_info", "version", w->dep.version ? w->dep.version : "", 1);
    prom_gauge1(&b, "process_start_time_seconds", "Unix time the process started.", (double)w->started_unix);
    render_health(w, &b);
    workers_get_stats(w->dep.w, &ws);
    prom_gauge1(&b, "openfsd_worker_threads", "Worker threads (password checks, store access).", ws.threads);
    prom_gauge1(&b, "openfsd_worker_queue_depth", "Jobs waiting for a worker.", ws.queued);
    prom_gauge1(&b, "openfsd_worker_jobs_running", "Jobs running on workers.", ws.running);
    prom_counter1(&b, "openfsd_worker_jobs_total", "Jobs the workers finished.", ws.completed);
    render_fsd(w, &b);
    render_v2(w, &b);
    render_sweatbox(w, &b);
    render_http(w, &b);
    render_backup(w, &b);
    if (w->dep.metar_metrics)
        w->dep.metar_metrics(w->dep.metar_ctx, &b);
    if (w->dep.cluster_metrics)
        w->dep.cluster_metrics(w->dep.cluster_ctx, &b);
    if (w->dep.roles_metrics)
        w->dep.roles_metrics(w->dep.roles_ctx, &b);
    http_respond_buf(r, 200, METRICS_TYPE, OPS_HEADERS, &b);
    buf_free(&b);
}

int ops_route(web *w, http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    if (!slice_eq_cstr(m, "GET") && !slice_eq_cstr(m, "HEAD"))
        return 0;
    if (slice_eq_cstr(p, "/healthz"))
        serve_healthz(w, r);
    else if (slice_eq_cstr(p, "/readyz"))
        serve_readyz(w, r);
    else if (slice_eq_cstr(p, "/metrics"))
        serve_metrics(w, r);
    else
        return 0;
    return 1;
}
