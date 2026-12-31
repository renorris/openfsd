/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server internals shared by server.c, route.c, snap.c, bridge.c and
 * sector.c. Loop thread, except where snap.c says otherwise. */
#ifndef OPENFSD_V2SRV_INTERNAL_H
#define OPENFSD_V2SRV_INTERNAL_H

#include "core/buf.h"
#include "core/log.h"
#include "core/text.h"
#include "crypto/keytext.h"
#include "fsd/peer.h"
#include "net/fjpool.h"
#include "net/udp.h"
#include "transport/driver.h"
#include "v2/acconfig.h"
#include "v2/filter.h"
#include "v2/fsdmap.h"
#include "v2/msg.h"
#include "v2/state.h"
#include "v2srv/v2srv.h"
#include "world/world.h"

#define RX_SOCKETS_MAX 16 /* UDP sockets the server reads in parallel (rx_sockets) */
#define V2SRV_RCVBUF (16 * 1024 * 1024) /* receive buffer asked for, per socket */
#define V2SRV_SNDBUF (4 * 1024 * 1024)  /* send buffer, with voice: a frame to thousands of listeners at once */
#define V2SRV_SNDBUF_LOW (1024 * 1024)  /* with less than this, frames to 1,000 listeners lose some */

#define V2S_DEMAND_COOKIE (1ull << 63)  /* DEMAND datagrams; STATE cookies stay below */
#define V2S_MAX_SECTORS 4               /* sectors one session may own */
#define V2S_SECTOR_MAX 32
#define V2S_TOKEN_MAX 96
#define V2S_TOKEN_REFRESH_MS 60000
#define V2S_FSD_POS_MS 5000u            /* @ and % to plaintext clients */
#define V2S_FSD_FAST_MS 200u            /* ^ after $SF */
#define V2S_FSD_IDLE_POS_PER_S 400u     /* peer positions a second while no plaintext client is online: the
                                         * website and the data feeds alone read them */
#define V2S_FSD_IDLE_POS_MAX_MS 30000u
#define V2S_METAR_PER_SESSION 8
#define V2S_METAR_TOTAL 32u

#define V2S_KILLED_ROWS 32u /* killed.c: rows of a server in the store */

enum { VS_HELLO, VS_AUTH, VS_ONLINE, VS_CLOSING };

#define V2S_SESS_MAGIC 0x5332u /* v2s_sess.magic (V2SRV_FOREIGN_MAGIC marks the others) */
#define V2S_DEMO_MAGIC 0x444d4fu /* the first member of a demo aircraft (demo.c), an FSD peer's user */

/* The pressure altitude difference one aircraft's client gives
 * (v2s_pdelta_set); the one in force is in its world entity. */
typedef struct {
    int32_t want;   /* the newest */
    uint32_t at;    /* network ms of the last change, if set */
    uint8_t set, due;
} v2s_pdelta;

typedef struct v2s_sess v2s_sess;

/* What a virtual session does with what reaches it. A virtual session has no
 * connection and no person behind it: the server is its client (the sweatbox's
 * aircraft and desk, sweatbox.c). It is online, in the world (it observes
 * nothing) and an FSD peer like any other, so text, plans, queries, searches,
 * kicks, the web pages and plaintext clients find it by the code that is
 * there. It has no limits, no resume token and no peer to peer, it counts as
 * nobody's login, and nothing about it is written to the store. */
typedef struct {
    /* A message for it (V2_MSG_*, see v2s_virtual_takes): from a tick, never
     * from inside the call that sent it, so it may answer. */
    void (*message)(v2s_sess *s, const v2_msg *m);
    /* Someone else ended it (a kill, a kick, the server stopping): it goes
     * when this returns, and its owner is forgotten. May run inside FSD
     * handling: take a note, send nothing. Not called for v2s_virtual_close. */
    void (*closed)(v2s_sess *s, const char *why);
} v2s_virtual;
#define V2S_VIRTUAL_QUEUE (256u * 1024u) /* bytes of messages waiting for the next tick; more are dropped */
#define V2S_VIRTUAL_PER_TICK 64u         /* messages handled in one */

struct v2s_sess {
    uint32_t magic;         /* V2S_SESS_MAGIC: the first member, like a foreign connection's */
    struct v2srv *srv;
    tp_conn *conn;          /* NULL once the transport closed (or before a resume attaches one) */
    const v2s_virtual *virt; /* a virtual session: conn is always NULL */
    void *owner;            /* of a virtual session: whose it is, NULL once it is given up */
    int state;
    uint64_t id;
    uint32_t slot;          /* world slot, WORLD_NONE before login */
    uint8_t voice_copies;   /* it loses voice packets: gets the frame before again with each (voice.c); up
                             * here, because a fan-out reads this line of every listener */
    fsd_peer *peer;         /* FSD stand-in (NULL without interop) */
    char ip[64];
    char ipkey[64];         /* login rate limit key */
    /* identity */
    char label[V2_LABEL_MAX + 1];
    text_lang lang;         /* what this person reads: everything the server says to them is in it. Of the
                             * next two, as docs/protocol-v2.md ("Language") has it */
    text_lang lang_asked;   /* the client's (LANGUAGE), or -1; chosen: by the user, not their computer's */
    uint8_t lang_chosen;
    uint8_t lang_known;     /* the account was read here: a resume on another edge does not */
    char account_lang[V2_LANGUAGE_MAX + 1u]; /* the account's, as a tag; "" none */
    int cid, rating, max_rating;
    uint32_t epoch;         /* the account's when it logged in, or its token's (killed.c) */
    int asked_cid;           /* the LOGIN's cid, for logging a refusal before cid is set */
    uint8_t role;
    uint32_t sim_type, fsd_rev;
    uint8_t devkey_regs;    /* DEVICE_KEY_REGISTER messages this session sent (capped) */
    char real_name[65];
    char client_name[33];
    /* From CLIENT_INFO (0 if it sent none): what the client supports. A
     * feature older clients lack is offered only to clients whose caps say
     * they have it (docs/upgrades.md). */
    uint32_t client_proto;
    uint64_t client_caps;
    v2s_pdelta pd;          /* its aircraft's pressure altitude (PRESSURE_DELTA) */
    struct v2s_told *told;  /* the sessions it was sent a SESSION_NAME for (names.c), or NULL */
    char aircraft[17];
    /* ATC */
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
    uint8_t fsd_fast;        /* a plaintext pilot is close: $SF 1 */
    uint8_t acc_told;        /* plaintext clients got acc_sent (acconfig.c) */
    v2_acc acc_sent;
    uint32_t acc_next;       /* the next change not before this */
    /* limits */
    double msg_tokens;       /* reliable messages */
    long long msg_t;
    double search_tokens;
    long long search_t;
    double write_tokens;     /* messages that write the store: flight plans, sector claims */
    long long write_t;
    long long label_t;       /* last LABEL_SET */
    int bad;                 /* malformed or refused messages, decaying */
    long long bad_t;
    int metar_jobs;
    int pending_jobs;
    /* lifecycle */
    long long created_ms;    /* or since when it is in its state, for VS_AUTH and VS_CLOSING */
    long long token_ms;      /* last RESUME_TOKEN */
    uint8_t unbind_reason;   /* V2_UNBIND_* when it goes */
    uint8_t release_sectors; /* orderly logoff: sectors released, not held */
    uint8_t logged_in;
    uint8_t in_log;         /* its coming was logged: so will be that it left */
    uint8_t counted;        /* in its address's sessions count */
    uint8_t online_counted; /* in its address's online count */
    uint8_t closing_queued;
    const char *close_why;
    v2s_sess *close_next;
    v2s_sess *all_prev, *all_next;
    v2s_sess *quiet_prev, *quiet_next; /* no LOGIN yet (v2srv.quiet_head) */
    uint8_t quiet;
    uint8_t hello; /* no LOGIN has come: counted in v2srv.nhello */
    struct v2s_p2p_sess *p2p; /* peer to peer (p2p.c), NULL until the handshake */
    struct v2s_vsess *voice; /* voice (voice.c), NULL while offline or without the capability */
    /* flight plan: the encoded FLIGHT_PLAN message, kept in the store under
     * (cid, label) */
    uint8_t *fp;
    size_t fp_len;
    uint32_t fp_rev;
    uint32_t fp_seq;         /* +1 at every label change: older lookups are ignored */
    long long fp_touch_ms;   /* last time its plan's activity was written (unix ms) */
    long long fp_changed_ms; /* when its plan was last filed or amended (unix ms; a relinked plan keeps
                                the stored time): orders its writes in the store */
    uint8_t fp_known;        /* the plan that is looked up is no news to anybody (held.c) */
    uint8_t fp_store_due;    /* changed by a plaintext controller while its write bucket was empty */
    /* a restart or a move (held.c) */
    uint8_t away;            /* it was told that the server goes: nothing more is sent on its connection */
    uint8_t away_ok;         /* and it has answered */
    long long held_until;    /* it is here without a connection, from the server before (wall ms), or 0 */
    buf later;               /* messages for it, until it is back */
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
    v2s_pdelta pd;
    /* aircraft configuration (acconfig.c) */
    v2_acc acc;
    uint8_t acc_known;       /* a whole one came */
    uint8_t acc_asks;        /* times the server asked for it */
    uint32_t acc_next;       /* ask again then */
    uint32_t acc_until;      /* the next position tells it, if the filter let nothing pass by then */
    /* a controller's frequencies, from its position (the sweatbox) */
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
} v2s_fsdc;

/* Something to do about a configuration at the next tick (acconfig.c). */
#define V2S_ACC_JOBS 512u
typedef struct {
    uint64_t id;             /* the v2 aircraft asked about, or the plaintext client */
    uint8_t what, nto;
    char to[V2_FSD_CALLSIGN_MAX];
} v2s_acc_job;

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

/* Per address (IPv4, or IPv6 /64), and for all /64s of an IPv6 /48 together:
 * the sessions counted against cfg.max_per_ip. Kept while it has any. */
typedef struct {
    char key[64];
    unsigned n[3];          /* AC_* */
} v2s_addr;
enum {
    AC_SESSIONS,            /* v2s_sess objects from here, in any state (the handshake limit) */
    AC_ONLINE,              /* of those, logged in (the login limit) */
    AC_QUIET                /* of those, without a LOGIN yet (quiet_add) */
};

/* One builder's output (snap.c). */
typedef struct {
    uint8_t (*pk)[V2_MAX_PACKET];
    udp_msg *msgs;
    size_t n, cap;
    tp_addr *to;
    unsigned long long records, dropped, packets, bytes;
} v2s_out;

typedef struct {
    uint64_t id;
    char label[V2_LABEL_MAX + 1];
} v2s_plane_id;

struct v2srv {
    v2srv_config cfg;
    loop *l;
    workers *w;
    workers *hsw;           /* handshake key work (NULL: on the loop thread) */
    unsigned rx_sockets;    /* sockets the driver reads (tp_driver_shard_rx) */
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
    v2s_acc_job acc[V2S_ACC_JOBS];
    unsigned nacc;
    struct v2s_names *names; /* sessions elsewhere, by the name their edge gave (names.c), or NULL */
    v2_fsdmap *map;
    uint32_t next_bridge_ms;
    v2s_sess *closing;
    size_t nsess, nonline;  /* virtual ones are in neither */
    uint32_t fell_silent;   /* v2srv_fell_silent */
    size_t nvirtual;        /* virtual sessions online */
    buf vq;                 /* messages for them: id (8), length (4), the message */
    size_t vq_off;          /* handled so far */
    /* auth */
    unsigned auth_inflight;  /* checks out: on the gate (waiting or running) or at the core */
    jobgate *gate;           /* cfg.auth_gate or own_gate */
    jobgate *own_gate;
    pwguard *guard;          /* cfg.guard or own_guard */
    pwguard *own_guard;
    log_limit login_log;     /* refused logins, at info */
    log_each online_log;     /* who came online, for each account */
    /* timers (ms on the endpoint clock) */
    uint32_t now_ms;
    uint64_t now_us;
    int64_t net_off_us;          /* network time = now_us + this (cfg.net_epoch) */
    uint64_t next_tick_us;
    uint32_t next_pass_ms;
    uint32_t next_housekeep_ms;
    int draining, stopping;
    int away;                    /* V2_AWAY_*: its clients were told that it goes (held.c) */
    size_t nheld;                /* sessions with held_until */
    size_t later_bytes;          /* in v2s_sess.later, all of them */
    v2s_plane_id *plane_ids;     /* of aircraft that are to come back (held.c) */
    size_t nplane_ids;
    uint32_t away_ms;            /* when away began */
    struct { uint64_t id; char why[256]; } outs[32]; /* thrown out while their clients were on the way here */
    unsigned nouts;
    uint32_t away_keep_ms;       /* and how long the sessions are kept for: their tokens are good for that long */
    uint8_t sbx_due;             /* cfg.hold is over, and the sweatbox does not know yet */
    /* cfg.rest: no ticks while nobody is here (server.c, "nobody here") */
    uint8_t empty;               /* nobody is connected: the time of training sessions stands still */
    uint8_t resting;             /* and there are no ticks either */
    uint64_t busy_us;            /* the last time that somebody was here, or something was left to do */
    uint64_t rested_us;          /* resting since then, */
    uint64_t rest_until_us;      /* and until then at most */
    size_t watchers;             /* v2srv_watchers */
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
    /* Sessions that were killed, here or on another edge: their tokens are
     * refused until the last of them has expired (until, Unix s). */
    struct { uint64_t id; long long until; } *killed;
    size_t nkilled, capkilled;
    v2srv_account *accounts; /* that were changed, the oldest first */
    size_t naccounts, capaccounts;
    uint32_t kills; /* added here to either, ever */
    int killed_saving, killed_dirty; /* killed.c: the list goes to the store, or has to */
    long long killed_retry_ms;       /* not before, if it could not be written */
    uint64_t killed_rows[V2S_KILLED_ROWS]; /* what is in this server's rows, as a hash; 0: nothing */
    int killed_reading, killed_again; /* and is read again */
    v2s_sess *quiet_head, *quiet_tail; /* handshake done, no LOGIN yet: the oldest first */
    size_t nquiet, quiet_max;
    size_t nhello; /* of nsess, those without a LOGIN: the quiet ones, and those whose handshake or end is under way */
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
    struct v2s_voice *voice; /* voice (voice.c), NULL: off */
    double build_us;        /* time of the builders per session, for slices (snap.c) */
    struct v2s_demo *demo;  /* demo aircraft (demo.c), cfg.demo_pilots of them */
    struct v2s_sweatbox *sbx; /* the sweatbox (sweatbox.c), or NULL: this server has none */
    size_t ndemo_up;        /* of those, flying now */
    v2srv_tick ticks[V2SRV_TICKS]; /* by number, modulo; the newest is not over yet (snap.c) */
    uint64_t ntick;              /* its number; 0: none yet */
    uint8_t tick_over;           /* it is over, and no other has begun: resting */
    loop_times tick_times;       /* the loop's times and the records sent when it began */
    unsigned long long tick_records;
    /* per-second rates (housekeeping) */
    long long rate_ms;
    unsigned long long rate_rx_p, rate_tx_p, rate_rx_b, rate_tx_b;
    double rx_pps, tx_pps, rx_bps, tx_bps;
};

/* held.c */
/* It is online, but cannot be sent anything now: v2s_send puts it by. */
int v2s_away(const v2s_sess *s);
/* What is written down for the next server: a field (tag, length, value), and the next one of a record (0: none). */
void v2s_f_num(buf *b, uint8_t tag, uint64_t v);
void v2s_f_bytes(buf *b, uint8_t tag, const void *p, size_t n);
int v2s_field(slice *r, uint8_t *tag, slice *f);
void v2s_training_record(buf *out, const buf *fields);
void v2s_trainer_record(buf *out, uint64_t id, uint32_t cur, const char at[8], uint32_t khz);
/* An aircraft of the sweatbox has the id again that it had there, 0: it had none. */
uint64_t v2s_plane_id_of(v2srv *v, const char *label);
void v2s_plane_ids_forget(v2srv *v);
int v2s_put_by(v2s_sess *s, const v2_msg *m);
void v2s_say_kill(v2s_sess *s, const v2_msg *kill);
int v2s_kill_told(v2s_sess *s, uint64_t id); /* s resumes the session id, which was thrown out: it is told, and closed. Or 0 */
void v2s_hold_on(v2s_sess *s);    /* it waits for its client, from now on for cfg.held_ms */
void v2s_held_over(v2s_sess *s);  /* its client is back, or it goes. Then one of: */
void v2s_later_send(v2s_sess *s);
void v2s_later_drop(v2s_sess *s);
void v2s_held_expire(v2srv *v, long long now);
void v2s_on_away(v2s_sess *s); /* its answer */

/* server.c */
v2s_sess *v2s_find(v2srv *v, uint64_t id);
/* Online without a connection: s has its id, account, label and address. 0 or -1. */
int v2s_hold(v2s_sess *s);
void v2s_send_token(v2s_sess *s, unsigned keep_s); /* at least so long */
void v2s_wake(v2srv *v); /* it does not rest from now on */
/* An id for a new session (or demo aircraft): the edge number and 48 random
 * bits, not in use. 0 if none was found. */
uint64_t v2s_new_session_id(v2srv *v);
/* Encode and send one message to s. 0, or -1 (not sent: the session is
 * closed if its stream is full). */
int v2s_send(v2s_sess *s, const v2_msg *m);
uint64_t v2s_caps(const v2srv *v); /* what this server announces (SERVER_INFO.caps) */
/* message in the session's language: TL(s->lang, ...). */
void v2s_error(v2s_sess *s, uint8_t code, uint32_t ref_type, uint64_t subject, const char *param,
               const char *message);
void v2s_fatal(v2s_sess *s, uint8_t code, uint32_t ref_type, text_ref message);
/* Close later (after this event): reason for unbinds, why for logs. */
void v2s_close(v2s_sess *s, uint8_t unbind_reason, const char *why);
void v2s_close_pending(v2srv *v);
void v2s_login(v2s_sess *s, const v2_msg *m);
int v2s_online(const v2s_sess *s);
void v2s_on_language(v2s_sess *s, const v2_language *l);
/* Online with a client that is connected, or virtual: a message for it gets there. */
int v2s_reachable(const v2s_sess *s);
/* The same for a person's session only: a client gets it, now or when it is back (held.c). */
int v2s_listens(const v2s_sess *s);
/* A new virtual session, online at once: in names it (cid 0: nobody's
 * account). NULL: out of memory, or the server is stopping. */
v2s_sess *v2s_virtual_open(v2srv *v, const v2s_virtual *ops, void *owner, const world_info *in);
/* Its owner has done with it (V2_UNBIND_*): it goes at the end of this tick. */
void v2s_virtual_close(v2s_sess *s, uint8_t unbind_reason, const char *why);
/* Another callsign, as LABEL_SET does. */
void v2s_virtual_relabel(v2s_sess *s, const char *label);
/* A controller (0: unknown) amended its plan, now s->fp: its owner gets it. */
void v2s_virtual_amended(v2s_sess *s, uint64_t by);
/* Hand waiting messages to the virtual sessions they are for (each tick). */
void v2s_virtual_run(v2srv *v);
/* Label or other registered fields changed (hooks.session UPDATE). */
void v2s_session_changed(v2s_sess *s);
/* Network time in ms (the server's clock). */
uint32_t v2s_now_ms(const v2srv *v);
uint64_t v2s_clock_us(const v2srv *v); /* the endpoint's clock now; v->now_us is that of the last service call */
long long v2s_wall_ms(const v2srv *v);

/* The resume-token keys (server.c): out[0] signs, any verifies; also the
 * keys peering tickets are signed with (p2p.c derives Ed25519 keys). */
size_t v2s_token_keys(v2srv *v, uint8_t (*out)[32]);

/* route.c */
void v2s_on_message(v2s_sess *s, const uint8_t *p, size_t n);
/* Deliver m (from field set) to one v2 session; 0 or -1. */
int v2s_deliver(v2srv *v, uint64_t to, const v2_msg *m);

/* names.c: SESSION_NAME */
#define V2S_NAMES 1024u /* names of sessions elsewhere kept (hashed, 24 bytes each) */
/* Before m goes to s: name the sessions m is from or about that s has no
 * binding for and was not told of. */
void v2s_names_before(v2s_sess *s, const v2_msg *m);
/* Before m is routed to a session elsewhere (0: broadcast): their names for
 * the edges it goes to (hooks.name). */
void v2s_names_ahead(v2srv *v, uint64_t to, const v2_msg *m);
/* A new connection (or the end): nothing was told. */
void v2s_names_forget(v2s_sess *s);

/* snap.c */
/* An aircraft's pressure altitude minus its altitude (checked: within
 * V2_PDELTA_MAX_FT), from its client or its FSD positions. Everyone who
 * sees it is told of every change, so it changes only by V2_PDELTA_STEP_FT
 * or more and once in V2_PDELTA_MIN_MS; a value that came too early waits
 * (pd->due: call again with pd->want). */
void v2s_pdelta_set(v2srv *v, uint32_t slot, v2s_pdelta *pd, int32_t ft);
/* The terrain below an aircraft (checked: within V2_GROUND_MAX_FT), a change
 * of V2_GROUND_STEP_FT or more. No limit of its own: receivers and other
 * edges are told of the newest one once in a pass (a second). */
void v2s_ground_set(v2srv *v, uint32_t slot, int known, int32_t ft);
void v2s_tick(v2srv *v);
void v2s_tick_end(v2srv *v); /* none comes for now: what the loop does from here on belongs to none */
void v2s_pass(v2srv *v);
void v2s_on_state(v2s_sess *s, const uint8_t *p, size_t n);
/* Resumed on a new connection: tells the sender its demand again. */
void v2s_demand_resume(v2s_sess *s);
void v2s_on_dgram_outcome(v2s_sess *s, uint64_t cookie, int acked);
int v2s_snap_init(v2srv *v);
void v2s_snap_free(v2srv *v);
void v2s_snap_threads(v2srv *v); /* helpers came to v->pool, or left it */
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
uint32_t v2s_fsd_pos_ms(const v2srv *v, int real);
/* Resolver for s's view (FSD callsigns <-> session ids). */
void v2s_resolver(v2s_sess *s, v2_resolver *r);
int v2s_is_fsd(v2srv *v, uint64_t id);

/* The state of a plaintext pilot into the world between two positions, for
 * its new configuration: 1 done, 0 later. */
int v2s_bridge_client_now(v2srv *v, v2s_fsdc *c);

/* acconfig.c: the aircraft configuration, FSD's JSON <-> the motion state.
 * client: a plaintext pilot sent one. apply: what is known into c->truth
 * (after each position). want: ask for it if it is missing and someone on
 * v2 may see the aircraft. query: a line FSD delivered to the v2 (or demo)
 * pilot id; 1 if it was about the configuration, and dealt with. step: each
 * tick. */
void v2s_acc_client(v2srv *v, v2s_fsdc *c, slice json);
void v2s_acc_apply(v2s_fsdc *c);
void v2s_acc_want(v2srv *v, v2s_fsdc *c, const world_ent *e);
int v2s_acc_query(v2srv *v, uint64_t id, slice line);
void v2s_acc_step(v2srv *v);

/* demo.c: demo traffic (cfg.demo_pilots). start: 0 or -1 (out of memory).
 * step (each tick, before world_forward): fly them and send what the world
 * and plaintext clients need. peer_closed: FSD closed a demo aircraft's
 * peer (a kick): it leaves and comes back later. free: all leave. */
int v2s_demo_start(v2srv *v);
void v2s_demo_step(v2srv *v);
/* With nobody here (cfg.rest): when there have to be ticks for it all the
 * same, in ms, most_ms if not before. */
uint64_t v2s_demo_due_in(const v2srv *v, uint64_t most_ms);
double v2s_demo_angle(const v2srv *v, unsigned i); /* where on its circle, degrees; for tests */
void v2s_demo_peer_closed(void *v2srv_ud, void *demo);
void v2s_demo_free(v2srv *v);
/* The session id of a demo aircraft that is an FSD peer's user (0: none);
 * its peer and world slot by that id (NULL: none). */
uint64_t v2s_demo_id(const void *user);
fsd_peer *v2s_demo_peer(v2srv *v, uint64_t id, uint32_t *slot);

/* voice.c (docs/protocol-v2-voice.md). init: before the endpoint is made (it
 * must know whether the capability is announced); start: after its driver;
 * free: before both go. All three do nothing with cfg.voice 0. */
int v2s_voice_init(v2srv *v);
int v2s_voice_start(v2srv *v);
void v2s_voice_free(v2srv *v);
void v2s_voice_threads(v2srv *v); /* as v2s_snap_threads, which calls it */
int v2s_voice_on(const v2srv *v);
int v2s_voice_active(const v2srv *v); /* something is on the air */
int v2s_voice_busy(const v2srv *v);   /* or is to be, or its end is not told yet */
/* tp_voice_fn and tp_round_fn (ud: the v2srv): a frame came, the receive
 * round is through. */
void v2s_voice_frame(void *ud, const tp_voice_rx *rx);
void v2s_voice_round(void *ud, tp_driver *d, uint64_t now);
/* The session logged in, or came back on a new connection: nothing is known
 * of its radios. drop: it goes; ends what it has on the air. */
void v2s_voice_online(v2s_sess *s);
void v2s_voice_drop(v2s_sess *s);
/* Its frequencies, facility or visibility centres are other ones. */
void v2s_voice_changed(v2s_sess *s);
/* It sent a position (cheap: only the first one matters here). */
void v2s_voice_position(v2s_sess *s);
/* RADIO_SET, SITE_SET, LOOP_PUT, LOOP_DROP of a session with s->voice, as
 * decoded and as it came: V2_EC_OK, or the reason to refuse it. */
uint8_t v2s_voice_message(v2s_sess *s, const v2_msg *m, const uint8_t *p, size_t n, const char **why);
/* The account of a session here may not transmit for so long (0: may again). */
void v2s_voice_mute(v2srv *v, v2s_sess *target, uint32_t minutes, slice reason);
/* What is due at now, and when to call again (UINT64_MAX: never). */
void v2s_voice_step(v2srv *v, uint64_t now);
uint64_t v2s_voice_next(const v2srv *v);
void v2s_voice_idle(const v2srv *v, uint64_t now); /* the loop goes to wait now */
double v2s_voice_share(double share, uint64_t wait); /* overload; for tests */
unsigned v2s_voice_gather(double load);              /* how long frames wait for others, us; for tests */
/* Between two parts of a snapshot tick, on the loop thread, with nothing out
 * on the pool: if something is on the air and the last time is some ms ago,
 * runs the event loop once, so that the frames that came meanwhile go out.
 * Sessions may come and go in it: keep no pointer to one across the call.
 * served: the tick begins, the loop has just run. */
void v2s_voice_serve(v2srv *v);
void v2s_voice_served(v2srv *v);
void v2s_voice_stats(v2srv *v, v2srv_stats *out);
void v2s_voice_scraped(v2srv *v); /* its longest times begin again */
/* The longest a frame can have waited in this server since the last call, us. */
uint32_t v2s_voice_wait_take(v2srv *v);

/* killed.c: sessions that were killed, whose tokens count no more. add: 1 if
 * that is new. read: the list of another server; how many are new, which the
 * network is told if tell. again: the rows were changed by somebody else. */
int v2s_was_killed(const v2srv *v, uint64_t id);
int v2s_killed_add(v2srv *v, uint64_t id);
void v2s_killed_load(v2srv *v);
void v2s_killed_save(v2srv *v);
void v2s_killed_tick(v2srv *v, long long now); /* tries again what could not be written, once somebody is there */
size_t v2s_killed_read(v2srv *v, slice text, int tell);
void v2s_killed_again(v2srv *v);
/* Accounts that were changed (v2srv_account). old: a session or token of this
 * epoch is from before the change. login_epoch: the epoch of a session whose
 * login was right just now; known 0: the core did not say it. core_login_old:
 * the core said that a login is right, and read the account as of epoch; was it
 * changed meanwhile? kills: v2srv_kills when it was asked. login_old_text:
 * why, for one that v2srv_login_old refuses. */
int v2s_epoch_before(uint32_t epoch, uint32_t now); /* of the same account, a change or some earlier */
int v2s_account_old(const v2srv *v, int cid, uint32_t epoch);
uint32_t v2s_login_epoch(const v2srv *v, int cid, int known, uint32_t epoch);
int v2s_core_login_old(v2srv *v, int cid, uint32_t epoch, uint32_t kills);
text_ref v2s_login_old_text(const v2srv *v, int cid);

/* sweatbox.c: training aircraft that instructors steer (cfg.sweatbox). All
 * do nothing on a server without one. */
int v2s_sbx_start(v2srv *v); /* 0 or -1 */
/* Its sessions for the server that comes next (held.c), and there: one of them,
 * written down ago_ms ago. coming: 1 until those are here again, with their
 * aircraft; nobody can connect before that, or they would see them come. */
void v2s_sbx_put(v2srv *v, buf *out);
void v2s_sbx_take(v2srv *v, slice fields, uint64_t ago_ms);
void v2s_sbx_take_trainer(v2srv *v, slice f);
int v2s_sbx_coming(v2srv *v);
void v2s_sbx_opened(v2srv *v); /* cfg.hold is over: before it no session is brought back */
void v2s_sbx_listen(v2srv *v); /* instead of a step while the server is about to go: what it is told now still counts */
void v2s_sbx_step(v2srv *v); /* each tick, before world_forward */
/* Writes its sessions to the store as they are, and they go on. putting_away:
 * 1 while something is on its way there. */
void v2s_sbx_put_away(v2srv *v);
int v2s_sbx_putting_away(const v2srv *v);
void v2s_sbx_empty(v2srv *v); /* v->empty changed: the time of its sessions stands still, or goes on */
int v2s_sbx_busy(const v2srv *v); /* nobody is here, but it has something to do in the next ticks */
/* When it has next: a session to put away, a save to try again (ms, most_ms
 * if not before). */
uint64_t v2s_sbx_due_in(const v2srv *v, uint64_t most_ms);
void v2s_sbx_drain(v2srv *v);
void v2s_sbx_free(v2srv *v);
/* A client left (either protocol). */
void v2s_sbx_left(v2srv *v, uint64_t id);
/* SWEATBOX_COMMAND and SWEATBOX_FILE from a client. 0: this server has no sweatbox. */
int v2s_sbx_message(v2s_sess *s, const v2_msg *m);
/* s->lang changed. */
void v2s_sbx_language(v2s_sess *s);
/* 1: this piece of an upload is counted by itself, not by the general limit of messages. */
int v2s_sbx_piece(const v2s_sess *s, const v2_msg *m);
/* Text on frequencies, from a client of either protocol: 1 if it was a
 * command, and nobody else is to get it. Queues only. */
int v2s_sbx_radio(v2srv *v, uint64_t from, const uint32_t *khz, size_t n, slice text);
/* A controller of either protocol told the others something about an aircraft (ATC_DATA). */
void v2s_sbx_entered(v2srv *v, const v2_msg *m);
/* Someone looks for this callsign, or writes to it (text, may be empty) and
 * nobody has it. The desk of a sweatbox that is off comes for an
 * administrator. 1: it was for the desk. Queues only. */
int v2s_sbx_call(v2srv *v, uint64_t from, slice label, slice text);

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
uint64_t v2s_fp_purge_in(const v2srv *v, uint64_t most_ms); /* the next purge of expired plans, in ms */
void v2s_fp_announce(v2s_sess *s);
/* Text of a virtual aircraft on a frequency: to every client that sees it, of
 * either protocol (route.c). */
void v2s_virtual_radio(v2s_sess *s, const v2_msg *m);
long long v2s_fp_touch_ms(const v2srv *v);
/* Messages that write the store (a flight plan filed or amended, a sector
 * claimed) take a token from the session's bucket: V2S_WRITE_PER_S, burst
 * V2S_WRITE_BURST. 1 to go on; 0 refused (ERROR RATE_LIMITED, a strike). */
#define V2S_WRITE_PER_S 1.0
#define V2S_WRITE_BURST 10.0
int v2s_write_ok(v2s_sess *s, uint32_t type, uint64_t subject);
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
int v2s_label_ok(slice label); /* a client may have it: valid, and not the sweatbox's desk */
size_t v2s_putu(char *dst, size_t cap, size_t len, unsigned long long v, unsigned base);
store *v2s_db(const v2srv *v);
/* devkey.c: device keys. check runs on a worker (the LOGIN auth 3 job):
 * 0 and *res filled (ok, max_rating) if sig is pub's signature over hash
 * and pub is registered to cid, else -1. register answers DEVICE_KEY_RESULT. */
int v2s_devkey_check(store *db, int cid, const uint8_t pub[32], const uint8_t hash[64], const uint8_t sig[64],
                     fsd_auth_result *res);
void v2s_devkey_register(v2s_sess *s, const v2_msg *m);

#endif
