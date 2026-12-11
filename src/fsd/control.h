/* The FSD control API: the only FSD header the web layer includes.
 * See docs/design/fsd-web-interface.md. Every call runs on the loop thread.
 */
#ifndef OPENFSD_FSD_CONTROL_H
#define OPENFSD_FSD_CONTROL_H

#include <stddef.h>

#include "core/slice.h"

typedef struct fsd_server fsd_server;

/* A read-only view of one online client. Pointers are valid only during the
 * callback that received the view. */
typedef struct {
    const char *callsign;
    int cid;
    const char *real_name;
    int rating, max_rating;
    int is_atc;
    int proto_rev;
    const char *client_name;  /* from $ID, e.g. "vPilot" */
    const char *ip;
    double lat, lon;
    long long logon_unix, last_update_unix;
    /* pilots */
    int altitude, groundspeed, heading;
    const char *transponder;
    const char *flight_plan;  /* $FP fields after the recipient, or NULL */
    /* controllers */
    int facility;
    int vis_range_nm;
    const char *frequency;    /* "128.550", or "" */
} fsd_online;

/* ---- reads -------------------------------------------------------------- */

typedef void (*fsd_online_fn)(void *ctx, const fsd_online *o);
void fsd_each_online(fsd_server *s, fsd_online_fn fn, void *ctx);
/* 0 and fills *out (valid until the next loop iteration) if online. */
int fsd_find(fsd_server *s, slice callsign, fsd_online *out);
size_t fsd_count(fsd_server *s);
/* Increments whenever anyone logs in, logs out or reports a position. */
unsigned long fsd_generation(fsd_server *s);

/* ---- commands ----------------------------------------------------------- */

/* Send $!! with `reason` to the client, then disconnect. 0 if found. */
int fsd_kick(fsd_server *s, slice callsign, const char *reason);
/* Disconnect every session of a CID (suspension, demotion, deletion,
 * password change). Returns how many were disconnected. */
int fsd_disconnect_cid(fsd_server *s, int cid, const char *reason);
/* #TM from "server" to everyone online. */
void fsd_broadcast(fsd_server *s, const char *text);
/* #TM from "server" to one callsign. 0 if found. */
int fsd_message(fsd_server *s, slice callsign, const char *text);

/* ---- events ------------------------------------------------------------- */

typedef enum {
    FSD_EVENT_LOGIN,
    FSD_EVENT_LOGOUT,
    FSD_EVENT_UPDATE /* position, frequency or flight plan changed */
} fsd_event;

typedef void (*fsd_event_fn)(void *ctx, fsd_event ev, const fsd_online *o);
/* At most 8 subscribers. Returns 0 on success. Callbacks must not call
 * fsd_kick/fsd_disconnect_cid synchronously. */
int fsd_subscribe(fsd_server *s, fsd_event_fn fn, void *ctx);

#endif
