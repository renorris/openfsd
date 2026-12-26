/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the parts of the swift glue share. Which thread runs what:
 *   main     swift's user interface and its simulator drivers (sw_ui.c, sw_sim.c)
 *   network  the thread of swift's network client: the adapter's home thread once it exists (sw_net.c, sw_out.c)
 *   voice    the thread of swift's voice client (sw_voice.c) */
#ifndef SW_GLUE_H
#define SW_GLUE_H

#include "sw_abi.h"
#include "sw_pure.h"

/* client.h: the callbacks of oan_client (sw_net.c) */
int sw_on_loaded(void);
void sw_on_start(void);
void sw_on_event(const oa_event *ev);
void sw_on_shutdown(void);
void sw_on_disabled(const char *why);

/* ---- sw_val.c: swift's values from ours and back. Whoever builds one destroys it. ---- */
sw_str *sw_qs(sw_str *q, const char *utf8);                       /* returns q; NULL is "" */
const char *sw_u8(const sw_str *q, char *out, size_t cap);        /* returns out */
void sw_strs_free(sw_strs *v);
void sw_make_callsign(sw_callsign *c, const char *s, int hint);
void sw_make_situation(sw_sit *s, const char *callsign, const oa_pose *p, int64_t now_ms, int ahead_ms);
void sw_make_transponder(sw_xpdr *x, const oa_pose *p);
void sw_make_parts(sw_parts *out, int lights, int config, int flaps, int engines, int on_ground, int64_t ms);
void sw_make_frequency(sw_num *f, uint32_t khz);
void sw_make_plan(sw_plan *out, const char *callsign, const oa_plan *p, int64_t now_ms);
/* An aircraft configuration as swift's JSON: {"config":{...}} to and from its parts. 0, or -1. */
int sw_config_to_text(const void *parts, char *out, size_t cap);
int sw_config_from_text(const char *text, sw_json *out);
/* What swift calls its own aircraft's radios and parts: squawk .. engines and on_ground of o. */
void sw_read_slow(const sw_aircraft *a, oa_own *o, uint32_t com_khz[2]);
/* Position, attitude and velocities of o. */
void sw_read_situation(const void *sit, oa_own *o);
uint32_t sw_khz(const void *frequency);

/* ---- sw_net.c: the session and what comes in. Network thread. ---- */
/* swift's network client starts to connect: log in to openfsd instead. */
void sw_net_connect(void *nc, uint32_t sim_type);
void sw_net_disconnect(void *nc);          /* the user, or swift itself */
void *sw_net_client(void);
int sw_net_up(void);                       /* swift is connected or connecting through us */
enum { SW_ASK_FOR_PLANE = 1, SW_ASK_FOR_NAME, SW_ASK_FOR_CAPS, SW_ASK_FOR_SERVER, SW_ASK_FOR_CONFIG };
void sw_net_metar(const char *station);                           /* any thread */
void sw_net_query(const char *callsign, int op, const char *arg);   /* ask that somebody; arg may be NULL */
void sw_net_answer(const char *callsign, int what);  /* swift asked about somebody, and the library knows it */
void sw_say(int severity, const char *text);                      /* swift's log and message line. Any thread */

/* ---- sw_sim.c: the simulator ---- */
void sw_sim_peer(const char *callsign, uint64_t session);         /* session 0: gone. Any thread */
void sw_sim_clear(void);
/* oa_pose_now for the network thread: `teleported` is told to it and to the simulator, whoever saw it first. */
int sw_sim_pose(uint64_t session, oa_pose *out);
int sw_sim_own(oa_own *out);                                      /* the last sample: 0, or -1. Any thread */
void sw_sim_slow(const oa_own *slow, const uint32_t com_khz[2]);  /* radios, lights and the like changed. Any thread */
uint32_t sw_sim_com(int i);
void sw_sim_report(void);                                         /* rates, to the log */

/* ---- sw_voice.c: voice ---- */
void sw_voice_start(void);                                        /* network thread; again does nothing */
int sw_voice_event(const oa_event *ev);                           /* network thread. 1: it was one of voice */
void sw_voice_end(int client_there);                              /* the adapter is off, or swift ends (0) */

void sw_let_go(void **shared);                                    /* gives a std::shared_ptr back (sw_out.c) */

/* ---- sw_find.c: swift's widgets by name. Main thread ---- */
void *sw_find(const void *object, const char *name);              /* below object; name may be "BEGIN*END". NULL: not there */
/* The switches for swift's own click and tone on the radio, which do nothing while our voice is on. How many it found. */
int sw_show_tones(const void *main_window, int shown);

/* ---- sw_ui.c: swift's windows ---- */
#ifdef SW_TYPES_ONLY /* tests/typetest/glue.c */
typedef void *(*tt_webdata_fn)(void *self, uint32_t readers, const void *config, void *owner);
extern tt_webdata_fn tt_real, tt_real_off;
void *tt_webdata(void *self, uint32_t readers, const void *config, void *owner);
void *tt_webdata_off(void *self, uint32_t readers, const void *config, void *owner);
#endif
#define SW_VATSIM_READERS 0xfu                                    /* data file, METAR, status, server list */
void sw_ui_close_login(void *page);                               /* the sentence instead of the login page */
sw_user *sw_our_user(sw_user *u);                                 /* made from the settings of the start alone */
sw_server *sw_our_server(sw_server *s);
enum { SW_UI_OFFLINE = 0, SW_UI_CONNECTING = 1, SW_UI_ONLINE = 2, SW_UI_RECONNECTING = 3 };
void sw_ui_sim(void);                                             /* a simulator came or went */
int sw_sim_there(void);
void sw_ui_state(int state, const char *why);                     /* any thread */
void sw_ui_online_as(const char *callsign);                       /* kept for the next start. Any thread */
void sw_ui_closed(void);                                          /* the adapter is off for good. Any thread */
void sw_ui_start(void);                                           /* main thread, once */
void sw_ui_voice(int offered, const char *line);                  /* 1, 0 or -1: not known; a sentence or "". Any thread */
void sw_ui_voice_again(void);                                     /* the same once more. Any thread */
void sw_ui_voice_over(void);                          /* the adapter is off */
void sw_ui_tones(int shown);                                      /* sw_show_tones. Any thread, also when the adapter is off */
void sw_ui_metar(const char *station, const char *text);          /* any thread */
int sw_on_main(void (*fn)(void *arg), void *arg);                 /* run it on swift's main thread. Any thread */

#endif
