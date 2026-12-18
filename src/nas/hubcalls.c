/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The hub methods the client invokes, and the topics it subscribes to.
 * Every invocation is completed: with a value, empty, or an error the
 * client shows as text. */
#include "nas/internal.h"

#include <string.h>

#include "core/log.h"
#include "proto/fsd.h"

typedef struct {
    nas *e;
    nas_conn *c;
    nas_hub *h;
    const sr_msg *m;
    slice inv;
    char method[40];
    mp_reader r;      /* positioned at the first argument */
    uint32_t nargs;
} call;

static void done(call *k) { nas_hub_complete_void(k->h, k->inv); }
static void fail(call *k, const char *text) { nas_fail(k->c, k->inv, k->method, text); }

/* A string argument (nil: ""). */
static int arg_str(call *k, char *out, size_t cap) { return mp_read_cstr(&k->r, out, cap); }

static int session_ok(call *k)
{
    if (k->e->owner != k->c || k->e->state != NAS_S_ONLINE || k->e->dedup_k >= 0) {
        fail(k, "No session is running.");
        return 0;
    }
    return 1;
}

/* Control functions: an active session, not an observer. */
static int control_ok(call *k)
{
    if (!session_ok(k))
        return 0;
    if (strcmp(k->e->role, "Observer") == 0) {
        fail(k, "Observers cannot do that.");
        return 0;
    }
    if (!k->e->active) {
        fail(k, "Activate the session first.");
        return 0;
    }
    return 1;
}

/* ---- topics ------------------------------------------------------------------------- */

typedef struct {
    const char *category;
    void (*push)(nas *e, nas_conn *c, const nas_topic *t); /* the current state, after a subscription */
} topic_row;

/* Each display category supplies an initial snapshot. */
static const topic_row TOPICS[] = {
    {"OpenPositions", nas_push_open_positions},
    {"FlightPlans", nas_push_flight_plans},
    {"StarsTracks", nas_stars_push_tracks},
    {"StarsConsolidation", nas_stars_push_consolidation},
    {"StarsCoordination", nas_stars_push_coordination},
    {"StarsConfiguration", nas_stars_push_configuration},
    {"StarsLineNumbers", nas_stars_push_lines},
    {"StarsShortTermConflicts", nas_stars_push_conflicts},
    {"EramTargets", nas_eram_push_targets},
    {"EramTracks", nas_eram_push_tracks},
    {"EramDataBlocks", nas_eram_push_blocks},
    {"EramTargetHistories", nas_eram_push_histories},
    {"EramSectorConfiguration", nas_eram_push_config},
    {"EramRouteLines", nas_eram_push_lines},
    {"EramCrrGroups", nas_eram_push_crr},
    {"EramShortTermConflicts", nas_eram_push_conflicts},
    {"NexradData", nas_push_nexrad},
    {"TowerCabAircraft", nas_tower_push},
    {"AsdexTargets", nas_tower_push},
    {"AsdexTracks", nas_tower_push},
    {"AsdexTempData", nas_tower_push},
    {"AsdexTempDataPresets", nas_tower_push},
    {"AsdexSafetyLogicConfiguration", nas_tower_push},
    {"AsdexHoldBars", nas_tower_push},
    {"AsdexAlerts", nas_tower_push},
    {"GroundTargets", nas_tower_push},
    {"SaabSaidTargets", nas_tower_push},
    {"SaabSaidTracks", nas_tower_push},
    {"SaabSaidTempData", nas_tower_push},
    {"SaabSaidTempDataPresets", nas_tower_push},
    {"FlightStrips", nas_strips_push},
};

static void m_subscribe(call *k)
{
    nas_topic t;
    nas_conn *c = k->c;
    size_t i;
    int have = 0;
    size_t row;
    if (nas_topic_read(&k->r, &t) != 0) {
        fail(k, "Malformed topic.");
        return;
    }
    for (row = 0; row < sizeof TOPICS / sizeof TOPICS[0]; row++)
        if (strcmp(TOPICS[row].category, t.category) == 0)
            break;
    if (row == sizeof TOPICS / sizeof TOPICS[0]) {
        fail(k, "Unknown topic.");
        return;
    }
    for (i = 0; i < c->nsubs; i++)
        have |= nas_topic_eq(&c->subs[i], &t);
    if (!have) {
        if (c->nsubs == NAS_MAX_SUBS) {
            fail(k, "Too many subscriptions.");
            return;
        }
        c->subs[c->nsubs++] = t;
    }
    done(k);
    TOPICS[row].push(k->e, c, &t);
}

static void m_unsubscribe(call *k)
{
    nas_topic t;
    nas_conn *c = k->c;
    size_t i;
    if (nas_topic_read(&k->r, &t) == 0)
        for (i = 0; i < c->nsubs; i++)
            if (nas_topic_eq(&c->subs[i], &t)) {
                c->subs[i] = c->subs[--c->nsubs];
                break;
            }
    done(k);
}

/* ---- the session ---------------------------------------------------------------------- */

static void m_server_configuration(call *k)
{
    buf *b = nas_hub_begin_result(k->h, k->inv);
    mp_array(b, 1);
    mp_int(b, k->e->udp_port);
    nas_hub_send(k->h);
    k->c->configured = 1;
}

static void m_start_session(call *k)
{
    nas_start_dto d;
    char err[200];
    if (nas_read_start(&k->r, &d) != 0) {
        fail(k, "Malformed session request.");
        return;
    }
    if (nas_session_start(k->e, k->c, &d, k->inv, err, sizeof err) != 0)
        fail(k, err);
    /* else completed once the network accepts the login */
}

static void m_end_session(call *k)
{
    if (k->e->owner == k->c)
        nas_session_end(k->e, "the controller disconnected");
    done(k);
}

static void set_active(call *k, int on)
{
    buf *b;
    if (!session_ok(k))
        return;
    if (on && strcmp(k->e->role, "Observer") == 0) {
        fail(k, "Observers cannot activate a session.");
        return;
    }
    nas_session_activate(k->e, on);
    done(k);
    b = nas_call(k->c, "SetSessionActive", 1);
    mp_bool(b, on);
    nas_call_send(k->c);
}

static void m_activate(call *k) { set_active(k, 1); }
static void m_deactivate(call *k) { set_active(k, 0); }

static void m_get_sessions(call *k)
{
    nas *e = k->e;
    buf *b;
    size_t i, j;
    uint32_t count = 0;
    buf entries;
    buf_init(&entries, 1u << 20);
    if (e->state == NAS_S_ONLINE && e->pos != NULL && e->artcc_i >= 0) {
        const nas_artcc *a = &e->artcc[e->artcc_i];
        nas_put_session_info(&entries, e->session_id, a->id, a->fac[e->fac_i].id, e->pos, e->role, e->callsign,
                             e->active);
        count++;
    }
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        const nas_posrec *r = &x->r;
        const nas_pos *p;
        char sid[17];
        if (x->session == e->self || !r->npos)
            continue;
        for (j = 0; j < e->nartcc; j++)
            if (strcmp(e->artcc[j].id, x->artcc) == 0)
                break;
        if (j == e->nartcc || (p = nas_artcc_position(&e->artcc[j], r->pos[0].position)) == NULL)
            continue;
        nas_hex64(sid, x->session);
        nas_put_session_info(&entries, sid, x->artcc, r->pos[0].facility, p, nas_role_name(r->role), r->callsign,
                             r->active);
        count++;
    }
    if (entries.err) {
        buf_free(&entries);
        fail(k, "Session list too large.");
        return;
    }
    b = nas_hub_begin_result(k->h, k->inv);
    mp_array(b, count);
    if (entries.len)
        buf_put(b, entries.p, entries.len);
    buf_free(&entries);
    nas_hub_send(k->h);
}

static void m_set_frequencies(call *k)
{
    nas *e = k->e;
    uint32_t tx[NAS_MAX_FREQS], rx[NAS_MAX_FREQS];
    size_t ntx = 0, nrx = 0;
    /* Never an error. The reader takes the whole arguments array. */
    mp_reader_init(&k->r, k->m->args.p, k->m->args.n);
    if (nas_read_freqs(&k->r, tx, &ntx, rx, &nrx) == 0 && e->owner == k->c) {
        memcpy(e->tx, tx, sizeof tx);
        memcpy(e->rx, rx, sizeof rx);
        e->ntx = ntx;
        e->nrx = nrx;
        nas_session_frequencies(e);
    }
    done(k);
}

static void m_set_controller_info(call *k)
{
    char info[NAS_INFO_MAX + 1];
    if (arg_str(k, info, sizeof info) != 0) {
        fail(k, "Malformed controller info.");
        return;
    }
    if (k->e->owner == k->c)
        memcpy(k->e->info, info, sizeof info);
    done(k);
}

/* Secondary positions: [FacilityId, PositionId]. */
static void secondary(call *k, int op)
{
    char fac[NAS_ID_MAX + 1], pos[NAS_ID_MAX + 1], err[120];
    uint32_t n;
    int rc;
    if (!session_ok(k))
        return;
    if (mp_read_array(&k->r, &n) != 0 || n < 2 || mp_read_cstr(&k->r, fac, sizeof fac) != 0 ||
        mp_read_cstr(&k->r, pos, sizeof pos) != 0) {
        fail(k, "Malformed position.");
        return;
    }
    err[0] = '\0';
    switch (op) {
    case 0: rc = nas_sec_open(k->e, fac, pos, err, sizeof err); break;
    case 1: rc = nas_sec_close(k->e, fac, pos, err, sizeof err); break;
    default: rc = nas_sec_activate(k->e, fac, pos, op == 2, err, sizeof err); break;
    }
    if (rc != 0) {
        fail(k, err[0] ? err : "That position cannot be used.");
        return;
    }
    done(k);
}

static void m_sec_open(call *k) { secondary(k, 0); }
static void m_sec_close(call *k) { secondary(k, 1); }
static void m_sec_activate(call *k) { secondary(k, 2); }
static void m_sec_deactivate(call *k) { secondary(k, 3); }

static void m_change_position(call *k)
{
    char fac[NAS_ID_MAX + 1], old[NAS_ID_MAX + 1], nw[NAS_ID_MAX + 1], err[120];
    const nas_pos *p;
    uint32_t n;
    if (!session_ok(k))
        return;
    if (mp_read_array(&k->r, &n) != 0 || n < 3 || mp_read_cstr(&k->r, fac, sizeof fac) != 0 ||
        mp_read_cstr(&k->r, old, sizeof old) != 0 || mp_read_cstr(&k->r, nw, sizeof nw) != 0) {
        fail(k, "Malformed position change.");
        return;
    }
    p = nas_artcc_position(&k->e->artcc[k->e->artcc_i], nw);
    if (p == NULL || (fac[0] && strcmp(k->e->artcc[k->e->artcc_i].fac[p->fac].id, fac) != 0)) {
        fail(k, "Unknown position.");
        return;
    }
    if (k->e->pos == NULL || strcmp(k->e->pos->id, old) != 0) {
        fail(k, "That is not the position this session works.");
        return;
    }
    if (nas_pos_change(k->e, p, err, sizeof err) != 0) {
        fail(k, err);
        return;
    }
    done(k);
}

/* ---- text ------------------------------------------------------------------------------- */

static int text_arg(call *k, char *out, size_t cap)
{
    if (arg_str(k, out, cap) != 0 || out[0] == '\0' || !v2_text_valid(slice_cstr(out))) {
        fail(k, "The message cannot be sent.");
        return -1;
    }
    return 0;
}

static void m_private(call *k)
{
    char to[32], text[1024];
    if (!session_ok(k))
        return;
    if (arg_str(k, to, sizeof to) != 0 || to[0] == '\0') {
        fail(k, "The message cannot be sent.");
        return;
    }
    if (text_arg(k, text, sizeof text) != 0)
        return;
    if (nas_send_private(k->e, to, text) != 0) {
        fail(k, "The message cannot be sent.");
        return;
    }
    done(k);
}

static void m_radio(call *k)
{
    nas *e = k->e;
    char text[1024];
    v2_dest d;
    size_t i, j;
    if (!session_ok(k) || text_arg(k, text, sizeof text) != 0)
        return;
    if (!e->active) {
        fail(k, "Activate the session to transmit.");
        return;
    }
    memset(&d, 0, sizeof d);
    d.kind = V2_DEST_FREQUENCY;
    for (i = 0; i < e->ntx && d.nfreq < V2_MAX_FREQS; i++) {
        uint32_t khz = e->tx[i] / 1000u;
        int dup = 0;
        for (j = 0; j < d.nfreq; j++)
            dup |= d.freq_khz[j] == khz;
        if (!dup && khz > 0 && khz <= V2_MAX_FREQ_KHZ)
            d.freq_khz[d.nfreq++] = khz;
    }
    if (d.nfreq == 0) {
        fail(k, "Not transmitting on any frequency.");
        return;
    }
    if (nas_send_text(e, &d, text) != 0) {
        fail(k, "The message cannot be sent.");
        return;
    }
    done(k);
}

static void text_to(call *k, uint8_t kind)
{
    char text[1024];
    v2_dest d;
    if (!session_ok(k) || text_arg(k, text, sizeof text) != 0)
        return;
    memset(&d, 0, sizeof d);
    d.kind = kind;
    if (nas_send_text(k->e, &d, text) != 0) {
        fail(k, "The message cannot be sent.");
        return;
    }
    done(k);
}

static void m_atc(call *k) { text_to(k, V2_DEST_ATC_CHAT); }

/* To every client of the NAS family (supervisors). */
static void m_nas_broadcast(call *k)
{
    if (k->e->owner == k->c && k->e->rating < FSD_RATING_SUPERVISOR) {
        fail(k, "Only supervisors can send that.");
        return;
    }
    text_to(k, V2_DEST_NAS);
}
static void m_wallop(call *k) { text_to(k, V2_DEST_SUPERVISORS); }
static void m_broadcast(call *k) { text_to(k, V2_DEST_ALL); }

/* ---- people ------------------------------------------------------------------------------ */

static int callsign_arg(call *k, char *cs, size_t cap)
{
    if (arg_str(k, cs, cap) != 0 || !v2_label_valid(slice_cstr(cs))) {
        fail(k, "Malformed request.");
        return -1;
    }
    return 0;
}

static void m_real_name(call *k)
{
    char cs[32];
    v2c_aircraft *a;
    buf *b;
    if (callsign_arg(k, cs, sizeof cs) != 0)
        return;
    a = nas_find_name(k->e, cs);
    if ((a != NULL && a->real_name[0]) || k->e->state != NAS_S_ONLINE || k->e->owner != k->c ||
        nas_lookup(k->e, k->c, k->inv, k->method, cs, L_REALNAME, NULL) != 0) {
        b = nas_hub_begin_result(k->h, k->inv);
        mp_str(b, a != NULL && a->real_name[0] ? a->real_name : NULL);
        nas_hub_send(k->h);
    }
    /* else completed with the answer */
}

static void m_user_id(call *k)
{
    char cs[32], id[16];
    v2c_aircraft *a;
    buf *b;
    if (arg_str(k, cs, sizeof cs) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    a = nas_find_name(k->e, cs);
    b = nas_hub_begin_result(k->h, k->inv);
    if (a != NULL && a->cid != 0) {
        (void)nas_dec(id, sizeof id, (long long)a->cid, 0);
        mp_str(b, id);
    } else {
        mp_nil(b);
    }
    nas_hub_send(k->h);
}

/* Requests whose answers come later as messages: completed now. */
static void lookup_now(call *k, int act)
{
    char cs[32];
    if (!session_ok(k) || callsign_arg(k, cs, sizeof cs) != 0)
        return;
    if (nas_lookup(k->e, NULL, slice_cstr(""), NULL, cs, act, NULL) != 0) {
        fail(k, "The request cannot be sent.");
        return;
    }
    done(k);
}

static void m_controller_info(call *k) { lookup_now(k, L_ATIS); }
static void m_client_info(call *k)
{
    /* the network answers supervisors only */
    if (k->e->owner == k->c && k->e->rating < FSD_RATING_SUPERVISOR) {
        fail(k, "Only supervisors can request client information.");
        return;
    }
    lookup_now(k, L_INFO);
}
static void m_client_version(call *k) { lookup_now(k, L_VERSION); }

static void m_kill(call *k)
{
    char cs[32], reason[256];
    if (!session_ok(k) || callsign_arg(k, cs, sizeof cs) != 0)
        return;
    reason[0] = '\0';
    if (k->nargs > 1 && arg_str(k, reason, sizeof reason) != 0)
        reason[0] = '\0';
    if (k->e->rating < FSD_RATING_SUPERVISOR) {
        fail(k, "Only supervisors can disconnect a client.");
        return;
    }
    if (nas_lookup(k->e, NULL, slice_cstr(""), NULL, cs, L_KILL, reason) != 0) {
        fail(k, "The request cannot be sent.");
        return;
    }
    done(k);
}

/* ---- flight plans ------------------------------------------------------------------------- */

static void m_amend(call *k)
{
    nas_fp_edit ed;
    char err[200];
    if (!control_ok(k))
        return;
    if (nas_read_fp_edit(&k->r, &ed) != 0) {
        fail(k, "Invalid flight plan.");
        return;
    }
    if (nas_amend_plan(k->e, &ed, err, sizeof err) != 0) {
        fail(k, err);
        return;
    }
    done(k);
}

static void m_new_code(call *k)
{
    char acid[32];
    v2c_aircraft *a;
    if (!control_ok(k))
        return;
    if (arg_str(k, acid, sizeof acid) != 0 || (a = nas_find_name(k->e, acid)) == NULL) {
        fail(k, "Aircraft not found.");
        return;
    }
    if (nas_code_request(k->e, k->c, a->session, k->inv, k->method) != 0)
        fail(k, "The request cannot be sent.");
    /* else completed with the answer */
}

static void m_voice_type(call *k)
{
    char acid[32], type[24];
    const char *code;
    v2c_aircraft *a;
    if (!control_ok(k))
        return;
    if (arg_str(k, acid, sizeof acid) != 0 || arg_str(k, type, sizeof type) != 0 ||
        (a = nas_find_name(k->e, acid)) == NULL) {
        fail(k, "Aircraft not found.");
        return;
    }
    /* The track's voice flag, as every controller client writes it. */
    if (strcmp(type, "Full") == 0)
        code = "v";
    else if (strcmp(type, "ReceiveOnly") == 0)
        code = "r";
    else if (strcmp(type, "TextOnly") == 0)
        code = "t";
    else
        code = "";
    (void)nas_send_atc_data(k->e, V2_ATC_VOICE_TYPE, a->session, code);
    done(k);
}

/* The remarks of a pilot's own VFR plan: such plans are never shown,
 * only their remarks are kept. */
static void m_vfr_remarks(call *k)
{
    char acid[32], rem[1025];
    const nas_plan *p;
    v2_msg m;
    buf *b;
    rem[0] = '\0';
    if (arg_str(k, acid, sizeof acid) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    p = nas_plan_by_label(k->e, acid);
    if (p != NULL && !nas_plan_network_vfr(p))
        p = NULL; /* a plan the client has: it asks only for those it lacks */
    if (p != NULL && v2_msg_decode(slice_make((const char *)p->msg, p->len), &m) == V2_MSG_OK) {
        size_t n = m.u.fp.plan.remarks.n < sizeof rem - 1u ? m.u.fp.plan.remarks.n : sizeof rem - 1u;
        memcpy(rem, m.u.fp.plan.remarks.p, n);
        rem[n] = '\0';
    }
    b = nas_hub_begin_result(k->h, k->inv);
    mp_str(b, p != NULL ? rem : NULL);
    nas_hub_send(k->h);
}


/* ---- the STARS display ---------------------------------------------------------------------- */

static void m_stars_command(call *k) { nas_stars_command(k->e, k->c, k->inv, k->method, &k->r); }
static void m_stars_shared(call *k) { nas_stars_shared_state(k->e, k->c, k->inv, k->method, &k->r); }
static void m_autotrack(call *k) { nas_autotrack_call(k->e, k->c, k->inv, k->method, &k->r); }

/* ---- the ERAM display ------------------------------------------------------------------------ */

static void m_eram_message(call *k) { nas_eram_message(k->e, k->c, k->inv, k->method, &k->r); }
static void m_eram_dwell(call *k) { nas_eram_dwell(k->e, k->c, k->inv, k->method, &k->r); }
static void m_eram_clear_po(call *k) { nas_eram_clear_pointout(k->e, k->c, k->inv, k->method, &k->r); }
static void m_eram_config(call *k) { nas_eram_set_config(k->e, k->c, k->inv, k->method, &k->r); }
static void m_eram_crr(call *k) { nas_eram_crr_call(k->e, k->c, k->inv, k->method, &k->r); }
/* ---- the tower displays ---------------------------------------------------------------------- */

static void m_tower(call *k) { nas_tower_call(k->e, k->c, k->inv, k->method, &k->r); }
static void m_strips(call *k) { nas_strips_call(k->e, k->c, k->inv, k->method, &k->r); }
static void m_tdls(call *k) { nas_tdls_call(k->e, k->c, k->inv, k->method, &k->r); }

/* No continuous range readout groups exist: nothing to clear or colour. */

/* ---- the table ------------------------------------------------------------------------------ */

typedef struct {
    const char *name;
    void (*fn)(call *k);
} method_row;

/* Display modules (STARS, ERAM, tower) add their methods here. */
static const method_row METHODS[] = {
    {"GetServerConfiguration", m_server_configuration},
    {"StartSession", m_start_session},
    {"EndSession", m_end_session},
    {"LeaveSession", m_end_session},
    {"ActivateSession", m_activate},
    {"DeactivateSession", m_deactivate},
    {"GetSessions", m_get_sessions},
    {"Subscribe", m_subscribe},
    {"Unsubscribe", m_unsubscribe},
    {"SetFrequencies", m_set_frequencies},
    {"SetControllerInfo", m_set_controller_info},
    {"OpenSecondaryPosition", m_sec_open},
    {"CloseSecondaryPosition", m_sec_close},
    {"ActivateSecondaryPosition", m_sec_activate},
    {"DeactivateSecondaryPosition", m_sec_deactivate},
    {"ChangeActiveStarsPosition", m_change_position},
    {"ChangeActiveEramPosition", m_change_position},
    {"SendPrivateMessage", m_private},
    {"SendRadioMessage", m_radio},
    {"SendAtcMessage", m_atc},
    {"SendWallopMessage", m_wallop},
    {"SendBroadcastMessage", m_broadcast},
    {"SendVnasBroadcastMessage", m_nas_broadcast},
    {"GetRealName", m_real_name},
    {"GetUserId", m_user_id},
    {"RequestControllerInfo", m_controller_info},
    {"KillClient", m_kill},
    {"RequestClientInfo", m_client_info},
    {"RequestClientVersion", m_client_version},
    {"CreateFlightPlan", m_amend},
    {"AmendFlightPlan", m_amend},
    {"RequestNewBeaconCode", m_new_code},
    {"SetVoiceType", m_voice_type},
    {"GetVfrFlightPlanRemarks", m_vfr_remarks},
    {"GenerateFrd", m_tdls},
    {"SendClearance", m_tdls},
    {"TdlsDump", m_tdls},
    {"SetHoldAnnotations", m_tdls},
    {"DeleteHoldAnnotations", m_tdls},
    {"UpdateAutoTrackAirports", m_autotrack},
    {"ProcessStarsCommand", m_stars_command},
    {"UpdateStarsSharedTrackState", m_stars_shared},
    {"ProcessEramMessage", m_eram_message},
    {"ToggleEramDwellLock", m_eram_dwell},
    {"ClearEramPointout", m_eram_clear_po},
    {"SetEramSectorConfiguration", m_eram_config},
    {"ClearOrDeleteEramCrrGroup", m_eram_crr},
    {"SetEramCrrGroupColor", m_eram_crr},
    {"EditAsdexDbFields", m_tower},
    {"TagAsdexTarget", m_tower},
    {"TerminateAsdexTrack", m_tower},
    {"SuspendAsdexTrack", m_tower},
    {"UnsuspendAsdexTrack", m_tower},
    {"InhibitAsdexAlerts", m_tower},
    {"EnableAllAsdexAlerts", m_tower},
    {"AddAsdexTempData", m_tower},
    {"DeleteAsdexTempData", m_tower},
    {"SaveAsdexTempDataPreset", m_tower},
    {"ToggleAsdexTempDataPreset", m_tower},
    {"DeleteAsdexTempDataPreset", m_tower},
    {"UpdateAsdexSafetyLogicConfiguration", m_tower},
    {"EditSaabSaidDbFields", m_tower},
    {"TagSaabSaidTarget", m_tower},
    {"TerminateSaabSaidTrack", m_tower},
    {"SuspendSaabSaidTrack", m_tower},
    {"UnsuspendSaabSaidTrack", m_tower},
    {"AddSaabSaidTempData", m_tower},
    {"DeleteSaabSaidTempData", m_tower},
    {"SaveSaabSaidTempDataPreset", m_tower},
    {"ToggleSaabSaidTempDataPreset", m_tower},
    {"DeleteSaabSaidTempDataPreset", m_tower},
    {"RequestFullFlightStripsState", m_strips},
    {"RequestFlightStrip", m_strips},
    {"RequestBlankStrip", m_strips},
    {"CreateStripItem", m_strips},
    {"UpdateStripItem", m_strips},
    {"DeleteStripItem", m_strips},
    {"MoveStripItem", m_strips},
};

void nas_hub_invoke(void *ud, nas_hub *h, const sr_msg *m)
{
    nas_conn *c = ud;
    call k;
    size_t i;
    memset(&k, 0, sizeof k);
    k.e = c->e;
    k.c = c;
    k.h = h;
    k.m = m;
    k.inv = m->invocation_id;
    {
        size_t n = m->target.n < sizeof k.method - 1u ? m->target.n : sizeof k.method - 1u;
        memcpy(k.method, m->target.p, n);
        k.method[n] = '\0';
    }
    c->e->st.invocations++;
    mp_reader_init(&k.r, m->args.p, m->args.n);
    if (mp_read_array(&k.r, &k.nargs) != 0) {
        if (m->has_id)
            fail(&k, "Malformed arguments.");
        return;
    }
    for (i = 0; i < sizeof METHODS / sizeof METHODS[0]; i++)
        if (slice_eq_cstr(m->target, METHODS[i].name)) {
            if (!m->has_id) {
                /* a call without a result: only the side effects */
                k.inv = slice_cstr("");
            }
            METHODS[i].fn(&k);
            return;
        }
    log_debug("nas: %s: not handled", k.method);
    if (m->has_id)
        fail(&k, "Unknown method.");
}
