/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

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

#include "core/buf.h"
#include "core/metrics.h"
#include "core/slice.h"
#include "core/text.h"
#include "crypto/noise.h"
#include "fsd/server.h"
#include "net/loop.h"
#include "net/pwguard.h"
#include "net/workers.h"
#include "store/store.h"
#include "transport/transport.h"
#include "v2/msg.h"

#define V2SRV_DEFAULT_PORT 6810
#define V2SRV_MAX_SESSIONS_DEFAULT 20000u
#define V2SRV_MAX_PER_IP_DEFAULT 1024u
#define V2SRV_MAX_PER_ACCOUNT_DEFAULT 16u

typedef struct v2srv v2srv;

/* ATC sector authority: who owns a sector, under which fencing term.
 * The default is the store (store_sector_claim on worker threads), which is
 * the single authority of an all-in-one server; a cluster backs it by its
 * replicated store instead. Either way the answer comes back through done,
 * on the loop thread (inline is allowed), exactly once. */
typedef struct {
    int rc;              /* 0 granted (row: the stored claim), STORE_CONFLICT (row: the owner), -1 error */
    store_sector row;
    int owner_elsewhere; /* STORE_CONFLICT: the owner is online on another edge (src/ctl) */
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

/* ---- multi-server roles (src/ctl) ------------------------------------------------
 *
 * An edge (or the edge half of an all-in-one) is this server plus the
 * control-plane module, which plugs in through these hooks. Every member
 * may be NULL: a NULL hook is the all-in-one behaviour, so a server
 * without src/ctl works exactly as before. All of them run on the loop
 * thread and must not block. */

/* A connection on this server's endpoint that is not a client: its user
 * pointer points to a struct whose first member is a uint32_t equal to
 * V2SRV_FOREIGN_MAGIC; its events go to hooks.event. */
#define V2SRV_FOREIGN_MAGIC 0x4f464354u /* "OFCT" */
#define V2SRV_HANDOFF_MAGIC 0x4f464841u /* "OFHA": the same for v2srv_config.handoff */
#define V2SRV_DEMO_MAX 1000u            /* v2srv_config.demo_pilots at most */

/* v2srv_config.sweatbox. NONE: this server has none (a role that cannot). AUTO: on
 * if an administrator switched it on (kept in the store). ON, OFF: whatever
 * the store says. */
enum { V2SRV_SBX_NONE = 0, V2SRV_SBX_AUTO, V2SRV_SBX_ON, V2SRV_SBX_OFF };
#define V2SRV_SBX_MAX_SESSIONS 64u
#define V2SRV_SBX_MAX_AIRCRAFT 500u     /* of one session */
#define V2SRV_SBX_MAX_TOTAL 2000u
#define V2SRV_SBX_MAX_LIB_MB 1024u

typedef struct {
    int cid;
    const uint8_t *secret;
    size_t secret_len;
    const char *ip;          /* bare address, for bans by address */
    int device;              /* LOGIN auth 3: secret = key (32) || signature (64) over hash */
    const uint8_t *hash;     /* device: the connection's handshake hash (64) */
} v2srv_login_req;
/* BUSY: the password checks are at their limit or shed (the client
 * retries later); UNAVAILABLE: nobody can check them now (no core); GUESSED:
 * too many wrong passwords for this account, so this one was not checked. */
enum {
    V2SRV_LOGIN_OK = 0,
    V2SRV_LOGIN_BAD,
    V2SRV_LOGIN_BANNED,
    V2SRV_LOGIN_UNAVAILABLE,
    V2SRV_LOGIN_BUSY,
    V2SRV_LOGIN_GUESSED
};
typedef struct {
    int result;              /* V2SRV_LOGIN_* */
    int max_rating;
    char language[36];       /* the account's, as a tag; "" = none */
    int has_epoch;           /* a core of an older release does not say it */
    uint32_t epoch;          /* the account's (fsd_auth_result) */
} v2srv_login_res;
typedef void (*v2srv_login_done)(void *ctx, const v2srv_login_res *r);
/* A stored plan (rc 0), STORE_NOT_FOUND, or -1. */
typedef void (*v2srv_fp_done)(void *ctx, int rc, const store_flightplan *fp);
typedef void (*v2srv_held_done)(void *ctx, const store_sector *rows, int n);
/* Peer to peer across edges: this server's party of a pair whose other
 * party is on another edge (the core issues those tickets). */
typedef struct {
    uint64_t session;
    int cid;
    uint8_t tpub[32];        /* its transport static key */
    uint8_t mode;            /* V2_P2P_* */
    char group[33];
    unsigned nt;             /* tickets it holds */
} v2srv_p2p_party;
typedef void (*v2srv_blocks_done)(void *ctx, int rc, const int *cids, int n);

/* A session on this server, as the control plane registers it. */
typedef struct {
    uint64_t id;
    const char *label;
    int cid, rating, role;   /* V2_ROLE_* */
    uint8_t facility;
    int resumed;             /* UP: came back with a resume token */
    int held;                /* DOWN: dropped, may resume (sectors held) */
    const char *ip;          /* UP: the bare address it comes from; "" for a plaintext client's */
} v2srv_session_info;
enum { V2SRV_SESSION_UP = 1, V2SRV_SESSION_DOWN, V2SRV_SESSION_UPDATE };

/* Audiences of a broadcast (hooks.broadcast, v2srv_route_in). */
enum { V2SRV_TO_ALL = 1, V2SRV_TO_ATC, V2SRV_TO_PILOTS, V2SRV_TO_SUP };

/* A candidate for LABEL_SEARCH (v2srv_label_result). */
typedef struct {
    uint64_t id;
    uint8_t kind;
    uint32_t dist_dnm;       /* tenths of a nm, 0xFFFFFFFF unknown */
    char label[11];
} v2srv_candidate;

/* Voice between edges (voice.c). hooks.voice says what a session of this
 * server has on the air, and v2srv_voice_in takes the same on another edge.
 *   BEGIN  tx, session, its name, and radios with their places
 *   PLACE  the same again, once a second: an aircraft moves, and an edge may
 *          have missed the beginning
 *   FRAME  tx and session, no radios; tail: the end of a VOICE datagram as it
 *          came (sequence number and frames, 1 or 2; 0: END, sent three times)
 *   END    over; nothing more of this tx comes
 *   FLUSH  only to hooks.voice, no transmission: all frames of this round were
 *          told. The moment for v2srv_voice_link */
enum { V2SRV_VOICE_BEGIN = 1, V2SRV_VOICE_PLACE, V2SRV_VOICE_FRAME, V2SRV_VOICE_END, V2SRV_VOICE_FLUSH };
typedef struct {
    uint32_t lat, lon;       /* binary angles (v2/motion.h) */
    int32_t alt_cm;          /* of the antenna, above mean sea level */
} v2srv_voice_place;
#define V2SRV_VOICE_RX 0x01u
#define V2SRV_VOICE_TX 0x02u
typedef struct {
    uint32_t freq_khz;
    uint8_t ground;          /* 1: a ground station at all of the places; 0: an aircraft at the first */
    uint8_t flags, group;    /* V2SRV_VOICE_RX and TX, and which radios are coupled: only of a coupling station */
    uint8_t nplaces;         /* at most 64 */
    const v2srv_voice_place *place;
} v2srv_voice_radio;
typedef struct {
    uint64_t session;        /* who talks */
    uint32_t tx;             /* the talking edge's number for it; with session, the key */
    uint8_t recording;       /* not the session itself: it goes on hearing on these radios */
    uint8_t kind;            /* V2_ROLE_* and label of the session, for the names of clients; label NULL: not known */
    const char *label;
    uint8_t nradios;         /* at most 32 */
    const v2srv_voice_radio *radio;
    /* FRAME, only to hooks.voice: a tail with the frame before it as well (2
     * frames), for a link that loses packets. NULL: tail is all there is. */
    const uint8_t *two;
    size_t ntwo;
} v2srv_voice_tx;
/* A radio here that receives on a channel (router_channel), at one place. */
typedef void (*v2srv_voice_rx_fn)(void *ctx, uint32_t channel_khz, const v2srv_voice_place *at);

typedef struct v2srv_session_view v2srv_session_view;
typedef void (*v2srv_each_fn)(void *ctx, const v2srv_session_view *s);

/* An account was changed so that whoever is online with it has to go, and no
 * resume token from before counts. No time says what "before" is, since the
 * clocks of servers differ: sessions and tokens carry the token_epoch
 * (store/store.h) of the account that logged in, and an epoch below this one is
 * from before. */
enum { V2SRV_ACCOUNT_CHANGED = 1, V2SRV_ACCOUNT_PASSWORD = 2, V2SRV_ACCOUNT_DELETED = 3 }; /* on the wire: only add */
typedef struct {
    int cid;
    uint32_t epoch;
    uint8_t why;             /* V2SRV_ACCOUNT_*: what its people are told */
    long long until;         /* remembered so long, Unix s */
    uint32_t heard;          /* v2srv_kills with it, on this server alone */
} v2srv_account;

typedef struct {
    void *ud;
    /* Foreign connections: accept returns 0 (accept, *user set) or -1
     * (refuse) for its own hellos, -2 for anything else (a client). */
    int (*accept)(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                  void **user);
    void (*event)(void *ud, const tp_event *ev);
    /* Credentials and bans checked elsewhere (the core). */
    void (*login)(void *ud, const v2srv_login_req *req, v2srv_login_done done, void *ctx);
    /* Flight plans kept elsewhere (the core's store), by account and label:
     * write one (fp->session_id: the writing session), refresh its activity
     * (store_fp_touch), read one (done: the stored row, whatever its age;
     * the caller applies the relink window). */
    void (*fp_put)(void *ud, const store_flightplan *fp);
    void (*fp_touch)(void *ud, int cid, const char *label, long long session);
    void (*fp_get)(void *ud, int cid, const char *label, v2srv_fp_done done, void *ctx);
    /* Sessions coming, going, changing (V2SRV_SESSION_*). */
    void (*session)(void *ud, int event, const v2srv_session_info *s);
    /* A session here was killed: no edge may take its resume tokens
     * (v2srv_session_killed there). */
    void (*killed)(void *ud, uint64_t id);
    /* An account was changed (v2srv_account_changed): for the servers that
     * have their accounts from this one. */
    void (*account)(void *ud, const v2srv_account *a);
    /* An encoded message for a session that is not on this server: 0 if it
     * is routed (to the edge that has it), -1 if nobody knows it. */
    int (*route)(void *ud, uint64_t to, const uint8_t *msg, size_t n);
    /* An encoded message for every session elsewhere of an audience. */
    void (*broadcast)(void *ud, int who, const uint8_t *msg, size_t n);
    /* Just before route (to) or broadcast (to 0): a session the message is
     * from or about, for the edges it goes to (v2srv_name_in there). slot:
     * its world entity here, or WORLD_NONE. */
    void (*name)(void *ud, uint64_t to, uint64_t session, uint8_t kind, const char *label, uint32_t slot);
    /* A session elsewhere that this server sees (world entity WE_REMOTE):
     * its controller configuration. 1 and *out, or 0. */
    int (*remote_atc)(void *ud, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq,
                      uint32_t *freq_khz);
    /* The same session's role (V2_ROLE_*) and rating. 1, or 0 if unknown. */
    int (*remote_info)(void *ud, uint64_t id, uint8_t *role, uint8_t *rating);
    /* DEVICE_KEY_REGISTER with the keys kept elsewhere (the core's store):
     * the proof is checked here; epoch: of the session's login (v2srv_account);
     * done gets a V2_EC_* code. */
    void (*devkey_put)(void *ud, int cid, uint32_t epoch, const uint8_t pub[32], const char *name,
                       void (*done)(void *ctx, int rc), void *ctx);
    /* Peer to peer with sessions on other edges (docs/p2p.md). want: mine
     * is in standing and in range of other (a WE_REMOTE entity) and holds no
     * ticket with it (ticket 0), or holds one that needs renewing. end: a
     * ticket with a remote party ended here; reason is the other's. */
    void (*p2p_want)(void *ud, const v2srv_p2p_party *mine, uint64_t other, uint64_t ticket);
    void (*p2p_end)(void *ud, uint64_t ticket, uint64_t other, uint8_t reason);
    /* The world slot of a session elsewhere (WORLD_NONE if not seen here). */
    uint32_t (*remote_slot)(void *ud, uint64_t id);
    /* Blocks kept elsewhere (the core's store): read an account's, write one. */
    void (*p2p_blocks)(void *ud, int cid, v2srv_blocks_done done, void *ctx);
    void (*p2p_block_put)(void *ud, int cid, int blocked, int on);
    /* LABEL_SEARCH: local candidates are found here (sorted, nearest
     * first); the hook adds the rest and answers with v2srv_label_result. */
    void (*search)(void *ud, uint64_t session, uint32_t query_id, const char *label, uint8_t max,
                   const v2srv_candidate *local, size_t nlocal, int have_pos, uint32_t lat, uint32_t lon);
    /* Kick a session that is not here (web, API). 0 or -1. */
    int (*kick)(void *ud, uint64_t id, const char *reason);
    /* Sessions on other edges for the web layer (v2srv_each). */
    void (*each)(void *ud, v2srv_each_fn fn, void *ctx);
    /* Voice: what goes on the air here, for other edges (V2SRV_VOICE_*).
     * Nothing it is given outlives the call. voice_rx: a VOICE frame that
     * came on a foreign connection. */
    void (*voice)(void *ud, int event, const v2srv_voice_tx *t, unsigned frames, const uint8_t *tail, size_t n);
    void (*voice_rx)(void *ud, const tp_voice_rx *rx);
    /* What receives here, so that other edges send only what somebody may
     * hear: every receiving radio, by channel and place, when it is tuned,
     * and about once a second as long as it is. */
    void (*voice_receiver)(void *ud, uint32_t channel_khz, const v2srv_voice_place *at);
    /* A session here couples radios: all of the coupled ones, when they
     * change, and about once a second; n 0: it does no longer. Its places
     * belong to it on every edge (v2srv_voice_couple_in), since what it
     * repeats is heard wherever its transmitters reach. */
    void (*voice_couple)(void *ud, uint64_t session, const v2srv_voice_radio *r, size_t n);
    /* A supervisor muted an account that has a session here, for so long from
     * now; 0: the mute is lifted. The account is muted wherever it logs in
     * (v2srv_voice_mutes_in). Not told when a mute runs out. */
    void (*voice_mute)(void *ud, int cid, uint32_t left_ms);
    /* After every interest pass, and at the end of every tick. */
    void (*pass)(void *ud);
    void (*tick)(void *ud);
    /* Nobody is on this server (cfg.rest): do its ticks still have something
     * to do there? 1 or 0. */
    int (*busy)(void *ud);
} v2srv_hooks;

struct sbx_windgrid;             /* sweatbox/wind.h */
struct aptdat_index;             /* sweatbox/aptdat.h */

/* X-Plane's airports for the sweatbox: v2srv_config.apts_state */
enum { V2SRV_APTS_OFF, V2SRV_APTS_COMING, V2SRV_APTS_READY, V2SRV_APTS_FAILED };

/* The server that takes over from this one (src/handoff/) connects here too:
 * accept and event as in v2srv_hooks, asked before everything else. accept
 * NULL: none may. */
typedef struct {
    void *ud;
    int (*accept)(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                  void **user);
    void (*event)(void *ud, const tp_event *ev);
} v2srv_handoff;

typedef struct {
    const char *listen;          /* "host:port"; default ":6810", which is every address, IPv4 and IPv6 */
    const char *join_host;       /* host named in the join link; NULL: the listen host, or this machine */
    int join_no_port;            /* the join link has no port: the name's SRV record says it, or it is the usual one */
    int hidden;                  /* no answer for whoever does not have our public key (default 1; 0: servers and
                                  * clients of releases before the knock can connect too) */
    unsigned edge_id;            /* top 16 bits of session ids (default 1) */
    noise_keypair key;           /* static key (keys_load_or_create_static) */
    const char *server_version;  /* SERVER_INFO.software */
    const char *network_name;    /* SERVER_INFO.network without the callback below; "" (default): not said */
    /* The network's name now, for each new connection's SERVER_INFO: at most
     * 64 bytes of it, "" or NULL while it is not known. Loop thread. An
     * edge's comes from its core (ctl_v2srv_config). */
    const char *(*network)(void *ctx);
    void *network_ctx;
    fsd_auth_fn auth;            /* the FSD callback (worker thread) */
    void *auth_ctx;
    fsd_metar_fn metar;          /* may be NULL */
    void *metar_ctx;
    /* The winds aloft for the sweatbox (app/winds.h): the forecast for a time, Unix seconds, a multiple of six hours. 1: *out has a
     * reference for the caller; 0: on its way, ask again; -1: it cannot be had now. Loop thread. NULL: sessions have no real wind,
     * neither aloft nor from weather reports. */
    int (*winds)(void *ctx, int64_t valid, const struct sbx_windgrid **out);
    void *winds_ctx;
    /* X-Plane's airports for the sweatbox (app/airports.h). NULL: this server has no such source. Loop thread only; none of them waits.
     *
     * apts_state: OFF: no administrator has accepted the data's licence yet. COMING: being fetched, *percent 0..100. FAILED: could not
     * be fetched; it is tried again by itself.
     * apts_index: all airports with name and place. 1: *out, which the caller holds until apts_index_done; 0: on its way, ask again;
     * -1: not now.
     * apts_text: the airport's own rows as in an apt.dat (with a header in front that aptdat_ reads), malloc'd, the caller frees it.
     * id: aptdat_entry.id. 1: there; 0: on its way, ask again; -1: there is no such airport; -2: not now. */
    int (*apts_state)(void *ctx, int *percent);
    int (*apts_index)(void *ctx, const struct aptdat_index **out);
    void (*apts_index_done)(void *ctx, const struct aptdat_index *x);
    int (*apts_text)(void *ctx, const char *id, char **text, size_t *len);
    void *apts_ctx;
    const char *(*motd)(void *ctx);
    void *motd_ctx;
    /* One more SERVER_NOTICE line for administrators (rating 12) after the
     * welcome text; NULL or "" sends nothing. Loop thread, at login. */
    const char *(*admin_notice)(void *ctx, text_lang lang);
    void *admin_notice_ctx;
    size_t max_sessions;         /* sessions online at most (20000; 0: no limit) */
    size_t max_per_ip;           /* sessions online per address, IPv6 per /64, and 16 times as many
                                  * per /48 (1024: a school, a mobile network; 0: no limit, nor
                                  * while login_burst is 0). More are refused UNAVAILABLE, so their
                                  * clients try again by themselves. New connections are dropped before any key
                                  * work while twice as many sessions (online or logging in) come
                                  * from that address; a resume of a session still here never
                                  * counts twice. The other limits by address follow it: new
                                  * connections at once (twice as many) and those that do not log
                                  * in (as many) */
    size_t max_per_account;      /* of those, sessions of one account from one address (16; 0: no
                                  * limit but the address's, as when the operator set that) */
    unsigned auth_concurrency;   /* credential checks at once (8) */
    unsigned auth_queue;         /* checks waiting beyond those (256); more logins are refused
                                  * UNAVAILABLE ("busy"), as are all while the gate sheds */
    /* The gate password checks go through (net/gate.h): the FSD server's,
     * so v2 and FSD logins share one limit and overload shedding. NULL:
     * the server makes its own from auth_concurrency and auth_queue. With
     * hooks.login (an edge: the core checks) it still decides shedding, and
     * at most twice auth_concurrency + auth_queue logins wait for the core. */
    jobgate *auth_gate;
    /* The limits on login attempts for each address and each account
     * (net/pwguard.h), shared with every other way to log in; NULL: the
     * server makes its own. With hooks.login the account's is the core's. */
    pwguard *guard;
    unsigned login_burst;        /* wrong ones per address, also the per-minute refill (10); 0: no
                                  * per-address limits at all, logins nor transport handshakes (load
                                  * tests) */
    /* Threads at most: they come and go with the load (v2srv_threads_tick). */
    int build_threads;           /* snapshot builders beside the loop thread; -1 auto (cpus - 1, up to 7) */
    int hs_threads;              /* threads for the key work of new connections; -1 auto (half the
                                  * CPUs, 1..4; none on one CPU); 0: on the loop thread */
    int rx_sockets;              /* UDP sockets on the port, read in parallel by the snapshot
                                  * threads (SO_REUSEPORT, Linux); -1 auto (half the CPUs, 1..8;
                                  * 1 elsewhere or without snapshot threads) */
    unsigned keepalive_ms;       /* transport keepalive (0: the transport's, 1000); clients
                                  * keep their own, the quieter side sets the pace */
    unsigned tick_hz;            /* snapshot ticks per second (30) */
    unsigned pass_ms;            /* interest pass period (1000) */
    int rest;                    /* 1: no ticks while nobody is connected, neither here nor over plaintext
                                  * FSD (v2srv_resting). For a server without others: links to them need
                                  * the ticks. 0 (default): always */
    uint32_t resume_lifetime_s;  /* resume tokens stay valid this long after a drop (120) */
    int held_ms;                 /* sessions of the server before wait so long for their clients (20,000). Longer where
                                  * these first have to hear of another address (--dns) */
    uint32_t sector_grace_ms;    /* sectors held for resume (120000) */
    uint32_t fp_relink_s;        /* a stored flight plan is attached to the next session of its
                                  * account and label within this long of its last activity:
                                  * filed, amended, or the end of its last session (86400) */
    uint32_t login_timeout_ms;   /* LOGIN must arrive within (15000) */
    uint32_t auth_timeout_ms;    /* then its check must come within, or it hears that the server is busy and
                                  * tries again by itself (25000). An adapter gives a server up that has said
                                  * nothing for 30 s; an edge waits for its core for 20 (ctl/internal.h) */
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
    /* Sectors a session holds in the authority (resume on another
     * edge): NULL to use the store. */
    void (*held)(void *ud, long long session, long long now_ms, v2srv_held_done done, void *ctx);
    void *held_ud;
    v2srv_hooks hooks;           /* multi-server roles (src/ctl) */
    v2srv_handoff handoff;       /* another server takes over (src/handoff) */
    int hold;                    /* this server does: nobody can connect before v2srv_open */
    int no_clients;              /* refuse client connections (a core without an edge) */
    long long (*unix_ms)(void *ud); /* wall clock for leases and token expiry; NULL: the real one */
    void *unix_ud;
    /* Transport limits (0: transport defaults). */
    size_t max_conns;
    /* 1: network time (what clients sync to, the times in STATE) is Unix
     * time when the server started, advancing with its monotonic clock, so
     * every server of a group agrees to within their clocks' sync (P2P
     * between clients on different edges needs it), and so does the same
     * server after a restart. 0: the clock itself. */
    int net_epoch;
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
     * checks. Off by default; where it is on, each user still opts in. */
    int p2p;                     /* 1: offered; 0: off (default: no tickets, P2P messages refused) */
    double p2p_range_nm;         /* tickets only within this distance (5); revoked beyond 120% of it */
    unsigned p2p_peer_cap;       /* tickets per session (8; at most 16) */
    uint32_t p2p_ticket_s;       /* ticket lifetime (300); renewed while under a minute is left */
    /* Demo traffic (demo.c): simulated aircraft the server flies itself,
     * circling in a grid around (demo_lat, demo_lon), seen by v2 clients,
     * plaintext clients and the web view like anyone else. 0: none. */
    unsigned demo_pilots;        /* at most V2SRV_DEMO_MAX */
    double demo_lat, demo_lon;   /* degrees (default 53.42, -6.27: EIDW, Dublin Airport) */
    /* Voice (docs/protocol-v2-voice.md). */
    int voice;                   /* 1: on (default); 0: the capability is not announced */
    const char *terrain;         /* packed terrain (tools/terrain.py), read on a worker; NULL: smooth earth */
    const char *terrain_note;    /* the server's own file that remembers a good check of the terrain (terrain_note.h),
                                  * in its data directory; NULL: every start checks all of it */
    double voice_sunspots;       /* smoothed sunspot number, for HF (100) */
    unsigned voice_budget;       /* voice datagrams sent in 20 ms at most; the weakest signals beyond it are
                                  * dropped. 0: by how many snapshot threads there may be */
    unsigned voice_gather_us;    /* tests: frames wait this long for others to go out with. 0: by how much of the
                                  * loop's time voice takes, mostly not at all */
    unsigned voice_slice_us;     /* the lists of listeners are refreshed in slices of this length (1000) */
    size_t voice_loop_bytes;     /* recordings kept, all sessions together (64 MiB) */
    /* The sweatbox (sweatbox.c, docs/sweatbox.md): training aircraft that
     * instructors steer. */
    int sweatbox;                /* V2SRV_SBX_*, NONE by default */
    int sweatbox_min_rating;     /* the highest rating an account needs to operate it; 0: as stored (8, I1) */
    unsigned sweatbox_sessions;  /* at once (16) */
    unsigned sweatbox_aircraft;  /* of one session (200) */
    unsigned sweatbox_total;     /* of all of them (500) */
    unsigned sweatbox_lib_mb;    /* files in the store in all (64); an account's share is an eighth */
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
/* A restart or a move that clients do not show (held.c). away: every client that
 * can (V2_CAP_AWAY) is told that this server goes (V2_AWAY_RESTART, V2_AWAY_MOVE),
 * that its user need not hear of it for quiet_s seconds, and gets a token that is
 * good for keep_s; nothing more is sent on their connections, and logins are
 * refused for the moment. V2_AWAY_STAYS: it came to nothing, all goes on. done: 1
 * once all of them have answered. put: the sessions, for the server that comes
 * next; it calls take before its first turn, and has them online without their
 * clients for a while. take: how many. ago_ms: since it was written, about; -1: only
 * the clocks say it, which are of one machine then. */
void v2srv_away(v2srv *v, int kind, unsigned quiet_s, unsigned keep_s);
int v2srv_away_done(const v2srv *v);
int v2srv_away_kind(const v2srv *v); /* what it said last; V2_AWAY_STAYS at first */
void v2srv_sessions_put(v2srv *v, buf *out);
size_t v2srv_sessions_take(v2srv *v, slice saved, long long ago_ms);
/* Tell everyone who was not told that way, in their language, stop accepting logins; sessions close as they leave. */
void v2srv_drain(v2srv *v, text_ref text);

/* Real mode, every loop pass: its threads come and go (net/workers.h,
 * net/fjpool.h). busy_pct: loop_busy_pct. v2srv_timeout_ms knows when one is
 * due. Rest: nobody is here, all of them that have nothing to do leave now. v
 * may be NULL. */
void v2srv_threads_tick(v2srv *v, long long now_ms, unsigned busy_pct);
void v2srv_threads_rest(v2srv *v);
/* Real mode: after every loop pass. */
void v2srv_service(v2srv *v);
/* Real mode: how long the loop may sleep (at most max_ms). */
int v2srv_timeout_ms(const v2srv *v, int max_ms);
/* cfg.rest: nobody is here, and all that those who were here left behind is
 * dealt with. A connection without a LOGIN is nobody; one of another server is
 * somebody. There are no ticks: v2srv_timeout_ms is then the time until the
 * next purge of flight plans, or until a training session that nobody came
 * back to is put away, and an hour at most. The next v2srv_service after
 * somebody came starts them again, at once. NULL: 1. */
int v2srv_resting(const v2srv *v);
/* While it rests: after each wait, before the first callback (loop_on_woke).
 * What a connection brings about is not to get the time of the last tick. */
void v2srv_woke(v2srv *v, long long now_us);
/* So many watch the live stream of the website: they see the demo traffic,
 * which stands still while nobody can. */
void v2srv_watchers(v2srv *v, size_t n);
/* External mode: run whatever is due at `now` (the endpoint clock, us);
 * returns when to call again. */
uint64_t v2srv_poll(v2srv *v, uint64_t now);
tp_endpoint *v2srv_endpoint(v2srv *v);

/* The join link (openfsd://host:port#key) and the bound port. */
const char *v2srv_join_link(const v2srv *v);
uint16_t v2srv_port(const v2srv *v);

/* Voice datagrams that went no further, by reason: those of clients, then
 * from OVERLOAD on those to listeners. */
enum {
    V2SRV_VDROP_MALFORMED, /* the body, or an Opus packet that no radio may send */
    V2SRV_VDROP_RATE,      /* more than 60 a second */
    V2SRV_VDROP_STALE,     /* for radios the client has retuned, or not told of yet */
    V2SRV_VDROP_REFUSED,   /* no radio that may transmit, or no place known */
    V2SRV_VDROP_MUTED,
    V2SRV_VDROP_CUT,       /* the transmission took too long */
    V2SRV_VDROP_LATE,      /* nothing new in it */
    V2SRV_VDROP_OLD,       /* waited in this server until it was no use any more */
    V2SRV_VDROP_OVERLOAD,  /* over the budget: the weakest signals */
    V2SRV_VDROP_BUDGET,    /* over what the listener's connection may take (these three: counted within a second) */
    V2SRV_VDROP_PATH,      /* over what its new address may be sent before it is validated */
    V2SRV_VDROP_CLOSED,    /* its connection takes none (closing) */
    V2SRV_VDROP_SOCKET,    /* the kernel had no room */
    V2SRV_VDROP_N
};

typedef struct {
    size_t sessions, pilots, controllers, observers, connections;
    unsigned long long logins, login_failures, resumes, resume_failures, kicks, abuse_closes;
    unsigned long long login_busy;        /* refused UNAVAILABLE: password checks full or shed */
    unsigned long long refused_full;      /* logins refused for max_sessions */
    unsigned long long refused_per_ip;    /* logins refused for max_per_ip */
    unsigned long long refused_per_ip_hs; /* INITIALs dropped before key work: twice max_per_ip */
    unsigned long long refused_per_account; /* logins refused for max_per_account */
    unsigned long long quiet_ended;       /* connections without a LOGIN that made room for newer ones */
    unsigned long long rx_packets, tx_packets, rx_bytes, tx_bytes;
    double rx_pps, tx_pps, rx_bytes_per_s, tx_bytes_per_s; /* over the last second or so */
    unsigned long long states_in, states_rejected, state_records_out, demands_out;
    unsigned long long messages_in, messages_out, rate_limited;
    unsigned long long writes_limited;    /* of rate_limited: store writes over V2S_WRITE_PER_S */
    unsigned long long fp_relinked;       /* stored flight plans attached to a session */
    unsigned long long binds_deferred;    /* binds held back for a full reliable backlog */
    unsigned build_threads, build_threads_max; /* now and at most, the loop's own among them */
    double tick_ms, build_ms, pass_ms;    /* the last tick, its build step, the last interest pass (all its steps) */
    double pass_step_ms;                  /* the longest step of the last interest pass */
    double tick_ms_max;                   /* the longest since v2srv_stats_scraped, like every _max here */
    metric_hist tick_time;                /* every tick since the start, seconds */
    unsigned long long ticks_skipped;     /* left out because an earlier one, or something else, took too long */
    double tick_period_s;                 /* the time there is for one: 1 / tick_hz */
    size_t visible_pairs;
    /* peer to peer */
    size_t p2p_tickets, p2p_direct;      /* live tickets; directions reported direct */
    unsigned long long p2p_issued, p2p_renewed, p2p_revoked, p2p_refused;
    unsigned long long p2p_rendezvous;   /* address lists released (always for a verified ticket) */
    unsigned long long p2p_samples, p2p_mismatches, p2p_device_keys;
    unsigned hs_threads, hs_threads_max;  /* now, and at most; 0: handshakes on the loop thread */
    size_t hs_pending;                    /* key work out on them now */
    unsigned long long hs_shed;           /* INITIALs dropped: rate, queue full, or receive backlog */
    unsigned long long hs_address_rate;   /* INITIALs dropped: the per-address handshake rate */
    unsigned long long hs_refused;        /* INITIALs dropped: connection or half-open limit, or the hello refused */
    unsigned long long half_open_ended;   /* connections that never answered and made room for newer ones */
    unsigned long long rx_conn_limited;   /* packets beyond what one connection may send, dropped */
    unsigned long long hs_no_key;         /* INITIALs from somebody who did not show that they have our public key */
    unsigned long long hs_bad_cookie;     /* INITIALs with a cookie not valid for their address */
    unsigned long long hs_replies_dropped;/* RETRY/VERSION replies not sent: their budget */
    size_t max_sessions;                  /* the configured limit (0: none) */
    unsigned long long rx_busy;           /* receive passes that found the loop overloaded */
    unsigned long long rx_kernel_drops;   /* datagrams the kernel dropped for a full queue (Linux) */
    size_t rx_queued;                     /* bytes in the sockets' receive queues now (Linux) */
    unsigned rx_sockets;                  /* sockets read (rx_sockets) */
    size_t demo_pilots;                   /* demo aircraft flying now (cfg.demo_pilots) */
    /* voice */
    int voice, voice_terrain;             /* on; the terrain is loaded */
    unsigned voice_terrain_checks;        /* how often all of a terrain file was read to check it */
    size_t voice_sessions;                /* sessions that can use it */
    size_t voice_transmitting, voice_listeners; /* transmissions now, recordings included; who hears them */
    size_t voice_recordings, voice_recording_bytes;
    unsigned long long voice_transmissions; /* begun */
    unsigned long long voice_frames_in, voice_frames_out; /* VOICE datagrams; out: handed to the socket, to
                                           * listeners and other edges */
    unsigned long long voice_dropped[V2SRV_VDROP_N];
    unsigned long long voice_paths;       /* radio paths computed */
    double voice_radio_s;                 /* time of the slices that keep the lists of listeners fresh */
    size_t voice_slice_paths;             /* paths one slice may compute now */
    double voice_slice_ms_max;            /* the longest slice */
    double voice_wait_ms_max;             /* the longest a frame can have waited in this server (from the
                                           * socket's buffer to the last listener) */
    size_t voice_overdue;                 /* transmissions whose list of listeners should have been looked at
                                           * again: more paths than the server computes in the time */
    unsigned long long voice_rounds, voice_batches; /* rounds that sent something; system calls or batches */
    double voice_round_s;                 /* time they took, all together */
    double voice_round_ms_max;            /* the longest */
    unsigned voice_gather_us;             /* how long frames wait for others to go out with */
    unsigned voice_budget_now;            /* datagrams that may go out in 20 ms, by what they cost and how long
                                           * frames waited lately */
    size_t voice_talk_waiting;            /* VOICE_TALK messages that wait for their turn */
    size_t virtual_sessions;              /* the sweatbox's aircraft and desk (not in sessions, pilots ...) */
    unsigned long long virtual_dropped;   /* messages for them dropped: too many waiting */
    unsigned long long later_dropped;     /* messages for sessions that were away: too many waiting */
} v2srv_stats;

/* "malformed", "rate"...: a label for metrics. */
const char *v2srv_voice_drop_name(unsigned reason);

/* The sweatbox, for the metrics and the readiness page. */
typedef struct {
    int have;                    /* this server has one */
    int on, forced, min_rating;
    size_t sessions, running;    /* running: not paused, and somebody is on the server */
    size_t aircraft, clients;    /* clients: that watch or gave commands */
    size_t due;                  /* commands and aircraft of all sessions that wait for their turn (sbx_sim_due) */
    size_t files, file_bytes;
    unsigned long long commands, refused; /* commands obeyed and not */
    unsigned long long steps, late_ms;    /* steps done; simulated time dropped because the server was busy */
    double step_ms, step_ms_max;          /* the last tick's steps of all sessions; the largest since the last scrape */
    double busy_ms;                       /* loop time of all steps so far */
    unsigned long long uploads, uploads_refused;
} v2srv_sweatbox_stats;
/* scrape: for the metrics; the largest step starts again. */
void v2srv_get_sweatbox(v2srv *v, int scrape, v2srv_sweatbox_stats *out);
/* A row of the store's settings changed behind this server's back (another
 * member of its group): key NULL for any. The sweatbox reads its files again.
 * V2SRV_KILLED_ROWS: sessions were killed or accounts changed there, and that
 * counts here too. */
#define V2SRV_KILLED_ROWS "v2.killed."
void v2srv_config_changed(v2srv *v, const char *key);

/* Changes nothing: anyone may look, at any time. */
void v2srv_get_stats(v2srv *v, v2srv_stats *out);
/* The longest times in the statistics (_max) begin again. For the metrics
 * alone, which report them "since the last scrape". */
void v2srv_stats_scraped(v2srv *v);

/* A snapshot tick, and what the loop's thread did from its beginning to the
 * beginning of the next one, or until the server had nobody left and stopped
 * its ticks (v2srv_resting): that time is in none of them. */
typedef struct {
    uint64_t n;                  /* the first one is 1 */
    long long at_us;             /* when it began (loop_now_us) */
    uint32_t period_us;          /* from there to the next one */
    uint32_t late_us;            /* how long after its time it began */
    uint32_t tick_us;            /* how long the tick itself took */
    uint32_t part_us[LOOP_T_N];  /* what the thread did in period_us (net/loop.h); zeros without a loop */
    uint32_t sessions, records;  /* sessions that got a snapshot, STATE records in them */
    uint32_t voice_wait_us;      /* the longest a voice frame can have waited here in that time */
} v2srv_tick;
#define V2SRV_TICKS 512u /* the last ones are kept: 17 s of them */
/* Tick n, or NULL: not kept any more, or not over yet. */
const v2srv_tick *v2srv_tick_get(const v2srv *v, uint64_t n);
/* The last one that is over; 0: none yet. */
uint64_t v2srv_tick_last(const v2srv *v);

/* Sessions and commands for the web layer (by session id). v2srv_each
 * lists this server's sessions, then (hooks.each) those on other edges;
 * v2srv_kick reaches those through hooks.kick. */
struct v2srv_session_view {
    unsigned long long id;
    const char *label;
    int cid, rating, role;   /* V2_ROLE_* */
    double lat, lon;
    int altitude_ft, groundspeed_kt, heading;
    int has_pos;
    unsigned edge;           /* the edge it is on */
    const char *ip;          /* v2srv_each_local: the address it comes from, with its port */
};
/* An address and port as text ("192.0.2.1:40000", "[2001:db8::1]:40000")
 * without the port. */
void v2srv_bare_ip(const char *ip, char out[64]);
void v2srv_each(v2srv *v, v2srv_each_fn fn, void *ctx);
/* Only this server's sessions. */
void v2srv_each_local(v2srv *v, v2srv_each_fn fn, void *ctx);
int v2srv_kick(v2srv *v, unsigned long long id, const char *reason);
/* An account has another language now (tag; "" none): its sessions on this
 * server follow at once, those on other edges at their next login. */
void v2srv_account_language(v2srv *v, int cid, const char *tag);

/* An account of this server's store was changed (its password, a lower rating)
 * or deleted: epoch is its token_epoch now, or one that it never had. All its
 * v2 sessions end, here and on every other server of the network, each told why
 * in its language, and their resume tokens count nowhere. Whoever logs in from
 * now on is not affected. Loop thread. Does nothing on a server whose accounts
 * are its core's: the ones in its own store are for its own website only. */
void v2srv_account_changed(v2srv *v, int cid, uint32_t epoch, int why);
/* What a person is told for V2SRV_ACCOUNT_*. */
text_ref v2srv_account_text(int why);

/* v2srv_config.listen in parts: "host:port", "[v6]:port", "host", ":port". 0, or -1. */
int v2srv_split_listen(const char *listen, char *host, size_t cap, uint16_t *port);

/* ---- for a handoff (src/handoff) ---------------------------------------------------- */

/* A server that takes over starts with cfg.hold: nobody can connect, and
 * clients that try are not answered, so they try again. open: they can now.
 * killed: the list of the server before (v2srv_killed_list there). Again, if
 * that list has grown: who is on it and came here already is thrown out. */
void v2srv_open(v2srv *v, slice killed);
/* How many sessions were killed here, and accounts changed: another number, another list. */
uint32_t v2srv_kills(const v2srv *v);
/* The sessions that were killed and the accounts that were changed, as text, the newest that fit into max bytes. */
void v2srv_killed_list(const v2srv *v, buf *out, size_t max);
/* Writes what is only in memory (the sweatbox's sessions) to the store, while
 * everything goes on. saving: 1 while it is not there yet. */
void v2srv_save(v2srv *v);
int v2srv_saving(const v2srv *v);
/* Clients that are online here on a connection. */
size_t v2srv_clients(const v2srv *v);
/* How many were online and then said nothing any more, since the start: the
 * way to them may be broken, or the server's own address another one now. */
uint32_t v2srv_fell_silent(const v2srv *v);

/* ---- for the control plane (src/ctl) ----------------------------------------------- */

struct world;
struct world *v2srv_world(v2srv *v);
const v2srv_config *v2srv_cfg(const v2srv *v);
/* A session that was killed on another edge: its resume tokens are refused
 * here too. It is closed if it is online here: it came with one before this
 * was known. */
void v2srv_session_killed(v2srv *v, uint64_t id);
/* The i-th session whose tokens are refused for that, for an edge that tells
 * a new core; 0: no more. */
uint64_t v2srv_killed_at(const v2srv *v, size_t i);
/* An account that was changed, as the core says: as v2srv_account_changed, but
 * hooks.account is not called. */
void v2srv_account_told(v2srv *v, const v2srv_account *a);
/* The i-th account that was changed, for an edge that registers: 1, or 0: no more. */
int v2srv_account_at(const v2srv *v, size_t i, v2srv_account *out);
/* Was this account changed after a login read it? Then the login does not count. */
int v2srv_login_old(const v2srv *v, int cid, uint32_t epoch);
/* Is the account or the address (ip, may be "") banned? 1, 0, or -1: the store
 * does not say. Blocks on the store. */
int v2srv_banned(store *db, int cid, const char *ip, long long now_s);
/* The endpoint clock (us) and network time (ms) of the last service call. */
uint64_t v2srv_now_us(const v2srv *v);
/* Network time minus the clock (net_epoch), microseconds. */
int64_t v2srv_net_offset_us(const v2srv *v);
/* A message from a session on another edge: to a session here (to != 0),
 * or to an audience here (to == 0, who = V2SRV_TO_*). 0, or -1 (no such
 * session here, or undecodable). */
int v2srv_route_in(v2srv *v, uint64_t to, int who, const uint8_t *msg, size_t n);
/* Who a session elsewhere is, from the edge that routes a message from or
 * about it (hooks.name there), before that message. */
void v2srv_name_in(v2srv *v, uint64_t session, uint8_t kind, const char *label);
/* Answer a LABEL_SEARCH handed to hooks.search (sorted here). */
void v2srv_label_result(v2srv *v, uint64_t session, uint32_t query_id, const v2srv_candidate *c, size_t n,
                        uint8_t max);
/* The EDGE_LIST every client gets at login and whenever it changes
 * (encoded message, NULL to clear): sent to everyone online now. */
void v2srv_set_edge_list(v2srv *v, const uint8_t *msg, size_t n);
/* A local session's controller configuration (for other edges). 1 or 0. */
int v2srv_atc_of(v2srv *v, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq, uint32_t *freq_khz);
/* Whether a session is online here. */
int v2srv_has_session(v2srv *v, uint64_t id);
/* The session resumed on another edge: close it here quietly, keeping its
 * sectors and plan for it (its connection here is dead). 0, or -1. */
int v2srv_moved(v2srv *v, uint64_t id);
/* Device keys, for a core that checks and keeps them for its edges (see
 * src/v2srv/devkey.c). check: 0 and *res if sig is pub's signature over the
 * handshake hash and pub is registered to cid, else -1. store: registers pub
 * for cid; a V2_EC_* code: SERVER_FULL when cid already holds
 * V2SRV_DEVKEYS_PER_ACCOUNT keys of its current credential epoch (one of
 * them again is an update, not refused). Both block on the store: call from
 * a worker. */
#define V2SRV_DEVKEYS_PER_ACCOUNT 16u
int v2srv_devkey_check(store *db, int cid, const uint8_t pub[32], const uint8_t hash[64], const uint8_t sig[64],
                       fsd_auth_result *res);
int v2srv_devkey_store(store *db, int cid, const uint8_t pub[32], const char *name, long long now_s);
/* The same for a session whose login had this epoch (NULL: not known): AUTH_FAILED
 * if the account was changed since. */
int v2srv_devkey_store_of(store *db, int cid, const uint32_t *epoch, const uint8_t pub[32], const char *name,
                          long long now_s);
/* Peer to peer across edges. ticket_in: a signed PEER_TICKET from the core
 * for a pair with one party here: verified, given to that party, and its
 * addresses released to the other (through hooks.route). 0 or -1 (then the
 * caller ends it). revoke_in: the other party's edge ended it. */
int v2srv_p2p_ticket_in(v2srv *v, const uint8_t *ticket, size_t n);
void v2srv_p2p_revoke_in(v2srv *v, uint64_t ticket, uint8_t reason);
/* The core: sign a PEER_TICKET (its sig is ignored) with the ticket key of
 * token_key into out. 0 or -1. */
int v2srv_ticket_sign(const uint8_t token_key[32], v2_msg *m, buf *out);
int v2srv_draining(const v2srv *v);
/* A transmission on another edge, as its hooks.voice told it; the arguments
 * are the same. Its listeners here are found by the same router. 0, -1 (no
 * voice here, a FRAME or END of a transmission not begun, out of memory) or
 * -2 (a FRAME that is none). A
 * transmission that falls silent ends by itself after 500 ms; a frame that
 * comes later finds it not begun. The talker's own session, if this server
 * has it (it moves from one edge to another), does not hear it. */
int v2srv_voice_in(v2srv *v, int event, const v2srv_voice_tx *t, unsigned frames, const uint8_t *tail, size_t n);
int v2srv_has_voice(const v2srv *v);
/* Every receiver here, by channel and place (what hooks.voice_receiver tells
 * within a second). */
void v2srv_voice_receivers(v2srv *v, v2srv_voice_rx_fn fn, void *ctx);
/* A coupling station of another edge, as its hooks.voice_couple told it; n 0:
 * it is gone. 0, or -1 (no voice here, too many, out of memory). */
int v2srv_voice_couple_in(v2srv *v, uint64_t session, const v2srv_voice_radio *r, size_t n);
/* Accounts muted on other edges, as their hooks.voice_mute told it, with the
 * time that is left now. hooks.voice_mute is not called for them, but
 * hooks.voice and hooks.voice_couple are, from inside: what a muted session has
 * on the air ends. Not allowed in a hook. */
typedef struct {
    int cid;
    uint32_t left_ms;        /* 0: lifted */
} v2srv_voice_muted;
void v2srv_voice_mutes_in(v2srv *v, const v2srv_voice_muted *m, size_t n);
/* VOICE frames for connections of our own (links to other servers), at once.
 * Allowed in hooks.voice, unlike the calls above. */
typedef struct {
    tp_conn *conn;
    uint8_t type;
    const uint8_t *body;
    size_t len;              /* <= TP_MAX_VOICE */
} v2srv_voice_out;
void v2srv_voice_link(v2srv *v, const v2srv_voice_out *o, size_t n);

#endif
