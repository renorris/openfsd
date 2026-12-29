/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An operator's side of the sweatbox (docs/sweatbox.md) on a client core
 * session: what the server says about it, kept up to date, the commands sent
 * and their answers, and files on their way. The sweatbox window, the terminal
 * and the adapter library use it, so all of them know the same things.
 *
 * No I/O, no threads: feed it every V2C_EV_MESSAGE and V2C_EV_ONLINE/OFFLINE
 * of the v2c, poll it, read its fields (they are this struct's, valid until
 * the next call). After a reconnect it asks for everything again by itself;
 * until the answer the view shows what was, with state SBXC_UNKNOWN.
 *
 * The server sends these messages only to a client that set V2_CAP_SWEATBOX in
 * v2c_config.caps (V2C_CAPS | V2_CAP_SWEATBOX). sbxc_online wants
 * v2c_server_caps.
 */
#ifndef OPENFSD_CLIENT_SWEATBOX_H
#define OPENFSD_CLIENT_SWEATBOX_H

#include "client/client.h"
#include "v2/sweatbox.h"

typedef struct sbxc sbxc;

/* A line of the conversation. */
typedef struct {
    uint64_t seq;            /* 1.. */
    uint32_t cmd;            /* the command it answers (sbxc_command's number), 0: none */
    uint8_t kind;            /* 0: a command of our own as sent; V2_SBX_R_* */
    uint64_t aircraft;       /* session id, 0 */
    char callsign[11];       /* its callsign then, "" */
    long long at_ms;         /* the caller's clock at sbxc_message or sbxc_command */
    char text[V2_SBX_LINE_MAX + 1];
} sbxc_line;
#define SBXC_LINES 1000u     /* the newest kept */

enum { SBXC_UNKNOWN = 0,     /* not online yet, or the server has not answered */
       SBXC_UNSUPPORTED,     /* a server without a sweatbox (an earlier build) */
       SBXC_OFF,             /* it is switched off there */
       SBXC_FORBIDDEN,       /* on, but this account may not operate it */
       SBXC_READY };

typedef struct {
    int state;               /* SBXC_* */
    v2_sbx_server server;
    v2_sbx_session *sessions; size_t nsessions;
    uint32_t current;        /* the session joined, 0 none */
    v2_sbx_aircraft *ac; size_t nac;    /* of the session joined, by callsign */
    v2_sbx_file *files; size_t nfiles;  /* by kind and name; navigation data of one name may be there of several accounts */
    char *airport; size_t airport_len;  /* the airport file of the session joined (sbx_airport_read), NULL: none */
    uint32_t airport_gen;    /* +1 when airport changes */
    char *navdata; size_t navdata_len;  /* the navigation data of the session joined (sbx_nav_read), or NULL: sbxc_nav */
    uint32_t navdata_gen;    /* +1 when it changes */
    uint32_t gen;            /* +1 when anything here changes */
} sbxc_view;

sbxc *sbxc_new(void);
void sbxc_free(sbxc *s);
/* What a client wants to hear of navigation data, before it is online or later; at first nothing. Its files in the
 * library (kind V2_SBX_F_NAVDATA in sbxc_view.files) are sent and fetched like others. A server that does not know
 * any (v2_sbx_server.max_navdata is 0) goes on as before. */
enum { SBXC_NAV_NONE = 0, SBXC_NAV_FILES /* the files in the library */, SBXC_NAV_ALL /* and the data of the session, up to 4 MB */ };
void sbxc_want(sbxc *s, v2c *c, int nav, long long now_ms);     /* c: may be NULL before it is online */

/* The navigation data of the session joined. Its file belongs to the account that uploaded it, and goes to others only
 * when its owner shares it. For who does not get it the session flies by it all the same, and the flight plans of the
 * aircraft come (sbxc_fms). In v2_sbx_session they have its cycle and nav_private, but not its name (navdata). */
enum { SBXC_NAVDATA_NONE = 0,  /* the session has none */
       SBXC_NAVDATA_PRIVATE,   /* it has some, which this account does not get */
       SBXC_NAVDATA_COMING,    /* on its way (with SBXC_NAV_ALL; else it stays so) */
       SBXC_NAVDATA_HERE };    /* sbxc_view.navdata */
int sbxc_nav(const sbxc *s);
int sbxc_has_nav(const v2_sbx_session *s);                      /* 1: a session has navigation data, whoever gets it. NULL: 0 */
const sbxc_view *sbxc_get(const sbxc *s);
const v2_sbx_session *sbxc_current(const sbxc *s);              /* NULL: none joined */
const v2_sbx_aircraft *sbxc_aircraft(const sbxc *s, uint64_t session);
const v2_sbx_route *sbxc_route(const sbxc *s, uint64_t session); /* the way it taxies along now, NULL: none, or not known (yet) */
/* The record with the way that it was told for after that, or for after its landing: `then` of it. NULL: none. */
const v2_sbx_route *sbxc_route_then(const sbxc *s, uint64_t session);
uint32_t sbxc_routes(const sbxc *s, uint64_t session); /* another number whenever the server has sent one of them for it; 0: none yet */
/* The flight plan it has now, and the line it flies by that. NULL: none, or not known (yet): each comes by itself. An
 * aircraft without a plan (v2_sbx_aircraft.fms is 0, always so with an earlier server) has fms_leg, next_nm10, next_s -1. */
const v2_sbx_fms *sbxc_fms(const sbxc *s, uint64_t session);
const v2_sbx_fms_line *sbxc_fms_line(const sbxc *s, uint64_t session);
const v2_sbx_aircraft *sbxc_by_callsign(const sbxc *s, const char *callsign);

void sbxc_online(sbxc *s, v2c *c, uint64_t server_caps, long long now_ms);
void sbxc_offline(sbxc *s);
int sbxc_message(sbxc *s, const v2_msg *m, long long now_ms);   /* 1: it was a sweatbox message */
void sbxc_poll(sbxc *s, v2c *c, long long now_ms);              /* uploads go on, answers time out */

/* Send a command line for an aircraft (0: none). Its number (1..), or 0: not
 * sent (offline, empty, too long). The answer comes as lines with that number,
 * the last one V2_SBX_R_OK or V2_SBX_R_ERROR; without an answer in 15 s one is made up. */
uint32_t sbxc_command(sbxc *s, v2c *c, uint64_t aircraft, const char *line, long long now_ms);
int sbxc_pending(const sbxc *s, uint32_t cmd);                  /* 1: its last line is still to come */
/* Lines after seq, oldest first: up to cap pointers. */
size_t sbxc_lines(const sbxc *s, uint64_t after, const sbxc_line **out, size_t cap);

/* Store a file in the server's library, or fetch one: a number like a
 * command's, 0 not sent. The answer is lines too. A fetched file waits in
 * sbxc_take, which hands it over (free it). One transfer at a time each way;
 * more wait their turn. At most v2_sbx_file_max(kind) bytes. */
uint32_t sbxc_upload(sbxc *s, v2c *c, int kind, const char *name, const char *data, size_t n, long long now_ms);
uint32_t sbxc_download(sbxc *s, v2c *c, int kind, const char *name, long long now_ms);
int sbxc_take(sbxc *s, uint32_t cmd, char **data, size_t *n);   /* 1, or 0: not there (yet) */
/* Bytes done and in all of a transfer, 0 when it is not one that is running. */
int sbxc_progress(const sbxc *s, uint32_t cmd, size_t *done, size_t *all);
/* Give up a transfer: its last line is an error that says so, and the next one
 * begins. What the server still says about it is ignored. 0, or -1: it is not
 * running, or all of it has been sent and the server's answer decides. (The
 * server forgets an upload of which the rest does not come.) */
int sbxc_cancel(sbxc *s, uint32_t cmd, long long now_ms);

#endif
