/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the client's threads and the library's thread share: the peers, the
 * event queue, the calls waiting for the library, and the status, under one
 * mutex. The session itself (core.h) belongs to the library's thread alone.
 *
 * The event queue never loses what the lifecycle promises, and stays bounded
 * when the client does not drain it:
 *   - each peer has at most one of each of its events queued (a position, a
 *     change, its frequencies); what they carry is read when they are taken,
 *     so the client gets the newest;
 *   - a peer that leaves before the client was told of it leaves no trace,
 *     and one that comes back before the client was told it left never left;
 *   - messages are limited in number and bytes: the oldest go first. So are
 *     the events of voice, and oa_voice_status has what they said;
 *   - of the sweatbox at most one event is queued. The rest about it is
 *     polled, and kept in sbxhub.h's part.
 *
 * Locks, in the order they may be taken: process_lock (the state directory,
 * one-time setup), the hub's mutex, process_log_lock (inside every log_*
 * call, around the client's log callback). Nothing here logs with the mutex
 * held, and the client's wake is called with no lock at all. poke runs under
 * the mutex: it only writes to a socket.
 *
 * Time is passed in (us, the loop's clock), so tests run it without threads. */
#ifndef OPENFSD_ADAPTER_HUB_H
#define OPENFSD_ADAPTER_HUB_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "adapter/convert.h"
#include "adapter/sbxhub.h"
#include "client/client.h"
#include "v2/motion.h"

#define HUB_MSGS_MAX 8192u             /* messages waiting for oa_next */
#define HUB_MSG_BYTES_MAX (4u << 20)
#define HUB_OUT_MAX (1u << 20)         /* bytes of messages waiting to be sent */
#define HUB_VOICE_MAX 512u             /* events of voice waiting */
#define HUB_ENDS_MAX 64u               /* OFFLINE events waiting: no new session meanwhile */
#define HUB_PASSWORD_MAX 2048u

/* The size of a struct up to and with a field: with the last field a struct
 * had when OA_ABI began, what its size 0 stands for. */
#define HUB_FIRST(type, last) (offsetof(type, last) + sizeof(((type *)0)->last))

typedef struct hub hub;
typedef struct hub_node hub_node;

/* Someone the session has in view. Allocated and freed by the hub; the
 * library's thread alone changes it (what other threads read, under the
 * mutex), except for the part marked as the client's. */
typedef struct hub_peer {
    oa_peer info;
    /* the library thread's own */
    uint64_t sid;                      /* its v2 session now; info.session is its id for the client */
    int bound;                         /* 0: not bound again yet after a reconnect */
    int shown;                         /* the client was told, or will be when it drains */
    uint64_t next_pos;
    v2_atc_config atc;
    int have_atc;
    struct hub_peer *prev, *next;      /* everyone there */
    /* shared */
    int have_state, teleported;
    v2_motion m;
    v2_blend blend;
    v2c_pdelta pdelta;                 /* pressure altitude minus altitude */
    v2c_ground ground;                 /* the terrain below it */
    uint32_t last_ms;                  /* network time the newest state arrived */
    int still;                         /* the connection was lost since: stands from still_at on */
    uint64_t still_at;
    /* the client's: what it was told */
    oa_peer told;
    int is_told, gone, sealed;         /* gone: LEAVE is queued; sealed: with its session */
    hub_node *n_appear, *n_update, *n_pos, *n_atc, *n_leave;
    struct hub_peer *hnext;
} hub_peer;

typedef struct {
    int role, rating;
    uint32_t cid, sim_type;
    char callsign[V2_LABEL_MAX + 1];
    char real_name[65];
    char password[HUB_PASSWORD_MAX];
    size_t password_n;
} hub_login;

enum { HUB_CONNECT = 1, HUB_DISCONNECT, HUB_ABANDON, HUB_SEND,
       HUB_SBX_COMMAND, HUB_SBX_PUT, HUB_SBX_GET, HUB_SBX_CANCEL };

typedef struct hub_cmd {
    struct hub_cmd *next;
    int type;
    unsigned gen;                      /* which oa_connect it belongs to; 0: none is up */
    hub_login *login;                  /* CONNECT */
    /* SEND */
    int msg_type;
    conv_ref to, target;
    uint64_t t;                        /* free for the library's thread */
    unsigned tries;
    /* SBX_*: bytes are the line or the file, with a NUL after them */
    uint32_t num;                      /* given to the client */
    uint64_t aircraft;
    int kind;
    char name[OA_SBX_NAME_MAX + 1];
    size_t n;
    unsigned char bytes[1];
} hub_cmd;

/* poke: called with the mutex held when a call waits for the library. */
hub *hub_new(void (*poke)(void *ud), void *ud);
void hub_free(hub *h);

/* ---- any thread: the oa_* calls (adapter.h) ------------------------------- */

int hub_connect(hub *h, const oa_login *l);
void hub_disconnect(hub *h);
void hub_abandon(hub *h);
int hub_send(hub *h, const oa_msg *m);
int hub_set_own(hub *h, const oa_own *own, uint64_t now);
int hub_set_controller(hub *h, const oa_controller *c);
int hub_next(hub *h, uint64_t now, oa_event *out);
int hub_pose(hub *h, uint64_t id, uint64_t now, oa_pose *out);
size_t hub_peers(hub *h, oa_peer *out, size_t cap);
int hub_find(hub *h, const char *callsign, oa_peer *out);
void hub_get_status(hub *h, oa_status *out);
void hub_sbx_enable(hub *h, int on);
void hub_sbx_status(hub *h, oa_sbx_status *out);
size_t hub_sbx_sessions(hub *h, oa_sbx_session *out, size_t item, size_t cap);
size_t hub_sbx_aircraft(hub *h, oa_sbx_aircraft *out, size_t item, size_t cap);
size_t hub_sbx_files(hub *h, oa_sbx_file *out, size_t item, size_t cap);
size_t hub_sbx_lines(hub *h, uint64_t after, oa_sbx_line *out, size_t item, size_t cap);
uint32_t hub_sbx_command(hub *h, uint64_t aircraft, const char *line);
uint32_t hub_sbx_upload(hub *h, int kind, const char *name, const void *data, size_t n);
uint32_t hub_sbx_download(hub *h, int kind, const char *name);
void hub_sbx_cancel(hub *h, uint32_t cmd);
void hub_sbx_progress(hub *h, uint32_t cmd, oa_sbx_progress *out);
int hub_sbx_take(hub *h, uint32_t cmd, void *out, size_t cap, size_t *n);
size_t hub_sbx_complete(hub *h, uint64_t aircraft, const char *line, size_t cursor, oa_sbx_completion *out, size_t item,
                        size_t cap);

/* ---- the library's thread -------------------------------------------------- */

/* The calls since the last time, oldest first (free each with hub_cmd_free). */
hub_cmd *hub_take(hub *h);
void hub_cmd_free(hub *h, hub_cmd *c);
/* The newest frame or controller position not taken yet: 1, or 0. Only what
 * the client said about its oa_connect number gen. */
int hub_take_own(hub *h, unsigned gen, oa_own *out, uint64_t *t);
int hub_take_controller(hub *h, unsigned gen, oa_controller *out);

/* V2C_EV_TIME: the clock of network time; every time kept from before moves
 * by shift_ms, so that the aircraft stay where they are. */
void hub_clock(hub *h, const v2c_clock *k, int shift_ms);

/* Traffic without news: HUB_STAND_US after the last datagram every aircraft
 * stands where it is by then. hub_heard: a datagram came at t. hub_lost: the
 * connection is gone; each peer stands until its own next state. */
#define HUB_STAND_US 15000000u
void hub_heard(hub *h, uint64_t t);
void hub_lost(hub *h);

/* CONNECTING, ONLINE, RECONNECTING. */
void hub_session(hub *h, int type, int flags, uint64_t session, const char *text);
void hub_language(hub *h, const char *tag);
/* The session of oa_connect number gen is over: everyone leaves, then OFFLINE. */
void hub_end(hub *h, unsigned gen, int code, int error, const char *text);

hub_peer *hub_first(hub *h);
hub_peer *hub_peer_by_id(hub *h, uint64_t id); /* there now, or NULL */
hub_peer *hub_peer_add(hub *h, const oa_peer *info, uint64_t sid); /* not shown yet; NULL: out of memory */
void hub_peer_update(hub *h, hub_peer *p, const oa_peer *info);
/* Its newest motion. 1 if it is a controller whose place is new. */
int hub_peer_state(hub *h, hub_peer *p, const v2_motion *m, uint32_t arrived_ms, int again);
void hub_peer_pressure(hub *h, hub_peer *p, const v2c_pdelta *d);
void hub_peer_ground(hub *h, hub_peer *p, const v2c_ground *g);
void hub_peer_show(hub *h, hub_peer *p);
void hub_peer_position(hub *h, hub_peer *p);
/* It left (code: OA_EV_PEER_LEAVE's). p is not valid afterwards. */
void hub_peer_drop(hub *h, hub_peer *p, int code);
/* atc_of: the controller whose ATC_CONFIG this is (the newest replaces one
 * not taken yet), else NULL. */
void hub_message(hub *h, const oa_msg *m, hub_peer *atc_of);

/* An OA_EV_VOICE, _TALK, _TRANSMIT, _VOICE_KEY or _VOICE_DEVICES: type, code,
 * flags, session, text (may be NULL), peer (session 0: none) and msg count. */
void hub_voice(hub *h, const oa_event *ev);
/* Whether the network has voice: 1, 0, -1 not known (for OA_MSG_VOICE_MUTE). */
void hub_set_offered(hub *h, int offered);

/* The sweatbox (sbxlink.c). wanted: the next login asks for it. A view
 * (taken over, NULL: none) or a line that is new, and how a file gets on. */
int hub_sbx_wanted(hub *h);
void hub_sbx_view(hub *h, sbxsnap *s);
void hub_sbx_line(hub *h, const oa_sbx_line *l);
void hub_sbx_moved(hub *h, uint32_t cmd, size_t done, size_t all);
void hub_sbx_fetched(hub *h, uint32_t cmd, char *data, size_t n);

/* Events wait and the client has not been woken for them lately. */
int hub_wake_due(hub *h, uint64_t now);
/* The state fields (state, holding, callsign) are published at once by
 * hub_session and hub_end; the rest here, once per pass. */
void hub_set_status(hub *h, const oa_status *st);
void hub_set_holding(hub *h, int holding);

/* Tests: what is queued. */
size_t hub_queued(hub *h, size_t *bytes);

#endif
