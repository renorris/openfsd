/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* Written by tools/gentargets.py from the 1.3.0 program; checked by tools/check.sh. */
#include "vrc.h"

/* A pass needs a place for its original; these two are never called, whatever happens. */
static oan_fn o_never;

static const oan_step s_get_string[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 08 56 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8B 75 08 89 75 F0 8D 45 0C C7 45 FC 00 00 00 00 50 83 E9 80 E8 ?? ?? ?? ?? 50", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_get_int[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 56 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 00 00 00 00 50 83 C1 70 E8 ?? ?? ?? ?? 8B 4D", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_set_string[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 01 00 00 00 50 83 E9 80 E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_set_int[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 00 00 00 00 50 83 C1 70 E8 ?? ?? ?? ?? 8B 4D 20 89 08 8B 4D", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_set_dirty[] = {{OAN_S_CODE, "8A 44 24 04 88 41 38 8B 0D ?? ?? ?? ?? E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_token[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 8C 02 00 00 A1", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_server_list[] = {{OAN_S_CODE, "51 8D 04 24 C7 05 ?? ?? ?? ?? 00 00 00 00 50 6A", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_version_check[] = {{OAN_S_CODE, "51 8D 04 24 50 6A 00 51 68 ?? ?? ?? ?? 6A 00 6A", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_connect_dialog[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 0C 02 00 00 A1", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_title[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 68 01 00 00 A1 ?? ?? ?? ?? 33 C5 89 45 F0 56 57 50 8D 45 F4 64 A3 00 00 00 00 8B F1 0F 57 C0 C7 85", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_chooser[] = {{OAN_S_CODE, "55 6A 00 68 ?? ?? ?? ?? 6A 00 6A 65 FF 35", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_radio_text[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 14 53 56 57 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 89 4D E4 83 7D 18 00 C7", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_purge_aircraft[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 68 A1 ?? ?? ?? ?? 33 C5 89 45 F0 56 57 50 8D 45 F4 64 A3 00 00 00 00 8B F1 89 75 A8 C7", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_purge_controllers[] = {{OAN_S_CODE, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 28 56 57 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8B F1 89 75 E0 33 FF C7 45", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_connect[] = {{OAN_S_CODE, "81 EC 1C 01 00 00 A1 ?? ?? ?? ?? 33 C4 89 84 24", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_disconnect[] = {{OAN_S_CODE, "56 8B 74 24 08 8B 86 F4 01 00 00 83 F8 03 75 73", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_wire[] = {{OAN_S_CODE, "81 EC 04 04 00 00 A1 ?? ?? ?? ?? 33 C4 89 84 24 00 04 00 00 56 8B B4 24 0C 04 00 00", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_amend[] = {{OAN_S_CODE, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 76 02 8B 09 8B 44 24 0C FF 70 38 FF 70 34 FF", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ho_accept[] = {{OAN_S_CODE, "56 57 8B 7C 24 0C 83 BF A8 00 00 00 0F 8D B7 94 00 00 00 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ho_cancel[] = {{OAN_S_CODE, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 FF 74 24 0C 68 ?? ?? ?? ?? FF 74", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_newinfo[] = {{OAN_S_CODE, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 50 68 ?? ?? ?? ?? 51", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_strip[] = {{OAN_S_CODE, "53 8B 5C 24 18 57 8B 7C 24 0C 83 BF A8 00 00 00", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_query[] = {{OAN_S_CODE, "8B 44 24 08 83 F8 08 77 2F FF 24 85", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_own_position[] = {{OAN_S_CODE, "56 57 8B 7C 24 0C 83 BF A8 00 00 00 0F 8D 8F 94 00 00 00 76", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_relief[] = {{OAN_S_CODE, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 76 02 8B 09 80 7C 24 08 00 B8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_help[] = {{OAN_S_CODE, "8B 54 24 04 80 7C 24 08 00 8D 82 94 00 00 00 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_reply[] = {{OAN_S_CODE, "8B 44 24 08 48 83 F8 06 0F 87 ?? ?? ?? ?? FF 24", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_atis[] = {{OAN_S_CODE, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 8A 44 24 0C 76 02 8B", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ping[] = {{OAN_S_CODE, "83 EC 08 8D 04 24 50 E8 ?? ?? ?? ?? 8B 4C 24 10", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_freq_text[] = {{OAN_S_CODE, "53 8B 5C 24 0C 55 8B 6C 24 14 85 DB 74 73 56 57", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_centre[] = {{OAN_S_CODE, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 F2 0F 10 44 24 14 83", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_shared[] = {{OAN_S_CODE, "83 7C 24 08 00 8B 54 24 04 8D 8A 94 00 00 00 74", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_identify[] = {{OAN_S_CODE, "8B 4C 24 08 85 C9 74 25 8B 54 24 04 83 BA A8 00", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_track[] = {{OAN_S_CODE, "8B 4C 24 10 8B 44 24 04 83 F9 05 0F 87", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ver[] = {{OAN_S_CODE, "8B 4C 24 04 8B 54 24 08 8D 81 94 00 00 00 85 D2", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ho_request[] = {{OAN_S_STRING, "$HO%s:%s:%s\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_ob[] = {{OAN_S_STRING, "$OB%s:%s\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_kill[] = {{OAN_S_STRING, "$!!%s:%s:%s\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_metar[] = {{OAN_S_STRING, "$AX%s:SERVER:METAR:%s\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_plane_request[] = {{OAN_S_STRING, "#SB%s:%s:PIR\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_text[] = {{OAN_S_STRING, "#TM%s:%s:%s\r\n", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "CC 8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", 40}, {OAN_S_ADD, NULL, 1}, {OAN_S_END, NULL, 0}};
static const oan_step s_all_titles[] = {{OAN_S_CODE, "51 56 8B F1 8B 56 04 8B 02 89 44 24 04 3B C2 74 1A 8B 48 14 E8", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_assign[] = {{OAN_S_CODE, "53 8B 5C 24 0C 55 56 8B F1 57 8B 6E 14 3B DD 77", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_delete[] = {{OAN_S_ANCHOR, "saving a text setting", 0}, {OAN_S_FWD, "51 52 E8", 200}, {OAN_S_ADD, NULL, 3}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_position_cb[] = {{OAN_S_CODE, "8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 15 8B 0D ?? ?? ?? ?? 6A 01 FF 74 24 10 FF", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_manager[] = {{OAN_S_ANCHOR, "aircraft position", 0}, {OAN_S_ADD, NULL, 2}, {OAN_S_PTR, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_main[] = {{OAN_S_ANCHOR, "settings changed", 0}, {OAN_S_ADD, NULL, 9}, {OAN_S_PTR, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_comms[] = {{OAN_S_ANCHOR, "typed radio text", 0}, {OAN_S_ADD, NULL, 0x4b}, {OAN_S_PTR, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_settings[] = {{OAN_S_ANCHOR, "window title", 0}, {OAN_S_ADD, NULL, 0xbc}, {OAN_S_PTR, NULL, 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_row_rx[] = {{OAN_S_CODE, "8B 41 6C 8B 51 68 2B C2 56 8B 74 24 08 C1 F8 02 3B F0 72 06 32 C0 5E C2 04 00 FF 34 B2 FF 71 04 FF 15 ?? ?? ?? ?? 85 C0 5E 0F 95 C0 C2 04 00", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_row_tx[] = {{OAN_S_CODE, "8B 41 60 8B 51 5C 2B C2 56 8B 74 24 08 C1 F8 02 3B F0 72 06 32 C0 5E C2 04 00 FF 34 B2 FF 71 04 FF 15 ?? ?? ?? ?? 85 C0 5E 0F 95 C0 C2 04 00", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_getaddrinfo[] = {{OAN_S_IMPORT, "WS2_32.dll!getaddrinfo", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_gethostbyname[] = {{OAN_S_IMPORT, "WS2_32.dll!#52", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ws_connect[] = {{OAN_S_IMPORT, "WS2_32.dll!#4", 0}, {OAN_S_END, NULL, 0}};
static const oan_step s_ws_sendto[] = {{OAN_S_IMPORT, "WS2_32.dll!#20", 0}, {OAN_S_END, NULL, 0}};

const oan_target vrc_targets[] = {
    {"saved text setting", NULL, 0, s_get_string, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 08 56 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8B 75 08 89 75 F0 8D 45 0C C7 45 FC 00 00 00 00 50 83 E9 80 E8 ?? ?? ?? ?? 50", NULL, OAN_HOOK_INLINE, (oan_fn)d_get_string, NULL, OAN_GATE, (oan_fn)r_get_string, (void *)&o_get_string},
    {"saved number setting", NULL, 0, s_get_int, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 56 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 00 00 00 00 50 83 C1 70 E8 ?? ?? ?? ?? 8B 4D", NULL, OAN_HOOK_INLINE, (oan_fn)d_get_int, NULL, OAN_GATE, (oan_fn)r_get_int, (void *)&o_get_int},
    {"saving a text setting", NULL, 0, s_set_string, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 01 00 00 00 50 83 E9 80 E8", NULL, OAN_HOOK_INLINE, (oan_fn)d_set_string, NULL, OAN_GATE, (oan_fn)r_set_string, (void *)&o_set_string},
    {"saving a number setting", NULL, 0, s_set_int, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8D 45 08 C7 45 FC 00 00 00 00 50 83 C1 70 E8 ?? ?? ?? ?? 8B 4D 20 89 08 8B 4D", NULL, OAN_HOOK_INLINE, (oan_fn)d_set_int, NULL, OAN_GATE, (oan_fn)r_set_int, (void *)&o_set_int},
    {"settings changed", NULL, 0, s_set_dirty, "8A 44 24 04 88 41 38 8B 0D ?? ?? ?? ?? E8", NULL, OAN_HOOK_INLINE, (oan_fn)d_set_dirty, (void *)&o_set_dirty, OAN_PASS, NULL, NULL},
    {"login", NULL, 0, s_token, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 8C 02 00 00 A1", NULL, OAN_HOOK_INLINE, (oan_fn)d_token, NULL, OAN_GATE, (oan_fn)r_token, NULL},
    {"list of servers", NULL, 0, s_server_list, "51 8D 04 24 C7 05 ?? ?? ?? ?? 00 00 00 00 50 6A", NULL, OAN_HOOK_INLINE, (oan_fn)d_server_list, NULL, OAN_GATE, (oan_fn)r_server_list, NULL},
    {"update check", NULL, 0, s_version_check, "51 8D 04 24 50 6A 00 51 68 ?? ?? ?? ?? 6A 00 6A", NULL, OAN_HOOK_INLINE, (oan_fn)d_version_check, NULL, OAN_GATE, (oan_fn)r_version_check, NULL},
    {"connect window", NULL, 0, s_connect_dialog, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 0C 02 00 00 A1", NULL, OAN_HOOK_INLINE, (oan_fn)d_connect_dialog, (void *)&o_connect_dialog, OAN_GATE, (oan_fn)r_connect_dialog, NULL},
    {"window title", NULL, 0, s_title, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 81 EC 68 01 00 00 A1 ?? ?? ?? ?? 33 C5 89 45 F0 56 57 50 8D 45 F4 64 A3 00 00 00 00 8B F1 0F 57 C0 C7 85", NULL, OAN_HOOK_INLINE, (oan_fn)d_title, (void *)&o_title, OAN_PASS, NULL, NULL},
    {"choice of a profile", NULL, 0, s_chooser, "55 6A 00 68 ?? ?? ?? ?? 6A 00 6A 65 FF 35", NULL, OAN_HOOK_INLINE, (oan_fn)d_chooser, (void *)&o_chooser, OAN_PASS, NULL, NULL},
    {"typed radio text", NULL, 0, s_radio_text, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 14 53 56 57 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 89 4D E4 83 7D 18 00 C7", NULL, OAN_HOOK_INLINE, (oan_fn)d_radio_text, (void *)&o_radio_text, OAN_PASS, NULL, NULL},
    {"removing aircraft", NULL, 0, s_purge_aircraft, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 68 A1 ?? ?? ?? ?? 33 C5 89 45 F0 56 57 50 8D 45 F4 64 A3 00 00 00 00 8B F1 89 75 A8 C7", NULL, OAN_HOOK_INLINE, (oan_fn)d_purge, (void *)&o_never, OAN_PASS, NULL, NULL},
    {"removing controllers", NULL, 0, s_purge_controllers, "55 8B EC 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 83 EC 28 56 57 A1 ?? ?? ?? ?? 33 C5 50 8D 45 F4 64 A3 00 00 00 00 8B F1 89 75 E0 33 FF C7 45", NULL, OAN_HOOK_INLINE, (oan_fn)d_purge, (void *)&o_never, OAN_PASS, NULL, NULL},
    {"connect", NULL, 0, s_connect, "81 EC 1C 01 00 00 A1 ?? ?? ?? ?? 33 C4 89 84 24", NULL, OAN_HOOK_INLINE, (oan_fn)d_connect, NULL, OAN_GATE, (oan_fn)r_connect, NULL},
    {"disconnect", NULL, 0, s_disconnect, "56 8B 74 24 08 8B 86 F4 01 00 00 83 F8 03 75 73", NULL, OAN_HOOK_INLINE, (oan_fn)d_disconnect, NULL, OAN_GATE, (oan_fn)r_si, NULL},
    {"sending", NULL, 0, s_wire, "81 EC 04 04 00 00 A1 ?? ?? ?? ?? 33 C4 89 84 24 00 04 00 00 56 8B B4 24 0C 04 00 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_wire, NULL, OAN_GATE, (oan_fn)r_wire, NULL},
    {"flight plan change", NULL, 0, s_amend, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 76 02 8B 09 8B 44 24 0C FF 70 38 FF 70 34 FF", NULL, OAN_HOOK_INLINE, (oan_fn)d_amend, NULL, OAN_GATE, (oan_fn)r_amend, NULL},
    {"accepting a handoff", NULL, 0, s_ho_accept, "56 57 8B 7C 24 0C 83 BF A8 00 00 00 0F 8D B7 94 00 00 00 8B", NULL, OAN_HOOK_INLINE, (oan_fn)d_ho_accept, NULL, OAN_GATE, (oan_fn)r_sss, NULL},
    {"refusing a handoff", NULL, 0, s_ho_cancel, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 FF 74 24 0C 68 ?? ?? ?? ?? FF 74", NULL, OAN_HOOK_INLINE, (oan_fn)d_ho_cancel, NULL, OAN_GATE, (oan_fn)r_sss, NULL},
    {"new ATIS notice", NULL, 0, s_newinfo, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 50 68 ?? ?? ?? ?? 51", NULL, OAN_HOOK_INLINE, (oan_fn)d_newinfo, NULL, OAN_GATE, (oan_fn)r_s, NULL},
    {"flight strip", NULL, 0, s_strip, "53 8B 5C 24 18 57 8B 7C 24 0C 83 BF A8 00 00 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_strip, NULL, OAN_GATE, (oan_fn)r_strip, NULL},
    {"questions to others", NULL, 0, s_query, "8B 44 24 08 83 F8 08 77 2F FF 24 85", NULL, OAN_HOOK_INLINE, (oan_fn)d_query, NULL, OAN_GATE, (oan_fn)r_sis, NULL},
    {"own position", NULL, 0, s_own_position, "56 57 8B 7C 24 0C 83 BF A8 00 00 00 0F 8D 8F 94 00 00 00 76", NULL, OAN_HOOK_INLINE, (oan_fn)d_own_position, NULL, OAN_GATE, (oan_fn)r_own, NULL},
    {"asking for relief", NULL, 0, s_relief, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 76 02 8B 09 80 7C 24 08 00 B8", NULL, OAN_HOOK_INLINE, (oan_fn)d_relief, NULL, OAN_GATE, (oan_fn)r_si, NULL},
    {"asking for help", NULL, 0, s_help, "8B 54 24 04 80 7C 24 08 00 8D 82 94 00 00 00 8B", NULL, OAN_HOOK_INLINE, (oan_fn)d_help, NULL, OAN_GATE, (oan_fn)r_sis, NULL},
    {"answers to others", NULL, 0, s_reply, "8B 44 24 08 48 83 F8 06 0F 87 ?? ?? ?? ?? FF 24", NULL, OAN_HOOK_INLINE, (oan_fn)d_reply, NULL, OAN_GATE, (oan_fn)r_siss, NULL},
    {"own ATIS", NULL, 0, s_atis, "8B 54 24 04 83 BA A8 00 00 00 0F 8D 8A 94 00 00 00 8A 44 24 0C 76 02 8B", NULL, OAN_HOOK_INLINE, (oan_fn)d_atis, NULL, OAN_GATE, (oan_fn)r_atis, NULL},
    {"ping", NULL, 0, s_ping, "83 EC 08 8D 04 24 50 E8 ?? ?? ?? ?? 8B 4C 24 10", NULL, OAN_HOOK_INLINE, (oan_fn)d_ping, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"radio text", NULL, 0, s_freq_text, "53 8B 5C 24 0C 55 8B 6C 24 14 85 DB 74 73 56 57", NULL, OAN_HOOK_INLINE, (oan_fn)d_freq_text, NULL, OAN_GATE, (oan_fn)r_freq_text, NULL},
    {"second centre of range", NULL, 0, s_centre, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00 F2 0F 10 44 24 14 83", NULL, OAN_HOOK_INLINE, (oan_fn)d_centre, NULL, OAN_GATE, (oan_fn)r_centre, NULL},
    {"shared aircraft data", NULL, 0, s_shared, "83 7C 24 08 00 8B 54 24 04 8D 8A 94 00 00 00 74", NULL, OAN_HOOK_INLINE, (oan_fn)d_shared, NULL, OAN_GATE, (oan_fn)r_shared, NULL},
    {"greeting controllers", NULL, 0, s_identify, "8B 4C 24 08 85 C9 74 25 8B 54 24 04 83 BA A8 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_identify, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"tracking", NULL, 0, s_track, "8B 4C 24 10 8B 44 24 04 83 F9 05 0F 87", NULL, OAN_HOOK_INLINE, (oan_fn)d_track, NULL, OAN_GATE, (oan_fn)r_track, NULL},
    {"version of others", NULL, 0, s_ver, "8B 4C 24 04 8B 54 24 08 8D 81 94 00 00 00 85 D2", NULL, OAN_HOOK_INLINE, (oan_fn)d_ver, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"offering a handoff", NULL, 0, s_ho_request, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_ho_request, NULL, OAN_GATE, (oan_fn)r_sss, NULL},
    {"text to observers", NULL, 0, s_ob, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_ob, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"removing a user", NULL, 0, s_kill, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_kill, NULL, OAN_GATE, (oan_fn)r_sss, NULL},
    {"weather report", NULL, 0, s_metar, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_metar, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"aircraft types", NULL, 0, s_plane_request, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_plane_request, NULL, OAN_GATE, (oan_fn)r_ss, NULL},
    {"private text", NULL, 0, s_text, "8B 4C 24 04 83 B9 A8 00 00 00 0F 8D 81 94 00 00 00 76 02 8B 00", NULL, OAN_HOOK_INLINE, (oan_fn)d_text, NULL, OAN_GATE, (oan_fn)r_sss, NULL},
    {"all window titles", NULL, 0, s_all_titles, "51 56 8B F1 8B 56 04 8B 02 89 44 24 04 3B C2 74 1A 8B 48 14 E8", (void *)&f_all_titles, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"copying text", NULL, 0, s_assign, "53 8B 5C 24 0C 55 56 8B F1 57 8B 6E 14 3B DD 77", (void *)&f_assign, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"freeing text", NULL, 0, s_delete, "E9", (void *)&f_delete, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"aircraft position", NULL, 0, s_position_cb, "8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 15 8B 0D ?? ?? ?? ?? 6A 01 FF 74 24 10 FF", NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"connection state", NULL, 0, s_manager, "00 00 00 00", (void *)&p_manager, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"main window", NULL, 0, s_main, "00 00 00 00", (void *)&p_main, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"Communications window", NULL, 0, s_comms, "00 00 00 00", (void *)&p_comms, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"settings", NULL, 0, s_settings, "00 00 00 00", (void *)&p_settings, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"RX of a frequency", NULL, 0, s_row_rx, "8B 41 6C 8B 51 68 2B C2 56 8B 74 24 08 C1 F8 02 3B F0 72 06 32 C0 5E C2 04 00 FF 34 B2 FF 71 04 FF 15 ?? ?? ?? ?? 85 C0 5E 0F 95 C0 C2 04 00", (void *)&f_row_rx, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"TX of a frequency", NULL, 0, s_row_tx, "8B 41 60 8B 51 5C 2B C2 56 8B 74 24 08 C1 F8 02 3B F0 72 06 32 C0 5E C2 04 00 FF 34 B2 FF 71 04 FF 15 ?? ?? ?? ?? 85 C0 5E 0F 95 C0 C2 04 00", (void *)&f_row_tx, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"looking up an address", NULL, 0, s_getaddrinfo, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)d_getaddrinfo, NULL, OAN_GATE, (oan_fn)r_getaddrinfo, NULL},
    {"looking up a computer", NULL, 0, s_gethostbyname, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)d_gethostbyname, NULL, OAN_GATE, (oan_fn)r_gethostbyname, (void *)&o_gethostbyname},
    {"outside connection", NULL, 0, s_ws_connect, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)d_ws_connect, NULL, OAN_GATE, (oan_fn)r_ws_connect, (void *)&o_ws_connect},
    {"outside message", NULL, 0, s_ws_sendto, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)d_ws_sendto, NULL, OAN_GATE, (oan_fn)r_ws_sendto, (void *)&o_ws_sendto},
};
#include "ntargets.h"
typedef char vrc_target_count[sizeof vrc_targets / sizeof vrc_targets[0] == VRC_NTARGETS ? 1 : -1];
