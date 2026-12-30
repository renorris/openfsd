/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/control.h"
#include "fsd/internal.h"
#include "proto/build.h"
#include "text/server.h"

void fsd_view(const session *s, fsd_online *o)
{
    memset(o, 0, sizeof *o);
    o->id = s->id;
    o->v2 = s->is_peer;
    o->callsign = s->is_peer ? s->label : s->callsign;
    o->alias = s->callsign;
    o->cid = s->cid;
    o->lang = s->lang;
    o->real_name = s->real_name;
    o->rating = s->rating;
    o->max_rating = s->max_rating;
    o->is_atc = s->is_atc;
    o->proto_rev = s->proto_rev;
    o->client_name = s->client_name;
    o->ip = s->ip;
    o->lat = s->lat;
    o->lon = s->lon;
    o->logon_unix = s->logon_unix;
    o->last_update_unix = s->last_update_unix;
    o->altitude = s->altitude;
    o->groundspeed = s->groundspeed;
    o->heading = s->heading;
    o->transponder = s->transponder;
    o->flight_plan = s->flight_plan;
    o->facility = s->facility;
    o->vis_range_nm = (int)(s->range_m / METERS_PER_NM + 0.5);
    o->frequency = s->frequency;
}

void fsd_emit(fsd_server *srv, fsd_event ev, const session *s)
{
    fsd_online o;
    size_t i;
    srv->generation++;
    if (srv->n_subs == 0)
        return;
    fsd_view(s, &o);
    for (i = 0; i < srv->n_subs; i++)
        srv->subs[i].fn(srv->subs[i].ctx, ev, &o);
}

void fsd_each_online(fsd_server *srv, fsd_online_fn fn, void *ctx)
{
    session *s;
    for (s = srv->all; s; s = s->all_next) {
        fsd_online o;
        if (s->state != SESS_ONLINE)
            continue;
        fsd_view(s, &o);
        fn(ctx, &o);
    }
}

int fsd_find(fsd_server *srv, slice callsign, fsd_online *out)
{
    session *s = registry_find(srv->reg, callsign);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    fsd_view(s, out);
    return 0;
}

int fsd_find_id(fsd_server *srv, unsigned long long id, fsd_online *out)
{
    session *s = peer_ids_find(srv, (uint64_t)id);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    fsd_view(s, out);
    return 0;
}

size_t fsd_count(fsd_server *srv) { return registry_count(srv->reg); }
unsigned long fsd_generation(fsd_server *srv) { return srv->generation; }

static void kill_session(fsd_server *srv, session *s, const char *reason)
{
    if (s->is_peer && reason && *reason)
        peer_set_why(s, slice_cstr(reason), 0);
    buf_reset(&srv->scratch);
    buf_puts(&srv->scratch, "$!!SERVER:");
    fsd_put_field(&srv->scratch, slice_make(s->callsign, s->callsign_len));
    buf_putc(&srv->scratch, ':');
    fsd_put_text(&srv->scratch, slice_cstr(reason ? reason : ""));
    buf_puts(&srv->scratch, "\r\n");
    sess_send_buf(s, &srv->scratch);
    sess_close_after_flush(s, TR(server_fsd_closed_kicked));
}

int fsd_kick(fsd_server *srv, slice callsign, const char *reason)
{
    session *s = registry_find(srv->reg, callsign);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    log_info(TE(server_fsd_log_kicking), s->callsign, reason ? reason : "");
    srv->st.kicks++;
    kill_session(srv, s, reason);
    return 0;
}

int fsd_kick_id(fsd_server *srv, unsigned long long id, const char *reason)
{
    session *s = peer_ids_find(srv, (uint64_t)id);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    log_info(TE(server_fsd_log_kicking_id), s->callsign, id, reason ? reason : "");
    srv->st.kicks++;
    kill_session(srv, s, reason);
    return 0;
}

int fsd_disconnect_cid(fsd_server *srv, int cid, text_ref reason)
{
    session *s, *next;
    int n = 0;
    for (s = srv->all; s; s = next) {
        next = s->all_next;
        if (s->cid == cid && (s->state == SESS_ONLINE || s->state == SESS_AUTH)) {
            if (s->state == SESS_ONLINE)
                kill_session(srv, s, text_get(s->lang, reason));
            else
                sess_close(s, text_get(TEXT_ENGLISH, reason)); /* for the log */
            srv->st.kicks++;
            n++;
        }
    }
    return n;
}

int fsd_disconnect_older(fsd_server *srv, int cid, unsigned epoch, text_ref reason)
{
    session *s, *next;
    int n = 0;
    for (s = srv->all; s; s = next) {
        next = s->all_next;
        if (s->cid != cid || s->is_peer || (s->state == SESS_ONLINE && s->epoch - epoch < FSD_EPOCHS_LATER))
            continue;
        if (s->state == SESS_ONLINE)
            kill_session(srv, s, text_get(s->lang, reason));
        else if (s->state == SESS_AUTH)
            sess_close(s, text_get(TEXT_ENGLISH, reason)); /* nobody knows yet which one it read */
        else
            continue;
        srv->st.kicks++;
        n++;
    }
    return n;
}

static void send_text(fsd_server *srv, session *s, const char *text)
{
    if (s->is_peer && srv->hooks.text && srv->hooks.text(srv->hooks.ud, s->peer_user, text) == 0)
        return; /* FSD's lines would lose what is not Latin-1 */
    buf_reset(&srv->scratch);
    fsd_build_text(&srv->scratch, slice_cstr("server"), slice_make(s->callsign, s->callsign_len),
                   slice_cstr(text));
    sess_send_buf(s, &srv->scratch);
}

void fsd_broadcast(fsd_server *srv, const char *text)
{
    session *s;
    for (s = srv->all; s; s = s->all_next)
        if (s->state == SESS_ONLINE)
            send_text(srv, s, text);
}

int fsd_message(fsd_server *srv, slice callsign, const char *text)
{
    session *s = registry_find(srv->reg, callsign);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    send_text(srv, s, text);
    return 0;
}

int fsd_message_id(fsd_server *srv, unsigned long long id, const char *text)
{
    session *s = peer_ids_find(srv, (uint64_t)id);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    send_text(srv, s, text);
    return 0;
}

int fsd_subscribe(fsd_server *srv, fsd_event_fn fn, void *ctx)
{
    if (srv->n_subs >= sizeof srv->subs / sizeof srv->subs[0])
        return -1;
    srv->subs[srv->n_subs].fn = fn;
    srv->subs[srv->n_subs].ctx = ctx;
    srv->n_subs++;
    return 0;
}

void fsd_unsubscribe(fsd_server *srv, fsd_event_fn fn, void *ctx)
{
    size_t i;
    for (i = 0; i < srv->n_subs; i++) {
        if (srv->subs[i].fn == fn && srv->subs[i].ctx == ctx) {
            srv->subs[i] = srv->subs[--srv->n_subs];
            return;
        }
    }
}

void fsd_get_stats(fsd_server *srv, fsd_stats *out)
{
    session *s;
    *out = srv->st;
    out->connections = srv->n_clients;
    out->max_clients = srv->cfg.max_clients;
    out->pilots = out->controllers = 0;
    for (s = srv->all; s; s = s->all_next) {
        if (s->state != SESS_ONLINE || s->is_peer)
            continue;
        if (s->is_atc)
            out->controllers++;
        else
            out->pilots++;
    }
    out->write_threads = sendpool_helpers(srv->sp);
    out->write_threads_max = sendpool_max(srv->sp);
    sendpool_stats(srv->sp, &out->write_shared_batches, &out->write_helper_items);
    out->shedding = srv->shed;
    out->draining = srv->draining;
}

void fsd_set_login_shed(fsd_server *srv, int on) { srv->shed = on != 0; }

size_t fsd_connections(fsd_server *srv) { return srv->n_clients; }

void fsd_drain(fsd_server *srv, text_ref text)
{
    session *s, *next;
    size_t i;
    if (srv->draining)
        return;
    srv->draining = 1;
    for (i = 0; i < srv->n_listeners; i++) {
        loop_remove(srv->l, srv->listeners[i]);
        sock_close(srv->listeners[i]);
    }
    srv->n_listeners = 0;
    for (s = srv->all; s; s = next) {
        const char *t = text ? text_get(s->lang, text) : "";
        next = s->all_next;
        if (s->is_peer)
            continue; /* the v2 server drains its own sessions */
        if (s->state == SESS_ONLINE) {
            if (*t)
                send_text(srv, s, t);
            sess_close_after_flush(s, TR(server_fsd_closed_shutting_down));
        } else if (s->state != SESS_CLOSING) {
            sess_fail(s, FSD_ERR_SERVER_FULL, *t ? text : TR(server_fsd_login_shutting_down));
        }
    }
    log_info(TE(server_fsd_log_draining), (unsigned long)srv->n_clients);
}
