/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Operations endpoints: /healthz (alive), /readyz (ready for traffic),
 * /metrics (Prometheus text format) and /metrics/live (the same samples and
 * every tick, for a screen that follows the server). Unauthenticated except
 * the metrics, cheap, and answered on the loop thread without touching the
 * store. Each address may ask 1000 times a second for the first two (limits.c). */
#include <string.h>

#include "core/compat.h"
#include "core/json.h"
#include "core/metrics.h"
#include "crypto/crypto.h"
#include "text/web.h"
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
        health_check(w->dep.health, loop_now_ms(), TEXT_ENGLISH, &rep);
        buf_puts(&b, ",\"loop_lag_ms\":");
        buf_put_i64(&b, rep.loop_lag_ms);
    }
    buf_puts(&b, "}");
    http_respond_buf(r, 200, "application/json", OPS_HEADERS, &b);
    buf_free(&b);
}

/* /readyz also says how much there is to do, and that takes a walk over all
 * sessions: so it is counted at most four times a second, when somebody asks.
 * Only this: whether the server is ready is looked at for every answer (when a
 * server moves to another machine, never are both of them ready). */
static void put_ops_stats(web *w, buf *out)
{
    buf *b = &w->ops_stats;
    long long now = loop_now_ms();
    v2srv_stats vs;
    v2srv_sweatbox_stats sb;
    if (w->dep.v2 == NULL)
        return;
    if (b->len > 0 && !b->err && now - w->ops_stats_ms < OPS_STATS_MS) {
        buf_put(out, b->p, b->len);
        return;
    }
    w->ops_stats_ms = now;
    buf_free(b);
    buf_init(b, 4096);
    v2srv_get_stats(w->dep.v2, &vs);
    buf_puts(b, ",\"v2\":{\"port\":");
    buf_put_u64(b, v2srv_port(w->dep.v2));
    buf_puts(b, ",\"sessions\":");
    buf_put_u64(b, vs.sessions);
    buf_puts(b, ",\"connections\":");
    buf_put_u64(b, vs.connections);
    buf_puts(b, ",\"rx_pps\":");
    buf_put_fixed(b, vs.rx_pps, 1);
    buf_puts(b, ",\"tx_pps\":");
    buf_put_fixed(b, vs.tx_pps, 1);
    buf_puts(b, ",\"rx_bytes_per_s\":");
    buf_put_fixed(b, vs.rx_bytes_per_s, 0);
    buf_puts(b, ",\"tx_bytes_per_s\":");
    buf_put_fixed(b, vs.tx_bytes_per_s, 0);
    buf_puts(b, ",\"snapshot_build_ms\":");
    buf_put_fixed(b, vs.build_ms, 3);
    buf_puts(b, ",\"tick_ms\":");
    buf_put_fixed(b, vs.tick_ms, 3);
    buf_puts(b, ",\"resumes\":");
    buf_put_u64(b, vs.resumes);
    buf_putc(b, '}');
    v2srv_get_sweatbox(w->dep.v2, 0, &sb);
    if (sb.have) {
        buf_puts(b, ",\"sweatbox\":{\"enabled\":");
        put_bool(b, sb.on);
        buf_puts(b, ",\"sessions\":");
        buf_put_u64(b, sb.sessions);
        buf_puts(b, ",\"aircraft\":");
        buf_put_u64(b, sb.aircraft);
        buf_putc(b, '}');
    }
    buf_put(out, b->p, b->len);
}

static void serve_readyz(web *w, http_req *r)
{
    buf b;
    health_report rep;
    int i;
    if (w->dep.health) {
        health_ask(w->dep.health, loop_now_ms());
        health_check(w->dep.health, loop_now_ms(), TEXT_ENGLISH, &rep);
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
    put_ops_stats(w, &b);
    buf_putc(&b, '}');
    http_respond_buf(r, rep.ready ? 200 : 503, "application/json", OPS_HEADERS, &b);
    buf_free(&b);
}

/* ---- /metrics ---- */

int ip_is_loopback(const char *ip)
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
    if (ip_is_loopback(http_peer_ip(r)) && http_header(r, "X-Forwarded-For").n == 0 &&
        http_header(r, "Forwarded").n == 0 && http_header(r, "X-Real-IP").n == 0)
        return 1;
    *status = 403;
    return 0;
}

static const char *label(buf *l, const char *key, const char *val)
{
    buf_init(l, 256);
    buf_puts(l, key);
    buf_putc(l, '=');
    prom_label_value(l, val);
    buf_putc(l, '\0');
    return l->err ? "" : l->p;
}

static void labeled(buf *b, const char *name, const char *key, const char *val, unsigned long long v)
{
    buf l;
    prom_u64(b, name, label(&l, key, val), v);
    buf_free(&l);
}

static void labeled_f64(buf *b, const char *name, const char *key, const char *val, double v)
{
    buf l;
    prom_f64(b, name, label(&l, key, val), v);
    buf_free(&l);
}

static void render_health(web *w, buf *b)
{
    health_stats hs;
    health_report rep;
    if (w->dep.health == NULL)
        return;
    health_ask(w->dep.health, loop_now_ms());
    health_get_stats(w->dep.health, &hs);
    health_check(w->dep.health, loop_now_ms(), TEXT_ENGLISH, &rep);
    prom_gauge1(b, "openfsd_ready", TE(web_log_metrics_ready), rep.ready);
    prom_gauge1(b, "openfsd_draining", TE(web_log_metrics_draining), rep.draining);
    prom_gauge1(b, "openfsd_overloaded", TE(web_log_metrics_overloaded), hs.overloaded);
    prom_counter1(b, "openfsd_overload_episodes_total", TE(web_log_metrics_overload_episodes_total),
                  hs.overload_episodes);
    prom_hist(b, "openfsd_loop_lag_seconds", TE(web_log_metrics_loop_lag_seconds), &hs.loop_lag);
    prom_hist(b, "openfsd_store_latency_seconds", TE(web_log_metrics_store_latency_seconds), &hs.store_latency);
    prom_gauge1(b, "openfsd_store_probe_seconds", TE(web_log_metrics_store_probe_seconds),
                rep.store_ms < 0 ? -1.0 : (double)rep.store_ms / 1000.0);
    prom_counter1(b, "openfsd_store_probes_total", TE(web_log_metrics_store_probes_total), hs.probes);
    prom_counter1(b, "openfsd_store_probe_failures_total", TE(web_log_metrics_store_probe_failures_total),
                  hs.probe_failures);
}

/* Password checks of every kind of login, the website's too. */
static void render_passwords(web *w, buf *b)
{
    pwmem_stats m;
    pwg_stats g;
    pwmem_get_stats(w->dep.a != NULL ? w->dep.a->mem : NULL, &m);
    pwg_get_stats(w->guard, &g);
    prom_head(b, "openfsd_password_attempts_refused_total", "counter",
              TE(web_log_metrics_password_attempts_refused_total));
    labeled(b, "openfsd_password_attempts_refused_total", "for", "address", g.refused_address);
    labeled(b, "openfsd_password_attempts_refused_total", "for", "account", g.refused_account);
    prom_head(b, "openfsd_password_checks_total", "counter", TE(web_log_metrics_password_checks_total));
    labeled(b, "openfsd_password_checks_total", "by", "bcrypt", m.bcrypts);
    labeled(b, "openfsd_password_checks_total", "by", "memory", m.right + m.wrong);
    prom_gauge1(b, "openfsd_passwords_remembered", TE(web_log_metrics_passwords_remembered), (double)m.entries);
}

static void render_fsd(web *w, buf *b)
{
    fsd_stats f;
    fsd_get_stats(w->dep.fsd, &f);
    prom_gauge1(b, "openfsd_fsd_connections", TE(web_log_metrics_fsd_connections), (double)f.connections);
    prom_gauge1(b, "openfsd_fsd_max_connections", TE(web_log_metrics_fsd_max_connections), (double)f.max_clients);
    prom_head(b, "openfsd_fsd_clients", "gauge", TE(web_log_metrics_fsd_clients));
    labeled(b, "openfsd_fsd_clients", "type", "pilot", f.pilots);
    labeled(b, "openfsd_fsd_clients", "type", "atc", f.controllers);
    prom_counter1(b, "openfsd_fsd_accepts_total", TE(web_log_metrics_fsd_accepts_total), f.accepts);
    prom_head(b, "openfsd_fsd_refused_total", "counter", TE(web_log_metrics_fsd_refused_total));
    labeled(b, "openfsd_fsd_refused_total", "reason", "full", f.refused_full);
    labeled(b, "openfsd_fsd_refused_total", "reason", "per_ip", f.refused_per_ip);
    prom_counter1(b, "openfsd_fsd_made_room_total", TE(web_log_metrics_fsd_made_room_total), f.made_room);
    prom_counter1(b, "openfsd_fsd_logins_total", TE(web_log_metrics_fsd_logins_total), f.logins);
    prom_head(b, "openfsd_fsd_login_failures_total", "counter", TE(web_log_metrics_fsd_login_failures_total));
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "credentials", f.login_fail_credentials);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "rating", f.login_fail_rating);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "callsign_in_use", f.login_fail_callsign);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "rate_limited", f.login_rate_limited);
    labeled(b, "openfsd_fsd_login_failures_total", "reason", "overloaded", f.login_shed);
    prom_counter1(b, "openfsd_fsd_kicks_total", TE(web_log_metrics_fsd_kicks_total), f.kicks);
    prom_counter1(b, "openfsd_fsd_output_overflows_total", TE(web_log_metrics_fsd_output_overflows_total), f.overflows);
    prom_counter1(b, "openfsd_fsd_lines_received_total", TE(web_log_metrics_fsd_lines_received_total), f.lines_in);
    prom_head(b, "openfsd_fsd_lines_dropped_total", "counter", TE(web_log_metrics_fsd_lines_dropped_total));
    labeled(b, "openfsd_fsd_lines_dropped_total", "kind", "text", f.dropped_text);
    labeled(b, "openfsd_fsd_lines_dropped_total", "kind", "other", f.dropped_other);
    prom_counter1(b, "openfsd_fsd_floods_total", TE(web_log_metrics_fsd_floods_total), f.floods);
    prom_counter1(b, "openfsd_fsd_input_pauses_total", TE(web_log_metrics_fsd_input_pauses_total), f.in_pauses);
    prom_counter1(b, "openfsd_fsd_lines_relayed_total", TE(web_log_metrics_fsd_lines_relayed_total), f.relayed);
    prom_counter1(b, "openfsd_fsd_received_bytes_total", TE(web_log_metrics_fsd_received_bytes_total), f.bytes_in);
    prom_counter1(b, "openfsd_fsd_sent_bytes_total", TE(web_log_metrics_fsd_sent_bytes_total), f.bytes_out);
    prom_counter1(b, "openfsd_fsd_fast_positions_thinned_total", TE(web_log_metrics_fsd_fast_positions_thinned_total),
                  f.thinned);
    prom_counter1(b, "openfsd_fsd_socket_writes_total", TE(web_log_metrics_fsd_socket_writes_total), f.writes);
    prom_counter1(b, "openfsd_fsd_leading_writes_total", TE(web_log_metrics_fsd_leading_writes_total), f.lead_writes);
    prom_gauge1(b, "openfsd_fsd_output_backlog_bytes", TE(web_log_metrics_fsd_output_backlog_bytes),
                (double)f.backlog_bytes);
    prom_gauge1(b, "openfsd_fsd_output_backlog_max_bytes", TE(web_log_metrics_fsd_output_backlog_max_bytes),
                (double)f.backlog_max_bytes);
    prom_gauge1(b, "openfsd_fsd_shedding_logins", TE(web_log_metrics_fsd_shedding_logins), f.shedding);
    prom_hist(b, "openfsd_fsd_flush_lag_seconds", TE(web_log_metrics_fsd_flush_lag_seconds), &f.flush_lag);
    prom_hist(b, "openfsd_fsd_flush_duration_seconds", TE(web_log_metrics_fsd_flush_duration_seconds), &f.flush_time);
    prom_gauge1(b, "openfsd_write_pool_threads", TE(web_log_metrics_write_pool_threads), f.write_threads);
    prom_gauge1(b, "openfsd_write_pool_threads_max", TE(web_log_metrics_write_pool_threads_max), f.write_threads_max);
    prom_counter1(b, "openfsd_write_pool_shared_batches_total", TE(web_log_metrics_write_pool_shared_batches_total),
                  f.write_shared_batches);
    prom_counter1(b, "openfsd_write_pool_helper_items_total", TE(web_log_metrics_write_pool_helper_items_total),
                  f.write_helper_items);
}

static void render_voice(buf *b, const v2srv_stats *v)
{
    unsigned i;
    prom_gauge1(b, "openfsd_v2_voice_enabled", TE(web_log_metrics_v2_voice_enabled), v->voice);
    if (!v->voice)
        return;
    prom_gauge1(b, "openfsd_v2_voice_terrain", TE(web_log_metrics_v2_voice_terrain), v->voice_terrain);
    prom_gauge1(b, "openfsd_v2_voice_sessions", TE(web_log_metrics_v2_voice_sessions), (double)v->voice_sessions);
    prom_gauge1(b, "openfsd_v2_voice_transmitting", TE(web_log_metrics_v2_voice_transmitting),
                (double)v->voice_transmitting);
    prom_gauge1(b, "openfsd_v2_voice_listeners", TE(web_log_metrics_v2_voice_listeners), (double)v->voice_listeners);
    prom_gauge1(b, "openfsd_v2_voice_recordings", TE(web_log_metrics_v2_voice_recordings), (double)v->voice_recordings);
    prom_gauge1(b, "openfsd_v2_voice_recording_bytes", TE(web_log_metrics_v2_voice_recording_bytes),
                (double)v->voice_recording_bytes);
    prom_counter1(b, "openfsd_v2_voice_transmissions_total", TE(web_log_metrics_v2_voice_transmissions_total),
                  v->voice_transmissions);
    prom_counter1(b, "openfsd_v2_voice_received_datagrams_total",
                  TE(web_log_metrics_v2_voice_received_datagrams_total), v->voice_frames_in);
    prom_counter1(b, "openfsd_v2_voice_sent_datagrams_total", TE(web_log_metrics_v2_voice_sent_datagrams_total),
                  v->voice_frames_out);
    prom_head(b, "openfsd_v2_voice_dropped_total", "counter", TE(web_log_metrics_v2_voice_dropped_total));
    for (i = 0; i < V2SRV_VDROP_N; i++)
        labeled(b, "openfsd_v2_voice_dropped_total", "reason", v2srv_voice_drop_name(i), v->voice_dropped[i]);
    prom_counter1(b, "openfsd_v2_voice_rounds_total", TE(web_log_metrics_v2_voice_rounds_total), v->voice_rounds);
    prom_head(b, "openfsd_v2_voice_round_seconds_total", "counter", TE(web_log_metrics_v2_voice_round_seconds_total));
    prom_f64(b, "openfsd_v2_voice_round_seconds_total", "", v->voice_round_s);
    prom_gauge1(b, "openfsd_v2_voice_round_max_seconds", TE(web_log_metrics_v2_voice_round_max_seconds),
                v->voice_round_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_voice_budget_datagrams", TE(web_log_metrics_v2_voice_budget_datagrams),
                v->voice_budget_now);
    prom_gauge1(b, "openfsd_v2_voice_gather_seconds", TE(web_log_metrics_v2_voice_gather_seconds),
                (double)v->voice_gather_us / 1e6);
    prom_gauge1(b, "openfsd_v2_voice_names_waiting", TE(web_log_metrics_v2_voice_names_waiting),
                (double)v->voice_talk_waiting);
    prom_gauge1(b, "openfsd_v2_voice_wait_max_seconds", TE(web_log_metrics_v2_voice_wait_max_seconds),
                v->voice_wait_ms_max / 1000.0);
    prom_counter1(b, "openfsd_v2_voice_paths_total", TE(web_log_metrics_v2_voice_paths_total), v->voice_paths);
    prom_head(b, "openfsd_v2_voice_radio_seconds_total", "counter", TE(web_log_metrics_v2_voice_radio_seconds_total));
    prom_f64(b, "openfsd_v2_voice_radio_seconds_total", "", v->voice_radio_s);
    prom_gauge1(b, "openfsd_v2_voice_slice_max_seconds", TE(web_log_metrics_v2_voice_slice_max_seconds),
                v->voice_slice_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_voice_lists_overdue", TE(web_log_metrics_v2_voice_lists_overdue),
                (double)v->voice_overdue);
}

static void render_v2(web *w, buf *b, int scrape)
{
    v2srv_stats v;
    if (w->dep.v2 == NULL)
        return;
    v2srv_get_stats(w->dep.v2, &v);
    if (scrape)
        v2srv_stats_scraped(w->dep.v2);
    prom_gauge1(b, "openfsd_v2_connections", TE(web_log_metrics_v2_connections), (double)v.connections);
    prom_head(b, "openfsd_v2_sessions", "gauge", TE(web_log_metrics_v2_sessions));
    labeled(b, "openfsd_v2_sessions", "role", "pilot", v.pilots);
    labeled(b, "openfsd_v2_sessions", "role", "atc", v.controllers);
    labeled(b, "openfsd_v2_sessions", "role", "observer", v.observers);
    prom_counter1(b, "openfsd_v2_logins_total", TE(web_log_metrics_v2_logins_total), v.logins);
    prom_counter1(b, "openfsd_v2_login_failures_total", TE(web_log_metrics_v2_login_failures_total), v.login_failures);
    prom_counter1(b, "openfsd_v2_logins_busy_total", TE(web_log_metrics_v2_logins_busy_total), v.login_busy);
    prom_head(b, "openfsd_v2_refused_total", "counter", TE(web_log_metrics_v2_refused_total));
    labeled(b, "openfsd_v2_refused_total", "reason", "full", v.refused_full);
    labeled(b, "openfsd_v2_refused_total", "reason", "per_ip", v.refused_per_ip);
    labeled(b, "openfsd_v2_refused_total", "reason", "per_ip_handshake", v.refused_per_ip_hs);
    labeled(b, "openfsd_v2_refused_total", "reason", "per_account", v.refused_per_account);
    prom_counter1(b, "openfsd_v2_resumes_total", TE(web_log_metrics_v2_resumes_total), v.resumes);
    prom_counter1(b, "openfsd_v2_resume_failures_total", TE(web_log_metrics_v2_resume_failures_total),
                  v.resume_failures);
    prom_counter1(b, "openfsd_v2_waiting_dropped_total", TE(web_log_metrics_v2_waiting_dropped_total),
                  v.later_dropped);
    prom_counter1(b, "openfsd_v2_kicks_total", TE(web_log_metrics_v2_kicks_total), v.kicks);
    prom_counter1(b, "openfsd_v2_abuse_disconnects_total", TE(web_log_metrics_v2_abuse_disconnects_total),
                  v.abuse_closes);
    prom_counter1(b, "openfsd_v2_rate_limited_total", TE(web_log_metrics_v2_rate_limited_total), v.rate_limited);
    prom_counter1(b, "openfsd_v2_writes_limited_total", TE(web_log_metrics_v2_writes_limited_total), v.writes_limited);
    prom_counter1(b, "openfsd_v2_flight_plans_relinked_total", TE(web_log_metrics_v2_flight_plans_relinked_total),
                  v.fp_relinked);
    prom_counter1(b, "openfsd_v2_received_packets_total", TE(web_log_metrics_v2_received_packets_total), v.rx_packets);
    prom_counter1(b, "openfsd_v2_sent_packets_total", TE(web_log_metrics_v2_sent_packets_total), v.tx_packets);
    prom_counter1(b, "openfsd_v2_received_bytes_total", TE(web_log_metrics_v2_received_bytes_total), v.rx_bytes);
    prom_counter1(b, "openfsd_v2_sent_bytes_total", TE(web_log_metrics_v2_sent_bytes_total), v.tx_bytes);
    prom_counter1(b, "openfsd_v2_states_received_total", TE(web_log_metrics_v2_states_received_total), v.states_in);
    prom_counter1(b, "openfsd_v2_states_rejected_total", TE(web_log_metrics_v2_states_rejected_total),
                  v.states_rejected);
    prom_counter1(b, "openfsd_v2_state_records_sent_total", TE(web_log_metrics_v2_state_records_sent_total),
                  v.state_records_out);
    prom_counter1(b, "openfsd_v2_demands_sent_total", TE(web_log_metrics_v2_demands_sent_total), v.demands_out);
    prom_counter1(b, "openfsd_v2_messages_received_total", TE(web_log_metrics_v2_messages_received_total),
                  v.messages_in);
    prom_counter1(b, "openfsd_v2_messages_sent_total", TE(web_log_metrics_v2_messages_sent_total), v.messages_out);
    prom_gauge1(b, "openfsd_v2_snapshot_threads", TE(web_log_metrics_v2_snapshot_threads), v.build_threads);
    prom_gauge1(b, "openfsd_v2_snapshot_threads_max", TE(web_log_metrics_v2_snapshot_threads_max), v.build_threads_max);
    prom_gauge1(b, "openfsd_v2_tick_seconds", TE(web_log_metrics_v2_tick_seconds), v.tick_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_snapshot_build_seconds", TE(web_log_metrics_v2_snapshot_build_seconds),
                v.build_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_interest_pass_seconds", TE(web_log_metrics_v2_interest_pass_seconds),
                v.pass_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_interest_step_seconds", TE(web_log_metrics_v2_interest_step_seconds),
                v.pass_step_ms / 1000.0);
    prom_gauge1(b, "openfsd_v2_tick_max_seconds", TE(web_log_metrics_v2_tick_max_seconds), v.tick_ms_max / 1000.0);
    prom_gauge1(b, "openfsd_v2_tick_period_seconds", TE(web_log_metrics_v2_tick_period_seconds), v.tick_period_s);
    prom_hist(b, "openfsd_v2_tick_duration_seconds", TE(web_log_metrics_v2_tick_duration_seconds), &v.tick_time);
    prom_counter1(b, "openfsd_v2_ticks_skipped_total", TE(web_log_metrics_v2_ticks_skipped_total), v.ticks_skipped);
    prom_gauge1(b, "openfsd_v2_visible_pairs", TE(web_log_metrics_v2_visible_pairs), (double)v.visible_pairs);
    prom_gauge1(b, "openfsd_v2_p2p_tickets", TE(web_log_metrics_v2_p2p_tickets), (double)v.p2p_tickets);
    prom_gauge1(b, "openfsd_v2_p2p_direct", TE(web_log_metrics_v2_p2p_direct), (double)v.p2p_direct);
    prom_counter1(b, "openfsd_v2_p2p_tickets_issued_total", TE(web_log_metrics_v2_p2p_tickets_issued_total),
                  v.p2p_issued);
    prom_counter1(b, "openfsd_v2_p2p_tickets_renewed_total", TE(web_log_metrics_v2_p2p_tickets_renewed_total),
                  v.p2p_renewed);
    prom_counter1(b, "openfsd_v2_p2p_tickets_revoked_total", TE(web_log_metrics_v2_p2p_tickets_revoked_total),
                  v.p2p_revoked);
    prom_counter1(b, "openfsd_v2_p2p_refused_total", TE(web_log_metrics_v2_p2p_refused_total), v.p2p_refused);
    prom_counter1(b, "openfsd_v2_p2p_rendezvous_total", TE(web_log_metrics_v2_p2p_rendezvous_total), v.p2p_rendezvous);
    prom_counter1(b, "openfsd_v2_p2p_samples_total", TE(web_log_metrics_v2_p2p_samples_total), v.p2p_samples);
    prom_counter1(b, "openfsd_v2_p2p_mismatches_total", TE(web_log_metrics_v2_p2p_mismatches_total), v.p2p_mismatches);
    prom_counter1(b, "openfsd_v2_p2p_device_keys_total", TE(web_log_metrics_v2_p2p_device_keys_total),
                  v.p2p_device_keys);
    render_voice(b, &v);
    prom_gauge1(b, "openfsd_v2_handshake_threads", TE(web_log_metrics_v2_handshake_threads), v.hs_threads);
    prom_gauge1(b, "openfsd_v2_handshake_threads_max", TE(web_log_metrics_v2_handshake_threads_max), v.hs_threads_max);
    prom_gauge1(b, "openfsd_v2_handshakes_pending", TE(web_log_metrics_v2_handshakes_pending), (double)v.hs_pending);
    prom_counter1(b, "openfsd_v2_handshakes_shed_total", TE(web_log_metrics_v2_handshakes_shed_total), v.hs_shed);
    prom_head(b, "openfsd_v2_handshakes_dropped_total", "counter", TE(web_log_metrics_v2_handshakes_dropped_total));
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "address_rate", v.hs_address_rate);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "limit", v.hs_refused);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "no_key", v.hs_no_key);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "bad_cookie", v.hs_bad_cookie);
    labeled(b, "openfsd_v2_handshakes_dropped_total", "reason", "reply_budget", v.hs_replies_dropped);
    prom_head(b, "openfsd_v2_connections_ended_total", "counter", TE(web_log_metrics_v2_connections_ended_total));
    labeled(b, "openfsd_v2_connections_ended_total", "reason", "half_open", v.half_open_ended);
    labeled(b, "openfsd_v2_connections_ended_total", "reason", "no_login", v.quiet_ended);
    prom_counter1(b, "openfsd_v2_packets_over_limit_total", TE(web_log_metrics_v2_packets_over_limit_total), v.rx_conn_limited);
    prom_gauge1(b, "openfsd_v2_max_sessions", TE(web_log_metrics_v2_max_sessions), (double)v.max_sessions);
    prom_counter1(b, "openfsd_v2_receive_overload_total", TE(web_log_metrics_v2_receive_overload_total), v.rx_busy);
    prom_counter1(b, "openfsd_v2_receive_kernel_drops_total", TE(web_log_metrics_v2_receive_kernel_drops_total),
                  v.rx_kernel_drops);
    prom_gauge1(b, "openfsd_v2_receive_sockets", TE(web_log_metrics_v2_receive_sockets), v.rx_sockets);
}

static void render_sweatbox(web *w, buf *b, int scrape)
{
    v2srv_sweatbox_stats s;
    if (w->dep.v2 == NULL)
        return;
    v2srv_get_sweatbox(w->dep.v2, scrape, &s);
    if (!s.have)
        return;
    prom_gauge1(b, "openfsd_sweatbox_on", TE(web_log_metrics_sweatbox_on), s.on);
    prom_gauge1(b, "openfsd_sweatbox_sessions", TE(web_log_metrics_sweatbox_sessions), (double)s.sessions);
    prom_gauge1(b, "openfsd_sweatbox_sessions_running", TE(web_log_metrics_sweatbox_sessions_running),
                (double)s.running);
    prom_gauge1(b, "openfsd_sweatbox_due", TE(web_log_metrics_sweatbox_due), (double)s.due);
    prom_gauge1(b, "openfsd_sweatbox_aircraft", TE(web_log_metrics_sweatbox_aircraft), (double)s.aircraft);
    prom_gauge1(b, "openfsd_sweatbox_clients", TE(web_log_metrics_sweatbox_clients), (double)s.clients);
    prom_gauge1(b, "openfsd_sweatbox_files", TE(web_log_metrics_sweatbox_files), (double)s.files);
    prom_gauge1(b, "openfsd_sweatbox_library_bytes", TE(web_log_metrics_sweatbox_library_bytes), (double)s.file_bytes);
    prom_head(b, "openfsd_sweatbox_commands_total", "counter", TE(web_log_metrics_sweatbox_commands_total));
    labeled(b, "openfsd_sweatbox_commands_total", "result", "ok", s.commands);
    labeled(b, "openfsd_sweatbox_commands_total", "result", "refused", s.refused);
    prom_head(b, "openfsd_sweatbox_uploads_total", "counter", TE(web_log_metrics_sweatbox_uploads_total));
    labeled(b, "openfsd_sweatbox_uploads_total", "result", "ok", s.uploads);
    labeled(b, "openfsd_sweatbox_uploads_total", "result", "refused", s.uploads_refused);
    prom_counter1(b, "openfsd_sweatbox_steps_total", TE(web_log_metrics_sweatbox_steps_total), s.steps);
    prom_head(b, "openfsd_sweatbox_dropped_seconds_total", "counter",
              TE(web_log_metrics_sweatbox_dropped_seconds_total));
    prom_f64(b, "openfsd_sweatbox_dropped_seconds_total", NULL, (double)s.late_ms / 1000.0);
    prom_head(b, "openfsd_sweatbox_busy_seconds_total", "counter", TE(web_log_metrics_sweatbox_busy_seconds_total));
    prom_f64(b, "openfsd_sweatbox_busy_seconds_total", NULL, s.busy_ms / 1000.0);
    prom_gauge1(b, "openfsd_sweatbox_step_seconds", TE(web_log_metrics_sweatbox_step_seconds), s.step_ms / 1000.0);
    prom_gauge1(b, "openfsd_sweatbox_step_max_seconds", TE(web_log_metrics_sweatbox_step_max_seconds),
                s.step_ms_max / 1000.0);
}

static void render_http(web *w, buf *b)
{
    http_stats hs;
    int code;
    if (w->http == NULL)
        return;
    http_get_stats(w->http, &hs);
    prom_gauge1(b, "openfsd_http_connections", TE(web_log_metrics_http_connections), (double)hs.connections);
    prom_counter1(b, "openfsd_http_connections_accepted_total", TE(web_log_metrics_http_connections_accepted_total),
                  hs.accepted);
    prom_counter1(b, "openfsd_http_connections_refused_total", TE(web_log_metrics_http_connections_refused_total),
                  hs.refused);
    prom_head(b, "openfsd_http_connections_dropped_total", "counter",
              TE(web_log_metrics_http_connections_dropped_total));
    labeled(b, "openfsd_http_connections_dropped_total", "reason", "room", hs.dropped[HTTP_DROP_ROOM]);
    labeled(b, "openfsd_http_connections_dropped_total", "reason", "slow", hs.dropped[HTTP_DROP_SLOW]);
    labeled(b, "openfsd_http_connections_dropped_total", "reason", "memory", hs.dropped[HTTP_DROP_MEMORY]);
    prom_head(b, "openfsd_http_buffer_bytes", "gauge", TE(web_log_metrics_http_buffer_bytes));
    labeled(b, "openfsd_http_buffer_bytes", "of", "requests", hs.body_bytes);
    labeled(b, "openfsd_http_buffer_bytes", "of", "answers", hs.out_bytes);
    prom_head(b, "openfsd_web_refused_total", "counter", TE(web_log_metrics_web_refused_total));
    labeled(b, "openfsd_web_refused_total", "reason", "rate", w->refused_rate);
    labeled(b, "openfsd_web_refused_total", "reason", "busy", w->refused_busy);
    prom_gauge1(b, "openfsd_web_work_waiting", TE(web_log_metrics_web_work_waiting), w->work.waiting);
    prom_head(b, "openfsd_http_requests_total", "counter", TE(web_log_metrics_http_requests_total));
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
    prom_head(b, "openfsd_backups_total", "counter", TE(web_log_metrics_backups_total));
    labeled(b, "openfsd_backups_total", "result", "ok", bs.ok);
    labeled(b, "openfsd_backups_total", "result", "error", bs.failed);
    prom_gauge1(b, "openfsd_backup_last_success_timestamp_seconds",
                TE(web_log_metrics_backup_last_success_timestamp_seconds),
                (double)bs.last_ok_unix);
    prom_gauge1(b, "openfsd_backup_last_duration_seconds", TE(web_log_metrics_backup_last_duration_seconds),
                bs.last_seconds);
    prom_gauge1(b, "openfsd_backup_last_size_bytes", TE(web_log_metrics_backup_last_size_bytes), (double)bs.last_bytes);
    prom_gauge1(b, "openfsd_backup_running", TE(web_log_metrics_backup_running), bs.running);
}

/* Where the event loop's time went. */
static void render_loop(web *w, buf *b)
{
    loop_times t;
    unsigned i;
    loop_get_times(w->dep.l, &t);
    prom_head(b, "openfsd_loop_seconds_total", "counter", TE(web_log_metrics_loop_seconds_total));
    for (i = 0; i < LOOP_T_N; i++)
        labeled_f64(b, "openfsd_loop_seconds_total", "part", loop_part_name(i), (double)t.us[i] / 1e6);
    prom_counter1(b, "openfsd_loop_passes_total", TE(web_log_metrics_loop_passes_total), t.passes);
}

static void refuse_metrics(web *w, http_req *r, int status)
{
    if (!web_charge(w, r, WEB_ASK_FEED, 1))
        return;
    if (status == 401)
        respond_text(r, 401, "WWW-Authenticate: Bearer\r\n" NOSNIFF, TL(request_lang(r, NULL), web_plain_metrics_token));
    else
        respond_text(r, 403, NOSNIFF, TL(request_lang(r, NULL), web_plain_metrics_loopback));
}

/* All of them. scrape: the ones "since the last scrape" begin again. */
static void render_all(web *w, buf *out, int scrape)
{
    buf b = *out;
    workers_stats ws;
    prom_head(&b, "openfsd_build_info", "gauge", TE(web_log_metrics_build_info));
    labeled(&b, "openfsd_build_info", "version", w->dep.version ? w->dep.version : "", 1);
    prom_gauge1(&b, "process_start_time_seconds", TE(web_log_metrics_process_start_time_seconds),
                (double)w->started_unix);
    render_health(w, &b);
    render_loop(w, &b);
    workers_get_stats(w->dep.w, &ws);
    prom_gauge1(&b, "openfsd_worker_threads", TE(web_log_metrics_worker_threads), ws.threads);
    prom_gauge1(&b, "openfsd_worker_threads_max", TE(web_log_metrics_worker_threads_max), ws.max);
    prom_gauge1(&b, "openfsd_worker_queue_depth", TE(web_log_metrics_worker_queue_depth), ws.queued);
    prom_gauge1(&b, "openfsd_worker_jobs_running", TE(web_log_metrics_worker_jobs_running), ws.running);
    prom_counter1(&b, "openfsd_worker_jobs_total", TE(web_log_metrics_worker_jobs_total), ws.completed);
    render_passwords(w, &b);
    render_fsd(w, &b);
    render_v2(w, &b, scrape);
    render_sweatbox(w, &b, scrape);
    render_http(w, &b);
    render_backup(w, &b);
    if (w->dep.metar_metrics)
        w->dep.metar_metrics(w->dep.metar_ctx, &b);
    if (w->dep.winds_metrics)
        w->dep.winds_metrics(w->dep.winds_ctx, &b);
    if (w->dep.airports)
        airports_metrics_cb(w->dep.airports, &b);
    if (w->dep.cluster_metrics)
        w->dep.cluster_metrics(w->dep.cluster_ctx, &b);
    if (w->dep.roles_metrics)
        w->dep.roles_metrics(w->dep.roles_ctx, &b);
    *out = b;
}

static void serve_metrics(web *w, http_req *r)
{
    buf b;
    int status = 0;
    if (!metrics_allowed(w, r, &status)) {
        refuse_metrics(w, r, status);
        return;
    }
    buf_init(&b, 1024u * 1024u);
    render_all(w, &b, 1);
    http_respond_buf(r, 200, METRICS_TYPE, OPS_HEADERS, &b);
    buf_free(&b);
}

/* ---- /metrics/live ---- */

/* The ticks after number `after` that are over and still kept, a line each:
 * "tick", its number, when it began, how long until the next one began, how
 * late it began, how long it took, sessions, records, the longest wait of a
 * voice frame, then the loop's time by part (all times in microseconds). */
static void put_ticks(const v2srv *v, uint64_t after, buf *b)
{
    uint64_t last = v2srv_tick_last(v), n;
    unsigned i;
    buf_puts(b, "tick_parts");
    for (i = 0; i < LOOP_T_N; i++) {
        buf_putc(b, ' ');
        buf_puts(b, loop_part_name(i));
    }
    buf_putc(b, '\n');
    if (after > last)
        after = 0; /* the server was restarted since */
    n = last >= V2SRV_TICKS && after < last - (V2SRV_TICKS - 1u) ? last - (V2SRV_TICKS - 1u) : after + 1u;
    for (; n <= last; n++) {
        const v2srv_tick *t = v2srv_tick_get(v, n);
        uint64_t f[8];
        if (t == NULL)
            continue;
        f[0] = t->n;
        f[1] = (uint64_t)t->at_us;
        f[2] = t->period_us;
        f[3] = t->late_us;
        f[4] = t->tick_us;
        f[5] = t->sessions;
        f[6] = t->records;
        f[7] = t->voice_wait_us;
        buf_puts(b, "tick");
        for (i = 0; i < sizeof f / sizeof f[0]; i++) {
            buf_putc(b, ' ');
            buf_put_u64(b, f[i]);
        }
        for (i = 0; i < LOOP_T_N; i++) {
            buf_putc(b, ' ');
            buf_put_u64(b, t->part_us[i]);
        }
        buf_putc(b, '\n');
    }
}

/* Every sample of /metrics without its comments, then the ticks after
 * ?after=N. Whoever watches takes nothing from the scraper: nothing "since
 * the last scrape" begins again. */
static void serve_live(web *w, http_req *r)
{
    buf all, b;
    char after[24];
    uint64_t n = 0;
    int status = 0;
    size_t i, e;
    if (!metrics_allowed(w, r, &status)) {
        refuse_metrics(w, r, status);
        return;
    }
    if (http_form_get(http_query(r), "after", after, sizeof after) == 0 && after[0] != '\0' &&
        slice_to_u64(slice_cstr(after), 10, &n) != 0) {
        respond_text(r, 400, NOSNIFF, TL(request_lang(r, NULL), web_plain_metrics_after));
        return;
    }
    buf_init(&all, 1024u * 1024u);
    buf_init(&b, 1024u * 1024u);
    render_all(w, &all, 0);
    for (i = 0; i < all.len; i = e) {
        const char *nl = memchr(all.p + i, '\n', all.len - i);
        e = nl != NULL ? (size_t)(nl - (const char *)all.p) + 1u : all.len;
        if (all.p[i] != '#')
            buf_put(&b, all.p + i, e - i);
    }
    if (all.err)
        b.err = all.err;
    buf_puts(&b, "now_us ");
    buf_put_u64(&b, (uint64_t)loop_now_us());
    buf_putc(&b, '\n');
    if (w->dep.v2 != NULL)
        put_ticks(w->dep.v2, n, &b);
    http_respond_buf(r, 200, "text/plain; charset=utf-8", OPS_HEADERS, &b);
    buf_free(&all);
    buf_free(&b);
}

int ops_route(web *w, http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    if (!slice_eq_cstr(m, "GET") && !slice_eq_cstr(m, "HEAD"))
        return 0;
    if (slice_eq_cstr(p, "/healthz") || slice_eq_cstr(p, "/readyz")) {
        if (!web_charge(w, r, WEB_ASK_PROBE, 1))
            return 1;
        if (slice_eq_cstr(p, "/healthz"))
            serve_healthz(w, r);
        else
            serve_readyz(w, r);
    } else if (slice_eq_cstr(p, "/metrics"))
        serve_metrics(w, r);
    else if (slice_eq_cstr(p, "/metrics/live"))
        serve_live(w, r);
    else
        return 0;
    return 1;
}
