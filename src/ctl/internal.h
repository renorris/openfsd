/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl internals shared by link.c, core.c, edge.c, plane.c and relay.c. */
#ifndef OPENFSD_CTL_INTERNAL_H
#define OPENFSD_CTL_INTERNAL_H

#include "ctl/ctl.h"
#include "ctl/wire.h"
#include "v2/filter.h"
#include "v2/motion.h"
#include "world/world.h"

#define CTL_MAX_PEERS 64u
#define CTL_LINK_UP_TIMEOUT_US 3000000u   /* a link not established by then is retried */
#define CTL_PING_US 250000u               /* edge-to-edge path probes */
#define CTL_PATH_DEAD_US 750000u          /* no answer this long: try another path */
#define CTL_PATH_BAN_US 5000000u          /* an abandoned path is not taken again this soon */
#define CTL_LOAD_MS 1000u
#define CTL_POS_MS 5000u
#define CTL_REQ_TIMEOUT_MS 10000u
#define CTL_AUTH_TIMEOUT_MS 20000u        /* a login: there may be a queue. Less than v2srv_config.auth_timeout_ms */
#define CTL_UNBIND_AFTER_MS 5000u         /* a publication outlives its subscription this long */
#define CTL_ADOPT_MS 5000u                /* a remote entity waits this long for its session to reappear */
#define CTL_CELL_KEEP_MS 10000u           /* interest in a cell outlives its last observer this long */
#define CTL_UNACKED_MAX (8u << 20)        /* reliable bytes held for a peer before the link resets */
#define CTL_RING 4096u                    /* state records in flight per peer */
#define CTL_HANDLE_QUARANTINE_MS 10000u

/* ---- maps ----------------------------------------------------------------------- */

/* u64 -> u32 (open addressing; key 0 is empty, so keys are stored +1 when
 * they may be 0). */
typedef struct {
    uint64_t *k;
    uint32_t *v;
    size_t cap, n, used;
} ctl_map;

int ctl_map_put(ctl_map *m, uint64_t k, uint32_t v);
int ctl_map_get(const ctl_map *m, uint64_t k, uint32_t *v); /* 1 found */
void ctl_map_del(ctl_map *m, uint64_t k);
void ctl_map_free(ctl_map *m);

/* ---- links ---------------------------------------------------------------------- */

enum { LK_TP = 1, LK_LOCAL = 2 };

typedef struct ctl_link ctl_link;
struct ctl_link {
    uint32_t magic;              /* V2SRV_FOREIGN_MAGIC: the first member (v2srv.h) */
    int kind;                    /* LK_* */
    struct ctl *c;
    tp_conn *conn;               /* LK_TP */
    ctl_link *other;             /* LK_LOCAL: the far end */
    buf inbox;                   /* LK_LOCAL: u32 length + message, queued by the far end */
    int opener;                  /* we opened it */
    int up;                      /* established */
    int voice;                   /* both ends take VOICE frames on it */
    int dead;                    /* closed: freed at the next sweep */
    int tp_held;                 /* accepted, not yet established: its connection (not known to
                                  * us until then) points here, so it is not freed before the
                                  * transport says ESTABLISHED or CLOSED */
    ctl_hello hello;             /* the far end's hello (accepted), or ours (opened) */
    uint8_t remote_key[32];
    uint64_t opened_us;
    int role;                    /* what it is to us: LR_* */
    void *user;                  /* the role's per-link data */
    ctl_link *next;              /* all links of the ctl */
};

enum {
    LR_EDGE_CORE = 1,  /* edge side of an edge-core link */
    LR_CORE_EDGE,      /* core side */
    LR_PEER_OUT,       /* our link to another edge (we send on it) */
    LR_PEER_IN,        /* another edge's link to us */
    LR_RELAY_OUT,      /* our link to a relay (edge side) */
    LR_RELAY_IN        /* an edge's link to us (relay side) */
};

ctl_link *link_open(struct ctl *c, const tp_peer *to, uint8_t lk, int role, void *user);
int link_send(ctl_link *l, const void *p, size_t n);
int link_send_buf(ctl_link *l, const buf *b);
int link_dgram(ctl_link *l, uint8_t type, const void *p, size_t n);
void link_close(ctl_link *l, const char *why);
size_t link_pending(const ctl_link *l);
/* A local pair (all-in-one: edge <-> core). */
void link_local_pair(struct ctl *c, ctl_link **edge_side, ctl_link **core_side);
/* Deliver queued local messages; free dead links. */
void link_service(struct ctl *c);

/* ---- core ----------------------------------------------------------------------- */

typedef struct {
    uint16_t id;
    uint8_t role;                /* CTL_ROLE_EDGE / RELAY */
    uint8_t flags;               /* CTL_EF_* */
    uint64_t inc;
    ctl_link *link;
    uint8_t key[32];
    char region[CTL_REGION_MAX + 1];
    char host[128];
    uint16_t port;
    uint32_t max_sessions, sessions, rx_pps;
    long long lease_until;       /* ms (ctl clock) */
    long long cells_until;       /* dead: its subscriptions stay until then (ms), for edges that still reach it */
    int alive;
    int used;
    int local;                   /* the in-process edge */
    uint8_t *cells;              /* CTL_CELLS bits (edges) */
} core_edge;

typedef struct {
    uint64_t id;
    uint16_t edge;
    uint32_t up_ms;              /* when it came online on that edge (our ctl_now_ms) */
    int cid;
    uint8_t role, rating, facility, has_pos, orphan, used;
    char label[11];
    uint32_t lat, lon;
    int32_t alt_ft;
    uint16_t gs, hdg;
    long long orphan_until;
} core_sess;

typedef struct ctl_core ctl_core;
ctl_core *core_new(struct ctl *c);
void core_free(ctl_core *k);
int core_accept(ctl_core *k, ctl_link *l, const ctl_hello *h);
void core_on_msg(ctl_core *k, ctl_link *l, const uint8_t *p, size_t n);
void core_on_down(ctl_core *k, ctl_link *l);
void core_tick(ctl_core *k, uint64_t now_us);
/* An all-in-one server with nobody on it: does core_tick (edge_tick) still
 * have something to send, or to wait for? */
int core_busy(const ctl_core *k);
/* An account was changed in the core's store: its sessions end on every edge. */
void core_account(ctl_core *k, const v2srv_account *a);
/* Close a session, on whatever edge it is. 0, or -1: nobody has it. */
int core_kick(ctl_core *k, uint64_t id, const char *reason);
void core_each_remote(ctl_core *k, uint16_t except_edge, v2srv_each_fn fn, void *ctx);
void core_stats(ctl_core *k, ctl_stats *st);
void core_metrics(ctl_core *k, buf *out);
void core_canary(ctl_core *k, const char *path, int ok, unsigned latency_ms);
int core_is_leader(ctl_core *k);
size_t core_token_keys(void *ud, uint8_t (*out)[32], size_t cap); /* ud: the ctl */

/* ---- edge ----------------------------------------------------------------------- */

/* Our aircraft as published to one peer edge (handle = index + 1). */
typedef struct {
    uint32_t slot, gen;
    uint64_t session;
    uint32_t info_gen;
    world_slow slow;
    uint32_t atc_sig;
    uint32_t last_sub_ms;
    uint32_t sent_ms;
    uint32_t freed_ms;           /* handle quarantine */
    uint16_t newest, acked;
    uint8_t used, have_newest, have_acked, dirty;
    uint8_t want_tier, want_atc; /* what the peer asked for (PB_WANT) */
    v2_demand want_atc_d;
} ctl_pub;

typedef struct {
    uint32_t pkt;
    uint32_t handle;             /* 0: done */
    uint16_t seq;
} ctl_ring;

#define CTL_MAX_PATHS 8u         /* direct + relays tried per peer */

struct voice_peer;               /* voice.c */

/* Another edge, or a relay. */
typedef struct {
    uint16_t id;
    uint8_t role;                /* CTL_ROLE_EDGE / RELAY */
    uint8_t flags;               /* CTL_DF_* */
    uint8_t dp_keep;             /* the core lost it, but it still answers us: keep exchanging */
    int used;
    char region[CTL_REGION_MAX + 1];
    tp_peer addr;
    uint8_t *cells_old;          /* its subscriptions before a full push (a new core) ... */
    uint64_t cells_old_until_us; /* ... kept until it has subscribed again at the new core */
    ctl_link *out;               /* our link to it */
    uint64_t out_retry_us;
    uint32_t their_inc32;
    int have_inc;
    /* path: 0 direct, else 1 + the relay's peer index */
    int path;
    uint64_t path_since_us;
    uint64_t pong_us[CTL_MAX_PEERS + 1u];     /* last answer per path */
    uint64_t alive_since_us[CTL_MAX_PEERS + 1u];
    uint64_t next_ping_us;
    uint32_t ping_seq;
    int64_t offset_us;           /* their clock minus ours */
    uint64_t min_rtt_us, offset_at_us, rtt_us;
    int have_offset;
    /* reliable, sending */
    uint32_t tx_seq;
    buf unacked;                 /* u32 seq, u16 len, message, ... */
    uint64_t unacked_sent_us;
    /* reliable, receiving */
    uint32_t rx_seq;
    int ack_due;
    /* publications */
    ctl_pub *pubs;
    uint32_t npubs, cappubs;
    uint32_t *hfree;             /* freed handles, oldest first */
    uint32_t nhfree, caphfree, hfree_head;
    ctl_map pub_by_slot;
    uint32_t *dirty;
    uint32_t ndirty, capdirty;
    uint32_t pkt;
    ctl_ring *ring;
    uint32_t ring_head, ring_len;
    /* states received */
    uint32_t rx_highest;
    uint64_t rx_mask;
    int rx_any;
    ctl_map rent_by_handle;      /* their handle -> remote entity index + 1 */
    uint8_t *cells;              /* their subscribed cells (CTL_CELLS bits) */
    uint64_t down_since_us;      /* no path answers (0: up) */
    uint32_t gen;                /* times we started over with it (see my_inc) */
    int broken;                  /* its backlog overflowed: start over at the next tick */
    int voice_path;              /* the best other path that answers and takes voice; -1: none */
    struct voice_peer *voice;    /* NULL: no voice here */
} ctl_peer;

/* An aircraft of another edge seen here. */
typedef struct {
    uint64_t session;
    uint32_t slot;               /* world */
    uint16_t owner;              /* peer edge id */
    uint32_t handle;             /* the owner's */
    uint8_t facility, nfreq, used, gone, have_seq, sent_tier, sent_atc, have_sent;
    uint8_t shadowed;            /* the session is still online here (moving): not in the world yet */
    uint16_t alt_owner;          /* another edge's binding, refused while the owner held it (0: none) ... */
    uint32_t alt_handle;         /* ... adopted if the owner lets go */
    world_slow alt_slow;         /* what that edge gave */
    world_slow slow;
    world_info info;
    uint32_t range_nm;
    uint32_t freq[V2_MAX_FREQS];
    uint16_t last_seq;
    uint32_t gone_ms;
    v2_demand sent_atc_d;
} ctl_rent;

typedef void (*ctl_fn)(void); /* any callback (function pointers convert to each other) */

typedef struct {
    uint32_t req;
    int kind;                    /* PQ_* */
    uint32_t deadline_ms;
    uint8_t *msg;                /* the request, resent after a reconnect */
    size_t len;
    ctl_fn done;                 /* the caller's callback, cast back by kind */
    void *ctx;
    /* search */
    uint64_t session;
    uint32_t query_id;
    uint8_t max;
    v2srv_candidate *local;
    size_t nlocal;
    int have_pos;
    uint32_t lat, lon;
} ctl_pending;
enum { PQ_AUTH = 1, PQ_CLAIM, PQ_HELD, PQ_FP, PQ_SEARCH, PQ_DEVKEY, PQ_BLOCKS, PQ_BLOCK };

typedef struct ctl_edge ctl_edge;
ctl_edge *edge_new(struct ctl *c);
void edge_free(ctl_edge *e);
void edge_attach(ctl_edge *e, v2srv *v);
void edge_stop(ctl_edge *e);
int edge_accept(ctl_edge *e, ctl_link *l, const ctl_hello *h);
void edge_on_msg(ctl_edge *e, ctl_link *l, const uint8_t *p, size_t n);
void edge_on_dgram(ctl_edge *e, ctl_link *l, uint8_t type, const uint8_t *p, size_t n);
void edge_on_up(ctl_edge *e, ctl_link *l);
void edge_on_down(ctl_edge *e, ctl_link *l);
void edge_tick(ctl_edge *e, uint64_t now_us);
int edge_busy(const ctl_edge *e);
void edge_pass(ctl_edge *e);
void edge_hooks(ctl_edge *e, v2srv_config *vc, int remote_core);
void edge_drain(ctl_edge *e);
size_t edge_to_move(ctl_edge *e);
void edge_stats(ctl_edge *e, ctl_stats *st);
void edge_metrics(ctl_edge *e, buf *out);
int edge_registered(ctl_edge *e);
uint16_t edge_id(ctl_edge *e);

/* ---- relay ----------------------------------------------------------------------- */

typedef struct ctl_relay ctl_relay;
ctl_relay *relay_new(struct ctl *c);
void relay_free(ctl_relay *r);
int relay_accept(ctl_relay *r, ctl_link *l, const ctl_hello *h);
void relay_on_msg(ctl_relay *r, ctl_link *l, const uint8_t *p, size_t n);
void relay_on_dgram(ctl_relay *r, ctl_link *l, uint8_t type, const uint8_t *p, size_t n);
void relay_on_down(ctl_relay *r, ctl_link *l);
void relay_stats(ctl_relay *r, ctl_stats *st);

/* ---- the ctl ---------------------------------------------------------------------- */

struct ctl {
    ctl_config cfg;
    char region[CTL_REGION_MAX + 1];
    char public_host[128];
    uint64_t inc;
    tp_endpoint *ep;
    v2srv *v2;
    ctl_link *links;
    ctl_core *core;
    ctl_edge *edge;
    ctl_relay *relay;
    uint64_t now_us;
    uint64_t next_tick_us;
    buf mb;                      /* message scratch */
    buf mb2;
    ctl_keys own_keys;
};

uint64_t ctl_now_us(struct ctl *c);
static inline uint32_t ctl_now_ms(struct ctl *c) { return (uint32_t)(ctl_now_us(c) / 1000u); }
long long ctl_unix_ms(struct ctl *c);
void ctl_rand(struct ctl *c, void *out, size_t n);
void ctl_set_tick(struct ctl *c);

#endif
