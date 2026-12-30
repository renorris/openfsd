/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD internals shared by server.c, registry.c and the handler files.
 * Everything here runs on the loop thread. */
#ifndef OPENFSD_FSD_INTERNAL_H
#define OPENFSD_FSD_INTERNAL_H

#include <stddef.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/text.h"
#include "net/sendpool.h"
#include "crypto/crypto.h"
#include "fsd/control.h"
#include "fsd/peer.h"
#include "fsd/server.h"
#include "net/pwguard.h"
#include "proto/fsd.h"

#define CALLSIGN_MAX 10
#define NAME_MAX_LEN 96
#define FSD_MAX_SEC_CENTERS 4
#define ADDR_KEY_MAX 48

/* ---- per-address limits (limits.c) -------------------------------------- */

/* Connection count for one peer address. IPv6
 * addresses are grouped by /64, since one host usually holds a whole /64. */
typedef struct addr_ent addr_ent;
struct addr_ent {
    char key[ADDR_KEY_MAX];
    size_t conns;
    size_t waiting;     /* scratch of make_room: how many of them have not logged in */
    addr_ent *next;
};

typedef struct addr_table addr_table;
addr_table *addr_table_new(size_t max_entries);
void addr_table_free(addr_table *t);
/* The entry for `ip`, created if new. When the table is full an idle entry is
 * recycled; NULL if none is idle. */
addr_ent *addr_lookup(addr_table *t, const char *ip);
/* Free entries with no connections. */
void addr_sweep(addr_table *t);
/* "192.0.2.1" stays as is; IPv6 becomes its /64 ("2001:db8:0:1::/64"). */
void addr_key(const char *ip, char out[ADDR_KEY_MAX]);
/* The /48 of an IPv6 address, as a name for addr_lookup. 0, or -1 for IPv4. */
int addr_site(const char *ip, char out[ADDR_KEY_MAX]);

/* ---- lines that go to many people (limits.c) -------------------------------
 *
 * What one client may send: two token buckets, refilled when they are used.
 * FAN_TEXT is text messages, to one person too. FAN_OTHER is the lines for
 * everybody in range, or for everybody, that clients send by themselves:
 * positions (5 or 6 a second), questions, flight plans. */
enum { FAN_TEXT, FAN_OTHER, FAN_KINDS };

typedef struct {
    double tokens; /* what is left */
    double over;   /* dropped, less what the time since has forgiven */
    long long ms;
} fan_bucket;

typedef enum { FAN_OK, FAN_DROP, FAN_CUT } fan_verdict;
void fan_init(fan_bucket b[FAN_KINDS], long long now_ms);
/* FAN_DROP: this line goes nowhere. FAN_CUT: nor does the client stop. *kind
 * says which bucket it was. */
fan_verdict fan_take(fan_bucket b[FAN_KINDS], const fsd_packet *p, long long now_ms, int *kind);

/* ---- fast-position tiers (tiers.c) ----------------------------------------
 *
 * Fast positions (`^`, 5 Hz) go to each pilot in range at a rate set by how
 * far away it is (cfg.tiers): near receivers get every line, farther ones at
 * most one per tier interval. Lines are dropped whole, never changed or
 * reordered. A line that differs from the last one every tier got (heading,
 * pitch, bank, velocity, on-ground) goes to every tier, and so does the
 * first line of a stream. Which lines a tier gets depends only on the
 * sender's stream, not on the receiver: no per-pair state. */

/* One sender's stream, as the tier rule sees it. */
typedef struct {
    int valid;          /* a fast position was seen */
    long long prev_ms;  /* when the previous one arrived */
    /* The last line every tier received. */
    double heading, pitch, bank;
    double vx, vy, vz;
    int on_ground;
} tier_state;

/* What the rule reads from one fast position. */
typedef struct {
    double heading, pitch, bank; /* degrees */
    double vx, vy, vz;           /* m/s */
    int on_ground;
} tier_sample;

/* Past any of these, a line goes to every tier. */
#define TIER_HEADING_DEG 5.0
#define TIER_PITCH_DEG 5.0
#define TIER_BANK_DEG 10.0
#define TIER_VEL_MPS 2.5

/* The tiers that receive this line, bit k for tier k (nearest first). The
 * bits run from bit 0 up: a tier that gets a line means every nearer tier
 * does. A tier gets the first line in each of its interval-long time slots
 * (offset by phase_ms, so senders do not all cross a slot edge together).
 * Updates st. */
unsigned tier_mask(const fsd_tier *tiers, size_t n, tier_state *st, long long now_ms, uint32_t phase_ms,
                   const tier_sample *smp);

typedef enum {
    SESS_IDENT,   /* waiting for $ID and #AA/#AP */
    SESS_AUTH,    /* credentials being checked on a worker */
    SESS_ONLINE,
    SESS_CLOSING  /* flushing a final error, then close */
} sess_state;

typedef struct session session;
struct session {
    /* What a broadcast touches, together in the first cache line. */
    buf out;
    session *flush_next;    /* link in srv->lazy or srv->lead */
    size_t out_off;     /* bytes of `out` already written to the socket */
    uint32_t wrote_ms;      /* low 32 bits of srv->now_ms at the last flush that wrote it */
    unsigned char state;    /* sess_state */
    unsigned char dead;     /* socket closed; freed once pending_jobs == 0 */
    unsigned char overflow; /* output queue exceeded the limit: close on next flush */
    unsigned char dirty;    /* SESS_LAZY | SESS_LEAD | SESS_URGENT: the flush lists it is in; SESS_BATCHED */

    unsigned char is_atc;
    text_lang lang;         /* what this person reads: everything the server says to them is in it */

    /* As a sender of fast positions: where the tier rule is in its stream. */
    tier_state tiers;
    uint32_t tier_phase;    /* ms, random per session */

    /* position */
    double lat, lon;
    double range_m;     /* visibility range (meters) */
    int proto_rev;
    int has_position;   /* at least one position report received */
    /* Secondary visibility centres ("'" packets, ATC only); range = range_m.
     * Set through registry_set_secondary. */
    int sec_valid[FSD_MAX_SEC_CENTERS];
    double sec_lat[FSD_MAX_SEC_CENTERS], sec_lon[FSD_MAX_SEC_CENTERS];
    uint32_t reg_slot;  /* registry slot while registered */
    int registered;     /* in the registry */

    fsd_server *srv;
    sock_t sock;
    char ip[64];
    long long close_deadline_ms; /* SESS_CLOSING: force close after this */
    int pending_jobs;
    int metar_jobs;     /* METAR requests waiting for their answer */
    addr_ent *addr;     /* per-address counters; holds one of addr->conns */
    addr_ent *site;     /* the same for its IPv6 /48, or NULL */
    fan_bucket fan[FAN_KINDS];
    long long fan_told_ms; /* when it was last told that a line was dropped */
    double in_tokens;   /* input byte budget (token bucket) */
    long long in_ms;    /* last refill */
    int read_paused;    /* out of input budget: not polled for reading */
    int write_armed;    /* LOOP_WRITE registered */
    buf in;             /* an incomplete line carried over between reads */
    size_t out_peak;    /* most output queued at a flush since the last tick */

    /* identity */
    uint64_t id;        /* session id (edge << 48 | 48 random bits), set at login */
    unsigned char is_peer;     /* a v2 session's stand-in (peer.c): no socket */
    unsigned char peer_closing;/* queued for closing after the flush (peer.c) */
    unsigned char peer_quiet;  /* closed by its owner: no closed hook */
    void *peer_user;
    char *peer_why;            /* why it was closed, UTF-8, for its owner; or NULL */
    session *peer_next;        /* srv->peer_close list */
    char label[CALLSIGN_MAX + 1]; /* peers: the v2 label (callsign holds the FSD alias) */
    char callsign[CALLSIGN_MAX + 1];
    size_t callsign_len;
    int cid;
    char real_name[NAME_MAX_LEN];
    int rating, max_rating;
    unsigned epoch;            /* its account's when it logged in (fsd_auth_result) */
    int sim_type;

    /* from $ID */
    int got_ident;
    uint16_t client_id;
    char client_name[32];
    char client_challenge[64];

    /* client auth ($ZC/$ZR) */
    int has_client_auth;
    vatsim_auth client_auth;

    int facility;       /* ATC facility type */
    char frequency[16];

    /* pilot state */
    int altitude, groundspeed, heading;
    char transponder[8];
    int send_fast;

    char *flight_plan;  /* $FP fields after the recipient, malloc'd */
    /* its stored copy (plans.c): writes take a token (FSD_PLAN_WRITES_*),
     * one at a time; a change while one is out is written after it */
    double plan_tokens;
    long long plan_t, plan_touch_ms;
    long long plan_changed_ms; /* when it was last filed or amended (unix ms): orders its writes */
    unsigned char plan_dirty, plan_busy, plan_lookup;
    unsigned char plan_ended; /* 1: it left, its end not yet written; 2: written */
    char beacon_code[8];

    long long login_at_ms, last_rx_ms;
    long long logon_unix, last_update_unix;

    session *all_prev, *all_next;
    session *wait_prev, *wait_next; /* srv->waiting */
    int in_waiting;
    session *urgent_next;   /* link in srv->dirty */
    session *grave_next;
};

#define SESS_LAZY 1u   /* in srv->lazy: written at the next coalesced flush */
#define SESS_URGENT 2u /* in srv->dirty: written at the end of this loop pass */
#define SESS_BATCHED 4u /* in the write batch being built (fsd_server_flush) */
#define SESS_LEAD 8u   /* in srv->lead: a broadcast after a quiet spell, written at the end of this pass */

/* sess_queue reads only the first cache line of a session. */
typedef char session_head_fits_a_line[offsetof(session, dirty) < 64 ? 1 : -1];

/* ---- registry (registry.c) ---------------------------------------------- */

/* Audience flags: who a client is, and who a query wants. */
#define REG_ATC 1u        /* controllers */
#define REG_VELOCITY 2u   /* protocol revision 101 */
#define REG_SUPERVISOR 4u /* rating >= SUP */
#define REG_REAL 8u       /* a plaintext FSD client, not a v2 session's peer */

#define REG_ERR_IN_USE (-1) /* callsign taken */
#define REG_ERR_NOMEM (-2)

typedef struct registry registry;
registry *registry_new(void);
void registry_free(registry *r);
/* 0, REG_ERR_IN_USE or REG_ERR_NOMEM. The client is filed at s->lat/lon
 * with s->range_m. */
int registry_add(registry *r, session *s);
void registry_remove(registry *r, session *s);
session *registry_find(registry *r, slice callsign);
/* Move a client and set its range. 0, or REG_ERR_NOMEM with the client
 * where it was. */
int registry_update_position(registry *r, session *s, double lat, double lon, double range_m);
/* Set secondary visibility centre idx (0..FSD_MAX_SEC_CENTERS-1). 0 or
 * REG_ERR_NOMEM. */
int registry_set_secondary(registry *r, session *s, int idx, double lat, double lon);
size_t registry_count(const registry *r);

/* Where a client is, for distance tiers: its latest reported position and
 * altitude (from @, ^, #SL or #ST). Kept beside the index, not in it, so an
 * update is three stores. */
void registry_set_point(registry *r, session *s, double lat, double lon, double alt_ft);

/* Visitors must not add, remove or move clients. */
typedef void (*visit_fn)(session *from, session *to, void *ctx);

/* A fast position's thinning, for registry_each_in_range_tiers. */
typedef struct {
    const fsd_tier *tiers;
    size_t n;
    unsigned mask;              /* tier_mask() for this line */
    double lat, lon, alt_ft;    /* the sender, as of this line */
    unsigned long long dropped; /* out: receivers left out */
} tier_query;
/* Every other registered client carrying all of the `need` flags whose
 * visibility box intersects one of `from`'s. Each is visited once. */
void registry_each_in_range(registry *r, session *from, unsigned need, visit_fn fn, void *ctx);
/* The same, leaving out pilots whose tier (by 3D distance from tq's point to
 * theirs) is not in tq->mask. Controllers are never left out. */
void registry_each_in_range_tiers(registry *r, session *from, unsigned need, tier_query *tq, visit_fn fn,
                                  void *ctx);
/* Every registered client except `from` carrying all of the `need` flags. */
void registry_each(registry *r, session *from, unsigned need, visit_fn fn, void *ctx);

/* The range-test kernel in use ("avx2", "neon", "sse2" or "scalar"), and a
 * way to pick one: tests compare them. -1 if this build or processor
 * lacks it. */
const char *registry_kernel(const registry *r);
int registry_set_kernel(registry *r, const char *name);
/* 0 if the index is consistent (tests). */
int registry_check(const registry *r);
/* Memory held by the index, in bytes. */
size_t registry_bytes(const registry *r);

/* ---- server (server.c) --------------------------------------------------- */

struct fsd_server {
    fsd_config cfg;
    loop *l;
    workers *w;
    registry *reg;
    sock_t listeners[8];
    size_t n_listeners;
    session *all;          /* every live session, online or not */
    session *dirty;        /* sessions to write at the end of this pass */
    session *lazy;         /* sessions holding broadcasts for the next coalesced flush */
    session *lead;         /* sessions to write at the end of this pass: their first broadcast after a quiet spell */
    long long lazy_deadline_ms;
    int lazy_armed;        /* lazy_deadline_ms is set */
    uint32_t lead_ms;      /* quiet spell that makes a broadcast leading (flush_ms), 0 = never */
    long long now_ms;      /* loop_now_ms() as of the latest read or flush */
    session *graveyard;    /* closed sessions waiting to be freed */
    sendpool *sp;          /* write threads (see fsd_server_flush) */
    send_item *batch;      /* one flush's writes */
    size_t batch_cap;
    buf scratch;           /* builder for server-originated packets */
    char *rbuf;            /* where every session's socket is read into */
    unsigned long generation;
    struct { fsd_event_fn fn; void *ctx; } subs[8];
    size_t n_subs;
    size_t n_clients;      /* sessions in `all` */
    /* Newest first: everybody who has not logged in (and some who have, until
     * make_room comes across them). */
    session *waiting;
    addr_table *addrs;
    /* Password checks: at most cfg.auth_concurrency on the workers, a
     * bounded number waiting (cfg.auth_gate, shared with v2 logins, or
     * own_gate), the rest refused. */
    jobgate *gate;
    jobgate *own_gate;
    /* Who may try a password at all (cfg.guard, shared, or own_guard). */
    pwguard *guard;
    pwguard *own_guard;
    log_limit busy_log;    /* logins refused busy */
    log_limit addr_log;    /* connections refused: full, or too many from one address */
    log_limit flood_log;   /* clients disconnected: they send too much, or do not read */
    log_limit ident_log;   /* clients of an unknown kind */
    log_each login_log;    /* who logged in, for each account */
    unsigned metar_inflight;
    int stopping;
    int draining;
    int shed;              /* refuse new logins (overload) */
    fsd_stats st;          /* counters; the gauges are filled in by fsd_get_stats */
    /* v2 interop (peer.c) */
    fsd_peer_hooks hooks;
    size_t n_peers;        /* peers in `all` (not counted in n_clients) */
    size_t n_real_online;  /* plaintext clients online */
    session *peer_close;   /* peers to close after this flush round */
    struct id_map *ids;    /* session id -> online session */
    uint64_t id_ctr;       /* ids when the CSPRNG fails */
};

/* peer.c */
int peer_ids_add(fsd_server *srv, session *s);
void peer_ids_remove(fsd_server *srv, session *s);
session *peer_ids_find(fsd_server *srv, uint64_t id);
void peer_ids_free(fsd_server *srv);
/* A fresh session id for this server's edge (never 0, never in use). */
uint64_t peer_new_id(fsd_server *srv);
/* Hand a peer's queued output to its owner (from the flush). */
void peer_drain(fsd_server *srv, session *s);
/* Why a peer is being closed, for its user to read (UTF-8, or Latin-1). */
void peer_set_why(session *s, slice text, int latin1);
/* Close the peers queued by peer_drain (after a flush round). */
void peer_close_pending(fsd_server *srv);

/* control.c */
void fsd_view(const session *s, fsd_online *o);
void fsd_emit(fsd_server *srv, fsd_event ev, const session *s);

/* Output is queued per session and written in batches, never blocking; a
 * session whose queue exceeds the configured limit is dropped.
 *
 * sess_send is for anything a client is waiting on (replies, errors,
 * private messages): it is written at the end of the current loop pass.
 * sess_queue is for broadcasts: it may wait up to cfg.flush_ms so that the
 * many lines a client in busy airspace receives share one write, except that
 * (with cfg.flush_leading) the first line after a client has gone a whole
 * interval without a write is written at the end of the pass. Whatever is
 * written first takes everything queued, so order is kept. */
void sess_append_slow(session *s, const char *p, size_t n);
static inline void sess_append(session *s, const char *p, size_t n)
{
    buf *o = &s->out;
    if (n <= o->cap - o->len) {
        memcpy(o->p + o->len, p, n);
        o->len += n;
    } else {
        sess_append_slow(s, p, n); /* grow, or mark the overflow */
    }
}
/* Reads and writes only the session's first cache line and the queue's tail. */
static inline void sess_queue(fsd_server *srv, session *s, const char *p, size_t n)
{
    if (s->dead | s->overflow)
        return;
    sess_append(s, p, n);
    if (!s->dirty) {
        /* Not written for a whole interval: this line goes now, and only
         * what follows it within the interval waits. */
        if (srv->lead_ms && (uint32_t)srv->now_ms - s->wrote_ms >= srv->lead_ms) {
            s->dirty = SESS_LEAD;
            s->flush_next = srv->lead;
            srv->lead = s;
        } else {
            s->dirty = SESS_LAZY;
            s->flush_next = srv->lazy;
            srv->lazy = s;
        }
    }
}
void sess_send(session *s, const char *p, size_t n);
void sess_send_buf(session *s, const buf *b);
/* $ER to this session. msg is in its language: TL(s->lang, ...). */
void sess_error(session *s, int code, const char *param, const char *msg);
/* Queue a final error and close after flushing (used during login). */
void sess_fail(session *s, int code, text_ref msg);
/* Peers (peer.c). */
session *sess_new_peer(fsd_server *srv);
void sess_input_line(session *s, slice line);
/* Close now: unregister (broadcasting the delete), drop the socket. why is
 * for the log (TE); the owner of a peer is told why as well. */
void sess_close(session *s, const char *why);
/* The same for a reason that a peer's user may read, in their language. */
void sess_close_told(session *s, text_ref why);
/* Unregister now and close once queued output is flushed (or 2 s pass). */
void sess_close_after_flush(session *s, text_ref why);

/* ---- routing (route.c) --------------------------------------------------- */

typedef enum {
    TO_ALL,
    TO_ATC,          /* controllers only */
    TO_SUPERVISORS,  /* rating >= SUP */
    TO_VELOCITY      /* protocol revision 101 clients only */
} audience;

void route_ranged(fsd_server *srv, session *from, audience who, const char *p, size_t n);
/* route_ranged, leaving out the pilots whose tier tq->mask lacks. */
void route_ranged_tiers(fsd_server *srv, session *from, audience who, tier_query *tq, const char *p, size_t n);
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

/* ---- stored flight plans (plans.c) -------------------------------------------- */

/* A plaintext pilot's plan changed (filed, amended): write it (rate-limited
 * and coalesced; the line is relayed regardless). */
#define FSD_PLAN_WRITES_PER_S 1.0
#define FSD_PLAN_WRITES_BURST 10.0
void plan_changed(session *s);
/* A plaintext pilot logged in: its stored plan, if any, is attached and
 * announced to controllers as if just filed. */
void plan_login(session *s);
/* It left: the plan's relink window starts now. */
void plan_logout(session *s);
/* Once a second: refresh attached plans, write coalesced changes. */
void plan_tick(fsd_server *srv);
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
