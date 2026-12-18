/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Client queries ($CQ/$CR), controller shared state (#PC), flight plans,
 * handoffs and secondary visibility centres.
 *
 * Permissions follow main's fsd/handler.go. Differences come from studying
 * what vPilot, xPilot, VRC and vatSys send and expect.
 */
#include <stdlib.h>
#include <string.h>

#include "fsd/internal.h"
#include "proto/build.h"

#define RECIPIENT_RANGED_ATC "@94835"

/* Capabilities the server advertises to $CQ SERVER:CAPS. vatSys copies
 * SECPOS/ATCINFO/ICAOEQ from this reply; SECPOS enables "'" packets. */
#define SERVER_CAPS "ATCINFO=1:SECPOS=1:MODELDESC=1:ICAOEQ=1"

static const buf *fwd(fsd_server *srv, const fsd_packet *p)
{
    buf_reset(&srv->scratch);
    buf_put_slice(&srv->scratch, p->line);
    buf_puts(&srv->scratch, "\r\n");
    return &srv->scratch;
}

static int active_controller(const session *s) { return s->is_atc && s->facility > FSD_FACILITY_OBS; }

static int in_list(slice v, const char *const *list)
{
    for (; *list; list++)
        if (slice_eq_cstr(v, *list))
            return 1;
    return 0;
}

static slice self_cs(const session *s) { return slice_make(s->callsign, s->callsign_len); }

/* Routing for queries: @94835 = ATC in range, @94836 (and xPilot's unused
 * @94386) = everyone in range, * = everyone, otherwise one callsign.
 * Only controllers may use * (VRC's NEWINFO): no pilot client sends it, and
 * it fans one line out to every client on the server. */
static void forward_query(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice to = fsd_field(p, 1);
    const buf *b;
    if (to.n == 0) {
        sess_error(s, FSD_ERR_NO_SUCH_CALLSIGN, "", "Invalid recipient");
        return;
    }
    if (slice_eq_cstr(to, "*") && !s->is_atc) {
        sess_error(s, FSD_ERR_INVALID_CONTROL, "", "Invalid control");
        return;
    }
    b = fwd(srv, p);
    if (slice_eq_cstr(to, RECIPIENT_RANGED_ATC))
        route_ranged(srv, s, TO_ATC, b->p, b->len);
    else if (slice_eq_cstr(to, "@94836") || slice_eq_cstr(to, "@94386"))
        route_ranged(srv, s, TO_ALL, b->p, b->len);
    else if (slice_eq_cstr(to, "*"))
        route_all(srv, s, TO_ALL, b->p, b->len);
    else
        route_direct(srv, s, to, b->p, b->len);
}

/* A controller counts as valid ATC when rated S1+ and not positioned as an
 * observer. vatSys and VRC ask about themselves right after #AA, before the
 * first %, so "not yet positioned" must answer Y (main answered N). */
static int valid_atc(const session *t)
{
    if (!t->is_atc || t->rating < FSD_RATING_S1)
        return 0;
    return !t->has_position || t->facility > FSD_FACILITY_OBS;
}

static void server_query(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice type = fsd_field(p, 2), target = fsd_field(p, 3);
    session *t;
    buf *b = &srv->scratch;

    if (p->type != FSD_CLIENT_QUERY)
        return;
    if (slice_eq_cstr(type, "ATC")) {
        if (target.n == 0) {
            sess_error(s, FSD_ERR_SYNTAX, "", "Invalid ATC request");
            return;
        }
        t = registry_find(srv->reg, target);
        buf_reset(b);
        fsd_build_cr_atc(b, self_cs(s), t != NULL && valid_atc(t), target);
        sess_send_buf(s, b);
    } else if (slice_eq_cstr(type, "IP")) {
        buf_reset(b);
        fsd_build_cr_ip(b, self_cs(s), slice_cstr(s->ip));
        sess_send_buf(s, b);
    } else if (slice_eq_cstr(type, "CAPS")) {
        buf_reset(b);
        fsd_build_cr(b, self_cs(s), "CAPS", slice_cstr(SERVER_CAPS));
        sess_send_buf(s, b);
    } else if (slice_eq_cstr(type, "FP")) {
        char acid[CALLSIGN_MAX + 1];
        size_t n;
        if (!s->is_atc)
            return;
        if (target.n == 0) {
            sess_error(s, FSD_ERR_SYNTAX, "", "Invalid flightplan request syntax");
            return;
        }
        n = target.n <= CALLSIGN_MAX ? target.n : CALLSIGN_MAX;
        memcpy(acid, target.p, n);
        acid[n] = '\0';
        t = registry_find(srv->reg, target);
        if (t == NULL) {
            if (srv->hooks.plan_lookup != NULL) {
                buf fields;
                char code[5];
                buf_init(&fields, FSD_MAX_LINE);
                if (srv->hooks.plan_lookup(srv->hooks.ud, target, &fields, code) == 0) {
                    buf_reset(b);
                    fsd_build_flight_plan(b, target, slice_cstr("*A"), slice_cstr(fields.p));
                    sess_send_buf(s, b);
                    buf_reset(b);
                    fsd_build_beacon_code(b, slice_cstr("server"), self_cs(s), target, slice_cstr(code));
                    sess_send_buf(s, b);
                    buf_free(&fields);
                    return;
                }
                buf_free(&fields);
            }
            sess_error(s, FSD_ERR_NO_SUCH_CALLSIGN, acid, "No such callsign");
            return;
        }
        if (t->flight_plan == NULL) {
            /* vatSys and VRC expect $ER 008 with the callsign as param. */
            sess_error(s, FSD_ERR_NO_FLIGHT_PLAN, acid, "No flightplan");
            return;
        }
        buf_reset(b);
        fsd_build_flight_plan(b, target, slice_cstr("*A"), slice_cstr(t->flight_plan));
        sess_send_buf(s, b);
        buf_reset(b);
        fsd_build_beacon_code(b, slice_cstr("server"), self_cs(s), target,
                              slice_cstr(t->beacon_code[0] ? t->beacon_code : "0"));
        sess_send_buf(s, b);
    }
    /* Other SERVER queries (INF, SV, RN) are not sent by supported clients. */
}

void handle_client_query(fsd_server *srv, session *s, const fsd_packet *p)
{
    static const char *const atc_open[] = {"BY", "HI", "HLP", "NOHLP", "WH", "NEWATIS", "NEWINFO", NULL};
    static const char *const atc_active[] = {"IT", "DR", "HT", "TA", "FA", "BC", "SC", "VT", "EST", "GD", "IPC", NULL};
    /* ATC and IP are answered by the server only (handled above); relayed
     * between clients they would let anyone forge the server's answer. */
    static const char *const anyone[] = {"ACC", "CAPS", "C?", "RN", "ATIS", "SV", NULL};
    slice to = fsd_field(p, 1), type = fsd_field(p, 2);

    if (slice_eq_cstr(to, "SERVER")) {
        server_query(srv, s, p);
        return;
    }
    if (in_list(type, atc_open)) {
        if (!s->is_atc) {
            sess_error(s, FSD_ERR_INVALID_CONTROL, "", "Invalid control");
            return;
        }
        forward_query(srv, s, p);
    } else if (in_list(type, atc_active)) {
        if (!active_controller(s)) {
            sess_error(s, FSD_ERR_INVALID_CONTROL, "", "Invalid control");
            return;
        }
        /* Remember beacon codes so $CQ SERVER:FP can report them. */
        if (slice_eq_cstr(type, "BC") && p->type == FSD_CLIENT_QUERY) {
            session *t = registry_find(srv->reg, fsd_field(p, 3));
            slice code = fsd_field(p, 4);
            if (t && code.n < sizeof t->beacon_code) {
                memcpy(t->beacon_code, code.p, code.n);
                t->beacon_code[code.n] = '\0';
            }
        }
        forward_query(srv, s, p);
        fsd_peer_atc_hook(srv, s, p->line);
    } else if (in_list(type, anyone)) {
        forward_query(srv, s, p);
    } else if (slice_eq_cstr(type, "INF")) {
        if (p->type == FSD_CLIENT_RESPONSE) {
            const buf *b = fwd(srv, p);
            route_direct(srv, s, to, b->p, b->len);
        } else if (s->rating >= FSD_RATING_SUPERVISOR) {
            forward_query(srv, s, p);
        } else {
            sess_error(s, FSD_ERR_INVALID_CONTROL, "", "Invalid control");
        }
    }
    /* Unknown query types: dropped silently, like the clients do. */
}

void handle_pro_controller(fsd_server *srv, session *s, const fsd_packet *p)
{
    /* Landline names: main's list plus vatSys/VRC's EC, OV, EO, MN, EM. */
    static const char *const open_types[] = {
        "VER", "ID", "DI",
        "IC", "IK", "IB", "IO", "EC",
        "OC", "OK", "OB", "OO", "OV", "EO",
        "MC", "MK", "MB", "MO", "MN", "EM", NULL};
    static const char *const active_types[] = {"IH", "SC", "GD", "TA", "FA", "VT", "BC", "HC", "PT", "DP", "ST", NULL};
    slice to = fsd_field(p, 1), type = fsd_field(p, 3);
    const buf *b;

    if (!s->is_atc)
        return;
    if (to.n < 2) {
        sess_error(s, FSD_ERR_SYNTAX, "", "Invalid recipient");
        return;
    }
    if (in_list(type, open_types)) {
        b = fwd(srv, p);
        route_direct(srv, s, to, b->p, b->len);
    } else if (in_list(type, active_types)) {
        if (!active_controller(s)) {
            sess_error(s, FSD_ERR_INVALID_CONTROL, "", "Invalid control");
            return;
        }
        if (slice_eq_cstr(type, "BC")) {
            session *t = registry_find(srv->reg, fsd_field(p, 4));
            slice code = fsd_field(p, 5);
            if (t && code.n < sizeof t->beacon_code) {
                memcpy(t->beacon_code, code.p, code.n);
                t->beacon_code[code.n] = '\0';
            }
        }
        b = fwd(srv, p);
        if (to.p[0] == '@')
            route_ranged(srv, s, TO_ATC, b->p, b->len);
        else
            route_direct(srv, s, to, b->p, b->len);
        fsd_peer_atc_hook(srv, s, p->line);
    }
}

static int store_plan(session *t, slice plan)
{
    char *copy = malloc(plan.n + 1u);
    if (copy == NULL)
        return -1;
    memcpy(copy, plan.p, plan.n);
    copy[plan.n] = '\0';
    free(t->flight_plan);
    t->flight_plan = copy;
    return 0;
}

void handle_flight_plan(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice plan = fsd_rest(p, 2);
    if (s->is_atc)
        return;
    if (store_plan(s, plan) != 0)
        return;
    plan_changed(s);
    fsd_emit(srv, FSD_EVENT_UPDATE, s);
    buf_reset(&srv->scratch);
    fsd_build_flight_plan(&srv->scratch, self_cs(s), slice_cstr("*A"), plan);
    route_all(srv, s, TO_ATC, srv->scratch.p, srv->scratch.len);
}

void handle_fp_amendment(fsd_server *srv, session *s, const fsd_packet *p)
{
    slice target = fsd_field(p, 2), plan = fsd_rest(p, 3);
    session *t;
    if (!active_controller(s))
        return;
    t = registry_find(srv->reg, target);
    if (t == NULL) {
        /* A plan for an aircraft not connected: the v2 server keeps those. */
        if (srv->hooks.plan_absent == NULL ||
            srv->hooks.plan_absent(srv->hooks.ud, s->id, s->is_peer, target, plan) != 0) {
            sess_error(s, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
            return;
        }
        buf_reset(&srv->scratch);
        fsd_build_fp_amendment(&srv->scratch, self_cs(s), slice_cstr("*A"), target, plan);
        route_all(srv, s, TO_ATC, srv->scratch.p, srv->scratch.len);
        return;
    }
    if (store_plan(t, plan) != 0)
        return;
    /* Stored where the pilot's plan lives: a v2 pilot's (a peer) by the v2
     * server, which already has it when the amendment came from a v2
     * controller (a peer too); a plaintext pilot's here. */
    if (!t->is_peer)
        plan_changed(t);
    else if (!s->is_peer && srv->hooks.plan)
        srv->hooks.plan(srv->hooks.ud, t->peer_user, plan);
    fsd_emit(srv, FSD_EVENT_UPDATE, t);
    buf_reset(&srv->scratch);
    fsd_build_fp_amendment(&srv->scratch, self_cs(s), slice_cstr("*A"), target, plan);
    route_all(srv, s, TO_ATC, srv->scratch.p, srv->scratch.len);
}

void handle_handoff(fsd_server *srv, session *s, const fsd_packet *p)
{
    const buf *b;
    if (!s->is_atc || s->facility <= FSD_FACILITY_FSS)
        return;
    b = fwd(srv, p);
    route_direct(srv, s, fsd_field(p, 1), b->p, b->len);
    fsd_peer_atc_hook(srv, s, p->line);
}

void handle_secondary_vis(fsd_server *srv, session *s, const fsd_packet *p)
{
    /* 'cs:index:lat:lon. vatSys sends up to two extra centres. */
    int idx;
    double lat, lon;
    if (!s->is_atc || p->nf < 4)
        return;
    if (slice_to_int(fsd_field(p, 1), 0, 100, &idx) != 0 || slice_to_double(fsd_field(p, 2), &lat) != 0 ||
        slice_to_double(fsd_field(p, 3), &lon) != 0 || lat < -90 || lat > 90 || lon < -180 || lon > 180) {
        sess_error(s, FSD_ERR_SYNTAX, "", "Invalid secondary visibility centre");
        return;
    }
    if (registry_set_secondary(srv->reg, s, idx % FSD_MAX_SEC_CENTERS, lat, lon) != 0)
        sess_close(s, "out of memory");
}
