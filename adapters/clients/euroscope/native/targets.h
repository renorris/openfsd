/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Addresses in EuroScope the glue uses, and the shapes of what is there.
 * ../tools/check.c checks them against the program, without Windows. */
#ifndef ES_TARGETS_H
#define ES_TARGETS_H

#include "client.h"

/* ---- shapes -------------------------------------------------------------- */

/* MSVC std::string (x86, release). For const& arguments only: a callee that
 * takes one by value would free our buffer. */
typedef struct {
    union {
        char buf[16];
        const char *ptr;
    } u;
    uint32_t size, cap;
} es_str;

typedef struct {
    double lon, lat;
    uint8_t valid, pad[7];
} es_coord;

/* A line split at ':'. text is owned: fields_free. */
typedef struct {
    char *text;
    char *f[200];
    int32_t n;
} es_fields;

typedef struct {
    void *obj, *ctl;
} es_shared;

typedef char es_check_str[sizeof(es_str) == 24 ? 1 : -1];
typedef char es_check_coord[sizeof(es_coord) == 24 ? 1 : -1];
#if defined(__i386__) || defined(_M_IX86)
typedef char es_check_fields[offsetof(es_fields, n) == 0x324 ? 1 : -1];
#endif

/* services of the factory */
enum {
    ES_POSITIONS = 0x30, ES_PLANS = 0x138, ES_CONTROLLERS = 0x178, ES_TARGETS_LIST = 0x180, ES_COMM = 0x1a8,
    ES_PLUGINS = 0x160, ES_ACTIVE = 0x200, ES_CHAT = 0x208, ES_STATE = 0x240
};
/* the session data (ES_CHAT): the program has asked its maker for a newer version */
enum { ES_CHAT_VERSION_ASKED = 0xb4 };
/* the connection state object */
enum { ES_ST_TYPE = 0x64, ES_ST_AUTH = 0x6a, ES_ST_CONN = 0x18c };
/* the connection description */
enum {
    ES_C_CALLSIGN = 0, ES_C_REALNAME = 0x18, ES_C_FACILITY = 0xc0, ES_C_RATING = 0xc4, ES_C_RANGE = 0xc8,
    ES_C_TOVATSIM = 0xcc, ES_C_ATIS2 = 0xd0, ES_C_ATIS3 = 0xe8, ES_C_ATIS4 = 0x100, ES_C_INPROC = 0x118
};
/* the connection state: a shift change is under way; a socket: its handle, its state */
enum { ES_ST_SHIFT = 0x6c, ES_SOCK_HANDLE = 0x38, ES_SOCK_STATE = 0x3c, ES_SOCK_FAILED = 3 };
enum { ES_KIND_SERVER = 1, ES_KIND_DIRECT = 2 };

/* ---- the table ------------------------------------------------------------ */

/* F(name): found by its first bytes, called only. H(name): the same, hooked, a pass.
 * Gates (client.h, "Gates and passes"): G0: never the original; G1: the original while
 * the adapter works; G2: harmless things go to the original always. */
#define ES_BYTES(F, H, G0, G1, G2) \
    F(factory) G1(connect_directly) G0(connect_simulator) G0(connect_proxy) G0(proxy_server) G0(reconnect) G0(reconnect_as) \
    G0(tcp_open) G1(save_last_session) G1(do_connect) H(disconnect) \
    F(target_position) F(plan_update) F(target_remove) F(plan_remove) \
    F(on_text) F(on_query) F(on_reply) F(on_handoff_offer) F(on_handoff_accept) F(on_pc) F(on_plan) \
    H(send_line) H(send_track) H(send_ho_cancel) H(send_ho_accept) \
    H(send_scratch) H(send_squawk) H(send_voice_type) H(send_text) H(send_freq_text) H(send_plan) H(send_amend) \
    H(send_position) G1(send_login) H(send_logoff) H(send_plane_request) H(send_atis_reply) \
    G2(settings_get_str) G2(settings_get_int) G1(dialog_load_last) F(dialog_init) \
    F(heard_ends_one) F(heard_begins_one) F(talking_ends_one) F(talking_begins_one)

/* S(name, string, back, prologue): found through a string it uses; all hooked, S0 as G0. */
#define P8 "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 08"
#define P4 "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 51"
#define PX "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50"
#define ES_STRINGS(S, S0) \
    S(send_drop, " release\r\n", 320, PX) \
    S(send_handoff, "$HO%s:%s:%s\r\n", 121, P8) \
    S(send_pointout, "#PC%s:%s:CCP:PT:%s\r\n", 121, P8) \
    S(send_final_alt, "$CQ%s:@94835:FA:%s:%d\r\n", 121, P8) \
    S(send_temp_alt, "$CQ%s:@94835:TA:%s:%d\r\n", 121, P8) \
    S(send_atc_chat, ":@49999:", 151, PX) \
    S(send_plan_request, ":SERVER:FP:", 151, PX) \
    S(send_who_has, ":@94835:WH:", 151, PX) \
    S(send_name_query, "$CQ%s:%s:RN\r\n", 118, PX) \
    S0(status_download, "Selected server URL: ", 1240, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 74 03 00 00")

/* C(name, from, at, begins): the call at `at` bytes into an earlier target goes there. */
#define ES_CALLS(C) \
    C(notify, connect_directly, 311, "56 57 8B B9 B4 05 00 00 8B 37") \
    C(message, connect_directly, 129, "55 8B EC") \
    C(fields_split, on_query, 142, "55 8B EC") \
    C(fields_free, on_query, 5914, "6A 01 FF 31 E8 ?? ?? ?? ?? 83 C4 08") \
    C(plan_ctor, on_plan, 57, "55 8B EC") \
    C(plan_load, on_plan, 169, "55 8B EC") \
    C(plan_dtor, on_plan, 340, "55 8B EC") \
    C(plan_changed, on_plan, 262, "55 8B EC") \
    C(plan_name, on_reply, 1751, "55 8B EC") \
    C(own_callsign, send_amend, 74, "55 8B EC") \
    C(string_assign, tcp_open, 31, "55 8B EC")

/* A(name, one): what tells every plug-in stands right behind what tells one, which is found by its bytes. */
#define ES_BEHIND "55 8B EC 56 57 8B F9 8B 77 3C 83 EE 01 78 23"
#define ES_ALL(A) \
    A(heard_ends, heard_ends_one) A(heard_begins, heard_begins_one) A(talking_ends, talking_ends_one) A(talking_begins, talking_begins_one)

#define ES_EXTERN(n) extern void *a_##n;
#define ES_EXTERN_A(n, one) ES_EXTERN(n)
#define ES_EXTERN_S(n, a, b, c) ES_EXTERN(n)
#define ES_EXTERN_C(n, a, b, c) ES_EXTERN(n)
ES_BYTES(ES_EXTERN, ES_EXTERN, ES_EXTERN, ES_EXTERN, ES_EXTERN)
ES_STRINGS(ES_EXTERN_S, ES_EXTERN_S)
ES_CALLS(ES_EXTERN_C)
ES_ALL(ES_EXTERN_A)
extern void *a_dialog_show, *a_atis_connect, *a_sink, *a_on_coord, *a_settings_set_int, *a_settings_set_str;

extern const oan_target es_targets[];
extern const size_t es_ntargets;

#endif
