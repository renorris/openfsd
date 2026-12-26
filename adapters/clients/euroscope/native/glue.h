/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: what its files share. */
#ifndef ES_GLUE_H
#define ES_GLUE_H

#include "sweatbox.h"
#include "targets.h"

/* ---- detours (out.c, session.c, store.c) and the originals ---------------- */
/* d_: the detour. o_: the original, while the adapter works. Gates also have r_: the refusal once it is off,
 * and with D2 x_: the real one, for the refusal alone. Table: targets.c. */
#define D(ret, name, args) ret OAN_THISCALL d_##name args; extern ret(OAN_THISCALL *o_##name) args;
#define D0(ret, name, args) ret OAN_THISCALL d_##name args; ret OAN_THISCALL r_##name args;
#define D1(ret, name, args) D(ret, name, args) ret OAN_THISCALL r_##name args;
#define D2(ret, name, args) D1(ret, name, args) extern ret(OAN_THISCALL *x_##name) args;
/* The gates (gates.c): every way of the program to a connection of its own. They stay closed for
 * the life of the process, also when the adapter is off. */
D1(int, connect_directly, (void *st, void *conn))
D0(int, connect_simulator, (void *st, void *conn, int a))
D0(int, connect_proxy, (void *st, void *conn))
D0(int, proxy_server, (void *comm, int a))
D0(void, reconnect, (void *st, void *conn))
D0(void, reconnect_as, (void *st, void *conn))
D0(void, tcp_open, (void *sock, const char *host, uint32_t len, int port))
D1(void, dialog_show, (void *dialog))
D1(int, do_connect, (void *st, void *conn))
/* the session (session.c) */
D(int, disconnect, (void *st))
D(void, sink, (void *self, const es_str *line, int kind, void *p, const es_str *who))
/* senders (out.c) */
D(void, send_line, (void *comm, char **line, int kind, int sock, char **from, int log))
D(void, send_track, (void *comm, const char *ac, int kind, int sock, const char *from))
D(void, send_drop, (void *comm, const char *ac))
D(void, send_ho_cancel, (void *comm, const char *ac, const char *to, const char *from))
D(void, send_handoff, (void *comm, const char *ac, const char *to))
D(void, send_ho_accept, (void *comm, const char *from, const char *ac, const char *to, int flag))
D(void, send_pointout, (void *comm, const char *ac, const char *to))
D(void, send_final_alt, (void *comm, const char *ac, int alt))
D(void, send_temp_alt, (void *comm, const char *ac, int alt))
D(void, send_scratch, (void *comm, const char *ac, const char *text, const char *from))
D(void, send_squawk, (void *comm, const char *ac, const char *code))
D(void, send_voice_type, (void *comm, const char *ac, int type))
D(void, send_text, (void *comm, const char *to, const char *text, int kind, int sock, const char *from, int log))
D(void, send_freq_text, (void *comm, const char *ac, const char *text))
D(void, send_atc_chat, (void *comm, const char *text))
D(void, send_plan, (void *comm, void *plan, int kind, const char *from))
D(void, send_amend, (void *comm, void *plan))
D(void, send_position, (void *comm, int kind))
D1(void, send_login, (void *comm, int kind, int sock, const char *from))
D(void, send_logoff, (void *comm, int kind, int sock, const char *from))
D(void, send_plan_request, (void *comm, const char *ac))
D(void, send_who_has, (void *comm, const char *ac))
D(void, send_name_query, (void *comm, const char *who))
D(void, send_plane_request, (void *comm, const char *ac))
D(void, send_atis_reply, (void *comm, const char *to, int part, const char *text, int kind, int sock))
/* the user's saved settings (store.c) */
D1(int, save_last_session, (void *st, void *conn))
D1(void, dialog_load_last, (void *st))
D2(const char *, settings_get_str, (void *set, const char *group, const char *key, const char *def))
D2(int, settings_get_int, (void *set, const char *group, const char *key, int def))
D2(void, settings_set_int, (void *set, const char *group, const char *key, const char *label, int value))
D2(void, settings_set_str, (void *set, const char *group, const char *key, const char *label, const char *value))
/* fetching VATSIM's status file (web.c) */
D0(int, status_download, (void *self))
/* a separate connection for an ATIS station (gates.c) */
D0(int, atis_connect, (void *comm, int a, int b, int c, int d, int e, int f, int g, int h, int i))
#undef D
#undef D0
#undef D1
#undef D2
#define D(ret, name, args) ret OAN_CDECL d_##name args; extern ret(OAN_CDECL *o_##name) args;
#define D0(ret, name, args) ret OAN_CDECL d_##name args; ret OAN_CDECL r_##name args;
#define D1(ret, name, args) D(ret, name, args) ret OAN_CDECL r_##name args;
#define D2(ret, name, args) D1(ret, name, args) extern ret(OAN_CDECL *x_##name) args;
/* the web and crash reports (web.c) */
D0(int, sentry_init, (void *options))
D2(int, curl_setopt, (void *h, int opt, void *a, void *b))
D2(int, curl_perform, (void *h))
D(int, curl_getinfo, (void *h, int info, void *out))
D(void, curl_cleanup, (void *h))
#undef D
#undef D0
#undef D1
#undef D2

/* ---- shared helpers -------------------------------------------------------- */

/* session.c */
int es_on_loaded(void);
void es_on_event(const oa_event *ev);
void es_on_start(void);
void es_on_disabled(const char *why);
int es_online(void);                 /* EuroScope is connected through us */
const char *es_own(void);            /* the own callsign, "" when offline */
void *es_service(int offset);        /* an object of the factory, or NULL */
void es_say(const char *text);       /* a line in the message window */
void *es_service_early(int offset);  /* also before we are up: only while the program itself uses the factory */
const char *es_std(const void *str); /* the text of one of its std::strings */

void es_session_connect(void *st);  /* log in */
void es_session_again(void *st, const void *conn); /* log off and on again */
void es_session_nowhere(int nowhere); /* online without a position */

/* out.c */
void es_controller_changed(int force);

/* store.c */
int es_store_load(void);
void es_web_no_new_version(void); /* the program does not ask for a newer one */
void es_store_started(void); /* the last session, which the program asked for too early */

/* web.c */
int es_web_init(void);
void es_metar_in(const char *station, const char *text);

#ifdef ES_TEST_KNOCK
void es_knock(void);                 /* test builds: try every gate (gates.c) */
#endif
/* the session's state for people, one line */
const char *es_state_text(void);

/* ui.c */
void es_ui_init(void);
void es_ui_state(void);              /* the state changed */
void es_ui_box(const char *text);    /* a window with it, until the user has read it */

/* copy with control characters gone; colon: what ':' becomes (0: kept) */
void es_clean(char *out, size_t cap, const char *in, char colon);

#endif
