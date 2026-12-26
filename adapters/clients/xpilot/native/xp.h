/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* xPilot 3.0.2, Windows x64. The client's network manager keeps all of its logic: the glue takes the place of the
 * line protocol below it. What the manager would have sent is caught as its typed message structs before they are
 * turned into text (out.c); what it would have received is handed to its own handlers as the same structs (in.c).
 * Everything runs on the client's main thread unless a comment says otherwise. */
#ifndef XP_H
#define XP_H
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stddef.h>
#include <stdint.h>

#include "client.h"

/* ---- Qt ------------------------------------------------------------------ */

typedef struct { void *d; const uint16_t *p; int64_t n; } qstr;  /* QString; d NULL: memory Qt never frees */
typedef struct { void *d; void *p; int64_t n; } qlist;           /* QList<T>, the same layout */

qstr qs(const char *utf8);                               /* a new QString: give it away or qs_free it */
void qs_free(qstr *s);
char *qs_get(const qstr *s, char *out, size_t cap);      /* as UTF-8, cut at cap; returns out */
const qstr *ql_at(const qlist *l, int64_t i);            /* element of a QStringList, or an empty string */
void ql_init(qlist *l, void *items, int64_t n);          /* a list over memory of ours, good during a call */
#define QS_STATIC(name, chars) \
    static uint16_t name##_buf[chars]; \
    static qstr name

/* ---- the client's structs ------------------------------------------------- */

#define AT(p, off, type) (*(type *)((char *)(p) + (off)))
enum {
    NM_FSD = 0x10, NM_SIM = 0xe0, NM_CALLSIGN = 0x1f0, NM_TYPE = 0x208, NM_OBSERVER = 0x238, NM_TOWERVIEW = 0x239, /* network manager */
    FSD_CONNECTED = 0x18,
    SIM_SOCKET = 0x10, SIM_HOST = 0x18, SIM_CONFIG = 0xc8, SIM_RADIO = 0xf8, SIM_VERSION = 0x170, SIM_DATA = 0x38, /* simulator adapter */
    TC_LIST = 0x38 /* type code database */
};
typedef struct {
    double lat, lon, msl_m, agl_m, pressure_ft, baro_mb, temp_err_ft, gs_kt, pitch, heading, bank, vlat, valt, vlon,
        vpitch, vheading, vbank, nose_wheel;
} xp_user;
typedef struct {
    uint8_t strobe, landing, taxi, beacon, nav, pad[3];
    int32_t engines;
    uint8_t running[4], reversing[4], gear, pad2[3];
    double flaps, speedbrake;
    uint8_t on_ground;
} xp_config;
typedef struct {
    uint8_t avionics, pad[3];
    uint32_t com1;
    uint8_t com1_tx, com1_rx, pad1[2];
    int32_t com1_vol;
    uint32_t com2;
    uint8_t com2_tx, com2_rx, pad2[2];
    int32_t com2_vol;
    uint8_t mode_c, ident;
    uint16_t code;
} xp_radio;

typedef struct { qstr from, to; } pdu_base;
typedef struct { pdu_base b; int32_t type, pad; qlist payload; } pdu_query; /* and the answer to one */
typedef struct {
    pdu_base b;
    int32_t squawk;
    uint8_t mode_c, ident, pad[2];
    int32_t rating, pad2;
    double lat, lon;
    int32_t true_alt, pressure_alt, gs, pad3;
    double pitch, heading, bank;
} pdu_pilot_pos;
typedef struct {
    pdu_base b;
    int32_t type, pad;
    double lat, lon, alt_true, alt_agl, pitch, heading, bank, vlon, valt, vlat, vpitch, vheading, vbank, nose_wheel;
} pdu_fast_pos;
typedef struct { pdu_base b; qlist freqs; int32_t facility, range, rating, pad; double lat, lon; } pdu_atc_pos;
typedef struct { pdu_base b; qlist freqs; qstr text; } pdu_radio;
typedef struct { pdu_base b; qstr text; } pdu_text; /* text, broadcast, wallop, metar and its request, kill, deletes */
typedef struct { pdu_base b; qstr equipment, airline, livery, csl; } pdu_plane;
enum { CQ_VALID_ATC = 1, CQ_CAPS = 2, CQ_COM1 = 3, CQ_NAME = 4, CQ_ATIS = 6, CQ_IP = 7, CQ_CONFIG = 24 };
enum { MSG_INFO = 9, MSG_ERROR = 10 };

/* The layout is part of the build: a wrong one must not compile. */
#define XP_CHECK(name, cond) typedef char xp_check_##name[(cond) ? 1 : -1]
XP_CHECK(query, offsetof(pdu_query, payload) == 0x38);
XP_CHECK(pilot, offsetof(pdu_pilot_pos, lat) == 0x40 && offsetof(pdu_pilot_pos, bank) == 0x70);
XP_CHECK(fast, offsetof(pdu_fast_pos, lat) == 0x38 && offsetof(pdu_fast_pos, nose_wheel) == 0xa0);
XP_CHECK(atc, offsetof(pdu_atc_pos, facility) == 0x48 && offsetof(pdu_atc_pos, lat) == 0x58);
XP_CHECK(radio, offsetof(pdu_radio, text) == 0x48);
XP_CHECK(plane, offsetof(pdu_plane, csl) == 0x78);
XP_CHECK(config, offsetof(xp_config, running) == 0xc && offsetof(xp_config, flaps) == 0x18 && offsetof(xp_config, on_ground) == 0x28);
XP_CHECK(rad, offsetof(xp_radio, com2) == 0x10 && offsetof(xp_radio, mode_c) == 0x1c && offsetof(xp_radio, code) == 0x1e);

/* ---- the client's functions (targets.c) ----------------------------------- */

typedef void (*meta_call)(void *self, int call, int index, void **args);
extern qstr *(*f_from_utf8)(qstr *ret, const void *view);
extern void (*f_dealloc)(void *d, int64_t size, int64_t align);
extern uint32_t (*f_host_ip4)(const void *host, void *ok);
extern void (*f_nm_connected)(void *nm);
extern void (*f_nm_login)(void *nm, qstr *password);
extern void (*f_nm_error)(void *nm, qstr *text);
extern void (*f_nm_pilot_pos)(void *nm, pdu_pilot_pos *);
extern void (*f_nm_fast_pos)(void *nm, pdu_fast_pos *);
extern void (*f_nm_atc_pos)(void *nm, pdu_atc_pos *);
extern void (*f_nm_del_pilot)(void *nm, pdu_text *);
extern void (*f_nm_del_atc)(void *nm, pdu_text *);
extern void (*f_nm_text)(void *nm, pdu_text *);
extern void (*f_nm_radio)(void *nm, pdu_radio *);
extern void (*f_nm_broadcast)(void *nm, pdu_text *);
extern void (*f_nm_metar)(void *nm, pdu_text *);
extern void (*f_nm_pi_req)(void *nm, pdu_base *);
extern void (*f_nm_pi_resp)(void *nm, pdu_plane *);
extern void (*f_nm_query)(void *nm, pdu_query *);
extern void (*f_nm_reply)(void *nm, pdu_query *);
extern void (*f_nm_kill)(void *nm, pdu_text *);
extern meta_call f_nm_meta, f_tc_meta, f_im_meta, f_xa_meta;
enum { SIG_NM_NOTIFY = 3, SIG_NM_SERVER = 8, SIG_TC_VALID = 2, SIG_IM_ERROR = 6, SIG_XA_REMOVED = 19 };

/* ---- life.c: connecting, disconnecting, what the user is told ------------- */

typedef enum { ST_OFFLINE, ST_CONNECTING, ST_ONLINE, ST_RECONNECTING, ST_CLOSED /* not ready, or stopped */ } xp_state;
extern xp_state g_state;
extern void *g_nm;                                       /* the network manager, once it connected */
extern char g_callsign[24];
extern int g_observer;
void life_event(const oa_event *ev);
void life_ready(void);
void life_ended(void);                                   /* tells the client, which was online */
void life_refused(void);                                 /* tells its window */
void r_nm_connect(void *nm, qstr *callsign, qstr *type, qstr *selcal, uint8_t observer);
void r_nm_tower(void *nm);
void r_fsd_connect(void *fsd, qstr *host, uint32_t port, uint8_t challenge);
void r_voice_up(void *voice, qstr *callsign, uint8_t enable);
void r_drop1(void *a);
void r_drop2(void *a, const void *b);
void r_fsd_send(void *fsd, qstr *line);
void note(int kind, const char *text);                   /* a line in the message window: MSG_INFO, MSG_ERROR */
void refuse(void *nm);                                   /* the adapter is off: say so instead of connecting */
void h_nm_connect(void *nm, qstr *callsign, qstr *type, qstr *selcal, uint8_t observer);
void h_nm_tower(void *nm);
void h_nm_ident(void *nm, void *pdu);
void h_dns_lookup(void *lookup);
void h_fsd_connect(void *fsd, qstr *host, uint32_t port, uint8_t challenge);
void h_fsd_disconnect(void *fsd);
void h_nm_disconnect(void *nm);
void h_sim_state(void *sim, uint8_t connected);
void h_voice_up(void *voice, qstr *callsign, uint8_t enable);
void h_voice_note(void *voice, qstr *text, int32_t kind);
extern void (*o_nm_connect)(void *, qstr *, qstr *, qstr *, uint8_t);
extern void (*o_nm_tower)(void *);
extern void (*o_fsd_disconnect)(void *);
extern void (*o_nm_disconnect)(void *);
extern void (*o_sim_state)(void *, uint8_t);
extern void (*o_voice_up)(void *, qstr *, uint8_t);

/* ---- peers.c: who is there; their creation, motion and removal ------------ */

typedef struct {
    uint64_t id;
    int kind;                                            /* OA_PILOT, OA_ATC, OA_OBSERVER */
    int facility;
    char name[24];                                       /* what the client calls it; unique */
    char type[24], airline[8], real_name[128];
    uint32_t freq[8], nfreq;
} peer;
void peers_event(const oa_event *ev);                    /* appear, rename, change, leave, position */
void peers_reset(void);
const peer *peer_id(uint64_t id);
const peer *peer_name(const char *name);                 /* as the client writes it; case is ignored */
void peers_atc_config(const oa_msg *m);
void peers_plane_info(uint64_t id, const char *type, const char *airline);
enum { ANS_VALID = 1, ANS_CAPS, ANS_NAME, ANS_CONFIG, ANS_TYPE };
void answer(int what, const char *name);                 /* the client asked about someone: answer it after this call */
void peers_start(void);                                  /* the 30 Hz clock */
void peers_stop(void);

/* ---- in.c: messages from the network -------------------------------------- */
void in_message(const oa_msg *m);
void in_atis_asked(const char *name);
void in_tick(double now);
void to_client_reply(const char *from, int type, const char *a, const char *b);
void to_client_config(const char *from, const char *json);

/* ---- out.c: what the client sends ----------------------------------------- */
void h_send_query(void *fsd, const pdu_query *q);
void h_send_reply(void *fsd, const pdu_query *q);
void h_send_leave(void *fsd, const void *pdu);
void h_send_metar(void *fsd, const pdu_text *q);
void h_send_text(void *fsd, const pdu_text *q);
void h_fsd_send(void *fsd, qstr *line);
qstr *h_ser_fast(qstr *ret, const void *pdu);
qlist *h_tok_none(const void *pdu, qlist *ret);
qlist *h_tok_none2(const void *pdu, qlist *ret);
qlist *h_tok_pos(const void *pdu, qlist *ret);
qlist *h_tok_atcpos(const pdu_atc_pos *pdu, qlist *ret);
qlist *h_tok_radio(const pdu_radio *pdu, qlist *ret);
qlist *h_tok_wallop(const pdu_text *pdu, qlist *ret);
qlist *h_tok_pireq(const pdu_base *pdu, qlist *ret);
qlist *h_tok_piresp(const pdu_plane *pdu, qlist *ret);

/* ---- own.c: the own aircraft at 30 Hz ------------------------------------- */
extern oa_own g_own;                                     /* the newest sample; size 0: none yet */
extern double g_frame;                                   /* seconds per simulator frame */
void own_push(void);                                     /* hand the newest over again */
void own_online(void);                                   /* the same right after the login; the log says when the place went out */
void own_tick(double now);
int own_xp12(void);
void own_reset(void);
void own_lost(void);                                     /* any thread: the simulator is gone */
int own_fresh(void);                                     /* there is a place, not older than two seconds */
typedef struct { uint32_t taken, sent, dropped, bad; int precise; } own_stats;
extern own_stats g_own_stats;
void h_sim_data(void *sim);
void h_sim_sub(void *sim, void *name, uint32_t id, uint32_t hz);
int64_t h_udp_read(void *sock, char *data, int64_t max, void *host, uint16_t *port);
extern void (*o_sim_data)(void *);
extern void (*o_sim_sub)(void *, void *, uint32_t, uint32_t);
extern int64_t (*o_udp_read)(void *, char *, int64_t, void *, uint16_t *);
int64_t h_udp_write(void *sock, const char *data, int64_t n, const void *host, uint16_t port);
extern int64_t (*o_udp_write)(void *, const char *, int64_t, const void *, uint16_t);

/* ---- store.c: the client's own files in a place of ours; downloads -------- */
extern int g_defaults;
int store_prepare(void);
const qstr *h_cfg_root(void);
uint8_t h_cfg_required(void *cfg);
void h_net_servers(void *self, const qstr *url);
void h_net_version(void *self);
void h_net_models(void *self);
void h_net_ctaf(void *nm, qstr *station);
void h_tc_validate(void *self, qstr *code);
extern void (*o_tc_validate)(void *, qstr *);

int store_read(const WCHAR *path, size_t max, char **out, size_t *n); /* 1: free(*out); 0: no such file; -1: it cannot be read */

/* ---- voice.c -------------------------------------------------------------- */
void voice_prepare(void);                                /* before the client runs */
int voice_there(void);                                   /* the client's voice was found, and is ours */
void voice_online(void *object, int allowed);
void voice_offline(void);
void voice_lost(void);                                   /* the connection, which comes back by itself */
void voice_sim_lost(void);                               /* any thread */
void voice_event(const oa_event *ev);
void voice_window(void);                                 /* the main window is there now */
void voice_end(void);                                    /* no session any more */

/* ---- ui.c: the screens ---------------------------------------------------- */
int ui_prepare(void);                                    /* before the client runs; -1: it must not start */
uint8_t h_res_register(int version, const uint8_t *tree, const uint8_t *names, const uint8_t *data);
extern uint8_t (*o_res_register)(int, const uint8_t *, const uint8_t *, const uint8_t *);
void ui_state(xp_state s, const char *text);             /* the state line */
void ui_voice(int voice, uint32_t transmitting, int page, const char *text); /* talk.h: talk_show */

#ifdef XP_FAULT_TEST /* test builds only: a fault of the adapter at a chosen moment */
void fault_at(const char *moment);
int fault_is(const char *moment);
#else
#define fault_at(moment) ((void)0)
#endif

double clock_s(void);                                    /* monotonic seconds */
#endif
