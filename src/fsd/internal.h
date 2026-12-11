/* FSD internals shared by server.c, registry.c and the handler files.
 * Everything here runs on the loop thread. */
#ifndef OPENFSD_FSD_INTERNAL_H
#define OPENFSD_FSD_INTERNAL_H

#include "core/buf.h"
#include "crypto/crypto.h"
#include "fsd/control.h"
#include "fsd/server.h"
#include "proto/fsd.h"

#define CALLSIGN_MAX 10
#define NAME_MAX_LEN 96
#define FSD_MAX_SEC_CENTERS 4

typedef enum {
    SESS_IDENT,   /* waiting for $ID and #AA/#AP */
    SESS_AUTH,    /* credentials being checked on a worker */
    SESS_ONLINE,
    SESS_CLOSING  /* flushing a final error, then close */
} sess_state;

typedef struct session session;
struct session {
    fsd_server *srv;
    sock_t sock;
    char ip[64];
    sess_state state;
    int dead;           /* socket closed; freed once pending_jobs == 0 */
    int overflow;       /* output queue exceeded the limit: close on next flush */
    long long close_deadline_ms; /* SESS_CLOSING: force close after this */
    int pending_jobs;
    int metar_jobs;     /* METAR requests on the worker pool */
    int write_armed;    /* LOOP_WRITE registered */
    int dirty;          /* in the flush list */
    buf in, out;

    /* identity */
    char callsign[CALLSIGN_MAX + 1];
    size_t callsign_len;
    int cid;
    char real_name[NAME_MAX_LEN];
    int rating, max_rating;
    int proto_rev;
    int is_atc;
    int sim_type;
    int registered;     /* in the registry */

    /* from $ID */
    int got_ident;
    uint16_t client_id;
    char client_name[32];
    char client_challenge[64];

    /* client auth ($ZC/$ZR) */
    int has_client_auth;
    vatsim_auth client_auth;

    /* position */
    double lat, lon;
    double range_m;     /* visibility range (meters) */
    int has_position;   /* at least one position report received */
    /* Secondary visibility centres ("'" packets, ATC only); range = range_m. */
    int sec_valid[FSD_MAX_SEC_CENTERS];
    double sec_lat[FSD_MAX_SEC_CENTERS], sec_lon[FSD_MAX_SEC_CENTERS];
    unsigned visit_stamp;
    int facility;       /* ATC facility type */
    char frequency[16];

    /* pilot state */
    int altitude, groundspeed, heading;
    char transponder[8];
    int send_fast;
    double closest_velocity_m;

    char *flight_plan;  /* $FP fields after the recipient, malloc'd */
    char beacon_code[8];

    long long login_at_ms, last_rx_ms;
    long long logon_unix, last_update_unix;

    /* registry links */
    session *hash_next;
    session *cell_prev, *cell_next;
    int cell;           /* grid cell index, -1 if not in the grid */
    session *atc_prev, *atc_next;
    session *reg_prev, *reg_next;
    session *all_prev, *all_next;
    session *dirty_next;
    session *grave_next;
};

/* ---- registry (registry.c) ---------------------------------------------- */

typedef struct registry registry;
registry *registry_new(double pilot_range_m);
void registry_free(registry *r);
/* 0 ok, -1 callsign in use. */
int registry_add(registry *r, session *s);
void registry_remove(registry *r, session *s);
session *registry_find(registry *r, slice callsign);
void registry_update_position(registry *r, session *s, double lat, double lon, double range_m);
size_t registry_count(const registry *r);

typedef void (*visit_fn)(session *from, session *to, void *ctx);
/* Every registered session except `from` whose visibility box intersects `from`'s. */
void registry_each_in_range(registry *r, session *from, visit_fn fn, void *ctx);
/* Every registered session except `from`. */
void registry_each(registry *r, session *from, visit_fn fn, void *ctx);
double registry_max_pilot_range(const registry *r);

/* ---- server (server.c) --------------------------------------------------- */

struct fsd_server {
    fsd_config cfg;
    loop *l;
    workers *w;
    registry *reg;
    sock_t listeners[8];
    size_t n_listeners;
    session *all;          /* every live session, online or not */
    session *dirty;        /* sessions with output to flush */
    session *graveyard;    /* closed sessions waiting to be freed */
    buf scratch;           /* builder for server-originated packets */
    unsigned long generation;
    struct { fsd_event_fn fn; void *ctx; } subs[8];
    size_t n_subs;
    unsigned metar_inflight;
};

/* control.c */
void fsd_view(const session *s, fsd_online *o);
void fsd_emit(fsd_server *srv, fsd_event ev, const session *s);

/* Queue bytes for a session. Never blocks; drops the session if its queue
 * exceeds the configured limit. */
void sess_send(session *s, const char *p, size_t n);
void sess_send_buf(session *s, const buf *b);
/* $ER to this session. */
void sess_error(session *s, int code, const char *param, const char *msg);
/* Queue a final error and close after flushing (used during login). */
void sess_fail(session *s, int code, const char *msg);
/* Close now: unregister (broadcasting the delete), drop the socket. */
void sess_close(session *s, const char *why);
/* Unregister now and close once queued output is flushed (or 2 s pass). */
void sess_close_after_flush(session *s, const char *why);

/* ---- routing (route.c) --------------------------------------------------- */

typedef enum {
    TO_ALL,
    TO_ATC,          /* controllers only */
    TO_SUPERVISORS,  /* rating >= SUP */
    TO_VELOCITY      /* protocol revision 101 clients only */
} audience;

void route_ranged(fsd_server *srv, session *from, audience who, const char *p, size_t n);
void route_all(fsd_server *srv, session *from, audience who, const char *p, size_t n);
/* Send to one callsign or reply $ER 7 (no such callsign) to `from`. */
void route_direct(fsd_server *srv, session *from, slice to, const char *p, size_t n);

/* ---- handlers (handle_*.c) ---------------------------------------------- */

void handle_packet(fsd_server *srv, session *s, const fsd_packet *p);

void handle_text(fsd_server *srv, session *s, const fsd_packet *p);
void handle_pilot_position(fsd_server *srv, session *s, const fsd_packet *p);
void handle_fast_position(fsd_server *srv, session *s, const fsd_packet *p);
void handle_atc_position(fsd_server *srv, session *s, const fsd_packet *p);
void handle_client_query(fsd_server *srv, session *s, const fsd_packet *p);
void handle_pro_controller(fsd_server *srv, session *s, const fsd_packet *p);
void handle_flight_plan(fsd_server *srv, session *s, const fsd_packet *p);
void handle_fp_amendment(fsd_server *srv, session *s, const fsd_packet *p);
void handle_handoff(fsd_server *srv, session *s, const fsd_packet *p);
void handle_kill(fsd_server *srv, session *s, const fsd_packet *p);
void handle_auth_challenge(fsd_server *srv, session *s, const fsd_packet *p);
void handle_metar(fsd_server *srv, session *s, const fsd_packet *p);
void handle_ping(fsd_server *srv, session *s, const fsd_packet *p);
void handle_secondary_vis(fsd_server *srv, session *s, const fsd_packet *p);

/* ---- geometry (registry.c) ---------------------------------------------- */

#define METERS_PER_NM 1852.0
double geo_distance_m(double lat1, double lon1, double lat2, double lon2);

#endif
