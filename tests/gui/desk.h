/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The server for the bench (bench.h): it speaks the real messages to the real
 * operator's client (client/sweatbox.h), and does only what a test tells it.
 * It obeys the few commands a window cannot do without (watch, sessions,
 * pausing, loading files, deleting) and says "ok" to all others; the test
 * moves aircraft by changing desk_ac and calling desk_tell.
 */
#ifndef OPENFSD_TESTS_GUI_DESK_H
#define OPENFSD_TESTS_GUI_DESK_H

#include "gui/sbxwin.h"
#include "sweatbox/sim.h"

#define DESK_AC 500

extern v2_sbx_server desk_server;
extern v2_sbx_session desk_session[8];
extern int desk_sessions;
extern uint32_t desk_current;
extern v2_sbx_aircraft desk_ac[DESK_AC];
extern int desk_nac;
extern v2_sbx_file desk_file[32];
#define DESK_CID 1000001u /* the account that is signed in */
extern int desk_files;
extern int desk_retries;       /* how often the window asked to connect again */
extern int desk_supported;     /* the server knows of sweatboxes (1) */
extern int desk_full;          /* the connection takes no pieces of files now (0) */
extern int desk_slow;          /* after a reset the aircraft come that many frames later (0) */
extern int desk_silent;        /* it does not answer (0) */
extern int desk_old;           /* it does not say where an aircraft goes after the way that it is on, nor knows clearances, active runways and circuits, as older servers (0) */
extern int desk_flood;         /* so many lines come after the next answers, at once */
extern int desk_hold;          /* everything takes its time: what was asked is answered once this is 0. 2: and it says now and then that it is at it */
extern int desk_late;          /* only so many percent of a file come (0: all). The rest: 0, then desk_tell */

void desk_reset(void);         /* a server that is on, with no session */
/* A session joined at the made-up airport of desk_apt, and n aircraft in
 * every state there is. */
void desk_scene(int n);
/* From now on the real simulation (sweatbox/sim.h) flies the session's
 * aircraft at EIZZ, which are none at first, and obeys their commands, `speed`
 * times as fast as the window's clock. */
void desk_fly(double speed);
/* The same at this airport, with the aircraft of this scenario, paused: a session called name. */
void desk_lesson(const sbx_apt *a, const sbx_air *air, const char *name, double speed);
sbx_sim *desk_sim(void);
extern int64_t desk_unix;      /* that is now, for its weather */
/* That simulation gets real weather from now on: a forecast, 45 kt from the west and more above, and a report of its airport.
 * lack: V2_SBX_WIND_*, why it gets none instead. */
void desk_weather(int lack);
/* A controller has entered these about an aircraft of that simulation in the program that they control with, 0 none. */
void desk_entered(const char *callsign, int squawk, int temp_ft);
v2c *desk_client(void);
uint32_t desk_net_ms(void); /* the network's time, for what moves */
void desk_step(sbw *w, int first); /* the bench calls it each frame */
void desk_airport(const sbx_apt *a); /* the session has this one now, NULL none: sent as a file */
/* It flies by this file of the library (desk_shelve, V2_SBX_F_NAVDATA) from now on, "" none. closed: it is somebody
 * else's and private, so the window hears its cycle, not its name. 0, or -1: there is no such file. */
int desk_navdata(const char *name, int closed);
void desk_tell(void);          /* everything is sent again in the next frame, with what has changed */

/* ---- several airports in the session joined ----
 * A window that says `airports` hears of all of them, with their layouts; another one only of the first, as with the real server.
 * The first, the primary one, is what desk_airport and desk_scene set, with the ICAO of the session. These are the others.
 * From a window that says `airports` the desk obeys `airport NAME [off]`, `center NAME`, `airports` and `find TEXT`, and looks for the
 * airport as the server does: those of desk_apt_no, its library, and then what desk_source has. */
#define DESK_PLACES 16               /* the first one too */
typedef struct {
    v2_sbx_airport r;                /* change worked, state or name as you like, then desk_tell. The counts are made of desk_ac */
    uint32_t session;                /* the session that has it */
} desk_place;
extern desk_place desk_more[DESK_PLACES];
extern int desk_nmore;
extern int desk_one;                 /* a server that knows one airport in a session, as older ones do (0) */
/* The session has this one too, or another layout of it. a NULL: it is known, and its layout is on its way (r.state). */
v2_sbx_airport *desk_add(const char *icao, const sbx_apt *a, int worked);
void desk_drop(const char *icao);    /* not any more */
/* Made-up airports: 0 is EIZZ (desk_apt(1)), 1 to 15 EIZA to EIZO, the same field 40 to 210 miles around it. */
const sbx_apt *desk_apt_no(int i);
sbx_pt desk_at_no(int i, double east_ft, double north_ft); /* from the middle of that one */
/* desk_scene with its aircraft at so many of these airports in turn, every second one worked. */
void desk_scene_at(int places, int n);
/* The airports that the server has beside its library: none at first. V2_SBX_SOURCE_READY: those of
 * tests/fixtures/sweatbox/made-up.apt.dat ("Merrow Field", ZZMA). A layout of theirs comes a moment after it was asked for. */
extern v2_sbx_source desk_source;
/* It also sends where all airports of the world are: those of desk_apt_no, ZZMA, and so many others, Q0 and so on, that it knows nothing
 * else about. */
void desk_world(int others);
int desk_places_asked(void);         /* so often it was asked for that */
int desk_finds(void);                /* so often it was asked for airports by name or place */
const char *desk_found(void);        /* the newest of these questions */

/* The next command (or the next that begins with `word`) is refused with this. */
void desk_refuse(const char *word, const char *why);
void desk_forget(uint64_t aircraft);   /* it is deleted there: the window is told */
void desk_say(int kind, uint64_t aircraft, const char *text); /* a line nobody asked for */

/* Lines the window sent, the newest last ("EIN12A: taxi a 28r"; without an
 * aircraft just the line). */
int desk_sent(void);
const char *desk_line(int i);  /* < 0 from the end */
/* What the window said last that it wants to hear: "watch nav airports". */
const char *desk_watched(void);
/* The last line sent; "" none. */
const char *desk_last(void);

/* EIZZ, made up: two parallel runways and one across, taxiways with a fork,
 * stands with headings, holds, pavement. rich 0: as an .apt has it. */
const sbx_apt *desk_apt(int rich);
sbx_pt desk_at(double east_ft, double north_ft); /* from its middle */
v2_sbx_aircraft *desk_find(const char *callsign);
/* Files in its library, with what is in them. What the window sends goes there too. */
void desk_shelve(int kind, const char *name, const char *p, size_t n);
const char *desk_shelf(int kind, const char *name, size_t *n); /* NULL: there is none */

#endif
