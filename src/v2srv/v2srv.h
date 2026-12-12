/* The v2 server in all-in-one mode (network v2, phase 4): one UDP listener
 * running the v2 transport, sessions with 64-bit ids, login through the
 * FSD auth callback, routing of the reliable catalog, the world store and
 * its per-tick snapshot builders, resume tokens, and interop with the
 * plaintext FSD server (src/fsd/peer.h). Loop thread only, except the
 * snapshot builders, which run fork-join (AGENTS.md).
 *
 *     v2srv *v = v2srv_start(&cfg, loop, workers, fsd);
 *     for (;;) {
 *         loop_run_once(l, v2srv_timeout_ms(v, other_deadline_ms));
 *         v2srv_service(v);
 *         ...
 *     }
 *
 * Tests run it on a simulated network instead (cfg.external): the caller
 * drives v2srv_endpoint() and calls v2srv_poll at the time it returns.
 * Wire protocol: docs/protocol-v2.md, docs/protocol-v2-motion.md,
 * docs/protocol-v2-transport.md; operation: docs/v2-server.md.
 */
#ifndef OPENFSD_V2SRV_V2SRV_H
#define OPENFSD_V2SRV_V2SRV_H

#include <stddef.h>
#include <stdint.h>

#include "crypto/noise.h"
#include "fsd/server.h"
#include "net/loop.h"
#include "net/workers.h"
#include "store/store.h"
#include "transport/transport.h"

#define V2SRV_DEFAULT_PORT 6810

typedef struct v2srv v2srv;

/* ATC sector authority: who owns a sector, under which fencing term.
 * The default is the store (store_sector_claim on worker threads), which is
 * the single authority of an all-in-one server; a cluster backs it by its
 * replicated store instead. Either way the answer comes back through done,
 * on the loop thread (inline is allowed), exactly once. */
typedef struct {
    int rc;              /* 0 granted (row: the stored claim), STORE_CONFLICT (row: the owner), -1 error */
    store_sector row;
} v2srv_claim_result;
typedef void (*v2srv_claim_done)(void *ctx, const v2srv_claim_result *r);
typedef struct {
    void *ud;
    /* Claim or renew want->name for want->owner_session until
     * want->lease_until (unix ms). takeover: a session of the same account
     * whose claim may be replaced (it dropped and its owner logged in
     * again), else 0. done may be NULL (renewals). */
    void (*claim)(void *ud, const store_sector *want, long long now_ms, long long takeover, v2srv_claim_done done,
                  void *ctx);
    /* Give up a sector held by session (no answer). */
    void (*release)(void *ud, const char *name, long long session);
} v2srv_authority;

typedef struct {
    const char *listen;          /* "host:port"; default "0.0.0.0:6810" */
    const char *join_host;       /* host named in the join link; NULL: the listen host, or this machine */
    unsigned edge_id;            /* top 16 bits of session ids (default 1) */
    noise_keypair key;           /* static key (keys_load_or_create_static) */
    const char *server_version;  /* SERVER_INFO.software */
    const char *network_name;    /* SERVER_INFO.network */
    fsd_auth_fn auth;            /* the FSD callback (worker thread) */
    void *auth_ctx;
    fsd_metar_fn metar;          /* may be NULL */
    void *metar_ctx;
    const char *(*motd)(void *ctx);
    void *motd_ctx;
    size_t max_sessions;         /* 0: no limit */
    unsigned auth_concurrency;   /* credential checks at once (8) */
    unsigned login_burst;        /* per address, also the per-minute refill (10); 0: no per-address
                                  * limits at all, logins nor transport handshakes (load tests) */
    int build_threads;           /* snapshot builders beside the loop thread; -1 auto (cpus - 1) */
    int hs_threads;              /* threads for the key work of new connections; -1 auto (half the
                                  * CPUs, 1..4; none on one CPU); 0: on the loop thread */
    int rx_sockets;              /* UDP sockets on the port, read in parallel by the snapshot
                                  * threads (SO_REUSEPORT, Linux); -1 auto (half the CPUs, 1..4;
                                  * 1 elsewhere or without snapshot threads) */
    unsigned keepalive_ms;       /* transport keepalive (0: the transport's, 1000); clients
                                  * keep their own, the quieter side sets the pace */
    unsigned tick_hz;            /* snapshot ticks per second (30) */
    unsigned pass_ms;            /* interest pass period (1000) */
    uint32_t resume_lifetime_s;  /* resume tokens stay valid this long after a drop (120) */
    uint32_t sector_grace_ms;    /* sectors and plans held for resume (120000) */
    uint32_t login_timeout_ms;   /* LOGIN must arrive within (15000) */
    double handshakes_per_s;     /* new connections per second in all; each costs five X25519
                                  * operations (on hs_threads). -1 auto: 500 per handshake thread,
                                  * 500 without; 0 = no limit */
    double pilot_range_nm;       /* 50 */
    double max_vis_range_nm;     /* ATC ranges are clamped (1500) */
    store *db;                   /* flight plans, sectors, bans; NULL: nothing persists (tests) */
    v2srv_authority authority;   /* claim NULL: the store (or memory without one) */
    /* Resume-token signing keys from elsewhere, e.g. a cluster's replicated
     * keys (group_token_keys), so a token verifies on every node: fill out
     * newest first and return how many; tokens are signed with out[0] and
     * any is accepted, as is the key derived from the static key (which
     * signs when there is no other). Loop thread; must not block. */
    size_t (*token_keys)(void *ud, uint8_t (*out)[32], size_t cap);
    void *token_keys_ud;
    long long (*unix_ms)(void *ud); /* wall clock for leases and token expiry; NULL: the real one */
    void *unix_ud;
    /* Transport limits (0: transport defaults). */
    size_t max_conns;
    /* Tests: no socket; the caller drives v2srv_endpoint() and calls
     * v2srv_poll. Snapshot packets go to emit (loop thread, after the
     * builders join); clock gives the endpoint's microseconds. */
    int external;
    void (*emit)(void *ud, const tp_addr *to, const uint8_t *p, size_t n);
    void *emit_ud;
    uint64_t (*clock)(void *ud);
    void *clock_ud;
    void (*random)(void *ud, void *out, size_t n); /* transport randomness (tests) */
    void *random_ud;
    /* Peer to peer (docs/p2p.md): server-vetted tickets, rendezvous and spot
     * checks. On by default; each user still chooses (off unless they opt in). */
    int p2p;                     /* 1: offered (default); 0: off (no tickets, P2P messages refused) */
    double p2p_range_nm;         /* tickets only within this distance (5); revoked beyond 120% of it */
    unsigned p2p_peer_cap;       /* tickets per session (8; at most 16) */
    uint32_t p2p_ticket_s;       /* ticket lifetime (300); renewed while under a minute is left */
    /* Tests: every reliable message the server sends, encoded, with the
     * session it goes to (loop thread, before it is queued). */
    void (*msg_tap)(void *ud, uint64_t session, const uint8_t *msg, size_t n);
    void *msg_tap_ud;
} v2srv_config;

void v2srv_config_defaults(v2srv_config *c);

/* fsd may be NULL (no interop). workers may be NULL: credential checks
 * then run inline (tests). NULL on failure (logged). */
v2srv *v2srv_start(const v2srv_config *cfg, loop *l, workers *w, fsd_server *fsd);
/* Close every session (they may resume elsewhere) and free. */
void v2srv_stop(v2srv *v);
/* Tell everyone, stop accepting logins; sessions close as they leave. */
void v2srv_drain(v2srv *v, const char *text);

/* Real mode: after every loop pass. */
void v2srv_service(v2srv *v);
/* Real mode: how long the loop may sleep (at most max_ms). */
int v2srv_timeout_ms(const v2srv *v, int max_ms);
/* External mode: run whatever is due at `now` (the endpoint clock, us);
 * returns when to call again. */
uint64_t v2srv_poll(v2srv *v, uint64_t now);
tp_endpoint *v2srv_endpoint(v2srv *v);

/* The join link (openfsd://host:port#key) and the bound port. */
const char *v2srv_join_link(const v2srv *v);
uint16_t v2srv_port(const v2srv *v);

typedef struct {
    size_t sessions, pilots, controllers, observers, connections;
    unsigned long long logins, login_failures, resumes, resume_failures, kicks, abuse_closes;
    unsigned long long rx_packets, tx_packets, rx_bytes, tx_bytes;
    double rx_pps, tx_pps, rx_bytes_per_s, tx_bytes_per_s; /* over the last second or so */
    unsigned long long states_in, states_rejected, state_records_out, demands_out;
    unsigned long long messages_in, messages_out, rate_limited;
    unsigned long long binds_deferred;    /* binds held back for a full reliable backlog */
    unsigned build_threads;
    double tick_ms, build_ms, pass_ms;    /* the last tick, its build step, the last interest pass (all its steps) */
    double pass_step_ms;                  /* the longest step of the last interest pass */
    double tick_ms_max;                   /* largest since the last read */
    size_t visible_pairs;
    /* peer to peer */
    size_t p2p_tickets, p2p_direct;      /* live tickets; directions reported direct */
    unsigned long long p2p_issued, p2p_renewed, p2p_revoked, p2p_refused;
    unsigned long long p2p_rendezvous;   /* address lists released (always for a verified ticket) */
    unsigned long long p2p_samples, p2p_mismatches, p2p_device_keys;
    unsigned hs_threads;                  /* 0: handshakes on the loop thread */
    size_t hs_pending;                    /* key work out on them now */
    unsigned long long hs_shed;           /* INITIALs dropped: rate, queue full, or receive backlog */
    unsigned long long rx_busy;           /* receive passes that found the loop overloaded */
    unsigned long long rx_kernel_drops;   /* datagrams the kernel dropped for a full queue (Linux) */
    size_t rx_queued;                     /* bytes in the sockets' receive queues now (Linux) */
    unsigned rx_sockets;                  /* sockets read (rx_sockets) */
} v2srv_stats;

void v2srv_get_stats(v2srv *v, v2srv_stats *out);

/* Sessions and commands for the web layer (by session id). */
typedef struct {
    unsigned long long id;
    const char *label;
    int cid, rating, role;   /* V2_ROLE_* */
    double lat, lon;
    int altitude_ft, groundspeed_kt, heading;
} v2srv_session_view;
typedef void (*v2srv_each_fn)(void *ctx, const v2srv_session_view *s);
void v2srv_each(v2srv *v, v2srv_each_fn fn, void *ctx);
int v2srv_kick(v2srv *v, unsigned long long id, const char *reason);

#endif
