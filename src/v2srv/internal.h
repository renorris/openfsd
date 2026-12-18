/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server internals shared by server.c, route.c, snap.c, bridge.c and
 * sector.c. Loop thread, except where snap.c says otherwise. */
#ifndef OPENFSD_V2SRV_INTERNAL_H
#define OPENFSD_V2SRV_INTERNAL_H

#include "core/buf.h"
#include "core/log.h"
#include "crypto/keytext.h"
#include "fsd/peer.h"
#include "net/fjpool.h"
#include "net/udp.h"
#include "transport/driver.h"
#include "v2/filter.h"
#include "v2/fsdmap.h"
#include "v2/msg.h"
#include "v2/state.h"
#include "v2srv/fac.h"
#include "v2srv/v2srv.h"
#include "world/world.h"

#define RX_SOCKETS_MAX 16 /* UDP sockets the server reads in parallel (rx_sockets) */
#define V2SRV_RCVBUF (16 * 1024 * 1024) /* receive buffer asked for, per socket */

#define V2S_DEMAND_COOKIE (1ull << 63)  /* DEMAND datagrams; STATE cookies stay below */
#define V2S_MAX_SECTORS 4               /* sectors one session may own */
#define V2S_SECTOR_MAX 32
#define V2S_TOKEN_MAX 96
#define V2S_FSD_POS_MS 5000u            /* @ and % to plaintext clients */
#define V2S_FSD_FAST_MS 200u            /* ^ after $SF */
#define V2S_FSD_IDLE_POS_MS 30000u      /* peer positions while no plaintext client is online */
#define V2S_METAR_PER_SESSION 8
#define V2S_METAR_TOTAL 32u

enum { VS_HELLO, VS_AUTH, VS_ONLINE, VS_CLOSING };

#define V2S_SESS_MAGIC 0x5332u /* v2s_sess.magic (V2SRV_FOREIGN_MAGIC marks the others) */
#define V2S_DEMO_MAGIC 0x444d4fu /* the first member of a demo aircraft (demo.c), an FSD peer's user */

typedef struct v2s_sess v2s_sess;
typedef struct v2s_track v2s_track;     /* track.c */
typedef struct v2s_frec v2s_frec;       /* facdata.c */
#define V2S_APLANS_MAX 4096u
typedef struct v2s_aplan v2s_aplan;     /* aplan.c */
#define V2S_FACID_MAX 32                /* FACILITY_DATA facility ids */
struct v2s_departure;                   /* track.c */
struct v2s_sess {
    uint32_t magic;         /* V2S_SESS_MAGIC: the first member, like a foreign connection's */
    struct v2srv *srv;
    tp_conn *conn;          /* NULL once the transport closed (or before a resume attaches one) */
    int state;
    uint64_t id;
    uint32_t slot;          /* world slot, WORLD_NONE before login */
    fsd_peer *peer;         /* FSD stand-in (NULL without interop) */
    char ip[64];
    char ipkey[64];         /* login rate limit key */
    /* identity */
    char label[V2_LABEL_MAX + 1];
    int cid, rating, max_rating;
    int asked_cid;           /* the LOGIN's cid, for logging a refusal before cid is set */
    uint8_t role;
    uint32_t sim_type, fsd_rev;
    uint8_t devkey_regs;    /* DEVICE_KEY_REGISTER messages this session sent (capped) */
    char real_name[65];
    char client_name[33];
    uint16_t client_major, client_minor; /* CLIENT_INFO's version (QUERY VERSION) */
    /* From CLIENT_INFO (0 if it sent none): what the client supports. A
     * feature older clients lack is offered only to clients whose caps say
     * they have it (docs/upgrades.md). */
    uint32_t client_proto;
    uint64_t client_caps;
    char aircraft[17];
    /* ATC */
    v2_atc_config position_config; /* POSITION: held inactive until the session opens a position */
    char position_artcc[V2S_FACID_MAX + 1];
    int position_active;
    uint8_t facility;
    uint32_t range_nm;
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
    char sectors[V2S_MAX_SECTORS][V2S_SECTOR_MAX + 1];
    /* motion */
    v2_validator val;
    v2_hist hist;
    v2_discrete last_disc;
    uint8_t have_disc;
    uint64_t demand_cookie;  /* the DEMAND in flight (0: none) */
    uint16_t demand_seq;
    /* reliable stream accounting (bind gating) */
    uint64_t written;
    /* FSD synthesis */
    uint32_t next_fsd_pos;
    uint32_t next_fsd_fast;
    uint32_t fast_until;     /* $SF 1 expires */
    uint8_t fsd_fast;
    /* limits */
    double msg_tokens;       /* reliable messages */
    long long msg_t;
    double search_tokens;
    long long search_t;
    double write_tokens;     /* messages that write the store: flight plans, sector claims */
    long long write_t;
    double fd_tokens;        /* facility records written (facdata.c) */
    long long fd_t;
    long long label_t;       /* last LABEL_SET */
    int bad;                 /* malformed or refused messages, decaying */
    long long bad_t;
    int metar_jobs;
    int pending_jobs;
    /* lifecycle */
    long long created_ms;
    long long file_ms;       /* the last FILE_REQUEST (facfiles.c); 0 none */
    long long token_ms;      /* last RESUME_TOKEN */
    uint8_t unbind_reason;   /* V2_UNBIND_* when it goes */
    uint8_t release_sectors; /* orderly logoff: sectors released, not held */
    uint8_t moved;           /* resumed on another edge: closed here, alive there */
    uint8_t logged_in;
    uint8_t counted;        /* in its address's sessions count */
    uint8_t online_counted; /* in its address's online count */
    uint8_t closing_queued;
    const char *close_why;
    v2s_sess *close_next;
    v2s_sess *all_prev, *all_next;
    struct v2s_p2p_sess *p2p; /* peer to peer (p2p.c), NULL until the handshake */
    char (*facsub)[V2S_FACID_MAX + 1]; /* FACILITY_SUBSCRIBE set (facdata.c), NULL = none */
    uint8_t nfacsub;
    /* flight plan: the encoded FLIGHT_PLAN message, kept in the store under
     * (cid, label) */
    uint8_t *fp;
    size_t fp_len;
    uint32_t fp_rev;
    uint32_t fp_seq;         /* +1 at every label change: older lookups are ignored */
    long long fp_touch_ms;   /* last time its plan's activity was written (unix ms) */
    long long fp_changed_ms; /* when its plan was last filed or amended (unix ms; a relinked plan keeps
                                the stored time): orders its writes in the store */
    uint8_t fp_store_due;    /* changed by a plaintext controller while its write bucket was empty */
};

/* id -> pointer (open addressing; ids 0 and 1 are never keys). */
typedef struct {
    uint64_t *k;
    void **v;
    size_t cap, n, used;
} v2s_idmap;

int v2s_idmap_add(v2s_idmap *m, uint64_t id, void *p);
void *v2s_idmap_get(const v2s_idmap *m, uint64_t id);
void v2s_idmap_del(v2s_idmap *m, uint64_t id, const void *p);
void v2s_idmap_free(v2s_idmap *m);

/* A plaintext FSD client in the world (bridge.c). */
typedef struct {
    uint64_t id;
    uint32_t slot;
    v2_filter f;
    v2_motion truth, sent;
    uint16_t seq;
    uint8_t have_truth, have_sent;
    v2_atc_config atc; /* from the last plaintext position */
} v2s_fsdc;

/* What this server knows of a sector (the authority decides). */
typedef struct {
    char name[V2S_SECTOR_MAX + 1];
    uint64_t owner;        /* session id */
    int cid;
    long long term;        /* fencing term of the owner's claim */
    long long lease_until; /* unix ms */
    uint8_t held;          /* the owner is offline: kept for its resume until lease_until */
    uint8_t used;
} v2s_sector;

/* A job on a worker thread (store calls). done runs on the loop thread;
 * sessions are found again by id there. */
typedef struct v2s_job v2s_job;
struct v2s_job {
    job base;
    struct v2srv *v;
    void (*run)(v2s_job *j);
    void (*done)(v2s_job *j);
};
void v2s_submit(struct v2srv *v, v2s_job *j);

/* Per address (IPv4, or IPv6 /64): the login rate limit, and the
 * sessions counted against cfg.max_per_ip. Kept while it has sessions or
 * was used in the last two minutes. */
typedef struct {
    char key[64];
    double tokens;
    long long t;
    unsigned sessions;      /* v2s_sess objects from here, in any state (the handshake limit) */
    unsigned online;        /* of those, logged in (the login limit) */
} v2s_addr;

/* One builder's output (snap.c). */
typedef struct {
    uint8_t (*pk)[V2_MAX_PACKET];
    udp_msg *msgs;
    size_t n, cap;
    tp_addr *to;
    unsigned long long records, dropped, packets, bytes;
} v2s_out;

/* Weather radar pictures from --v2-weather-dir (weather.c). */
#define V2S_WX_MAX 16
struct v2s_wx_job;
struct v2s_wx_pub { /* a picture published now */
    char fac[V2S_FACID_MAX + 1];
    double top, left;
    uint32_t width, height, sig, nchunks;
    size_t len;
};

struct v2srv {
    v2srv_config cfg;
    loop *l;
    workers *w;
    workers *hsw;           /* handshake key work (NULL: on the loop thread) */
    unsigned rx_sockets;    /* sockets the driver reads (tp_driver_shard_rx) */
    unsigned hs_threads;
    fsd_server *fsd;
    tp_endpoint *ep;
    tp_driver *drv;
    udp_sock sock;          /* the driver's (copied for the builders) */
    uint16_t port;
    char join[JOINLINK_MAX + 1];
    uint8_t resume_key[32];
    world *wd;
    fjpool *pool;
    v2s_out out[FJ_MAX_HELPERS + 1];
    v2s_sess *all;
    v2s_idmap ids;
    v2s_idmap fsdc;         /* plaintext clients by id */
    struct v2s_code_wait *code_wait; /* kept plans: requests at the holder */
    size_t ncode_wait;
    uint32_t code_seq;
    v2s_idmap tracks;       /* shared tracks by target (track.c) */
    struct v2s_departure *deps; /* sessions that left, until gone for good (track.c) */
    size_t ndeps, capdeps;
    v2s_frec *frec;         /* shared facility records (facdata.c) */
    size_t nfrec, capfrec;
    uint32_t *frec_ix;      /* their index by (facility, kind, key): entry + 1, 0 empty */
    size_t frec_ixcap;
    struct v2s_faccount *faccount; /* records per facility */
    size_t nfaccount, capfaccount;
    struct v2s_wx_job *wx_job; /* weather.c: the read in progress */
    struct v2s_fac *fac;      /* facfiles.c, atcauto.c: facility data and automation (NULL: none) */
    struct v2s_wx_pub wx_pub[V2S_WX_MAX];
    size_t nwx_pub;
    long long wx_next_ms;
    char wx_err[160];          /* the last problem logged */
    struct v2s_aplan **aplans; /* plans for aircraft not connected (aplan.c) */
    size_t naplans, capaplans;
    uint64_t ended_plans[V2S_APLANS_MAX]; /* withdrawals can overtake the core's replies */
    size_t next_ended;
    uint64_t *aplan_fsd;    /* plaintext pilots that came online: attach due (aplan.c) */
    size_t naplan_fsd, capaplan_fsd;
    v2_fsdmap *map;
    uint32_t next_bridge_ms;
    v2s_sess *closing;
    size_t nsess, nonline;
    /* auth */
    unsigned auth_inflight;  /* checks out: on the gate (waiting or running) or at the core */
    jobgate *gate;           /* cfg.auth_gate or own_gate */
    jobgate *own_gate;
    log_limit login_log;     /* refused logins, at info */
    /* timers (ms on the endpoint clock) */
    uint32_t now_ms;
    uint64_t now_us;
    int64_t net_off_us;          /* network time = now_us + this (cfg.net_epoch) */
    uint64_t next_tick_us;
    uint32_t next_pass_ms;
    uint32_t next_housekeep_ms;
    int draining, stopping;
    /* sectors and held plans */
    v2s_sector *sectors;
    size_t nsectors, capsectors;
    unsigned jobs;          /* v2s_jobs out */
    store *own_db;          /* the in-memory store opened when cfg.db is NULL */
    long long fp_purge_ms;  /* last purge of expired flight plans (unix ms) */
    int fp_purging;
    long long next_renew_ms;
    /* used resume nonces (single use) */
    struct { uint64_t nonce; long long until; uint8_t key[32]; uint8_t have_key; } *nonces; /* key: the
                                 transport key of the client that used it */
    size_t nnonces, capnonces;
    v2s_addr *addrs;
    size_t naddrs, capaddrs;
    /* Open-addressing indexes of the two arrays (entry + 1, 0 empty; a
     * power of two at least twice the entries), rebuilt when housekeeping
     * compacts them. NULL: plain scans. */
    uint32_t *nonce_ix, *addr_ix;
    size_t nonce_ixcap, addr_ixcap;
    unsigned metar_inflight;
    /* scratch */
    buf mb;                 /* message encoding */
    buf lb;                 /* FSD line rendering */
    buf vb;                 /* fsdmap verification */
    buf hb;                 /* messages for the control plane (hooks.route, hooks.broadcast) */
    uint32_t *list;         /* builder session list (indices into slist) */
    v2s_sess **slist;
    uint8_t *sbuilt;        /* [i]: a builder began packets for slist[i] (settle it) */
    size_t slist_cap;
    v2srv_stats st;
    uint8_t *edge_list;     /* the encoded EDGE_LIST for clients (src/ctl), or NULL */
    size_t edge_list_len;
    struct v2s_p2p *p2p;    /* peer to peer (p2p.c) */
    struct v2s_demo *demo;  /* demo aircraft (demo.c), cfg.demo_pilots of them */
    size_t ndemo_up;        /* of those, flying now */
    double tick_ms_max;
    /* per-second rates (housekeeping) */
    long long rate_ms;
    unsigned long long rate_rx_p, rate_tx_p, rate_rx_b, rate_tx_b;
    double rx_pps, tx_pps, rx_bps, tx_bps;
};

/* server.c */
v2s_sess *v2s_find(v2srv *v, uint64_t id);
/* An id for a new session (or demo aircraft): the edge number and 48 random
 * bits, not in use. 0 if none was found. */
uint64_t v2s_new_session_id(v2srv *v);
/* Encode and send one message to s. 0, or -1 (not sent: the session is
 * closed if its stream is full). */
int v2s_send(v2s_sess *s, const v2_msg *m);
void v2s_error(v2s_sess *s, uint8_t code, uint32_t ref_type, uint64_t subject, const char *param,
               const char *message);
void v2s_fatal(v2s_sess *s, uint8_t code, uint32_t ref_type, const char *message);
/* Close later (after this event): reason for unbinds, why for logs. */
void v2s_close(v2s_sess *s, uint8_t unbind_reason, const char *why);
void v2s_close_pending(v2srv *v);
void v2s_login(v2s_sess *s, const v2_msg *m);
int v2s_online(const v2s_sess *s);
/* Label or other registered fields changed (hooks.session UPDATE). */
void v2s_session_changed(v2s_sess *s);
/* Network time in ms (the server's clock). */
uint32_t v2s_now_ms(const v2srv *v);
long long v2s_wall_ms(const v2srv *v);

/* The resume-token keys (server.c): out[0] signs, any verifies; also the
 * keys peering tickets are signed with (p2p.c derives Ed25519 keys). */
size_t v2s_token_keys(v2srv *v, uint8_t (*out)[32]);

/* route.c */
void v2s_on_message(v2s_sess *s, const uint8_t *p, size_t n);
/* m to every other edge's sessions of a kind (V2SRV_TO_*), if there are edges. */
void v2s_remote_all(v2srv *v, int who, const v2_msg *m);
/* A TEXT from the server (from 0; plaintext: from "server") to one session,
 * here or elsewhere. 0, or -1. */
int v2s_server_text(v2srv *v, uint64_t to, const char *text);
/* An ATC_DATA from s (from set), routed by its dest as if s sent it. */
void v2s_route_atc_data(v2s_sess *s, const v2_msg *m);

/* track.c: shared tracks (docs/protocol-v2.md#shared-tracks) */
/* A controller's HANDOFF, POINTOUT or ATC_DATA (others are ignored). */
void v2s_track_msg(v2srv *v, uint64_t from, const v2_msg *m);
/* A plaintext controller's ATC line (the FSD server's atc hook). */
void v2s_track_fsd_line(v2srv *v, uint64_t from, slice line);
uint16_t v2s_track_code_issue(v2srv *v, const v2srv_plan_code *request);
void v2s_track_code_result(v2s_sess *s, const v2_code_result *result);
void v2s_track_code_request(v2s_sess *s, const v2_code_request *q);
/* Keep current if free in these ranges, else the first free code. Other
 * tracks, squawks and plans reserve codes. V2_CODE_NONE if none. */
uint16_t v2s_code_pick(v2srv *v, const v2_code_range *r, size_t n, uint64_t target, uint16_t current);
/* Give target's track the code by assigned (by: as them when online, else
 * as the server). 0, or -1. */
int v2s_track_set_beacon(v2srv *v, uint64_t target, uint16_t code, uint64_t by);
/* obs was just told of target (HANDLE_BIND). */
void v2s_track_bound(v2s_sess *obs, uint64_t target);
/* A session of this server came online (or resumed) / left; may_resume:
 * it may come back with the same id within the resume lifetime. */
void v2s_track_session_up(v2srv *v, uint64_t id);
void v2s_track_session_down(v2srv *v, uint64_t id, int may_resume);
void v2s_track_housekeep(v2srv *v);
/* A TRACK from another edge. */
void v2s_track_remote(v2srv *v, const v2_track *k);
size_t v2s_track_count(const v2srv *v);
/* A target's shared track as it stands (0: none; *out empty, beacon none). */
typedef struct {
    uint64_t writer, owner, handoff_to, beacon_by;
    char owner_label[17];
    uint32_t temp_alt, final_alt;
    uint16_t beacon;
    char voice[9], sp[65], sp2[65];
} v2s_track_info;
int v2s_track_view(v2srv *v, uint64_t target, v2s_track_info *out);
/* Does session s see the target (its visible table)? */
int v2s_sees_target(v2srv *v, v2s_sess *s, uint64_t target);
/* The server acting for controller `from` (a v2 session here or on another
 * edge, or a plaintext client): ATC_DATA op about target with one argument
 * (text NULL: none), as if that controller had sent it to ATC nearby: the
 * shared track changes as theirs, controllers that see the target are told,
 * plaintext clients get the FSD line from them. -1 if from is nobody that
 * can (not online, not a controller). */
int v2s_atc_as(v2srv *v, uint64_t from, uint8_t op, uint64_t target, const char *text);
/* An ATC_DATA to the controllers here (but its sender) that see its target. */
void v2s_atc_deliver_seeing(v2srv *v, const v2_msg *m);
void v2s_track_free(v2srv *v);
/* shared facility records (facdata.c) */
/* Is d a record about s itself (subject s), new or already s's? */
int v2s_facdata_own(v2s_sess *s, const v2_facility_data *d);
int v2s_facdata_msg(v2s_sess *s, const v2_facility_data *d); /* -1 when full */
void v2s_facdata_subscribe(v2s_sess *s, const v2_facility_subscribe *q);
void v2s_facdata_departed(v2srv *v, uint64_t id);
void v2s_facdata_remote(v2srv *v, const v2_facility_data *d);
void v2s_facdata_housekeep(v2srv *v);
size_t v2s_facdata_count(const v2srv *v);
void v2s_facdata_free(v2srv *v);
/* Records the server itself writes (writer 0, no subject). 0, or -1 when full. */
int v2s_facdata_server_put(v2srv *v, const char *facility, uint8_t kind, const char *key, slice value);
/* The same with a subject (the record ends when that session leaves for good). */
int v2s_facdata_server_put_s(v2srv *v, const char *facility, uint8_t kind, const char *key, uint64_t subject,
                             slice value);
/* Record i of the store (0 .. v2s_facdata_count - 1), valid until the store changes. */
typedef struct {
    const char *facility, *key;
    uint8_t kind;
    uint32_t revision;
    uint64_t writer, subject;
    slice value;
} v2s_frec_view;
int v2s_facdata_at(const v2srv *v, size_t i, v2s_frec_view *out);
void v2s_facdata_server_del(v2srv *v, const char *facility, uint8_t kind, const char *key);
/* A record's writer and value as kept now. 0, or -1 if there is none. */
int v2s_facdata_peek(v2srv *v, const char *facility, uint8_t kind, const char *key, uint64_t *writer, slice *value);

/* weather.c */
void v2s_weather_tick(v2srv *v);
void v2s_weather_stop(v2srv *v);
/* aplan.c: flight plans for aircraft not connected (docs/v2-server.md#flight-plans).
 * A controller files or amends a plan for a callsign nobody uses: the
 * server keeps it under a subject id of its own, shows it to every
 * controller, and attaches it to the next pilot to connect with that
 * callsign. */
#define V2S_APLAN_REFRESH_MS 60000
/* The plan's subject id for label (0: none). */
uint64_t v2s_aplan_id(v2srv *v, slice label);
/* The label of an absent plan's subject id; NULL if id is not one. */
const char *v2s_aplan_label(v2srv *v, uint64_t id);
/* A plan for label from controller `from` (a v2 session, a plaintext client,
 * 0: the server): kept, numbered, and delivered to v2 controllers here and
 * on other edges. bridge: rendered for plaintext clients too (not when FSD
 * already relayed it). 0, or -1 (full, or the plan does not encode). */
int v2s_aplan_put(v2srv *v, uint64_t from, slice label, const v2_plan *pl, int bridge, v2s_sess *via);
/* A v2 pilot came online (or relabelled): the absent plan of its label, if
 * any, becomes its own. 1 if a plan attached. */
int v2s_aplan_attach(v2s_sess *s);
/* A plaintext pilot came online (the FSD hook): checked at housekeeping. */
void v2s_aplan_fsd_login(v2srv *v, uint64_t id);
/* Plans kept here, for FLIGHT_PLAN_QUERY of subject 0: each as a delivery to s. */
void v2s_aplan_each(v2srv *v, v2s_sess *s);
void v2s_aplan_remote(v2srv *v, const v2_flight_plan *fp);
/* A WITHDRAWN from another edge: its copy goes (sessions are told by the caller). */
void v2s_aplan_withdrawn_remote(v2srv *v, uint64_t subject);
/* Entry i of the kept plans: made here; its FLIGHT_PLAN (0 or -1). */
int v2s_aplan_local_at(v2srv *v, size_t i);
int v2s_aplan_msg_at(v2srv *v, size_t i, v2_msg *m);
void v2s_aplan_housekeep(v2srv *v);
int v2s_aplan_lookup(void *ud, slice label, buf *fields, char code[5]);
void v2s_aplan_load(v2srv *v);
void v2s_aplan_free(v2srv *v);
/* The plan of subject ended for good (its aircraft left, or the absent plan
 * attached or expired): FLIGHT_PLAN WITHDRAWN to sessions with capability
 * NAS here, and to the other edges when local. */
void v2s_fp_withdrawn(v2srv *v, uint64_t subject, const char *label, int local);
/* The label of any session (or absent plan) this server knows; "" if none. */
void v2s_label_of(v2srv *v, uint64_t id, char *out, size_t cap);

/* Deliver m (from field set) to one v2 session; 0 or -1. */
int v2s_deliver(v2srv *v, uint64_t to, const v2_msg *m);

/* snap.c */
void v2s_tick(v2srv *v);
void v2s_pass(v2srv *v);
void v2s_on_state(v2s_sess *s, const uint8_t *p, size_t n);
void v2s_on_dgram_outcome(v2s_sess *s, uint64_t cookie, int acked);
int v2s_snap_init(v2srv *v);
void v2s_snap_free(v2srv *v);
void v2s_world_info(const v2s_sess *s, world_info *in);

/* bridge.c: plaintext FSD interop (all no-ops without an FSD server) */
void v2s_bridge_init(v2srv *v);
void v2s_bridge_join(v2s_sess *s);
void v2s_bridge_leave(v2s_sess *s);
void v2s_bridge_stop(v2srv *v);
/* Hand rendered FSD lines (CRLF or LF separated) to a peer as its input. */
void v2s_bridge_lines(fsd_peer *peer, const char *p, size_t n);
/* Render m (from s) for plaintext clients and hand it to FSD. */
void v2s_bridge_send(v2s_sess *s, const v2_msg *m);
/* Positions of v2 sessions to plaintext clients (each tick). */
void v2s_bridge_positions(v2srv *v);
/* Resolver for s's view (FSD callsigns <-> session ids). */
void v2s_resolver(v2s_sess *s, v2_resolver *r);
int v2s_is_fsd(v2srv *v, uint64_t id);
/* Resolver for the server's own view: FSD callsigns and kept plans. */
void v2s_fsd_resolver(v2srv *v, v2_resolver *r);

/* demo.c: demo traffic (cfg.demo_pilots). start: 0 or -1 (out of memory).
 * step (each tick, before world_forward): fly them and send what the world
 * and plaintext clients need. peer_closed: FSD closed a demo aircraft's
 * peer (a kick): it leaves and comes back later. free: all leave. */
int v2s_demo_start(v2srv *v);
void v2s_demo_step(v2srv *v);
void v2s_demo_peer_closed(void *v2srv_ud, void *demo);
void v2s_demo_free(v2srv *v);

/* sector.c */
void v2s_sectors_load(v2srv *v);
void v2s_sector_claim(v2s_sess *s, const v2_sector_claim *c);
void v2s_sector_release(v2s_sess *s, const char *name, int notify);
/* The owner left: hold (or release) its sectors. */
void v2s_sectors_leave(v2s_sess *s, int hold);
/* A resumed session takes its held sectors back. */
void v2s_sectors_resume(v2s_sess *s);
void v2s_sectors_expire(v2srv *v);
int v2s_owns_sector(const v2s_sess *s);
/* Flight plans (sector.c), by account and label. store: write s->fp
 * (filed or amended). touch: its activity, now (attached, refreshed).
 * detach: the session ends or changes label: its plan's relink window
 * starts now, and the session has no plan. lookup: the stored plan of
 * (cid, label), if within the relink window, is attached and announced
 * (login, resume, LABEL_SET; pilots only). housekeep: refresh attached
 * plans, purge expired ones. announce (route.c): s->fp to every
 * controller as if just filed, and to s itself as a delivery. */
/* Its plan was filed or amended just now: stamps the change (unix ms, later
 * than its previous change) that orders its writes in the store. */
void v2s_fp_changed(v2s_sess *s);
void v2s_fp_store(v2s_sess *s);
/* s->fp from $FP fields (the store's form), as filed by s. 0 or -1. */
int v2s_fp_set_fields(v2s_sess *s, slice fields, uint32_t revision);
void v2s_fp_touch(v2s_sess *s);
void v2s_fp_detach(v2s_sess *s);
void v2s_fp_lookup(v2s_sess *s);
void v2s_fp_housekeep(v2srv *v);
void v2s_fp_announce(v2s_sess *s);
long long v2s_fp_touch_ms(const v2srv *v);
/* Messages that write the store (a flight plan filed or amended, a sector
 * claimed) take a token from the session's bucket: V2S_WRITE_PER_S, burst
 * V2S_WRITE_BURST. 1 to go on; 0 refused (ERROR RATE_LIMITED, a strike). */
#define V2S_WRITE_PER_S 1.0
#define V2S_WRITE_BURST 10.0
/* Controllers whose clients keep shared tracks (capability ATC_TRACKS)
 * write more: amendments and code requests from a radar display. */
#define V2S_WRITE_TRACKS_PER_S 5.0
#define V2S_WRITE_TRACKS_BURST 30.0
int v2s_write_ok(v2s_sess *s, uint32_t type, uint64_t subject);
/* Facility records (memory only, small) have a bucket of their own: a
 * tower controller moves strips and tags targets in quick runs. */
#define V2S_FACDATA_PER_S 10.0
#define V2S_FACDATA_BURST 100.0
#define V2S_FACDATA_RECORDS 65536u   /* cfg.facility_records default */
#define V2S_FACDATA_PER_FAC 4096u    /* cfg.facility_records_per_facility default */
int v2s_facdata_ok(v2s_sess *s, uint32_t type, uint64_t subject);
/* The same without refusing anything: 1 if a token was taken. */
int v2s_write_take(v2s_sess *s);
/* Renew the leases of online owners (housekeeping). */
void v2s_sectors_renew(v2srv *v);
long long v2s_unix_ms(const v2srv *v);
/* Reliable bytes queued for a session beyond which binds wait for a later
 * pass (the transport's own limit, stream_send_max, is 256 KiB). */
#define V2S_TOKEN_KEYS 4 /* resume-token keys accepted at once */
#define V2S_BIND_BACKLOG (64u * 1024u)
/* Bounded string helpers (AGENTS.md: snprintf only for logs). Both always
 * terminate; v2s_strcpy truncates. v2s_putu appends v in base 10 or 16
 * (lowercase) at dst + len and returns the new length. */
void v2s_strcpy(char *dst, size_t cap, const char *src);
size_t v2s_putu(char *dst, size_t cap, size_t len, unsigned long long v, unsigned base);
store *v2s_db(const v2srv *v);
/* devkey.c: device keys. check runs on a worker (the LOGIN auth 3 job):
 * 0 and *res filled (ok, max_rating) if sig is pub's signature over hash
 * and pub is registered to cid, else -1. register answers DEVICE_KEY_RESULT. */
int v2s_devkey_check(store *db, int cid, const uint8_t pub[32], const uint8_t hash[64], const uint8_t sig[64],
                     fsd_auth_result *res);
void v2s_devkey_register(v2s_sess *s, const v2_msg *m);

#endif
