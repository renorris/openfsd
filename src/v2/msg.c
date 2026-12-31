/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 application messages: table-driven encode and decode.
 *
 * Every message is described by a const field table (catalog order). One
 * encoder and one decoder walk the tables, so every message gets the same
 * limits, character classes and canonical-form rules. See msg.h and
 * docs/protocol-v2.md.
 */
#include <stddef.h>
#include <string.h>

#include "v2/msg.h"
#include "v2/sweatbox.h"

/* ---- field descriptors ------------------------------------------------------- */

enum {
    F_U8,     /* uint8_t, range min..max */
    F_FLAGS8, /* uint8_t, only bits in max */
    F_U16,    /* uint16_t, range */
    F_U32,    /* uint32_t fixed */
    F_I32,    /* int32_t fixed, range (min/max as int32) */
    F_U64,    /* uint64_t fixed */
    F_VU,     /* uint32_t varint, range */
    F_VU64,   /* uint64_t varint */
    F_STR,    /* slice, vu length min..max, character class */
    F_BYTES,  /* slice, vu length min..max, any bytes */
    F_FIX,    /* slice, exactly max bytes, no length prefix */
    F_DEST,   /* v2_dest, allowed kinds in max */
    F_LIST    /* uint8_t count + array, count min..max */
};

enum { C_TEXT, C_LABEL, C_TOKEN, C_KEY, C_LINE };

struct list_desc;

typedef struct {
    const char *name;
    unsigned char kind, cls;
    unsigned short off;
    uint32_t min, max;
    const struct list_desc *list;
} field;

typedef struct list_desc {
    unsigned short count_off;
    unsigned short elem_size;
    const field *f;
    unsigned char nf;
} list_desc;

typedef struct {
    uint32_t type;
    const char *name;
    unsigned char dir;
    const field *f;
    unsigned char nf;
    int (*check)(const void *u);
} msg_desc;

#define OFF(s, m) ((unsigned short)offsetof(s, m))
#define D_U8(s, m, lo, hi) {#m, F_U8, 0, OFF(s, m), lo, hi, NULL}
#define D_FLAGS(s, m, mask) {#m, F_FLAGS8, 0, OFF(s, m), 0, mask, NULL}
#define D_U16(s, m, lo, hi) {#m, F_U16, 0, OFF(s, m), lo, hi, NULL}
#define D_U32(s, m) {#m, F_U32, 0, OFF(s, m), 0, 0xFFFFFFFFu, NULL}
#define D_I32(s, m, lim) {#m, F_I32, 0, OFF(s, m), 0, lim, NULL}
#define D_U64(s, m) {#m, F_U64, 0, OFF(s, m), 0, 0, NULL}
#define D_VU(s, m, lo, hi) {#m, F_VU, 0, OFF(s, m), lo, hi, NULL}
#define D_VU64(s, m) {#m, F_VU64, 0, OFF(s, m), 0, 0, NULL}
#define D_STR(s, m, cls, lo, hi) {#m, F_STR, cls, OFF(s, m), lo, hi, NULL}
#define D_BYTES(s, m, lo, hi) {#m, F_BYTES, 0, OFF(s, m), lo, hi, NULL}
#define D_FIX(s, m, n) {#m, F_FIX, 0, OFF(s, m), n, n, NULL}
#define D_DEST(s, m, mask) {#m, F_DEST, 0, OFF(s, m), 0, mask, NULL}
#define D_LIST(s, m, lo, hi, ld) {#m, F_LIST, 0, OFF(s, m), lo, hi, &ld}
#define NF(a) ((unsigned char)(sizeof(a) / sizeof((a)[0])))

#define DEST_ALL 0x3FFu
#define DEST_SERVER_OR_SESSION (V2_DEST_BIT(V2_DEST_SERVER) | V2_DEST_BIT(V2_DEST_SESSION))
#define CID_MAX 2147483647u
#define LAT_MAX 900000000u
#define LON_MAX 1800000000u

/* SERVER_INFO */
static const field f_server_info[] = {
    D_VU(v2_server_info, version, 1, 255),
    D_U16(v2_server_info, edge, 0, 0xFFFF),
    D_VU64(v2_server_info, caps),
    D_STR(v2_server_info, software, C_TEXT, 0, 64),
    D_STR(v2_server_info, network, C_TEXT, 0, V2_NETWORK_MAX),
};
/* CLIENT_INFO */
static const field f_client_info[] = {
    D_VU(v2_client_info, version, 1, 255),
    D_U16(v2_client_info, client_id, 0, 0xFFFF),
    D_STR(v2_client_info, name, C_TEXT, 0, 32),
    D_VU(v2_client_info, ver_major, 0, 0xFFFF),
    D_VU(v2_client_info, ver_minor, 0, 0xFFFF),
    D_VU(v2_client_info, cid, 0, CID_MAX),
    D_STR(v2_client_info, machine_id, C_TEXT, 0, 64),
    D_STR(v2_client_info, sim, C_TEXT, 0, 32),
    D_VU64(v2_client_info, caps),
};
/* LOGIN */
static const field f_login[] = {
    D_U8(v2_login, role, 1, 3),
    D_VU(v2_login, cid, 0, CID_MAX),
    D_U8(v2_login, auth, 1, 4),
    D_BYTES(v2_login, secret, 0, 2048),
    D_STR(v2_login, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
    D_STR(v2_login, real_name, C_TEXT, 0, 64),
    D_U8(v2_login, rating, 0, 255),
    D_VU(v2_login, sim_type, 0, 0xFFFF),
    D_VU(v2_login, fsd_rev, 0, 0xFFFF),
};
/* LOGIN_RESULT */
static const field f_login_result[] = {
    D_U8(v2_login_result, result, 0, V2_EC_MAX),
    D_U64(v2_login_result, session),
    D_VU(v2_login_result, cid, 0, CID_MAX),
    D_U8(v2_login_result, rating, 0, 255),
    D_U8(v2_login_result, role, 0, 3),
    D_STR(v2_login_result, message, C_TEXT, 0, 256),
};
/* RESUME_TOKEN */
static const field f_resume_token[] = {
    D_BYTES(v2_resume_token, token, 16, 128),
    D_VU(v2_resume_token, lifetime_s, 0, 0xFFFFFFFFu),
};
/* LOGOFF */
static const field f_logoff[] = {
    D_U64(v2_logoff, from),
    D_U8(v2_logoff, role, 1, 3),
    D_VU(v2_logoff, cid, 0, CID_MAX),
    D_STR(v2_logoff, reason, C_TEXT, 0, 128),
};
/* SERVER_NOTICE */
static const field f_notice[] = {
    D_U8(v2_notice, kind, 1, 4),
    D_STR(v2_notice, text, C_TEXT, 0, 1024),
};
/* ERROR */
static const field f_error[] = {
    D_U8(v2_error, code, 1, V2_EC_MAX),
    D_FLAGS(v2_error, flags, V2_ERROR_FATAL),
    D_VU(v2_error, ref_type, 0, 0xFFFFFFFFu),
    D_U64(v2_error, subject),
    D_STR(v2_error, param, C_TEXT, 0, 64),
    D_STR(v2_error, message, C_TEXT, 0, 256),
};
/* KILL */
static const field f_kill[] = {
    D_U64(v2_kill, from),
    D_U64(v2_kill, target),
    D_STR(v2_kill, reason, C_TEXT, 0, 256),
};
/* EDGE_LIST */
static const field f_edge[] = {
    D_U16(v2_edge, edge, 0, 0xFFFF),
    D_FLAGS(v2_edge, flags, V2_EDGE_DRAINING | V2_EDGE_RELAY),
    D_STR(v2_edge, host, C_TOKEN, 1, 255),
    D_U16(v2_edge, port, 1, 0xFFFF),
    D_FIX(v2_edge, key, V2_KEY_LEN),
};
static const list_desc l_edge = {OFF(v2_edge_list, count), sizeof(v2_edge), f_edge, NF(f_edge)};
static const field f_edge_list[] = {
    D_U32(v2_edge_list, serial),
    D_LIST(v2_edge_list, e, 0, V2_MAX_EDGES, l_edge),
    D_BYTES(v2_edge_list, sig, 0, V2_SIG_LEN),
};
/* LABEL_SET */
static const field f_label_set[] = {
    D_STR(v2_label_set, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
};
/* LANGUAGE */
static const field f_language[] = {
    D_STR(v2_language, tag, C_TOKEN, 0, V2_LANGUAGE_MAX),
    D_U8(v2_language, chosen, 0, 1),
};
/* SERVER_AWAY */
static const field f_away[] = {
    D_U8(v2_server_away, kind, 0, 2),
    D_U16(v2_server_away, quiet_s, 0, 0xFFFF),
    D_U16(v2_server_away, keep_s, 0, 0xFFFF),
};
/* HANDLE_BIND */
static const field f_bind[] = {
    D_VU(v2_handle_bind, handle, 1, V2_MAX_HANDLE),
    D_U64(v2_handle_bind, session),
    D_U8(v2_handle_bind, kind, 1, 3),
    D_FLAGS(v2_handle_bind, flags, V2_BIND_VERIFIED_ATC | V2_BIND_P2P),
    D_STR(v2_handle_bind, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
    D_VU(v2_handle_bind, cid, 0, CID_MAX),
    D_U8(v2_handle_bind, rating, 0, 255),
    D_VU(v2_handle_bind, sim_type, 0, 0xFFFF),
    D_STR(v2_handle_bind, aircraft, C_TOKEN, 0, 16),
    D_STR(v2_handle_bind, real_name, C_TEXT, 0, 64),
};
/* HANDLE_UNBIND */
static const field f_unbind[] = {
    D_VU(v2_handle_unbind, handle, 1, V2_MAX_HANDLE),
    D_U64(v2_handle_unbind, session),
    D_U8(v2_handle_unbind, reason, 1, 4),
    D_U8(v2_handle_unbind, kind, 1, 3),
    D_VU(v2_handle_unbind, cid, 0, CID_MAX),
};
/* SESSION_NAME */
static const field f_name[] = {
    D_U64(v2_session_name, session),
    D_U8(v2_session_name, kind, 1, 3),
    D_STR(v2_session_name, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
};
/* PRESSURE_DELTA */
static const field f_pdelta[] = {
    D_VU(v2_pressure_delta, handle, 0, 0x1FFFFFu),
    D_I32(v2_pressure_delta, delta_ft, V2_PDELTA_MAX_FT),
};
/* GROUND */
static const field f_ground[] = {
    D_VU(v2_ground, handle, 0, 0x1FFFFFu),
    D_U8(v2_ground, known, 0, 1),
    D_I32(v2_ground, ground_ft, V2_GROUND_MAX_FT),
};
/* LABEL_SEARCH */
static const field f_search[] = {
    D_VU(v2_label_search, query_id, 0, 0xFFFFFFFFu),
    D_STR(v2_label_search, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
    D_U8(v2_label_search, max, 1, V2_MAX_CANDIDATES),
};
/* LABEL_RESULT */
static const field f_candidate[] = {
    D_U64(v2_candidate, session),
    D_U8(v2_candidate, kind, 1, 3),
    D_VU(v2_candidate, distance_dnm, 0, 0xFFFFFFFFu),
    D_STR(v2_candidate, label, C_LABEL, V2_LABEL_MIN, V2_LABEL_MAX),
};
static const list_desc l_candidate = {OFF(v2_label_result, count), sizeof(v2_candidate), f_candidate,
                                      NF(f_candidate)};
static const field f_result[] = {
    D_VU(v2_label_result, query_id, 0, 0xFFFFFFFFu),
    D_LIST(v2_label_result, c, 0, V2_MAX_CANDIDATES, l_candidate),
};
/* TEXT */
static const field f_text[] = {
    D_U64(v2_text, from),
    D_DEST(v2_text, to, DEST_ALL),
    D_STR(v2_text, text, C_TEXT, 0, 4096),
};
/* QUERY, REPLY */
static const field f_arg[] = {{"arg", F_STR, C_TEXT, 0, 0, 4096, NULL}};
static const list_desc l_qargs = {OFF(v2_query, argc), sizeof(slice), f_arg, 1};
static const field f_query[] = {
    D_U64(v2_query, from),
    D_DEST(v2_query, to, DEST_ALL),
    D_U8(v2_query, kind, 0, V2_Q_KIND_COUNT - 1),
    D_STR(v2_query, name, C_TOKEN, 0, 16),
    D_U64(v2_query, target),
    D_LIST(v2_query, argv, 0, V2_MAX_ARGS, l_qargs),
};
/* PLANE_INFO_REQUEST */
static const field f_pir[] = {
    D_U64(v2_plane_info_request, from),
    D_U64(v2_plane_info_request, to),
};
/* PLANE_INFO */
static const field f_pair[] = {
    D_STR(v2_pair, key, C_KEY, 1, 16),
    D_STR(v2_pair, value, C_TEXT, 0, 128),
};
static const list_desc l_pair = {OFF(v2_plane_info, count), sizeof(v2_pair), f_pair, NF(f_pair)};
static const field f_plane_info[] = {
    D_U64(v2_plane_info, from),
    D_U64(v2_plane_info, to),
    D_LIST(v2_plane_info, p, 0, V2_MAX_PAIRS, l_pair),
};
/* ATIS */
static const field f_atis[] = {
    D_U64(v2_atis, from),
    D_U64(v2_atis, to),
    D_U8(v2_atis, part, 1, 5),
    D_STR(v2_atis, value, C_TEXT, 0, 1024),
};
/* ATC_CONFIG */
static const field f_freq[] = {{"freq_khz", F_VU, 0, 0, 1, V2_MAX_FREQ_KHZ, NULL}};
static const list_desc l_freq = {OFF(v2_atc_config, nfreq), sizeof(uint32_t), f_freq, 1};
static const field f_atc_config[] = {
    D_U64(v2_atc_config, from),
    D_U8(v2_atc_config, facility, 0, 6),
    D_VU(v2_atc_config, range_nm, 0, 0xFFFF),
    D_LIST(v2_atc_config, freq_khz, 0, V2_MAX_FREQS, l_freq),
};
/* VIS_CENTER */
static const field f_vis_center[] = {
    D_U64(v2_vis_center, from),
    D_U8(v2_vis_center, index, 0, 15),
    D_I32(v2_vis_center, lat_e7, LAT_MAX),
    D_I32(v2_vis_center, lon_e7, LON_MAX),
};
/* SECTOR_CLAIM / RELEASE / RESULT */
static const field f_sector_claim[] = {
    D_STR(v2_sector_claim, sector, C_TOKEN, 1, 32),
    D_U8(v2_sector_claim, facility, 0, 6),
    D_VU(v2_sector_claim, freq_khz, 0, V2_MAX_FREQ_KHZ),
};
static const field f_sector_release[] = {
    D_STR(v2_sector_release, sector, C_TOKEN, 1, 32),
};
static const field f_sector_result[] = {
    D_STR(v2_sector_result, sector, C_TOKEN, 1, 32),
    D_U8(v2_sector_result, result, 1, 5),
    D_U64(v2_sector_result, term),
    D_U64(v2_sector_result, owner),
    D_STR(v2_sector_result, message, C_TEXT, 0, 256),
};
/* HANDOFF, POINTOUT */
static const field f_handoff[] = {
    D_U8(v2_handoff, op, 1, 4),
    D_U64(v2_handoff, from),
    D_U64(v2_handoff, to),
    D_U64(v2_handoff, target),
};
static const field f_pointout[] = {
    D_U64(v2_pointout, from),
    D_U64(v2_pointout, to),
    D_U64(v2_pointout, target),
};
/* ATC_DATA */
static const field f_atc_arg[] = {{"arg", F_STR, C_TEXT, 0, 0, 1024, NULL}};
static const list_desc l_atc_args = {OFF(v2_atc_data, argc), sizeof(slice), f_atc_arg, 1};
static const field f_atc_data[] = {
    D_U64(v2_atc_data, from),
    D_DEST(v2_atc_data, to, DEST_ALL),
    D_U8(v2_atc_data, op, 1, V2_ATC_OP_COUNT - 1),
    D_FLAGS(v2_atc_data, flags, V2_ATC_FSD_PC),
    D_U64(v2_atc_data, target),
    D_LIST(v2_atc_data, argv, 0, V2_MAX_ATC_ARGS, l_atc_args),
};
/* SQUAWK_ASSIGN */
static const field f_squawk[] = {
    D_U64(v2_squawk_assign, from),
    D_U64(v2_squawk_assign, to),
    D_U16(v2_squawk_assign, code, 0, 07777),
    D_FLAGS(v2_squawk_assign, flags, V2_SQUAWK_FORCE),
};
/* FLIGHT_PLAN */
#define D_PLAN(m, hi) {"plan." #m, F_STR, C_TEXT, \
    (unsigned short)(offsetof(v2_flight_plan, plan) + offsetof(v2_plan, m)), 0, hi, NULL}
static const field f_fp[] = {
    D_U8(v2_flight_plan, op, 1, 3),
    D_U64(v2_flight_plan, from),
    D_DEST(v2_flight_plan, to, DEST_SERVER_OR_SESSION | V2_DEST_BIT(V2_DEST_ALL_ATC) |
                                   V2_DEST_BIT(V2_DEST_ATC_NEARBY)),
    D_U64(v2_flight_plan, subject),
    D_VU(v2_flight_plan, revision, 0, 0xFFFFFFFFu),
    D_PLAN(rules, 4),
    D_PLAN(aircraft, 64),
    D_PLAN(tas, 8),
    D_PLAN(dep, 8),
    D_PLAN(dep_time, 8),
    D_PLAN(act_dep_time, 8),
    D_PLAN(alt, 16),
    D_PLAN(dest, 8),
    D_PLAN(hrs_enroute, 4),
    D_PLAN(min_enroute, 4),
    D_PLAN(hrs_fuel, 4),
    D_PLAN(min_fuel, 4),
    D_PLAN(alternate, 8),
    D_PLAN(remarks, 1024),
    D_PLAN(route, 2048),
};
static const field f_fp_query[] = {
    D_U64(v2_fp_query, from),
    D_U64(v2_fp_query, subject),
};
/* METAR */
static const field f_metar_request[] = {
    D_U64(v2_metar_request, from),
    D_STR(v2_metar_request, station, C_TOKEN, 1, 8),
};
static const field f_metar[] = {
    D_STR(v2_metar, station, C_TOKEN, 0, 8),
    D_STR(v2_metar, text, C_TEXT, 0, 1024),
};
/* P2P */
static const field f_device_key[] = {
    D_FIX(v2_device_key, key, V2_KEY_LEN),
    D_STR(v2_device_key, name, C_TEXT, 0, 32),
    D_FIX(v2_device_key, proof, V2_SIG_LEN),
};
static const field f_device_key_result[] = {
    D_U8(v2_device_key_result, result, 0, V2_EC_MAX),
    D_FIX(v2_device_key_result, key, V2_KEY_LEN),
};
static const field f_p2p_prefs[] = {
    D_U8(v2_p2p_prefs, mode, 0, 2),
    D_STR(v2_p2p_prefs, group, C_TOKEN, 0, V2_P2P_GROUP_MAX),
};
static const field f_ticket_request[] = {
    D_U64(v2_ticket_request, peer),
};
static const field f_ticket[] = {
    D_U64(v2_ticket, ticket_id),
    D_U32(v2_ticket, not_before),
    D_U32(v2_ticket, not_after),
    D_U64(v2_ticket, session_a),
    D_FIX(v2_ticket, key_a, V2_KEY_LEN),
    D_U64(v2_ticket, session_b),
    D_FIX(v2_ticket, key_b, V2_KEY_LEN),
    D_VU64(v2_ticket, allowed),
    D_FIX(v2_ticket, sig, V2_SIG_LEN),
};
static const field f_ticket_revoke[] = {
    D_U64(v2_ticket_revoke, ticket_id),
    D_U8(v2_ticket_revoke, reason, 0, 5),
};
static const field f_net_addr[] = {
    D_U8(v2_net_addr, family, 4, 6),
    D_BYTES(v2_net_addr, addr, 4, 16),
    D_U16(v2_net_addr, port, 1, 0xFFFF),
};
static const list_desc l_net_addr = {OFF(v2_rendezvous, count), sizeof(v2_net_addr), f_net_addr, NF(f_net_addr)};
static const field f_rendezvous[] = {
    D_U64(v2_rendezvous, ticket_id),
    D_LIST(v2_rendezvous, a, 0, V2_MAX_NET_ADDRS, l_net_addr),
};
/* TUNNEL */
static const field f_tunnel[] = {
    D_FLAGS(v2_tunnel, flags, V2_TUNNEL_HEADER | V2_TUNNEL_HAS_BODY),
    D_U64(v2_tunnel, from),
    D_DEST(v2_tunnel, to, DEST_ALL),
    D_STR(v2_tunnel, tag, C_TOKEN, 0, 3),
    D_STR(v2_tunnel, body, C_LINE, 0, 4096),
};

static const field f_peer_status[] = {
    D_U64(v2_peer_status, ticket_id),
    D_U8(v2_peer_status, path, 0, 3),
};
static const field f_peer_sample[] = {
    D_U64(v2_peer_sample, ticket_id),
    D_BYTES(v2_peer_sample, state, 6, 101),
};
static const field f_user_block[] = {
    D_U64(v2_user_block, subject),
    D_U8(v2_user_block, block, 0, 1),
};
/* RADIO_SET */
static const field f_radio[] = {
    D_U8(v2_radio, index, 0, V2_MAX_RADIOS - 1),
    D_VU(v2_radio, freq_khz, 1, V2_MAX_FREQ_KHZ),
    D_FLAGS(v2_radio, flags, V2_RADIO_RX | V2_RADIO_TX),
    D_U8(v2_radio, group, 0, V2_MAX_RADIOS),
    D_BYTES(v2_radio, sites, 0, V2_MAX_SITES),
};
static const list_desc l_radio = {OFF(v2_radio_set, count), sizeof(v2_radio), f_radio, NF(f_radio)};
static const field f_radio_set[] = {
    D_U8(v2_radio_set, gen, 0, 255),
    D_LIST(v2_radio_set, r, 0, V2_MAX_RADIOS, l_radio),
};
/* SITE_SET */
static const field f_site[] = {
    D_U8(v2_site, id, 0, 255),
    D_I32(v2_site, lat_e7, LAT_MAX),
    D_I32(v2_site, lon_e7, LON_MAX),
    D_I32(v2_site, height_ft, V2_SITE_HEIGHT_MAX_FT),
    D_U8(v2_site, ref, V2_SITE_MSL, V2_SITE_AGL),
};
static const list_desc l_site = {OFF(v2_site_set, count), sizeof(v2_site), f_site, NF(f_site)};
static const field f_site_set[] = {
    D_LIST(v2_site_set, s, 0, V2_MAX_SITES, l_site),
};
/* VOICE_STATE, VOICE_TALK, VOICE_MUTE */
static const field f_voice_state[] = {
    D_U8(v2_voice_state, state, V2_VOICE_OFF, V2_VOICE_CUT),
    D_U8(v2_voice_state, max_radios, 0, V2_MAX_RADIOS),
    D_U8(v2_voice_state, max_sites, 0, V2_MAX_SITES),
    D_VU(v2_voice_state, seconds, 0, 0xFFFFFFFFu),
};
static const field f_voice_talk[] = {
    D_U16(v2_voice_talk, tx, 1, 0xFFFF),
    D_U64(v2_voice_talk, session),
    D_VU(v2_voice_talk, freq_khz, 1, V2_MAX_FREQ_KHZ),
    D_U8(v2_voice_talk, on, 0, 1),
};
static const field f_voice_mute[] = {
    D_U64(v2_voice_mute, session),
    D_VU(v2_voice_mute, minutes, 0, 0xFFFF),
    D_STR(v2_voice_mute, reason, C_TEXT, 0, 256),
};
/* LOOP_PUT, LOOP_DROP */
static const field f_loop_put[] = {
    D_U8(v2_loop_put, loop, 0, V2_MAX_LOOPS - 1),
    D_VU(v2_loop_put, freq_khz, 1, V2_MAX_FREQ_KHZ),
    D_BYTES(v2_loop_put, sites, 0, V2_MAX_SITES),
    D_VU(v2_loop_put, total, 1, V2_LOOP_MAX),
    D_VU(v2_loop_put, offset, 0, V2_LOOP_MAX - 1),
    D_BYTES(v2_loop_put, data, 1, V2_LOOP_CHUNK_MAX),
};
static const field f_loop_drop[] = {
    D_U8(v2_loop_drop, loop, 0, V2_MAX_LOOPS - 1),
};
/* SWEATBOX_* */
static const field f_sbx_command[] = {
    D_VU(v2_sweatbox_command, id, 1, 0xFFFFFFFFu),
    D_U64(v2_sweatbox_command, aircraft),
    D_STR(v2_sweatbox_command, line, C_TEXT, 1, V2_SBX_LINE_MAX),
};
static const field f_sbx_reply[] = {
    D_VU(v2_sweatbox_reply, id, 0, 0xFFFFFFFFu),
    D_U8(v2_sweatbox_reply, kind, V2_SBX_R_LINE, V2_SBX_R_COMMAND),
    D_U64(v2_sweatbox_reply, aircraft),
    D_STR(v2_sweatbox_reply, text, C_TEXT, 0, V2_SBX_LINE_MAX),
};
static const field f_sbx_file[] = {
    D_VU(v2_sweatbox_file, id, 0, 0xFFFFFFFFu),
    D_U8(v2_sweatbox_file, op, V2_SBX_OP_PUT, V2_SBX_OP_LIVE),
    D_U8(v2_sweatbox_file, kind, V2_SBX_F_AIRPORT, V2_SBX_F_PLACES),
    D_STR(v2_sweatbox_file, name, C_TEXT, 0, V2_SBX_FILENAME_MAX),
    D_VU(v2_sweatbox_file, total, 0, V2_SBX_NAVDATA_MAX), /* check_sbx_file: less for the other kinds */
    D_VU(v2_sweatbox_file, offset, 0, V2_SBX_NAVDATA_MAX),
    D_BYTES(v2_sweatbox_file, data, 0, V2_SBX_BODY_MAX),
};
static const field f_sbx_state[] = {
    D_BYTES(v2_sweatbox_state, body, 1, V2_SBX_BODY_MAX),
};

/* ---- cross-field rules --------------------------------------------------------- */

static int check_login(const void *u)
{
    const v2_login *m = u;
    if (m->auth == V2_AUTH_DEVICE)
        return m->secret.n == V2_KEY_LEN + V2_SIG_LEN;
    if (m->auth == V2_AUTH_RESUME)
        return m->secret.n >= 16 && m->secret.n <= 128;
    return 1;
}

static int check_ground(const void *u)
{
    const v2_ground *m = u;
    return m->known || m->ground_ft == 0;
}

static int check_query(const void *u)
{
    const v2_query *m = u;
    return (m->kind == V2_Q_OTHER) == (m->name.n > 0);
}

static int check_edge_list(const void *u)
{
    const v2_edge_list *m = u;
    return m->sig.n == 0 || m->sig.n == V2_SIG_LEN;
}

static int check_rendezvous(const void *u)
{
    const v2_rendezvous *m = u;
    size_t i;
    if (m->count > V2_MAX_NET_ADDRS)
        return 1; /* the list field reports V2_MSG_LENGTH; never read past a[] */
    for (i = 0; i < m->count; i++) {
        const v2_net_addr *a = &m->a[i];
        if (!((a->family == 4 && a->addr.n == 4) || (a->family == 6 && a->addr.n == 16)))
            return 0;
    }
    return 1;
}

static int check_p2p_prefs(const void *u)
{
    const v2_p2p_prefs *m = u;
    return m->mode != V2_P2P_GROUP || m->group.n > 0;
}

/* No byte twice. What is wrong with the slice itself its field reports. */
static int distinct_bytes(slice s)
{
    uint32_t seen[8] = {0};
    size_t i;
    if (s.p == NULL)
        return 1;
    for (i = 0; i < s.n && i < 256u; i++) {
        unsigned c = (unsigned char)s.p[i];
        uint32_t bit = (uint32_t)1 << (c & 31u);
        if (seen[c >> 5] & bit)
            return 0;
        seen[c >> 5] |= bit;
    }
    return 1;
}

static int check_radio_set(const void *u)
{
    const v2_radio_set *m = u;
    uint32_t seen = 0;
    size_t i;
    if (m->count > V2_MAX_RADIOS)
        return 1; /* as in check_rendezvous */
    for (i = 0; i < m->count; i++) {
        const v2_radio *r = &m->r[i];
        if (r->index >= V2_MAX_RADIOS || (seen >> r->index & 1u) || !distinct_bytes(r->sites))
            return 0;
        seen |= (uint32_t)1 << r->index;
    }
    return 1;
}

static int check_site_set(const void *u)
{
    const v2_site_set *m = u;
    char id[V2_MAX_SITES];
    size_t i;
    if (m->count > V2_MAX_SITES)
        return 1;
    for (i = 0; i < m->count; i++) {
        if (m->s[i].ref == V2_SITE_AGL && m->s[i].height_ft < 0)
            return 0;
        id[i] = (char)m->s[i].id;
    }
    return distinct_bytes(slice_make(id, m->count));
}

static int check_loop_put(const void *u)
{
    const v2_loop_put *m = u;
    if (m->data.n > V2_LOOP_CHUNK_MAX)
        return 1;
    return (uint64_t)m->offset + m->data.n <= m->total && distinct_bytes(m->sites);
}

static int check_sbx_file(const void *u)
{
    const v2_sweatbox_file *m = u;
    if (m->total > v2_sbx_file_max(m->kind))
        return 0;
    if (m->op == V2_SBX_OP_GET)
        return m->total == 0 && m->offset == 0 && m->data.n == 0;
    return m->offset <= m->total && m->data.n <= m->total - m->offset;
}

static int check_tunnel(const void *u)
{
    const v2_tunnel *m = u;
    if (!(m->flags & V2_TUNNEL_HAS_BODY) && m->body.n != 0)
        return 0;
    if (m->flags & V2_TUNNEL_HEADER)
        return m->tag.n >= 1;
    /* raw mode: the whole (non-empty) line is the body, addressed to the server */
    return m->tag.n == 0 && (m->flags & V2_TUNNEL_HAS_BODY) && m->body.n > 0 && m->to.kind == V2_DEST_SERVER;
}

/* ---- the catalog ----------------------------------------------------------------- */

#define MSG(t, d, f, chk) {V2_MSG_##t, #t, V2_DIR_##d, f, NF(f), chk}
static const msg_desc CATALOG[] = {
    MSG(SERVER_INFO, S2C, f_server_info, NULL),
    MSG(CLIENT_INFO, C2S, f_client_info, NULL),
    MSG(LOGIN, C2S, f_login, check_login),
    MSG(LOGIN_RESULT, S2C, f_login_result, NULL),
    MSG(RESUME_TOKEN, S2C, f_resume_token, NULL),
    MSG(LOGOFF, C2S, f_logoff, NULL),
    MSG(SERVER_NOTICE, S2C, f_notice, NULL),
    MSG(ERROR, S2C, f_error, NULL),
    MSG(KILL, BOTH, f_kill, NULL),
    MSG(EDGE_LIST, S2C, f_edge_list, check_edge_list),
    MSG(LABEL_SET, BOTH, f_label_set, NULL),
    MSG(LANGUAGE, BOTH, f_language, NULL),
    MSG(SERVER_AWAY, BOTH, f_away, NULL),
    MSG(HANDLE_BIND, S2C, f_bind, NULL),
    MSG(HANDLE_UNBIND, S2C, f_unbind, NULL),
    MSG(LABEL_SEARCH, C2S, f_search, NULL),
    MSG(LABEL_RESULT, S2C, f_result, NULL),
    MSG(SESSION_NAME, S2C, f_name, NULL),
    MSG(PRESSURE_DELTA, BOTH, f_pdelta, NULL),
    MSG(GROUND, BOTH, f_ground, check_ground),
    MSG(TEXT, BOTH, f_text, NULL),
    MSG(QUERY, BOTH, f_query, check_query),
    MSG(REPLY, BOTH, f_query, check_query),
    MSG(PLANE_INFO_REQUEST, BOTH, f_pir, NULL),
    MSG(PLANE_INFO, BOTH, f_plane_info, NULL),
    MSG(ATIS, BOTH, f_atis, NULL),
    MSG(ATC_CONFIG, BOTH, f_atc_config, NULL),
    MSG(VIS_CENTER, C2S, f_vis_center, NULL),
    MSG(SECTOR_CLAIM, C2S, f_sector_claim, NULL),
    MSG(SECTOR_RELEASE, C2S, f_sector_release, NULL),
    MSG(SECTOR_RESULT, S2C, f_sector_result, NULL),
    MSG(HANDOFF, BOTH, f_handoff, NULL),
    MSG(POINTOUT, BOTH, f_pointout, NULL),
    MSG(ATC_DATA, BOTH, f_atc_data, NULL),
    MSG(SQUAWK_ASSIGN, BOTH, f_squawk, NULL),
    MSG(FLIGHT_PLAN, BOTH, f_fp, NULL),
    MSG(FLIGHT_PLAN_QUERY, C2S, f_fp_query, NULL),
    MSG(METAR_REQUEST, C2S, f_metar_request, NULL),
    MSG(METAR, S2C, f_metar, NULL),
    MSG(DEVICE_KEY_REGISTER, C2S, f_device_key, NULL),
    MSG(DEVICE_KEY_RESULT, S2C, f_device_key_result, NULL),
    MSG(P2P_PREFS, C2S, f_p2p_prefs, check_p2p_prefs),
    MSG(PEER_TICKET_REQUEST, C2S, f_ticket_request, NULL),
    MSG(PEER_TICKET, S2C, f_ticket, NULL),
    MSG(PEER_TICKET_REVOKE, S2C, f_ticket_revoke, NULL),
    MSG(RENDEZVOUS, BOTH, f_rendezvous, check_rendezvous),
    MSG(PEER_STATUS, C2S, f_peer_status, NULL),
    MSG(PEER_SAMPLE, C2S, f_peer_sample, NULL),
    MSG(USER_BLOCK, C2S, f_user_block, NULL),
    MSG(RADIO_SET, C2S, f_radio_set, check_radio_set),
    MSG(SITE_SET, C2S, f_site_set, check_site_set),
    MSG(VOICE_STATE, S2C, f_voice_state, NULL),
    MSG(VOICE_TALK, S2C, f_voice_talk, NULL),
    MSG(VOICE_MUTE, C2S, f_voice_mute, NULL),
    MSG(LOOP_PUT, C2S, f_loop_put, check_loop_put),
    MSG(LOOP_DROP, C2S, f_loop_drop, NULL),
    MSG(SWEATBOX_COMMAND, C2S, f_sbx_command, NULL),
    MSG(SWEATBOX_REPLY, S2C, f_sbx_reply, NULL),
    MSG(SWEATBOX_FILE, BOTH, f_sbx_file, check_sbx_file),
    MSG(SWEATBOX_STATE, S2C, f_sbx_state, NULL),
    MSG(TUNNEL, BOTH, f_tunnel, check_tunnel),
};
#define NCATALOG (sizeof CATALOG / sizeof CATALOG[0])

static const msg_desc *find(uint32_t type)
{
    size_t i;
    for (i = 0; i < NCATALOG; i++)
        if (CATALOG[i].type == type)
            return &CATALOG[i];
    return NULL;
}

const char *v2_msg_name(uint32_t type)
{
    const msg_desc *d = find(type);
    return d ? d->name : NULL;
}

int v2_msg_known(uint32_t type) { return find(type) != NULL; }

int v2_msg_direction(uint32_t type)
{
    const msg_desc *d = find(type);
    return d ? d->dir : 0;
}

uint32_t v2_msg_type_at(size_t i) { return i < NCATALOG ? CATALOG[i].type : 0; }

const char *v2_status_name(int status)
{
    switch (status) {
    case V2_MSG_OK: return "OK";
    case V2_MSG_TRUNCATED: return "TRUNCATED";
    case V2_MSG_LENGTH: return "LENGTH";
    case V2_MSG_CHARSET: return "CHARSET";
    case V2_MSG_VARINT: return "VARINT";
    case V2_MSG_RANGE: return "RANGE";
    case V2_MSG_UNKNOWN: return "UNKNOWN";
    case V2_MSG_TOO_BIG: return "TOO_BIG";
    case V2_MSG_NOSPACE: return "NOSPACE";
    default: return "?";
    }
}

const char *v2_error_name(int code)
{
    static const char *const LOW[] = {
        "OK", "CALLSIGN_IN_USE", "LABEL_INVALID", "ALREADY_LOGGED_IN", "SYNTAX", "SOURCE_INVALID",
        "AUTH_FAILED", "NO_SUCH_SESSION", "NO_FLIGHT_PLAN", "NO_WEATHER", "VERSION", "RATING_TOO_HIGH",
        "SERVER_FULL", "SUSPENDED", "NOT_AUTHORIZED", "POSITION_NOT_ALLOWED", "SOFTWARE", "AUTH_TIMEOUT"};
    static const char *const HIGH[] = {"RATE_LIMITED", "UNKNOWN_MESSAGE", "TOO_LARGE", "AMBIGUOUS_LABEL",
                                       "SECTOR_TAKEN", "UNAVAILABLE", "RESUME_EXPIRED", "TICKET_INVALID",
                                       "P2P_REFUSED", "INTERNAL"};
    if (code >= 0 && code <= V2_EC_AUTH_TIMEOUT)
        return LOW[code];
    if (code >= V2_EC_RATE_LIMITED && code <= V2_EC_MAX)
        return HIGH[code - V2_EC_RATE_LIMITED];
    return NULL;
}

/* ---- character classes --------------------------------------------------------- */

int v2_label_valid(slice s)
{
    size_t i;
    if (s.n < V2_LABEL_MIN || s.n > V2_LABEL_MAX)
        return 0;
    for (i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return 0;
    }
    return !slice_eq_cstr(s, "SERVER") && !slice_eq_cstr(s, "CLIENT") && !slice_eq_cstr(s, "FP");
}

int v2_text_valid(slice s)
{
    const unsigned char *p = (const unsigned char *)s.p;
    size_t i = 0, n = s.n;
    while (i < n) {
        unsigned char c = p[i];
        uint32_t cp;
        size_t need, k;
        if (c < 0x80) {
            if (c < 0x20 || c == 0x7F)
                return 0;
            i++;
            continue;
        }
        if ((c & 0xE0) == 0xC0) {
            need = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            need = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            need = 3;
            cp = c & 0x07u;
        } else {
            return 0;
        }
        if (n - i <= need)
            return 0;
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        if ((need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) || (need == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += need + 1;
    }
    return 1;
}

static int class_ok(int cls, slice s)
{
    size_t i;
    switch (cls) {
    case C_TEXT: return v2_text_valid(s);
    case C_LABEL: return v2_label_valid(s);
    case C_TOKEN:
        for (i = 0; i < s.n; i++) {
            unsigned char c = (unsigned char)s.p[i];
            if (c < 0x21 || c > 0x7E || c == ':')
                return 0;
        }
        return 1;
    case C_KEY:
        for (i = 0; i < s.n; i++) {
            char c = s.p[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                return 0;
        }
        return 1;
    default: /* C_LINE */
        for (i = 0; i < s.n; i++)
            if (s.p[i] == '\r' || s.p[i] == '\n' || s.p[i] == '\0')
                return 0;
        return 1;
    }
}

/* ---- varints ------------------------------------------------------------------- */

size_t v2_msg_varint_len(uint64_t v)
{
    size_t n = 1;
    while (v >= 0x80) {
        v >>= 7;
        n++;
    }
    return n;
}

void v2_msg_put_varint(buf *b, uint64_t v)
{
    char tmp[10];
    size_t n = 0;
    while (v >= 0x80) {
        tmp[n++] = (char)(0x80u | (unsigned)(v & 0x7Fu));
        v >>= 7;
    }
    tmp[n++] = (char)v;
    buf_put(b, tmp, n);
}

int v2_msg_get_varint(const unsigned char *p, size_t n, size_t *i, uint64_t *out)
{
    uint64_t v = 0;
    unsigned shift = 0;
    size_t k = *i;
    for (;;) {
        unsigned char c;
        if (k >= n)
            return V2_MSG_TRUNCATED;
        c = p[k++];
        if (shift == 63 && c > 1)
            return V2_MSG_VARINT; /* more than 64 bits */
        v |= (uint64_t)(c & 0x7Fu) << shift;
        if (!(c & 0x80u)) {
            /* minimal: a final zero byte is only allowed as the first byte */
            if (c == 0 && k - *i > 1)
                return V2_MSG_VARINT;
            break;
        }
        shift += 7;
        if (shift > 63)
            return V2_MSG_VARINT;
    }
    *i = k;
    *out = v;
    return V2_MSG_OK;
}

/* ---- decode ------------------------------------------------------------------------ */

typedef struct {
    const unsigned char *p;
    size_t n, i;
} rd;

static int rd_fixed(rd *r, size_t len, uint64_t *out)
{
    uint64_t v = 0;
    size_t k;
    if (r->n - r->i < len)
        return V2_MSG_TRUNCATED;
    for (k = 0; k < len; k++)
        v = (v << 8) | r->p[r->i + k];
    r->i += len;
    *out = v;
    return V2_MSG_OK;
}

static int rd_bytes(rd *r, size_t len, slice *out)
{
    if (r->n - r->i < len)
        return V2_MSG_TRUNCATED;
    *out = slice_make((const char *)r->p + r->i, len);
    r->i += len;
    return V2_MSG_OK;
}

static int dest_valid(const v2_dest *d, uint32_t allowed)
{
    size_t i;
    if (d->kind >= V2_DEST_KIND_COUNT || !(allowed & V2_DEST_BIT(d->kind)))
        return V2_MSG_RANGE;
    if (d->kind == V2_DEST_SESSION && d->session == V2_SESSION_NONE)
        return V2_MSG_RANGE;
    if (d->kind == V2_DEST_FREQUENCY) {
        if (d->nfreq < 1 || d->nfreq > V2_MAX_FREQS)
            return V2_MSG_LENGTH;
        for (i = 0; i < d->nfreq; i++)
            if (d->freq_khz[i] < 1 || d->freq_khz[i] > V2_MAX_FREQ_KHZ)
                return V2_MSG_RANGE;
    }
    return V2_MSG_OK;
}

static int dec_fields(rd *r, const field *f, size_t nf, char *base);

static int dec_field(rd *r, const field *f, char *base)
{
    void *at = base + f->off;
    uint64_t v;
    int st;
    switch (f->kind) {
    case F_U8:
    case F_FLAGS8:
        if ((st = rd_fixed(r, 1, &v)) != 0)
            return st;
        if (f->kind == F_U8 ? (v < f->min || v > f->max) : (v & ~(uint64_t)f->max) != 0)
            return V2_MSG_RANGE;
        *(uint8_t *)at = (uint8_t)v;
        return V2_MSG_OK;
    case F_U16:
        if ((st = rd_fixed(r, 2, &v)) != 0)
            return st;
        if (v < f->min || v > f->max)
            return V2_MSG_RANGE;
        *(uint16_t *)at = (uint16_t)v;
        return V2_MSG_OK;
    case F_U32:
        if ((st = rd_fixed(r, 4, &v)) != 0)
            return st;
        *(uint32_t *)at = (uint32_t)v;
        return V2_MSG_OK;
    case F_I32: {
        int32_t s;
        if ((st = rd_fixed(r, 4, &v)) != 0)
            return st;
        s = v >= 0x80000000u ? (int32_t)((int64_t)v - 0x100000000LL) : (int32_t)v;
        if (s > (int32_t)f->max || s < -(int32_t)f->max)
            return V2_MSG_RANGE;
        *(int32_t *)at = s;
        return V2_MSG_OK;
    }
    case F_U64:
        if ((st = rd_fixed(r, 8, &v)) != 0)
            return st;
        *(uint64_t *)at = v;
        return V2_MSG_OK;
    case F_VU:
        if ((st = v2_msg_get_varint(r->p, r->n, &r->i, &v)) != 0)
            return st;
        if (v < f->min || v > f->max)
            return V2_MSG_RANGE;
        *(uint32_t *)at = (uint32_t)v;
        return V2_MSG_OK;
    case F_VU64:
        return v2_msg_get_varint(r->p, r->n, &r->i, (uint64_t *)at);
    case F_STR:
    case F_BYTES: {
        slice s;
        if ((st = v2_msg_get_varint(r->p, r->n, &r->i, &v)) != 0)
            return st;
        if (v > f->max || v < f->min)
            return V2_MSG_LENGTH;
        if ((st = rd_bytes(r, (size_t)v, &s)) != 0)
            return st;
        if (f->kind == F_STR && !class_ok(f->cls, s))
            return V2_MSG_CHARSET;
        *(slice *)at = s;
        return V2_MSG_OK;
    }
    case F_FIX:
        return rd_bytes(r, f->max, (slice *)at);
    case F_DEST: {
        v2_dest *d = at;
        memset(d, 0, sizeof *d);
        if ((st = rd_fixed(r, 1, &v)) != 0)
            return st;
        d->kind = (uint8_t)v;
        if (d->kind >= V2_DEST_KIND_COUNT || !(f->max & V2_DEST_BIT(d->kind)))
            return V2_MSG_RANGE;
        if (d->kind == V2_DEST_SESSION) {
            if ((st = rd_fixed(r, 8, &d->session)) != 0)
                return st;
        } else if (d->kind == V2_DEST_FREQUENCY) {
            size_t k;
            if ((st = v2_msg_get_varint(r->p, r->n, &r->i, &v)) != 0)
                return st;
            if (v < 1 || v > V2_MAX_FREQS)
                return V2_MSG_LENGTH;
            d->nfreq = (uint8_t)v;
            for (k = 0; k < d->nfreq; k++) {
                if ((st = v2_msg_get_varint(r->p, r->n, &r->i, &v)) != 0)
                    return st;
                if (v < 1 || v > V2_MAX_FREQ_KHZ)
                    return V2_MSG_RANGE;
                d->freq_khz[k] = (uint32_t)v;
            }
        }
        return dest_valid(d, f->max);
    }
    default: { /* F_LIST */
        const list_desc *l = f->list;
        size_t k;
        if ((st = v2_msg_get_varint(r->p, r->n, &r->i, &v)) != 0)
            return st;
        if (v < f->min || v > f->max)
            return V2_MSG_LENGTH;
        *(uint8_t *)(base + l->count_off) = (uint8_t)v;
        for (k = 0; k < (size_t)v; k++)
            if ((st = dec_fields(r, l->f, l->nf, (char *)at + k * l->elem_size)) != 0)
                return st;
        return V2_MSG_OK;
    }
    }
}

static int dec_fields(rd *r, const field *f, size_t nf, char *base)
{
    size_t i;
    int st;
    for (i = 0; i < nf; i++)
        if ((st = dec_field(r, &f[i], base)) != 0)
            return st;
    return V2_MSG_OK;
}

void v2_msg_init(v2_msg *m, uint32_t type)
{
    memset(m, 0, sizeof *m);
    m->type = type;
}

int v2_msg_decode(slice in, v2_msg *out)
{
    rd r;
    uint64_t type;
    const msg_desc *d;
    int st;
    memset(out, 0, sizeof *out);
    if (in.n > V2_MSG_MAX)
        return V2_MSG_TOO_BIG;
    r.p = (const unsigned char *)in.p;
    r.n = in.n;
    r.i = 0;
    if ((st = v2_msg_get_varint(r.p, r.n, &r.i, &type)) != 0)
        return st;
    if (type == 0 || type > 0xFFFFFFFFu)
        return V2_MSG_RANGE;
    out->type = (uint32_t)type;
    d = find(out->type);
    if (d == NULL) {
        out->ext = slice_make(in.p + r.i, in.n - r.i);
        return V2_MSG_UNKNOWN;
    }
    if ((st = dec_fields(&r, d->f, d->nf, (char *)&out->u)) != 0)
        return st;
    if (d->check && !d->check(&out->u))
        return V2_MSG_RANGE;
    out->ext = slice_make(in.p + r.i, in.n - r.i);
    return V2_MSG_OK;
}

/* ---- encode ------------------------------------------------------------------------ */

/* The encoder writes through `wr`: with b == NULL it only validates and
 * counts, which is what v2_msg_check uses. */
typedef struct {
    buf *b;
    size_t n;
} wr;

static void w_put(wr *w, const void *p, size_t n)
{
    if (n == 0)
        return;
    if (w->b)
        buf_put(w->b, p, n);
    w->n += n;
}

static void w_varint(wr *w, uint64_t v)
{
    char tmp[10];
    size_t n = 0;
    while (v >= 0x80) {
        tmp[n++] = (char)(0x80u | (unsigned)(v & 0x7Fu));
        v >>= 7;
    }
    tmp[n++] = (char)v;
    w_put(w, tmp, n);
}

static void w_fixed(wr *w, uint64_t v, size_t len)
{
    char tmp[8];
    size_t k;
    for (k = 0; k < len; k++)
        tmp[k] = (char)(unsigned char)(v >> (8u * (len - 1u - k)));
    w_put(w, tmp, len);
}

static int enc_fields(wr *w, const field *f, size_t nf, const char *base);

static int enc_field(wr *w, const field *f, const char *base)
{
    const void *at = base + f->off;
    switch (f->kind) {
    case F_U8:
    case F_FLAGS8: {
        uint32_t v = *(const uint8_t *)at;
        if (f->kind == F_U8 ? (v < f->min || v > f->max) : (v & ~f->max) != 0)
            return V2_MSG_RANGE;
        w_fixed(w, v, 1);
        return V2_MSG_OK;
    }
    case F_U16: {
        uint32_t v = *(const uint16_t *)at;
        if (v < f->min || v > f->max)
            return V2_MSG_RANGE;
        w_fixed(w, v, 2);
        return V2_MSG_OK;
    }
    case F_U32: w_fixed(w, *(const uint32_t *)at, 4); return V2_MSG_OK;
    case F_I32: {
        int32_t v = *(const int32_t *)at;
        if (v > (int32_t)f->max || v < -(int32_t)f->max)
            return V2_MSG_RANGE;
        w_fixed(w, (uint32_t)v, 4);
        return V2_MSG_OK;
    }
    case F_U64: w_fixed(w, *(const uint64_t *)at, 8); return V2_MSG_OK;
    case F_VU: {
        uint32_t v = *(const uint32_t *)at;
        if (v < f->min || v > f->max)
            return V2_MSG_RANGE;
        w_varint(w, v);
        return V2_MSG_OK;
    }
    case F_VU64: w_varint(w, *(const uint64_t *)at); return V2_MSG_OK;
    case F_STR:
    case F_BYTES:
    case F_FIX: {
        slice s = *(const slice *)at;
        if (s.n > f->max || s.n < f->min)
            return V2_MSG_LENGTH;
        if (s.n && s.p == NULL)
            return V2_MSG_LENGTH;
        if (f->kind == F_STR && !class_ok(f->cls, s))
            return V2_MSG_CHARSET;
        if (f->kind != F_FIX)
            w_varint(w, s.n);
        w_put(w, s.p, s.n);
        return V2_MSG_OK;
    }
    case F_DEST: {
        const v2_dest *d = at;
        size_t k;
        int st = dest_valid(d, f->max);
        if (st != 0)
            return st;
        w_fixed(w, d->kind, 1);
        if (d->kind == V2_DEST_SESSION) {
            w_fixed(w, d->session, 8);
        } else if (d->kind == V2_DEST_FREQUENCY) {
            w_varint(w, d->nfreq);
            for (k = 0; k < d->nfreq; k++)
                w_varint(w, d->freq_khz[k]);
        }
        return V2_MSG_OK;
    }
    default: { /* F_LIST */
        const list_desc *l = f->list;
        uint32_t count = *(const uint8_t *)(base + l->count_off);
        size_t k;
        int st;
        if (count < f->min || count > f->max)
            return V2_MSG_LENGTH;
        w_varint(w, count);
        for (k = 0; k < count; k++)
            if ((st = enc_fields(w, l->f, l->nf, (const char *)at + k * l->elem_size)) != 0)
                return st;
        return V2_MSG_OK;
    }
    }
}

static int enc_fields(wr *w, const field *f, size_t nf, const char *base)
{
    size_t i;
    int st;
    for (i = 0; i < nf; i++)
        if ((st = enc_field(w, &f[i], base)) != 0)
            return st;
    return V2_MSG_OK;
}

static int enc_msg(wr *w, const v2_msg *m)
{
    const msg_desc *d = find(m->type);
    int st;
    if (d == NULL)
        return m->type == 0 ? V2_MSG_RANGE : V2_MSG_UNKNOWN;
    if (d->check && !d->check(&m->u))
        return V2_MSG_RANGE;
    if (m->ext.n && m->ext.p == NULL)
        return V2_MSG_LENGTH;
    w_varint(w, m->type);
    if ((st = enc_fields(w, d->f, d->nf, (const char *)&m->u)) != 0)
        return st;
    w_put(w, m->ext.p, m->ext.n);
    return w->n > V2_MSG_MAX ? V2_MSG_TOO_BIG : V2_MSG_OK;
}

int v2_msg_check(const v2_msg *m, size_t *len)
{
    wr w = {NULL, 0};
    int st = enc_msg(&w, m);
    if (len)
        *len = st == 0 ? w.n : 0;
    return st;
}

int v2_msg_encode(buf *b, const v2_msg *m)
{
    wr w;
    size_t start = b->len;
    int st;
    if (b->err)
        return V2_MSG_NOSPACE;
    /* Validate first, so nothing is appended on error. */
    if ((st = v2_msg_check(m, NULL)) != 0)
        return st;
    w.b = b;
    w.n = 0;
    (void)enc_msg(&w, m);
    if (b->err) {
        b->len = start;
        return V2_MSG_NOSPACE;
    }
    return V2_MSG_OK;
}

int v2_edge_host_put(char *out, size_t cap, const char *host)
{
    size_t n = strlen(host), i, six = memchr(host, ':', n) != NULL;
    if (n == 0 || n + 2u * six >= cap)
        return -1;
    if (six)
        *out++ = '[';
    for (i = 0; i < n; i++)
        *out++ = host[i] == ':' ? '-' : host[i];
    if (six)
        *out++ = ']';
    *out = '\0';
    return 0;
}

int v2_edge_host_get(char *out, size_t cap, slice host)
{
    size_t i;
    int six = host.n > 0 && host.p[0] == '[';
    if (six) {
        if (host.n < 4u || host.p[host.n - 1u] != ']')
            return -1;
        host = slice_make(host.p + 1, host.n - 2u);
    }
    if (host.n == 0 || host.n >= cap)
        return -1;
    for (i = 0; i < host.n; i++) {
        char c = host.p[i];
        if (six && !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '-' || c == '.'))
            return -1;
        out[i] = six && c == '-' ? ':' : c;
    }
    out[i] = '\0';
    return 0;
}
