/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where everything is in the official build, and the glue's entry points. */
#include "xp.h"

#include "targets_302.inc"

qstr *(*f_from_utf8)(qstr *, const void *);
void (*f_dealloc)(void *, int64_t, int64_t);
uint32_t (*f_host_ip4)(const void *, void *);
void (*f_nm_connected)(void *);
void (*f_nm_login)(void *, qstr *);
void (*f_nm_error)(void *, qstr *);
void (*f_nm_pilot_pos)(void *, pdu_pilot_pos *);
void (*f_nm_fast_pos)(void *, pdu_fast_pos *);
void (*f_nm_atc_pos)(void *, pdu_atc_pos *);
void (*f_nm_del_pilot)(void *, pdu_text *);
void (*f_nm_del_atc)(void *, pdu_text *);
void (*f_nm_text)(void *, pdu_text *);
void (*f_nm_radio)(void *, pdu_radio *);
void (*f_nm_broadcast)(void *, pdu_text *);
void (*f_nm_metar)(void *, pdu_text *);
void (*f_nm_pi_req)(void *, pdu_base *);
void (*f_nm_pi_resp)(void *, pdu_plane *);
void (*f_nm_query)(void *, pdu_query *);
void (*f_nm_reply)(void *, pdu_query *);
void (*f_nm_kill)(void *, pdu_text *);
meta_call f_nm_meta, f_tc_meta, f_im_meta, f_xa_meta;

#define S(name) static const oan_step S_##name[] = {SIG_##name}
S(from_utf8); S(host_ip4); S(dealloc);
S(nm_connected); S(nm_login); S(nm_error); S(nm_pilot_pos); S(nm_fast_pos); S(nm_atc_pos); S(nm_del_pilot);
S(nm_del_atc); S(nm_text); S(nm_radio); S(nm_broadcast); S(nm_metar); S(nm_pi_req); S(nm_pi_resp); S(nm_query);
S(nm_reply); S(nm_kill); S(nm_meta); S(tc_meta); S(im_meta); S(xa_meta);
S(res_register); S(fsd_connect); S(fsd_disconnect); S(fsd_send); S(nm_disconnect); S(nm_connect); S(nm_tower); S(nm_ident);
S(dns_lookup); S(ui_table); S(send_query); S(send_reply);
S(send_leave); S(send_metar); S(send_text); S(ser_fast); S(tok_pilot); S(tok_atc); S(tok_pos); S(tok_atcpos);
S(tok_radio); S(tok_wallop); S(tok_pireq); S(tok_piresp); S(sim_data); S(sim_sub); S(udp_read); S(udp_write);
S(sim_state); S(cfg_root); S(cfg_required); S(net_servers); S(net_version); S(net_ctaf); S(net_models);
S(tc_validate); S(voice_up); S(voice_note);

/* The second word of each is what the log and the user see, so it says nothing of the inside. */
#define CALL(name, plain) {plain, NULL, 1u, S_##name, EXP_##name, &f_##name, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL}
#define CALL_AT(name, plain) {plain, NULL, 1u, S_##name, EXP_##name, NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL}
#define PASS(name, plain, fn) {plain, NULL, 1u, S_##name, EXP_##name, NULL, OAN_HOOK_INLINE, (oan_fn)(fn), &o_##name, OAN_PASS, NULL, NULL}
/* What connects, logs in, uses the saved account or sends. GATE has no way to the client's own function at all;
 * GATE_ON has one while the adapter is on (it ends in the others); GATE_REAL's is for what is right in every state. */
#define GATE_(name, plain, fn, no, orig, real) \
    {plain, NULL, 1u, S_##name, EXP_##name, NULL, OAN_HOOK_INLINE, (oan_fn)(fn), orig, OAN_GATE, (oan_fn)(no), real}
#define GATE(name, plain, fn, no) GATE_(name, plain, fn, no, NULL, NULL)
#define GATE_ON(name, plain, fn, no) GATE_(name, plain, fn, no, &o_##name, NULL)
#define GATE_REAL(name, plain, fn, no) GATE_(name, plain, fn, no, NULL, &o_##name)
/* Gates that are the same in every state: they refuse what VATSIM's part wants, or give ours, and never needed the
 * session. The generic part wants a function of its own for the time after a fault. */
static uint8_t r_res_register(int version, const uint8_t *tree, const uint8_t *names, const uint8_t *data) { return h_res_register(version, tree, names, data); }
static void r_voice_note(void *voice, qstr *text, int32_t kind) { h_voice_note(voice, text, kind); }
static const qstr *r_cfg_root(void) { return h_cfg_root(); }
static uint8_t r_cfg_required(void *cfg) { return h_cfg_required(cfg); }
static void r_net_ctaf(void *nm, qstr *station) { h_net_ctaf(nm, station); }
static void r_net_models(void *self) { h_net_models(self); }
static qstr *r_ser_fast(qstr *ret, const void *pdu) { return h_ser_fast(ret, pdu); }
static const oan_target TARGETS[] = {
    CALL(from_utf8, "text conversion"),
    CALL(host_ip4, "address of the simulator"),
    CALL(dealloc, "memory"),
    CALL(nm_connected, "connection made"),
    CALL(nm_login, "login done"),
    CALL(nm_error, "network error"),
    CALL(nm_pilot_pos, "aircraft nearby"),
    CALL(nm_fast_pos, "aircraft motion"),
    CALL(nm_atc_pos, "controllers nearby"),
    CALL(nm_del_pilot, "aircraft leaving"),
    CALL(nm_del_atc, "controller leaving"),
    CALL(nm_text, "private message"),
    CALL(nm_radio, "radio message"),
    CALL(nm_broadcast, "broadcast message"),
    CALL(nm_metar, "weather report"),
    CALL(nm_pi_req, "aircraft type asked"),
    CALL(nm_pi_resp, "aircraft type"),
    CALL(nm_query, "question"),
    CALL(nm_reply, "answer"),
    CALL(nm_kill, "removal from the network"),
    CALL(nm_meta, "network notices"),
    CALL(tc_meta, "type code notices"),
    CALL(im_meta, "model installer notices"),
    CALL(xa_meta, "simulator notices"),
    CALL_AT(ui_table, "screens"),
    /* the edited screens, without which the client's own connect window and account page would be there */
    GATE_REAL(res_register, "adapted screens", h_res_register, r_res_register),
    /* every way to connect */
    GATE_ON(nm_connect, "connect", h_nm_connect, r_nm_connect),
    GATE_ON(nm_tower, "tower view", h_nm_tower, r_nm_tower),
    GATE(fsd_connect, "network connection", h_fsd_connect, r_fsd_connect),
    GATE(dns_lookup, "server lookup", h_dns_lookup, r_drop1),
    GATE(nm_ident, "account login", h_nm_ident, r_drop2),
    GATE_ON(voice_up, "voice", h_voice_up, r_voice_up),
    GATE(voice_note, "voice notices", h_voice_note, r_voice_note),
    /* the saved account, and what asks VATSIM */
    GATE(cfg_root, "saved account", h_cfg_root, r_cfg_root),
    GATE(cfg_required, "account check", h_cfg_required, r_cfg_required),
    GATE(net_servers, "server list", h_net_servers, r_drop2),
    GATE(net_version, "check for a newer version", h_net_version, r_drop1),
    GATE(net_ctaf, "frequency lookup", h_net_ctaf, r_net_ctaf),
    GATE(net_models, "model download", h_net_models, r_net_models),
    /* everything it sends */
    GATE(fsd_send, "sending", h_fsd_send, r_fsd_send),
    GATE(send_query, "sending a question", h_send_query, r_drop2),
    GATE(send_reply, "sending an answer", h_send_reply, r_drop2),
    GATE(send_leave, "sending a logoff", h_send_leave, r_drop2),
    GATE(send_metar, "asking for the weather", h_send_metar, r_drop2),
    GATE(send_text, "sending a private message", h_send_text, r_drop2),
    GATE(ser_fast, "sending own motion", h_ser_fast, r_ser_fast),
    GATE(tok_pilot, "sending the login", h_tok_none, h_tok_none2),
    GATE(tok_atc, "sending a controller login", h_tok_none2, h_tok_none),
    GATE(tok_pos, "sending own position", h_tok_pos, h_tok_none),
    GATE(tok_atcpos, "sending an observer position", h_tok_atcpos, h_tok_none),
    GATE(tok_radio, "sending a radio message", h_tok_radio, h_tok_none),
    GATE(tok_wallop, "calling a supervisor", h_tok_wallop, h_tok_none),
    GATE(tok_pireq, "asking for an aircraft type", h_tok_pireq, h_tok_none),
    GATE(tok_piresp, "sending own aircraft type", h_tok_piresp, h_tok_none),
    /* passes: ending a connection, the simulator on this computer, the check of a type code against a list */
    PASS(fsd_disconnect, "disconnect", h_fsd_disconnect),
    PASS(nm_disconnect, "disconnect button", h_nm_disconnect),
    PASS(sim_data, "simulator data", h_sim_data),
    PASS(sim_sub, "simulator subscriptions", h_sim_sub),
    PASS(udp_read, "simulator link, in", h_udp_read),
    PASS(udp_write, "simulator link, out", h_udp_write),
    PASS(sim_state, "simulator state", h_sim_state),
    PASS(tc_validate, "type code check", h_tc_validate),
};

static int on_loaded(void)
{
    /* The compiled form of its interface files would be stored where the client finds it again when it runs by
     * itself. The variable is this process's only. */
    if (!SetEnvironmentVariableW(L"QML_DISABLE_DISK_CACHE", L"1"))
        return -1;
    if (ui_prepare() != 0 || store_prepare() != 0)
        return -1;
    voice_prepare(); /* the client also runs without it */
    return 0;
}
static void on_start(void) { life_ready(); }
static void on_event(const oa_event *ev)
{
    if (ev->type == OA_EV_MESSAGE)
        in_message(&ev->msg);
    else if (ev->type >= OA_EV_PEER_APPEAR && ev->type <= OA_EV_POSITION)
        peers_event(ev);
    else if (ev->type >= OA_EV_VOICE)
        voice_event(ev);
    else
        life_event(ev);
}
static void on_shutdown(void)
{
    voice_end();
    peers_stop();
}
static void on_disabled(const char *why)
{
    (void)why; /* in the log already */
    voice_end();
    peers_stop();
    if (oan_was_online())
        life_ended();
    life_refused();
}
const oan_client oan_client_glue = {
    OAN_ABI, TARGETS, sizeof TARGETS / sizeof TARGETS[0], on_loaded, on_start, on_event, on_shutdown, on_disabled,
};
