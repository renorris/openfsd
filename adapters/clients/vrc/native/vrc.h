/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* Addresses in comments are VAs in VRC 1.3.0 (image base 0x400000). */
#ifndef VRC_H
#define VRC_H

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>

#include "client.h"
#include "voice.h"
#include "sweatbox.h"

/* ---- the client's own types ---------------------------------------------- */

typedef struct { /* MSVC std::string, x86: moves freely (no pointer to itself) */
    union { char buf[16]; char *ptr; } u;
    uint32_t len, cap;
} vstr;

typedef struct { /* aircraft position */
    double lat, lon;
    int32_t alt, pdelta, gs, pad0;
    double heading, bank, pitch;
    int16_t squawk, pad1;
    int32_t mode;           /* 'S' 'N' 'Y' */
    int32_t rating, pad2;
} vpos;

typedef struct { /* controller position */
    int32_t freq;           /* kHz; VRC_NO_FREQ: none */
    int32_t facility, range, rating;
    double lat, lon;
    int32_t alt, pad;
} vatc;

typedef struct {
    int32_t type;           /* 'I' 'V' ... */
    const char *aircraft;
    int32_t tas;
    const char *dep;
    int32_t dep_time, act_dep_time;
    const char *alt, *dest;
    int32_t hrs, min, fuel_hrs, fuel_min;
    const char *alternate, *remarks, *route;
} vplan;

#ifndef VRC_HOST_TEST
typedef char vrc_sizes[(sizeof(vstr) == 24 && sizeof(vpos) == 0x48 && offsetof(vpos, heading) == 0x20 &&
                        offsetof(vpos, squawk) == 0x38 && offsetof(vpos, rating) == 0x40 &&
                        offsetof(vatc, lat) == 0x10 && sizeof(vplan) == 60) ? 1 : -1];
#endif

#define VRC_NO_FREQ 199998
#define VRC_ATC_CHAT 149999

/* session object */
#define S_CALLSIGN 0x94
#define S_REALNAME 0xac
#define S_RATING 0xdc
#define S_CAPS 0x100
#define S_LAT 0x1e0
#define S_LON 0x1e8
#define S_ALT 0x1f0
#define S_STATE 0x1f4
#define S_SOCKET 0x1f8
enum { VST_IDLE = 1, VST_CONNECTING = 2, VST_CONNECTED = 3, VST_DISCONNECTED = 4, VST_FAILED = 5 };
/* its callbacks: a function, then its ud */
enum {
    CB_STATE = 0x220, CB_TEXT = 0x228, CB_FREQ_TEXT = 0x230, CB_POSITION = 0x238, CB_ATC = 0x250, CB_KILLED = 0x258,
    CB_PLAN = 0x268, CB_HO_REQUEST = 0x270, CB_HO_ACCEPT = 0x278, CB_HO_CANCEL = 0x280, CB_METAR = 0x288,
    CB_QUERY = 0x298, CB_REPLY = 0x2a0, CB_CAPS = 0x2a8, CB_ATIS = 0x2b0, CB_ERROR = 0x2c0, CB_PLANE_INFO = 0x2f0,
    CB_PILOT_LEFT = 0x2f8, CB_ATC_LEFT = 0x300, CB_SHARED = 0x318, CB_TRACK = 0x328, CB_RELIEF = 0x330,
    CB_IDENTIFY = 0x338, CB_STRIP = 0x348, CB_HELP = 0x350
};
/* query and reply numbers (both directions) */
enum { VQ_PLAN = 0, VQ_COM1 = 1, VQ_INFO = 2, VQ_ATIS = 3, VQ_SERVER = 4, VQ_REALNAME = 5, VQ_ATC = 6, VQ_CAPS = 7, VQ_IP = 8 };
/* network manager */
#define NM_SESSION 0x1c
#define NM_SERVERS_READY 0x78
/* a radar window */
#define WND_HWND 0x20

/* ---- shared by the glue's files ------------------------------------------ */

enum { PH_OFFLINE = 0, PH_CONNECTING, PH_ONLINE, PH_RECONNECTING };
typedef struct {
    int phase;              /* PH_* */
    int was_online;         /* since the last connect */
    uint64_t id;            /* own session */
    int dialog;             /* inside the connect dialog's procedure */
    int dialog_command;     /* ... handling WM_COMMAND */
} vrc_state;
extern vrc_state G;

/* glue.c */
const char *vrc_ansi(const char *utf8);     /* valid until 64 KB more were converted */
const char *vrc_utf8(const char *ansi);
const char *vs(const vstr *s);

uint32_t own_primary(void);                 /* kHz, 0 none */
int own_rating(void);
void push_position(void);                   /* own place and frequencies to the library, when they changed */

/* radio.c */
void radio_start(void);
void radio_off(void);                       /* the adapter was turned off */
void radio_title(char *out, size_t cap);

/* profile.c: the seven keys of the connect dialog live here, never in the client's profile */
void profile_init(void);
const char *profile_callsign(void);
const char *net_name(void);                 /* UTF-8, cleaned, cut to 40 bytes and "..." */
void net_line(char *out, size_t cap, int room, int (*width)(void *, const char *), void *ud);

/* ui.c */
void ui_connect_dialog(HWND dlg);
int OAN_CDECL d_chooser(void);
extern int (OAN_CDECL *o_chooser)(void);
extern void (OAN_THISCALL *o_radio_text)(void *, vstr);
void OAN_THISCALL d_radio_text(void *nm, vstr text);
void ui_titles(void);
void ui_comms_title(HWND h, const char *text); /* UTF-8; "": its own again */
int ui_title(const char *t, const char *net, const char *say, char *out, size_t cap);                       /* write every radar window's title again */

/* detours, in targets.c's order */
void *OAN_THISCALL d_get_string(void *self, vstr *ret, vstr key);
int OAN_THISCALL d_get_int(void *self, vstr key);
void OAN_THISCALL d_set_string(void *self, vstr key, vstr val);
void OAN_THISCALL d_set_int(void *self, vstr key, int val);
void OAN_THISCALL d_set_dirty(void *self, int on);
void *OAN_THISCALL d_token(void *nm, vstr *ret);
void OAN_THISCALL d_server_list(void *nm);
void OAN_CDECL d_version_check(void);
INT_PTR OAN_STDCALL d_connect_dialog(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);
void OAN_THISCALL d_title(void *wnd);
void OAN_THISCALL d_purge(void *self);
int OAN_CDECL d_connect(char *s);
void OAN_CDECL d_disconnect(char *s, int delay);
void OAN_CDECL d_wire(char *s, const char *fmt, ...);
void OAN_CDECL d_amend(char *s, const char *who, const vplan *p);
void OAN_CDECL d_ho_accept(char *s, const char *to, const char *target);
void OAN_CDECL d_ho_cancel(char *s, const char *to, const char *target);
void OAN_CDECL d_ho_request(char *s, const char *to, const char *target);
void OAN_CDECL d_ob(char *s, const char *text);
void OAN_CDECL d_kill(char *s, const char *who, const char *why);
void OAN_CDECL d_newinfo(char *s);
void OAN_CDECL d_strip(char *s, const char *to, const char *target, int type, const char *const *notes);
void OAN_CDECL d_metar(char *s, const char *station);
void OAN_CDECL d_query(char *s, int op, const char *who);
void OAN_CDECL d_plane_request(char *s, const char *who);
void OAN_CDECL d_own_position(char *s, const vatc *p);
void OAN_CDECL d_relief(char *s, int on);
void OAN_CDECL d_help(char *s, int on, const char *text);
void OAN_CDECL d_reply(char *s, int op, const char *to, const char *value);
void OAN_CDECL d_atis(char *s, const char *to, int letter, const char *text);
void OAN_CDECL d_ping(char *s, const char *to);
void OAN_CDECL d_freq_text(char *s, int n, const int *freqs, const char *text);
void OAN_CDECL d_centre(char *s, int idx, double lat, double lon);
void OAN_CDECL d_shared(char *s, const char *to, const char *target, int idx, const char *value);
void OAN_CDECL d_identify(char *s, const char *to);
void OAN_CDECL d_text(char *s, const char *to, const char *text);
void OAN_CDECL d_track(char *s, const char *to, const char *target, int op);
void OAN_CDECL d_ver(char *s, const char *to);
/* What gates do once the adapter is off (client.h, "Gates and passes"): nothing, and nothing of the session is used. */
int OAN_CDECL r_connect(char *s);
void *OAN_THISCALL r_token(void *nm, vstr *ret);
INT_PTR OAN_STDCALL r_connect_dialog(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);
void *OAN_THISCALL r_get_string(void *self, vstr *ret, vstr key);
int OAN_THISCALL r_get_int(void *self, vstr key);
void OAN_THISCALL r_set_string(void *self, vstr key, vstr val);
void OAN_THISCALL r_set_int(void *self, vstr key, int val);
void OAN_THISCALL r_server_list(void *nm);
void OAN_CDECL r_version_check(void);
int WSAAPI r_getaddrinfo(const char *node, const char *svc, const struct addrinfo *hints, struct addrinfo **res);
struct hostent *WSAAPI r_gethostbyname(const char *name);
int WSAAPI r_ws_connect(SOCKET s, const struct sockaddr *a, int len);
int WSAAPI r_ws_sendto(SOCKET s, const char *p, int n, int flags, const struct sockaddr *a, int len);
void OAN_CDECL r_s(char *s);
void OAN_CDECL r_si(char *s, int a);
void OAN_CDECL r_ss(char *s, const char *a);
void OAN_CDECL r_sss(char *s, const char *a, const char *b);
void OAN_CDECL r_sis(char *s, int a, const char *b);
void OAN_CDECL r_siss(char *s, int a, const char *b, const char *c);
void OAN_CDECL r_wire(char *s, const char *fmt, ...);
void OAN_CDECL r_amend(char *s, const char *who, const vplan *p);
void OAN_CDECL r_strip(char *s, const char *to, const char *target, int type, const char *const *notes);
void OAN_CDECL r_own(char *s, const vatc *p);
void OAN_CDECL r_atis(char *s, const char *to, int letter, const char *text);
void OAN_CDECL r_freq_text(char *s, int n, const int *freqs, const char *text);
void OAN_CDECL r_centre(char *s, int idx, double lat, double lon);
void OAN_CDECL r_shared(char *s, const char *to, const char *target, int idx, const char *value);
void OAN_CDECL r_track(char *s, const char *to, const char *target, int op);
int WSAAPI d_getaddrinfo(const char *node, const char *svc, const struct addrinfo *hints, struct addrinfo **res);
struct hostent *WSAAPI d_gethostbyname(const char *name);
int WSAAPI d_ws_connect(SOCKET s, const struct sockaddr *a, int len);
int WSAAPI d_ws_sendto(SOCKET s, const char *p, int n, int flags, const struct sockaddr *a, int len);

/* originals and addresses, set by the engine */
extern void *(OAN_THISCALL *o_get_string)(void *, vstr *, vstr);
extern int (OAN_THISCALL *o_get_int)(void *, vstr);
extern void (OAN_THISCALL *o_set_string)(void *, vstr, vstr);
extern void (OAN_THISCALL *o_set_int)(void *, vstr, int);
extern void (OAN_THISCALL *o_set_dirty)(void *, int);
extern INT_PTR (OAN_STDCALL *o_connect_dialog)(HWND, UINT, WPARAM, LPARAM);
extern void (OAN_THISCALL *o_title)(void *);
extern struct hostent *(WSAAPI *o_gethostbyname)(const char *);
extern int (WSAAPI *o_ws_connect)(SOCKET, const struct sockaddr *, int);
extern int (WSAAPI *o_ws_sendto)(SOCKET, const char *, int, int, const struct sockaddr *, int);
extern char **p_manager;                                    /* the client's network manager pointer */
extern void **p_main;                                       /* its main object */
extern void (OAN_THISCALL *f_all_titles)(void *);
extern void (OAN_THISCALL *f_assign)(vstr *, const char *, size_t);
extern void (OAN_CDECL *f_delete)(void *, size_t);
extern char **p_comms;                                      /* its Communications window */
extern void **p_settings;                                   /* its settings */
extern unsigned char (OAN_THISCALL *f_row_rx)(void *, int); /* is a row of that window switched to RX, to TX */
extern unsigned char (OAN_THISCALL *f_row_tx)(void *, int);

/* What every closed gate says once the adapter is off. */

/* Test builds only (tools/fault_build.sh): a fault here, once, when the file STATE/fault-WHERE exists. */
#ifdef VRC_TEST_FAULT
void test_fault(const char *where);
#define TEST_FAULT(where) test_fault(where)
#else
#define TEST_FAULT(where) ((void)0)
#endif

#endif
