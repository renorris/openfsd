/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Multi-server roles (network v2, phase 6): the control plane between
 * edges and the core, the edge-to-edge data plane, and relays.
 *
 * One `ctl` per process hosts whichever roles the process runs:
 *
 *   all-in-one   core + edge (the edge's link to the core is in-process:
 *                messages pass through a queue, never the network)
 *   --role edge  edge: connects to the core(s), serves clients through its
 *                v2 server, exchanges positions with other edges
 *   --role core  core without clients
 *   --role relay relay: forwards edge-to-edge traffic, keeps no state
 *
 * Everything travels over the v2 transport with pinned keys (an edge pins
 * the core's key from its join link; the core pins edges' keys from
 * --edge-keys; edges and relays pin each other's keys from the core's
 * directory). Edges and cores share the v2 server's endpoint (one UDP
 * port: connections are told apart by their hello); a relay has an
 * endpoint of its own.
 *
 * Control plane (edge <-> core): registration and a lease renewed by 1 s
 * load reports; the session registry and label index (rebuilt from the
 * edges after a core restart or leader change); logins, sector claims and
 * flight plans forwarded to the core (an edge verifies resume tokens
 * itself, with the token keys the core hands out); subscriptions to cells
 * of the simulated world; kills; the edge list clients fail over through.
 *
 * Data plane (edge <-> edge, directly or through a relay): an edge
 * publishes its aircraft to every edge subscribed to their cell (the core
 * is never in the path), at the tightest precision any client of the
 * receiving edge needs (per-tier forwarding), with latest-state
 * reliability, and routes reliable messages to sessions by id.
 *
 * Loop thread only, like the v2 server it plugs into (v2srv.h hooks). The
 * core's store calls run on the worker pool. See docs/deployment.md.
 */
#ifndef OPENFSD_CTL_CTL_H
#define OPENFSD_CTL_CTL_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "crypto/noise.h"
#include "fsd/server.h"
#include "net/workers.h"
#include "store/store.h"
#include "transport/transport.h"
#include "v2srv/v2srv.h"

#define CTL_MAX_CORES 8u
#define CTL_MAX_KEYS 4u
#define CTL_REGION_MAX 31u

enum { CTL_RELAY_NEVER = 0, CTL_RELAY_AUTO = 1, CTL_RELAY_ALWAYS = 2 };

typedef struct ctl ctl;

/* Token keys an edge got from its core (shared with v2srv_config.token_keys
 * before the ctl exists: pass ctl_token_keys and this holder). */
typedef struct {
    uint8_t k[CTL_MAX_KEYS][32];
    size_t n;
} ctl_keys;
size_t ctl_token_keys(void *ud, uint8_t (*out)[32], size_t cap);

typedef struct {
    /* what runs here */
    int core, edge, relay;
    uint16_t id;                 /* edge or relay number (1..65535) */
    const char *region;          /* edges and relays: relays serve their region */
    noise_keypair key;           /* this node's static key (the v2 server's) */
    /* edge */
    tp_peer cores[CTL_MAX_CORES];/* remote cores, in failover order (none: the local core) */
    size_t ncores;
    const char *public_host;     /* what clients and other edges connect to */
    uint16_t public_port;
    int relay_policy;            /* CTL_RELAY_* (AUTO: through a relay to edges of other regions) */
    ctl_keys *keys;              /* filled from the core (resume tokens) */
    uint32_t margin_nm;          /* subscription margin beyond what clients see (30) */
    /* core */
    store *db;                   /* accounts, bans, sectors, flight plans */
    workers *w;                  /* store calls (NULL: inline, tests) */
    fsd_auth_fn auth;
    void *auth_ctx;
    /* The password checks edges forward go through this gate (net/gate.h:
     * the one FSD and v2 logins share). Past its limit, or while it sheds,
     * the core answers busy at once (V2SRV_LOGIN_BUSY) and the client
     * retries later. NULL: a gate of the core's own (8 at once, 256 waiting). */
    jobgate *auth_gate;
    /* The limits on password attempts (net/pwguard.h): the one of this
     * server's own logins. The edges keep the addresses' limits, the core
     * the accounts'. NULL: no limit. */
    pwguard *guard;
    const uint8_t (*edge_keys)[32]; /* edges and relays allowed to register */
    size_t n_edge_keys;
    int allow_any_edge;          /* tests and labs: any key may register */
    /* The network's token keys, the one that signs first; the core gives them
     * to its edges and tells them when they change. None (0): a group that
     * founds itself, and until it has one the core does not lead. NULL: one
     * derived from key. */
    size_t (*token_keys)(void *ud, uint8_t (*out)[32], size_t cap);
    void *token_keys_ud;
    /* The network's name (as v2srv_config.network), which the core hands its
     * edges: they have no settings of their own to take it from. NULL: none. */
    const char *(*network)(void *ctx);
    void *network_ctx;
    /* Leadership of a core group: 1 and *term while this node may act
     * (NULL: always, term 1). leader_link names the leader's join link for
     * edges that reached a follower (NULL or "" if unknown). */
    int (*is_leader)(void *ud, uint64_t *term);
    const char *(*leader_link)(void *ud);
    void *leader_ud;
    const char *const *core_links; /* every core node's join link (CT_CORES), may be NULL */
    size_t n_core_links;
    uint32_t lease_ms;           /* an edge silent this long is dead (3000) */
    uint32_t orphan_ms;          /* sessions of a dead edge wait this long to resume elsewhere (120000) */
    long long (*unix_ms)(void *ud); /* wall clock for store calls (NULL: time()) */
    void *unix_ud;
    /* A relay's voice: VOICE frames for its links, now (as v2srv_voice_link).
     * NULL: it says that it takes none, and edges look for another path. */
    void (*voice_out)(void *ud, const v2srv_voice_out *o, size_t n);
    void *voice_ud;
    /* clocks and randomness (tests) */
    uint64_t (*clock)(void *ud); /* microseconds; NULL: the endpoint's notion (tp_endpoint_now) */
    void *clock_ud;
    void (*random)(void *ud, void *out, size_t n);
    void *random_ud;
} ctl_config;

void ctl_config_defaults(ctl_config *c);

ctl *ctl_new(const ctl_config *cfg);
/* Before stopping the v2 server (or freeing the endpoint): close every
 * link quietly and detach; ctl_free afterwards. */
void ctl_stop(ctl *c);
void ctl_free(ctl *c);

/* Edge and all-in-one: fill the v2 server's hooks (and authority) before
 * v2srv_start, then attach the server. A remote edge also takes logins,
 * flight plans and sector claims to its core; an edge with a local core
 * keeps the server's own (the core shares its store). */
void ctl_v2srv_config(ctl *c, v2srv_config *vc);
int ctl_attach(ctl *c, v2srv *v);
/* Relay or core without a v2 server: an endpoint of our own. Create it
 * with ctl_tp_event / ctl_tp_accept as on_event / on_accept and the ctl as
 * ud, then attach. */
void ctl_tp_event(void *ud, const tp_event *ev);
int ctl_tp_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                  void **user);
int ctl_attach_endpoint(ctl *c, tp_endpoint *ep);
/* A relay with voice_out: tp_config.on_voice (ud: the ctl), and what passes on
 * all that came since, to be called after every receive round. */
void ctl_tp_voice(void *ud, const tp_voice_rx *rx);
void ctl_voice_flush(ctl *c);

/* Without a v2 server (relay, core-only): run timers. Returns when to call
 * again (us). With a v2 server the hooks do it. */
uint64_t ctl_poll(ctl *c, uint64_t now_us);

/* Edge drain (upgrade): clients are told to migrate (EDGE_LIST with this
 * edge draining), the core stops steering new clients here. */
void ctl_drain(ctl *c);
/* Sessions here that could still go to another edge: what a server that stops
 * waits for. 0 when no other edge is up. */
size_t ctl_to_move(ctl *c);

/* ---- status --------------------------------------------------------------------- */

/* Voice between edges (voice.c). */
typedef struct {
    int on;
    unsigned tx_out, tx_in;      /* transmissions now: of sessions here, of other edges */
    unsigned own_cells, peer_cells;       /* interest: ours, all peers' */
    unsigned own_couplers, peer_couplers; /* stations that couple radios */
    unsigned lossy;              /* peers that get every frame twice */
    unsigned mutes;              /* accounts muted now, on any edge */
    unsigned long long work;     /* looking for who may hear: pairs of places */
    unsigned long long unsure;   /* and transmissions sent on without looking at everything */
    unsigned long long frames_out, datagrams_out, bytes_out; /* a frame to three edges counts three times */
    unsigned long long frames_in, datagrams_in, bytes_in;
    unsigned long long dropped_path;      /* datagrams: no link to the peer takes voice */
    unsigned long long dropped_unknown;   /* of a transmission or a peer not known (yet) */
    unsigned long long dropped_limit, dropped_malformed;
} ctl_voice_stats;

typedef struct {
    /* edge */
    int registered;              /* the core accepted us and the link is up */
    uint64_t core_term;
    unsigned peers, peers_up;    /* edges in the directory, data paths up */
    unsigned relays, relays_up;
    unsigned subscribed_cells;
    unsigned pubs, remote;       /* our aircraft published to other edges, theirs here */
    unsigned long long states_out, states_in, states_resent, routed_out, routed_in;
    unsigned long long core_reconnects, path_switches, pending;
    long long core_down_ms;      /* how long the core has been unreachable (0: up) */
    /* core */
    unsigned edges, edges_alive, sessions, orphans;
    unsigned long long edges_expired, auth_requests, claims, moved;
    unsigned long long auth_busy;      /* forwarded logins answered busy (the gate full or shed) */
    unsigned p2p_pairs;          /* cross-edge pairs asking or holding a ticket */
    unsigned long long p2p_issued, p2p_renewed, p2p_ended;
    /* relay */
    unsigned long long relayed_msgs, relayed_dgrams, relay_drops;
    unsigned long long relayed_voice, relay_voice_drops;
    ctl_voice_stats voice;
} ctl_stats;

void ctl_get_stats(ctl *c, ctl_stats *st);
/* Readiness of this node's role: 1 ready, else 0 and why. */
int ctl_ready(ctl *c, char *why, size_t cap);
/* Prometheus text: openfsd_ctl_* series for the roles running here. */
void ctl_metrics(ctl *c, buf *out);
/* JSON object for /readyz ("role", "edge", "registered", ...). */
void ctl_ready_json(ctl *c, buf *out);

/* Log every peer's data-plane state (diagnostics). */
void ctl_dump(ctl *c);

/* Canary results reported by an edge's or core's canary (canary.h). */
void ctl_canary_report(ctl *c, const char *path, int ok, unsigned latency_ms);

#endif
