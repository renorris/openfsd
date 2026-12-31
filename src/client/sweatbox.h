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

/* An airport of the session joined. */
typedef struct {
    v2_sbx_airport r;        /* of an older server: what its session says, so without a name and a place */
    char *file; size_t len;  /* its layout (sbx_airport_read), NULL: not here yet. The one before stays until all of another is here */
    uint32_t gen;            /* another number whenever file is another one, and never one that an airport had before; 0 without a file */
} sbxc_airport;

typedef struct {
    int state;               /* SBXC_* */
    v2_sbx_server server;
    v2_sbx_source source;    /* the airports the server has beside its library's; state V2_SBX_SOURCE_NONE from an older server, and
                              * without sbxc_say_airports */
    v2_sbx_session *sessions; size_t nsessions;
    uint32_t current;        /* the session joined, 0 none */
    char at[8];              /* the airport of it where this operator works: commands that name none are about it. "": the primary one,
                              * as without sbxc_say_airports and from an older server */
    v2_sbx_aircraft *ac; size_t nac;    /* of the session joined, by callsign */
    v2_sbx_file *files; size_t nfiles;  /* by kind and name; navigation data of one name may be there of several accounts */
    sbxc_airport *airports; size_t nairports; /* of the session joined: the primary one first, the others by ICAO. One at most without
                              * sbxc_say_airports, and from an older server */
    char *airport; size_t airport_len;  /* the primary one's file, NULL: none */
    uint32_t airport_gen;    /* +1 when airport changes */
    char *navdata; size_t navdata_len;  /* the navigation data of the session joined (sbx_nav_read), or NULL: sbxc_nav */
    uint32_t navdata_gen;    /* +1 when it changes */
    char *places; size_t places_len;    /* where the airports of source are (v2_sbx_places_open), or NULL: sbxc_want_places */
    uint32_t places_gen;     /* +1 when it changes */
    uint32_t gen;            /* +1 when anything else here changes. Not for a file until all of it is here: */
    uint32_t pieces;         /* +1 when more of one is, or it is given up: sbxc_progress, sbxc_places_progress */
} sbxc_view;

sbxc *sbxc_new(void);
void sbxc_free(sbxc *s);
/* What a client wants to hear of navigation data, before it is online or later; at first nothing. Its files in the
 * library (kind V2_SBX_F_NAVDATA in sbxc_view.files) are sent and fetched like others. A server that does not know
 * any (v2_sbx_server.max_navdata is 0) goes on as before. */
enum { SBXC_NAV_NONE = 0, SBXC_NAV_FILES /* the files in the library */, SBXC_NAV_ALL /* and the data of the session, up to V2_SBX_NAVDATA_MAX */ };
void sbxc_want(sbxc *s, v2c *c, int nav, long long now_ms);     /* c: may be NULL before it is online */

/* This client can show several airports of a session: from now on all of them are in sbxc_view.airports, and without this
 * the primary one alone. Beside others v2_sbx_aircraft.at always has a code, that of the primary one, too. Best before it is
 * online: later everything is asked for once more. c as for sbxc_want. */
void sbxc_say_airports(sbxc *s, v2c *c, long long now_ms);
/* The airport of the session with this code. "" is the primary one, so v2_sbx_aircraft.at can be given as it is. NULL: none. */
const sbxc_airport *sbxc_airport_of(const sbxc *s, const char *icao);
/* Airports of the world by code or name, "@53.42,-6.27" for those around that place: the server looks in its library and in what else
 * it has (sbxc_view.source). The same text can be given again and again: sbxc_poll asks when it changed, for the newest one alone, and
 * asks again while the server's list is on its way. "": nothing any more. Only a server with v2_sbx_server.max_airports is asked, and
 * nothing of it is in the conversation. who: there are several of these side by side, 0.. below SBXC_FINDS. */
#define SBXC_FINDS 3
void sbxc_find(sbxc *s, int who, const char *text);
/* The newest answer, and *text (may be NULL) what it answers; NULL: none yet. While another one is under way it is that before. */
const v2_sbx_found *sbxc_found(const sbxc *s, int who, const char **text);

/* sbxc_view.places is wanted, for a map of all airports: some 400 KB, which a server that can send them (v2_sbx_source.places) sends
 * after everything else. It comes once, stays while the connection is lost and comes back, and nothing of it is in the conversation. */
void sbxc_want_places(sbxc *s);
int sbxc_places_progress(const sbxc *s, size_t *done, size_t *all); /* 1: on its way. *all is 0 before the first piece */

/* The navigation data of the session joined, which everybody in it gets. Older servers give it only to the account that
 * uploaded it: others have its cycle and nav_private in v2_sbx_session, but not its name (navdata), and the flight plans of
 * the aircraft (sbxc_fms). */
enum { SBXC_NAVDATA_NONE = 0,  /* the session has none */
       SBXC_NAVDATA_PRIVATE,   /* it has some, which this account does not get: from an older server */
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
/* Instead of sbxc_online after a quiet one (v2c_event.quiet): the server was
 * started again, or moved. The view stays, what is under way goes on, and what
 * the server does not tell of any more goes. */
void sbxc_again(sbxc *s, v2c *c, uint64_t server_caps, long long now_ms);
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
/* The same for what the server sends by itself: the layout of this airport of the session ("": the primary one), and the
 * session's navigation data. 0: no piece of it is here yet, or all are. */
int sbxc_layout_progress(const sbxc *s, const char *icao, size_t *done, size_t *all);
int sbxc_nav_progress(const sbxc *s, size_t *done, size_t *all);
/* Give up a transfer: its last line is an error that says so, and the next one
 * begins. What the server still says about it is ignored. 0, or -1: it is not
 * running, or all of it has been sent and the server's answer decides. (The
 * server forgets an upload of which the rest does not come.) */
int sbxc_cancel(sbxc *s, uint32_t cmd, long long now_ms);

#endif
