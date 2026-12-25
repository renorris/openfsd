/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What each target is called where the user or the log can see it: when a hook is gone, or a
 * target is not found. Plain words, nothing from inside the program. */
#ifndef ES_NAMES_H
#define ES_NAMES_H

#ifdef ES_OWN_NAMES /* for ../tools: the names of targets.h */
#define NAME(n) #n
#else
#define NAME(n) N_##n
#endif

/* gates */
#define N_connect_directly "connect"
#define N_connect_simulator "simulator session"
#define N_connect_proxy "shared connection"
#define N_proxy_server "sharing the connection"
#define N_reconnect "reconnect"
#define N_reconnect_as "shift change"
#define N_do_connect "log in"
#define N_send_login "login message"
#define N_tcp_open "outgoing connection"
#define N_atis_connect "ATIS connection"
#define N_dialog_show "connect window"
#define N_dialog_load_last "saved account in the connect window"
#define N_save_last_session "saved account"
#define N_settings_get_str "read a setting (text)"
#define N_settings_get_int "read a setting (number)"
#define N_settings_set_str "save a setting (text)"
#define N_settings_set_int "save a setting (number)"
#define N_status_download "VATSIM server list"
#define N_sentry_init "crash reports"
#define N_curl_setopt "web address"
#define N_curl_perform "web request"
/* passes */
#define N_curl_getinfo "web result"
#define N_curl_cleanup "web request done"
#define N_disconnect "disconnect"
#define N_sink "message to the network"
#define N_send_line "other message"
#define N_send_track "start tracking"
#define N_send_drop "stop tracking"
#define N_send_handoff "offer a handoff"
#define N_send_ho_cancel "cancel a handoff"
#define N_send_ho_accept "accept a handoff"
#define N_send_pointout "point out"
#define N_send_scratch "scratchpad"
#define N_send_squawk "assign a squawk"
#define N_send_final_alt "final altitude"
#define N_send_temp_alt "temporary altitude"
#define N_send_voice_type "voice type"
#define N_send_text "send text"
#define N_send_freq_text "send text on the frequency"
#define N_send_atc_chat "controller chat"
#define N_send_plan "file a flight plan"
#define N_send_amend "amend a flight plan"
#define N_send_plan_request "ask for a flight plan"
#define N_send_who_has "ask who is tracking"
#define N_send_name_query "ask for a name"
#define N_send_plane_request "ask for the aircraft type"
#define N_send_position "own position"
#define N_send_logoff "logoff message"
#define N_send_atis_reply "ATIS text"
/* called, not hooked */
#define N_factory "program parts"
#define N_target_position "aircraft position"
#define N_target_remove "aircraft gone"
#define N_plan_update "flight plan shown"
#define N_plan_remove "flight plan gone"
#define N_on_text "text received"
#define N_on_query "question received"
#define N_on_reply "answer received"
#define N_on_handoff_offer "handoff offered"
#define N_on_handoff_accept "handoff accepted"
#define N_on_pc "coordination received"
#define N_on_coord "coordination between others"
#define N_on_plan "flight plan received"
#define N_dialog_init "connect window set-up"
#define N_notify "state shown"
#define N_message "message window"
#define N_fields_split "text in parts"
#define N_fields_free "text in parts, done"
#define N_plan_ctor "flight plan, new"
#define N_plan_load "flight plan, filled in"
#define N_plan_dtor "flight plan, done"
#define N_plan_changed "flight plan, changed"
#define N_plan_name "pilot's name"
#define N_own_callsign "own callsign"
#define N_string_assign "text copied"
#define N_string_new "text, new"
#define N_string_free "text, done"

#endif
