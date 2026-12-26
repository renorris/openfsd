/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Packet handlers. Routing and permissions follow main's fsd/handler.go
 * unless a comment says otherwise. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/internal.h"
#include "proto/build.h"
#include "text/server.h"

#define SEND_FAST_NM 5.0
/* METAR requests waiting for their answer, per client and in total. Over either,
 * the request is answered at once with $ER 9 (no weather profile). */
#define METAR_MAX_PER_CLIENT 8
#define METAR_MAX_TOTAL 32u
#define RECIPIENT_ATC_CHAT "@49999"

/* The received line plus CRLF, in the server scratch buffer. */
static const buf *fwd(fsd_server *srv, const fsd_packet *p)
{
    buf_reset(&srv->scratch);
    buf_put_slice(&srv->scratch, p->line);
    buf_puts(&srv->scratch, "\r\n");
    return &srv->scratch;
}

static int parse_latlon(const fsd_packet *p, size_t ilat, size_t ilon, double *lat, double *lon)
{
    return slice_to_double(fsd_field(p, ilat), lat) == 0 && slice_to_double(fsd_field(p, ilon), lon) == 0 &&
           *lat >= -90.0 && *lat <= 90.0 && *lon >= -180.0 && *lon <= 180.0;
}

/* ---- text messages --------------------------------------------------------- */

void handle_text(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice to = fsd_field(p, 1);
    const buf *b;
    if (slice_eq_cstr(to, RECIPIENT_ATC_CHAT)) {
        if (s->is_atc) {
            b = fwd(srv, p);
            route_ranged(srv, s, TO_ATC, b->p, b->len);
        }
        return;
    }
    if (!s->is_peer && srv->hooks.client_text != NULL && to.n > 0 &&
        (to.p[0] == '@' || registry_find(srv->reg, to) == NULL) &&
        srv->hooks.client_text(srv->hooks.ud, s->id, to, fsd_rest(p, 2)))
        return;
    if (to.n > 0 && to.p[0] == '@') { /* radio frequency */
        b = fwd(srv, p);
        route_ranged(srv, s, TO_ALL, b->p, b->len);
        return;
    }
    if (slice_eq_cstr(to, "*S")) { /* wallop */
        b = fwd(srv, p);
        route_all(srv, s, TO_SUPERVISORS, b->p, b->len);
        return;
    }
    if (slice_eq_cstr(to, "*")) { /* broadcast: supervisors only */
        if (s->rating >= FSD_RATING_SUPERVISOR) {
            b = fwd(srv, p);
            route_all(srv, s, TO_ALL, b->p, b->len);
        }
        return;
    }
    if (slice_eq_cstr(to, "FP") || slice_eq_cstr(to, "SERVER"))
        return;
    b = fwd(srv, p);
    route_direct(srv, s, to, b->p, b->len);
}

/* ---- positions ------------------------------------------------------------- */

typedef struct {
    fsd_server *srv;
    const buf *b;
    int look;    /* still looking for a protocol-101 pilot within SEND_FAST_NM */
    double band; /* degrees of latitude that span SEND_FAST_NM */
} pos_ctx;

static void pos_visit(session *from, session *to, void *vctx)
{
    pos_ctx *c = vctx;
    if (to->state != SESS_ONLINE)
        return;
    sess_queue(c->srv, to, c->b->p, c->b->len);
    /* One pilot that close settles it, and none is that close unless it is
     * that close in latitude alone, so few recipients need the distance. */
    if (c->look && !to->is_atc && to->proto_rev >= FSD_PROTO_REV_VATSIM2022 &&
        fabs(to->lat - from->lat) < c->band &&
        geo_distance_m(from->lat, from->lon, to->lat, to->lon) < SEND_FAST_NM * METERS_PER_NM)
        c->look = 0;
}

void handle_pilot_position(fsd_server *srv, session *s, const fsd_packet *p)
{
    double lat, lon;
    uint64_t pbh_raw;
    int v, track;
    pos_ctx c;
    if (s->is_atc)
        return;
    if (!parse_latlon(p, 4, 5, &lat, &lon)) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_position));
        return;
    }
    if (registry_update_position(srv->reg, s, lat, lon, srv->cfg.pilot_range_nm * METERS_PER_NM) != 0) {
        sess_close_told(s, TR(server_fsd_closed_no_memory));
        return;
    }
    s->has_position = 1;

    track = s->proto_rev >= FSD_PROTO_REV_VATSIM2022;
    c.srv = srv;
    c.b = fwd(srv, p);
    c.look = track;
    /* A nautical mile is a minute of latitude; the margin covers rounding. */
    c.band = SEND_FAST_NM / 60.0 * 1.01;
    if (!s->is_peer)
        fsd_peer_position_hook(srv, s, p->line);
    /* A peer's position goes to plaintext clients only, and nowhere if
     * there are none. */
    if (!s->is_peer || srv->n_real_online > 0)
        registry_each_in_range(srv->reg, s, s->is_peer ? REG_REAL : 0u, pos_visit, &c);

    {
        slice sq = fsd_field(p, 2);
        size_t n = sq.n < sizeof s->transponder - 1u ? sq.n : sizeof s->transponder - 1u;
        memcpy(s->transponder, sq.p, n);
        s->transponder[n] = '\0';
    }
    if (slice_to_int(fsd_field(p, 6), -100000, 1000000, &v) == 0)
        s->altitude = v;
    if (slice_to_int(fsd_field(p, 7), 0, 100000, &v) == 0)
        s->groundspeed = v;
    if (slice_to_u64(fsd_field(p, 8), 10, &pbh_raw) == 0 && pbh_raw <= 0xffffffffu) {
        fsd_pbh pbh;
        fsd_pbh_unpack((uint32_t)pbh_raw, &pbh);
        s->heading = (int)(pbh.heading + 0.5) % 360;
    }
    registry_set_point(srv->reg, s, lat, lon, (double)s->altitude);
    s->last_update_unix = (long long)time(NULL);
    fsd_emit(srv, FSD_EVENT_UPDATE, s);

    /* Send-fast: ask rev-101 pilots for high-rate updates while another
     * rev-101 pilot is within 5 nm (main's rule). */
    if (track) {
        int want = !c.look;
        if (want != s->send_fast) {
            s->send_fast = want;
            buf_reset(&srv->scratch);
            fsd_build_send_fast(&srv->scratch, slice_make(s->callsign, s->callsign_len), want);
            sess_send_buf(s, &srv->scratch);
        }
    }
}

/* The fields of a `^` the tier rule compares: PBH (5) and the velocities
 * (6-8: east, up, north). 0, or -1 if any does not parse. */
static int fast_sample(const fsd_packet *p, tier_sample *smp)
{
    uint64_t raw;
    fsd_pbh pbh;
    if (slice_to_u64(fsd_field(p, 5), 10, &raw) != 0 || raw > 0xffffffffu ||
        slice_to_double(fsd_field(p, 6), &smp->vx) != 0 || slice_to_double(fsd_field(p, 7), &smp->vy) != 0 ||
        slice_to_double(fsd_field(p, 8), &smp->vz) != 0)
        return -1;
    fsd_pbh_unpack((uint32_t)raw, &pbh);
    smp->heading = pbh.heading;
    smp->pitch = pbh.pitch;
    smp->bank = pbh.bank;
    smp->on_ground = pbh.on_ground;
    return 0;
}

/* ^, #SL and #ST, to protocol-101 clients in range. `^` (5 Hz) is thinned
 * by distance when tiers are on (see tiers.c); a line that does not parse
 * goes to everyone, as it always has. */
void handle_fast_position(fsd_server *srv, session *s, const fsd_packet *p)
{
    const buf *b;
    double lat, lon, alt;
    int have_point;
    tier_sample smp;
    if (s->is_atc) /* like @: controllers do not fly */
        return;
    have_point = parse_latlon(p, 1, 2, &lat, &lon) && slice_to_double(fsd_field(p, 3), &alt) == 0;
    if (have_point)
        registry_set_point(srv->reg, s, lat, lon, alt);
    if (!s->is_peer)
        fsd_peer_position_hook(srv, s, p->line);
    else if (srv->n_real_online == 0)
        return;
    b = fwd(srv, p);
    if (p->type == FSD_FAST_POSITION && srv->cfg.n_tiers > 0 && have_point && fast_sample(p, &smp) == 0) {
        tier_query tq;
        tq.tiers = srv->cfg.tiers;
        tq.n = srv->cfg.n_tiers;
        tq.mask = tier_mask(srv->cfg.tiers, srv->cfg.n_tiers, &s->tiers, srv->now_ms, s->tier_phase, &smp);
        tq.lat = lat;
        tq.lon = lon;
        tq.alt_ft = alt;
        tq.dropped = 0;
        route_ranged_tiers(srv, s, TO_VELOCITY, &tq, b->p, b->len);
        srv->st.thinned += tq.dropped;
        return;
    }
    route_ranged(srv, s, TO_VELOCITY, b->p, b->len);
}

static int all_digits(slice f)
{
    size_t i;
    for (i = 0; i < f.n; i++)
        if (f.p[i] < '0' || f.p[i] > '9')
            return 0;
    return 1;
}

static void store_frequency(session *s, slice f)
{
    /* "28550" means 128.550 MHz. */
    if (f.n == 5 && all_digits(f)) {
        s->frequency[0] = '1';
        memcpy(s->frequency + 1, f.p, 2);
        s->frequency[3] = '.';
        memcpy(s->frequency + 4, f.p + 2, 3);
        s->frequency[7] = '\0';
    } else {
        /* Anything else is shown as-is, so keep only digits and dots. */
        size_t i, n = f.n < sizeof s->frequency - 1u ? f.n : sizeof s->frequency - 1u;
        for (i = 0; i < n; i++)
            if (!((f.p[i] >= '0' && f.p[i] <= '9') || f.p[i] == '.'))
                n = 0;
        memcpy(s->frequency, f.p, n);
        s->frequency[n] = '\0';
    }
}

void handle_atc_position(fsd_server *srv, session *s, const fsd_packet *p)
{
    int facility;
    double lat, lon, range_nm;
    const buf *b;
    if (!s->is_atc)
        return;
    if (slice_to_int(fsd_field(p, 2), -100, 100, &facility) != 0) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_facility));
        return;
    }
    if (!fsd_facility_allowed(s->rating, facility)) {
        sess_fail(s, FSD_ERR_INVALID_POSITION_FOR_RATING, TR(server_fsd_error_position_not_allowed));
        return;
    }
    if (!parse_latlon(p, 5, 6, &lat, &lon)) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_position));
        return;
    }
    if (slice_to_double(fsd_field(p, 3), &range_nm) != 0 || range_nm < 0 || range_nm > 5000) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_range));
        return;
    }
    /* Clamped, not refused: a huge range puts most of the network in
     * range, and every packet this controller sends then goes to all of it. */
    if (srv->cfg.max_vis_range_nm > 0 && range_nm > srv->cfg.max_vis_range_nm)
        range_nm = srv->cfg.max_vis_range_nm;
    s->facility = facility;
    s->has_position = 1;
    store_frequency(s, fsd_field(p, 1));
    if (registry_update_position(srv->reg, s, lat, lon, range_nm * METERS_PER_NM) != 0) {
        sess_close_told(s, TR(server_fsd_closed_no_memory));
        return;
    }
    if (!s->is_peer)
        fsd_peer_position_hook(srv, s, p->line);
    if (!s->is_peer || srv->n_real_online > 0) {
        b = fwd(srv, p);
        route_ranged(srv, s, TO_ALL, b->p, b->len);
    }
    s->last_update_unix = (long long)time(NULL);
    fsd_emit(srv, FSD_EVENT_UPDATE, s);
}

/* ---- misc ------------------------------------------------------------------- */

void handle_kill(fsd_server *srv, session *s, const fsd_packet *p)
{
    session *victim;
    const buf *b;
    if (s->rating < FSD_RATING_SUPERVISOR)
        return;
    victim = registry_find(srv->reg, fsd_field(p, 1));
    if (victim == NULL) {
        sess_error(s, FSD_ERR_NO_SUCH_CALLSIGN, "", TL(s->lang, server_fsd_error_no_such_callsign));
        return;
    }
    /* Deliver the $!! (clients show its reason) before disconnecting. */
    b = fwd(srv, p);
    sess_send(victim, b->p, b->len);
    log_info(TE(server_fsd_log_killed), s->callsign, victim->callsign);
    if (victim->is_peer && fsd_rest(p, 2).n > 0)
        peer_set_why(victim, fsd_rest(p, 2), 1);
    sess_close_after_flush(victim, TR(server_fsd_closed_killed));
}

void handle_auth_challenge(fsd_server *srv, session *s, const fsd_packet *p)
{
    char resp[32];
    if (!s->has_client_auth) {
        sess_error(s, FSD_ERR_UNAUTHORIZED_SOFTWARE, "", TL(s->lang, server_fsd_error_no_challenge));
        return;
    }
    vatsim_auth_respond(&s->client_auth, fsd_field(p, 2), resp);
    buf_reset(&srv->scratch);
    fsd_build_auth_response(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_make(resp, 32));
    sess_send_buf(s, &srv->scratch);
}

void handle_ping(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice to = fsd_field(p, 1);
    if (slice_eq_cstr(to, "SERVER")) {
        if (p->type == FSD_PING) {
            buf_reset(&srv->scratch);
            fsd_build_pong(&srv->scratch, slice_make(s->callsign, s->callsign_len), fsd_rest(p, 2));
            sess_send_buf(s, &srv->scratch);
        }
        return;
    }
    {
        const buf *b = fwd(srv, p);
        route_direct(srv, s, to, b->p, b->len);
    }
}

typedef struct {
    session *s; /* kept alive by pending_jobs */
    char icao[8];
} metar_req;

static void metar_error(session *s, const char *icao)
{
    char msg[256];
    text_snprintf(msg, sizeof msg, TL(s->lang, server_fsd_error_metar_failed), icao);
    sess_error(s, FSD_ERR_NO_WEATHER_PROFILE, icao, msg);
}

static void metar_done(void *ud, const char *text)
{
    metar_req *m = ud;
    session *s = m->s;
    fsd_server *srv = s->srv;
    s->pending_jobs--;
    s->metar_jobs--;
    srv->metar_inflight--;
    if (!s->dead && s->state == SESS_ONLINE) {
        if (text != NULL) {
            buf_reset(&srv->scratch);
            fsd_build_metar(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_cstr(text));
            sess_send_buf(s, &srv->scratch);
        } else {
            metar_error(s, m->icao);
        }
    }
    free(m);
}

void handle_metar(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice icao = fsd_field(p, 3);
    metar_req *m;
    char up[8];
    size_t i;
    if (!slice_eq_cstr(fsd_field(p, 1), "SERVER") || !slice_eq_cstr(fsd_field(p, 2), "METAR"))
        return;
    if (icao.n < 3 || icao.n > 4) {
        sess_error(s, FSD_ERR_NO_WEATHER_PROFILE, "", TL(s->lang, server_fsd_error_bad_station));
        return;
    }
    for (i = 0; i < icao.n; i++) {
        char c = icao.p[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) {
            sess_error(s, FSD_ERR_NO_WEATHER_PROFILE, "", TL(s->lang, server_fsd_error_bad_station));
            return;
        }
    }
    for (i = 0; i < icao.n; i++) {
        char c = icao.p[i];
        up[i] = (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    }
    up[icao.n] = '\0';
    /* No source, or too many requests waiting for it: answer now. */
    if (srv->cfg.metar == NULL || s->metar_jobs >= METAR_MAX_PER_CLIENT || srv->metar_inflight >= METAR_MAX_TOTAL) {
        metar_error(s, up);
        return;
    }
    m = calloc(1, sizeof *m);
    if (m == NULL)
        return;
    m->s = s;
    memcpy(m->icao, up, icao.n + 1u);
    s->pending_jobs++;
    s->metar_jobs++;
    srv->metar_inflight++;
    srv->cfg.metar(srv->cfg.metar_ctx, m->icao, metar_done, m);
}

/* ---- dispatch ---------------------------------------------------------------- */

void handle_packet(fsd_server *srv, session *s, const fsd_packet *p)
{
    switch (p->type) {
    case FSD_TEXT_MESSAGE: handle_text(srv, s, p); break;
    case FSD_PILOT_POSITION: handle_pilot_position(srv, s, p); break;
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION:
    case FSD_STOPPED_POSITION: handle_fast_position(srv, s, p); break;
    case FSD_ATC_POSITION: handle_atc_position(srv, s, p); break;
    case FSD_SECONDARY_VIS: handle_secondary_vis(srv, s, p); break;
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT: sess_close(s, TE(server_fsd_log_closed_logoff)); break;
    case FSD_SQUAWKBOX: {
        const buf *b = fwd(srv, p);
        route_direct(srv, s, fsd_field(p, 1), b->p, b->len);
        break;
    }
    case FSD_PRO_CONTROLLER: handle_pro_controller(srv, s, p); break;
    case FSD_CLIENT_QUERY:
    case FSD_CLIENT_RESPONSE: handle_client_query(srv, s, p); break;
    case FSD_KILL: handle_kill(srv, s, p); break;
    case FSD_AUTH_CHALLENGE: handle_auth_challenge(srv, s, p); break;
    case FSD_HANDOFF_REQUEST:
    case FSD_HANDOFF_ACCEPT: handle_handoff(srv, s, p); break;
    case FSD_METAR_REQUEST: handle_metar(srv, s, p); break;
    case FSD_FLIGHT_PLAN: handle_flight_plan(srv, s, p); break;
    case FSD_FP_AMENDMENT: handle_fp_amendment(srv, s, p); break;
    case FSD_PING:
    case FSD_PONG: handle_ping(srv, s, p); break;
    case FSD_ADD_ATC:
    case FSD_ADD_PILOT:
    case FSD_CLIENT_IDENT: sess_error(s, FSD_ERR_ALREADY_REGISTERED, "",
                                      TL(s->lang, server_fsd_error_already_registered)); break;
    default: break; /* server-to-client types and unhandled weather PDUs: drop */
    }
}
