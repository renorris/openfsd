/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 client core: one v2 session on top of the transport (src/transport).
 *
 * What it does for its owner (the openfsd client, the adapter library, a
 * benchmark):
 *   - connect to a server pinned by its static key (a join link, or an
 *     address plus key), with failover across a list of servers;
 *   - log in (password or token) over the reliable channel, and resume the
 *     same session after a drop or a failover with the server's resume
 *     token (falling back to a normal login when the token is refused);
 *   - send the own aircraft's state: every simulator frame goes through
 *     the sender filter (src/v2/filter.h) driven by the server's DEMAND, and
 *     what the filter fires leaves as a STATE datagram; if the newest state
 *     is lost, the next frame sends the current state in full (latest-state
 *     reliability: a copy of the lost one would be stale);
 *   - keep a local view of everyone the server binds (handle -> session id,
 *     label, kind, models with delta baselines) and show each with
 *     convergence blending (v2_blend);
 *   - send and receive the reliable catalog (docs/protocol-v2.md): the
 *     owner sends any message with v2c_send (its `from` is filled in) and
 *     gets every message the core does not consume as V2C_EV_MESSAGE;
 *   - network time (the server's clock, from the transport's time sync);
 *   - voice, for an owner that wants it (v2c_config.on_voice): it tells each
 *     server the radios, sites and recordings, sends audio at once and hands
 *     on what arrives. The codec and the buffer are the owner's.
 *
 * Like the transport it is pure and time-injected: `now` is the endpoint's
 * clock in microseconds (tp_driver_now() on a real socket). It owns no
 * socket: drive v2c_endpoint() with a tp_driver (v2c_attach does that) or a
 * simulated network, and call v2c_poll at the time it asks for. Several
 * clients may share one endpoint (a benchmark): create the endpoint with
 * v2c_dispatch as its tp_config.on_event and pass it in the config.
 * Single thread: all calls for one client (and its endpoint) from one
 * thread.
 *
 *     v2c_config cfg;
 *     v2c_config_defaults(&cfg);
 *     v2c_config_link(&cfg, "openfsd://host:6810#key");   (resolves the host)
 *     cfg.cid = 1000; cfg.secret = "..."; cfg.label = "DLH123"; ...
 *     cfg.on_event = on_event;
 *     v2c *c = v2c_new(&cfg, now);
 *     v2c_start(c, now);
 *     each frame:  v2c_set_own(c, &truth, now);
 *     each pass:   next = v2c_poll(c, now);
 */
#ifndef OPENFSD_CLIENT_CLIENT_H
#define OPENFSD_CLIENT_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "crypto/keytext.h"
#include "crypto/noise.h"
#include "net/loop.h"
#include "transport/transport.h"
#include "v2/filter.h"
#include "v2/motion.h"
#include "v2/msg.h"
#include "v2/state.h"
#include "v2/voice.h"

#define V2C_MAX_SERVERS 8

typedef struct v2c v2c;

/* Someone's pressure altitude minus their altitude, a change eased in over
 * V2C_PDELTA_EASE_MS. Plain data: copy it by value like v2_blend. */
#define V2C_PDELTA_EASE_MS 4000u
typedef struct {
    double from;               /* feet, at t0 */
    int32_t to;                /* feet */
    uint32_t t0;               /* network ms */
    uint8_t known;             /* the server gave one (it may be 0) */
} v2c_pdelta;
/* The difference in feet to show at network time net_ms (as v2_blend_pose);
 * 0 while none is known, so that pressure altitude equals altitude. Pure:
 * touches no client, any thread may call it on its copy. */
double v2c_pdelta_at(const v2c_pdelta *d, uint32_t net_ms);

/* The clock of network time: network time = this clock + v2c_clock_at. A
 * correction is eased in: network time runs at most 5 % faster or slower
 * meanwhile, never backwards. Plain data like v2c_pdelta. */
typedef struct {
    int64_t from_us, to_us;    /* offset at `at`, and where it goes */
    uint64_t at;               /* endpoint clock */
} v2c_clock;
int64_t v2c_clock_at(const v2c_clock *k, uint64_t now);

/* The terrain below someone, feet above mean sea level, as their simulator
 * has it: a change eased in over V2C_GROUND_EASE_MS, a first one at once. */
#define V2C_GROUND_EASE_MS 1000u
typedef v2c_pdelta v2c_ground;
/* The terrain to show at net_ms, like v2c_pdelta_at: 1, or 0 while it is
 * not known (0 ft is a valid terrain). Known only while the aircraft is low.
 * Their altitude minus this is their height above their own ground; it can
 * be a few feet off, and below zero. */
int v2c_ground_at(const v2c_ground *g, uint32_t net_ms, double *ft);

/* Someone in view: bound by the server (HANDLE_BIND), updated by STATE. */
typedef struct {
    uint32_t handle;
    uint64_t session;
    uint8_t kind;              /* V2_ROLE_* */
    uint8_t flags;             /* V2_BIND_* (bit 0: verified controller) */
    char label[V2_LABEL_MAX + 1];
    uint32_t cid;
    uint8_t rating;
    uint32_t sim_type;
    char aircraft[17];
    char real_name[65];
    int have_state;            /* m and blend are valid */
    int waiting;               /* only m is: shown once this connection has a network time */
    uint8_t stale;             /* there before a resume, and the server has not bound it again yet */
    uint8_t again;             /* nothing newer came since a resume: the next is eased in (v2_blend_soft) */
    uint8_t have_next;         /* that came, and waits for this connection's network time: next */
    v2_motion next;
    v2_motion m;               /* newest state */
    v2_blend blend;            /* convergence from what was shown */
    v2_hist hist;              /* delta baselines */
    v2c_pdelta pdelta;         /* pressure altitude: V2C_EV_PRESSURE_DELTA when it changes */
    v2c_ground ground;         /* the terrain below: V2C_EV_GROUND when it changes */
    uint32_t last_ms;          /* network time of the newest state's arrival */
    unsigned long long updates;
    void *user;                /* the owner's */
} v2c_aircraft;

typedef enum {
    V2C_EV_ONLINE = 1,   /* logged in (resumed: same session as before, and everyone in view stays in view.
                          * quiet: the owner was not told that there was no server for a while) */
    V2C_EV_LOGIN_FAILED, /* code, text; the client stops (no retry). UNAVAILABLE (the server
                          * busy, or its core unreachable) is retried first, after a growing
                          * delay (V2C_BUSY_MIN_US, doubling to reconnect_max_us, up to
                          * V2C_BUSY_TRIES times), with V2C_EV_OFFLINE code 1 meanwhile */
    V2C_EV_MESSAGE,      /* msg: a reliable message the core did not consume */
    V2C_EV_BIND,         /* ac: new, or its identity changed (label, flags, type) */
    V2C_EV_UNBIND,       /* ac: leaving the view (freed after the event); code = V2_UNBIND_* */
    V2C_EV_STATE,        /* ac: a newer state arrived. code 1: the first since a resume (v2_blend_soft) */
    V2C_EV_DEMAND,       /* the server changed the own aircraft's demand (v2c_demand) */
    V2C_EV_OFFLINE,      /* connection lost; code 1 if the core will reconnect and resume */
    V2C_EV_KILLED,       /* KILL from the server or a supervisor: text = reason, msg = the KILL; stopped */
    V2C_EV_FAILOVER,     /* the transport moved to servers[code] */
    V2C_EV_DEVICE_REFUSED, /* the server refused the device key; the core logs in with the secret next */
    V2C_EV_PEER,         /* a peer link changed: session = the peer, code = V2_PATH_* (how we receive it);
                            text: "ticket", "direct", "relayed", "closed" */
    V2C_EV_TOKEN,        /* a new resume token arrived (v2c_resume_get; a host may save it) */
    V2C_EV_PRESSURE_DELTA, /* ac->pdelta changed (someone's pressure altitude) */
    V2C_EV_TIME,         /* the clock changed (v2c_clock_of). code: the network time of this server is
                          * that many ms ahead of the last one's; add it (modulo 2^32) to every network
                          * time the owner keeps, as the core did to its own, and nothing moves. It
                          * comes before anything with a time of the new server */
    V2C_EV_GROUND,       /* ac->ground changed (the terrain below someone low, or none) */
    V2C_EV_VOICE,        /* what the session may do with voice changed (v2c_voice_get) */
    V2C_EV_TALK,         /* msg: VOICE_TALK, a transmission this client hears begins or is over.
                          * v2c_callsign knows whose it is, in view or not */
    V2C_EV_LANGUAGE      /* the language of the account (v2c_account_language) */
} v2c_event_type;

/* A server that restarts, or hands over to another one, says so
 * (docs/protocol-v2.md, "A server that restarts or moves"). For as long as it
 * asks for, V2C_QUIET_MAX_S at the most, the core behaves as if nothing had
 * happened: no OFFLINE or FAILOVER, v2c_online stays true, everyone in view
 * flies on by their last state, and messages are kept and sent when a server
 * answers. Only then, if none does: OFFLINE. */
#define V2C_QUIET_MAX_S 600u
#define V2C_QUIET_MOVE_S 30u        /* a network's server that only asks to go to another one */
#define V2C_LATER_MAX (1u << 20)    /* bytes of messages that are kept */

/* Logins refused UNAVAILABLE: retried this many times, the first after at
 * least this long (doubling, randomized like reconnects). */
#define V2C_BUSY_TRIES 8u
#define V2C_BUSY_MIN_US 2000000u

typedef struct {
    v2c_event_type type;
    const v2_msg *msg;
    v2c_aircraft *ac;
    uint64_t session;          /* ONLINE: own id; ONLINE code: the V2_AUTH_* the login used */
    int code;                  /* LOGIN_FAILED: V2_EC_*; UNBIND: reason; OFFLINE: will retry */
    int resumed;               /* ONLINE */
    int quiet;                 /* ONLINE */
    const char *text;          /* LOGIN_FAILED, KILLED, OFFLINE: reason (not NUL-free guaranteed) */
} v2c_event;

typedef void (*v2c_event_fn)(void *ud, v2c *c, const v2c_event *ev);

#define V2C_CAPS \
    ((uint64_t)(V2_CAP_SESSION_NAMES | V2_CAP_PRESSURE_DELTA | V2_CAP_AIRCRAFT_CONFIG | V2_CAP_GROUND | \
                V2_CAP_LANGUAGE | V2_CAP_AWAY))

/* A VOICE datagram of the server's, while its packet is being read: copy what
 * is needed later. */
typedef void (*v2c_voice_fn)(void *ud, v2c *c, const v2_voice_down *d, uint64_t now);
/* A packet to be sent now. */
typedef void (*v2c_out_fn)(void *ud, const tp_addr *to, const uint8_t *p, size_t n);

/* A server that is named by a host name. It may move to another address: the
 * name says where, the key that it is the same one. */
#define V2C_HOME_ADDRS 4 /* two hosts, or one with IPv4 and IPv6 twice over */
typedef struct {
    joinlink link; /* port 0: the name's SRV records say it (net/srv.h) */
    tp_addr addr[V2C_HOME_ADDRS]; /* what the name stood for when it was last looked up, the best first */
    uint8_t n;
    uint8_t guess; /* only a guess: its SRV records could not be asked for */
} v2c_home;

typedef struct {
    tp_peer servers[V2C_MAX_SERVERS]; /* address + pinned static key, in failover order */
    size_t nservers;
    v2c_home homes[V2C_MAX_SERVERS];  /* those of them that have a name ("names" below) */
    size_t nhomes;
    int look;                  /* 1: no login. The server says what it is (v2c_p2p_offered,
                                * v2c_network_name) and nothing else; the owner then ends it */
    /* login */
    uint8_t role;              /* V2_ROLE_PILOT (default), ATC, OBSERVER */
    uint32_t cid;
    uint8_t auth;              /* V2_AUTH_PASSWORD (default) or V2_AUTH_TOKEN */
    const char *secret;        /* password or token (copied) */
    const char *label;         /* callsign (copied) */
    const char *real_name;
    uint8_t rating;            /* requested (pilots: 1) */
    uint32_t sim_type;
    uint32_t fsd_rev;          /* LOGIN.fsd_rev: the FSD revision of a client behind an adapter, else 0 */
    const char *client_name;   /* CLIENT_INFO */
    const char *language;      /* what the server writes to the user in, as a tag (copied; NULL or "": not
                                * said): see v2c_set_language */
    int language_chosen;
    uint32_t client_version;
    uint64_t caps;             /* CLIENT_INFO.caps: V2C_CAPS, what the core handles. An owner that hands the
                                * SWEATBOX_* messages on to client/sweatbox.h adds V2_CAP_SWEATBOX */
    /* Device key (Ed25519, docs/protocol-v2.md "Security model"): secret is
     * seed || public key, 64 bytes, copied. device_login: log in with it
     * (LOGIN auth 3, a signature over the handshake hash, no password); if
     * the server refuses it, V2C_EV_DEVICE_REFUSED and the next connection
     * logs in with `secret` (when there is one). device_register: after a
     * password or token login, register the key (DEVICE_KEY_REGISTER); the
     * answer is a V2C_EV_MESSAGE with DEVICE_KEY_RESULT. */
    const uint8_t *device_secret;
    const char *device_name;
    int device_login;
    int device_register;
    /* behaviour */
    int reconnect;             /* resume after a drop (1) */
    uint64_t reconnect_min_us; /* first retry delay (500 ms), doubling; each delay is
                                * randomized by +-50% so clients dropped together spread out */
    uint64_t reconnect_max_us; /* (8 s) */
    size_t max_aircraft;       /* view size limit (8192); further binds are ignored */
    /* endpoint: shared (on_event = v2c_dispatch), or NULL for an own one */
    tp_endpoint *endpoint;
    const tp_config *tp;       /* own endpoint: base config (NULL: defaults) */
    void (*random)(void *ud, void *out, size_t n); /* own endpoint (NULL: CSPRNG) */
    void *random_ud;
    v2c_event_fn on_event;
    void *ud;
    /* Peer to peer (docs/p2p.md). Needs the own endpoint (not a shared one)
     * and a device key (device_secret above, or v2c_set_device): the core
     * registers it in each session that logged in with a password or token
     * once the user takes part. Nothing happens until the user chose
     * (p2p_mode here, or v2c_p2p_set later). */
    uint8_t p2p_mode;             /* V2_P2P_OFF (default) / V2_P2P_GROUP / V2_P2P_NEARBY */
    const char *p2p_group;        /* group code for V2_P2P_GROUP (copied) */
    uint64_t p2p_direct_timeout_us; /* no direct path after this (5 s): relayed, for now */
    uint64_t p2p_retry_us;        /* then try direct again after this (30 s), each time later, up to
                                     ten times this, until an address changes */
    int p2p_no_portmap;           /* do not ask the router to forward a port (v2c_attach) */
    /* Voice ("voice" below). NULL: none, and the core does not announce it. On
     * a shared endpoint its tp_config.on_voice must be v2c_voice_dispatch. */
    v2c_voice_fn on_voice;
    v2c_out_fn voice_out;         /* how audio leaves without v2c_attach (a simulated network) */
} v2c_config;

void v2c_config_defaults(v2c_config *c);
/* Add the server a join link names (openfsd://host:port#key) to
 * cfg->servers; the host is resolved here (blocking). 0, or -1 (malformed,
 * unresolvable, or the list is full). */
int v2c_config_link(v2c_config *cfg, const char *link);

v2c *v2c_new(const v2c_config *cfg, uint64_t now);
void v2c_free(v2c *c); /* without another event */
/* Connect and log in. 0, or -1 (no servers, or the endpoint is full). */
int v2c_start(v2c *c, uint64_t now);
/* Log off and close (the session ends on the server; no resume). */
void v2c_stop(v2c *c, uint64_t now);

tp_endpoint *v2c_endpoint(v2c *c);
/* Run what is due at now (reconnects, resending the newest own state);
 * returns when to call again (endpoint timers are the endpoint's). */
uint64_t v2c_poll(v2c *c, uint64_t now);
/* tp_config.on_event of an endpoint shared by several clients. */
void v2c_dispatch(void *ud, const tp_event *ev);

/* Names. While nobody answers, the names of cfg->homes are looked up again,
 * the first time after a second, then less and less often: v2c_attach does
 * that, on a thread of its own. Without it the owner does: when v2c_home_due
 * says so, call v2c_home_asked, look the names up, and v2c_home_found for each.
 * The client goes to an address it did not have at once, and forgets those the
 * name does not stand for any more. What servers have told stays in the list,
 * for a name may still say where the server was. */
int v2c_home_due(const v2c *c, uint64_t now);
/* When it will be due, UINT64_MAX: not now. */
uint64_t v2c_home_next(const v2c *c);
void v2c_home_asked(v2c *c, uint64_t now);
void v2c_home_found(v2c *c, size_t i, const tp_addr *a, size_t n, uint64_t now);
/* Looks a home up: fills in addr, n and guess. n 0: no answer. Blocks. */
void v2c_home_look(v2c_home *h);

/* Real socket: open a UDP socket and a tp_driver on loop l for the own
 * endpoint. Then call v2c_service after every loop pass, and wait at most
 * v2c_timeout_ms. 0 or -1. */
int v2c_attach(v2c *c, loop *l);
void v2c_service(v2c *c);
/* After v2c_stop on a real socket: 1 while the home router is still being asked
 * to take back the port it forwards. Go on with v2c_service until 0 (2 s at the
 * most) before v2c_free, or some routers keep the port for hours, or for ever. */
int v2c_finishing(const v2c *c);
int v2c_timeout_ms(v2c *c, int max_ms);

/* Online: logged in and connected, or it will be again in a moment (above). */
int v2c_online(const v2c *c);
/* 1 while the server is away for a moment, as it said: nobody is told, and
 * nothing comes from it. v2c_online is 1 as well. */
int v2c_quiet(const v2c *c);
uint64_t v2c_session(const v2c *c);   /* own session id (0 before the first login) */
const char *v2c_label(const v2c *c);
/* ---- resume across a restart of the host ------------------------------------------
 *
 * The server's resume token lives in memory. A host that wants to resume
 * after its own process restarts (a crash) saves it whenever it changes
 * (V2C_EV_TOKEN) and supplies it to the next v2c before v2c_start. The
 * client core writes no files; keep the token as secret as a password, and
 * forget it after v2c_stop (a logoff ends the session: the token is void). */
#define V2C_TOKEN_MAX TP_MAX_RESUME
typedef struct {
    uint8_t token[V2C_TOKEN_MAX];
    size_t len;                /* 16..V2C_TOKEN_MAX */
    tp_peer server;            /* the server that issued it (address and static key) */
    uint64_t session;          /* the session it resumes */
    uint32_t cid;
    uint8_t role;              /* V2_ROLE_* */
    char label[V2_LABEL_MAX + 1]; /* the label it was issued under */
    long long expires;         /* unix seconds: valid until at least then (the server keeps a session this
                                * long after its connection is lost; a token is never valid past it) */
    uint16_t seq;              /* the number of the own aircraft's newest state then */
} v2c_resume;
/* The current token, its server and expiry (unix_now: the wall clock, in
 * seconds, at now). 0, or -1 if there is none (before the first login,
 * after a logoff, a kill or a fatal error). */
int v2c_resume_get(const v2c *c, uint64_t now, long long unix_now, v2c_resume *out);
/* Before v2c_start: resume with a saved token. Refused (-1) if it has
 * expired at unix_now, or its account or role are not the config's; then
 * the core logs in normally. Its server is tried first (added in front of
 * the configured servers if it is not one of them). A token the server
 * refuses (RESUME_EXPIRED) also falls back to a normal login. 0 or -1.
 * The own states go on from V2C_SEQ_SKIP above r->seq, so that they are newer
 * than all the last run sent after it saved this (a token comes every minute). */
#define V2C_SEQ_SKIP 16384u
int v2c_resume_set(v2c *c, const v2c_resume *r, long long unix_now);

/* The language the user reads, as a BCP 47 tag, for all that the server writes
 * to them, from now on. chosen: they chose it in this program, so it counts
 * before the one of their account; 0: it is their computer's, for when the
 * account has none. */
void v2c_set_language(v2c *c, const char *tag, int chosen);
/* The language of the account as the server said it last: "" when it has
 * none, NULL when no server said. V2C_EV_LANGUAGE when it comes. */
const char *v2c_account_language(const v2c *c);

/* Use (or stop using) a device key from now on; the same rules as the
 * config fields. secret may be NULL (none). */
void v2c_set_device(v2c *c, const uint8_t *secret, const char *name, int login, int reg);
/* Network time in ms at now: the server's clock once synchronized, and the
 * last estimate across reconnects, resumes and failovers (our own clock only
 * before the first time sample ever). */
uint32_t v2c_network_ms(const v2c *c, uint64_t now);
/* 1 once the network time of this connection is known, a round trip after it
 * is up. Until then the own state is not sent and those of others wait. Also 1
 * while the server is away and the owner is not told. */
int v2c_time_valid(const v2c *c);
/* What v2c_network_ms adds, for a host that evaluates models on another
 * thread: a copy is good until the next V2C_EV_TIME. */
const v2c_clock *v2c_clock_of(const v2c *c);

/* Send a reliable message. Fields naming the sender (from) are set by the
 * core. 0, or -1 (offline, invalid, or the send buffer is full). */
int v2c_send(v2c *c, v2_msg *m);
/* Convenience: private text to a session; text to frequencies. */
int v2c_text_to(v2c *c, uint64_t session, const char *text);

/* One simulator frame of the own aircraft: truth->t0 is ignored (the core
 * stamps network time), every other term filled in (see v2_filter_step).
 * Returns 1 if a STATE was queued, 0 if the filter held it, -1 offline or
 * without a network time yet (v2c_time_valid). */
int v2c_set_own(v2c *c, const v2_motion *truth, uint64_t now);
/* The newest own state that the server has acknowledged. 0, or -1: none. */
int v2c_own_arrived(const v2c *c, v2_motion *out);
/* The own aircraft's pressure altitude minus the altitude given to
 * v2c_set_own, in feet. The client's own value, not one computed from the
 * altitude on the way. 0 (or an impossible value, beyond V2_PDELTA_MAX_FT):
 * none, also when a client stops giving one. Call it with every frame: the
 * core sends a change of V2_PDELTA_STEP_FT, at most every V2_PDELTA_MIN_MS,
 * again after a login or resume, and nothing to a server of an earlier build. */
void v2c_set_pressure_delta(v2c *c, double delta_ft, uint64_t now);
/* The terrain below the own aircraft, feet above mean sea level, as the
 * simulator has it, and the altitude of the same frame (the one given to
 * v2c_set_own). known 0: the simulator does not say. Call it with every
 * frame, at any height and on the ground too: the core tells the others only
 * while the aircraft is less than V2_GROUND_LOW_FT above it, a change of
 * V2_GROUND_STEP_FT at most every V2_GROUND_MIN_MS, and otherwise once that
 * there is none. After a login or resume, and with a server of an earlier
 * build, as v2c_set_pressure_delta. */
void v2c_set_ground(v2c *c, int known, double ground_ft, double alt_ft, uint64_t now);
/* The demand in force for the own aircraft (tier A until told). */
const v2_demand *v2c_demand(const v2c *c);

/* The view. */
v2c_aircraft *v2c_find_handle(v2c *c, uint32_t handle);
v2c_aircraft *v2c_find_session(v2c *c, uint64_t session);
/* The callsign of a session, and its kind (V2_ROLE_*, if kind is not NULL):
 * of the client itself, of whoever is in view, and of whoever a message is
 * from or about while V2C_EV_MESSAGE reports it, in view or not: the server
 * names those out of view by itself, right before the message, and the last
 * 128 of these names are kept. NULL if unknown: session 0 (the server),
 * someone no message mentioned, someone who left the view, or a server of
 * an earlier build. A label may change: ask with each message. The string is
 * valid until the core next runs. */
const char *v2c_callsign(v2c *c, uint64_t session, uint8_t *kind);
size_t v2c_count(const v2c *c);
/* Visit everyone in view (no binds or unbinds from fn). */
void v2c_each(v2c *c, void (*fn)(void *ctx, v2c_aircraft *ac), void *ctx);
/* What to show for ac at now (blended). -1 before its first state. */
int v2c_pose(const v2c *c, const v2c_aircraft *ac, uint64_t now, v2_pose *out);

/* ---- voice (docs/protocol-v2-voice.md) ------------------------------------------------ */

typedef struct {
    uint8_t index;             /* 0..V2_MAX_RADIOS-1 */
    uint8_t flags;             /* V2_RADIO_* */
    uint8_t group;             /* cross-coupled with the others of the same number; 0: none */
    uint8_t nsites;            /* none: at the client's own position. A pilot's do not count */
    uint32_t freq_khz;
    uint8_t site[V2_MAX_SITES];
} v2c_radio;

/* What the owner wants, the whole of it each time, at any time after v2c_new.
 * It is kept, and told to every server the session comes to; to one without
 * voice nothing is sent. 0, or -1: not valid (nothing changes), or no
 * on_voice. */
int v2c_voice_radios(v2c *c, const v2c_radio *r, size_t n, uint64_t now);
/* Before the radios that use them. */
int v2c_voice_sites(v2c *c, const v2_site *s, size_t n, uint64_t now);
/* A recording for the server to repeat, framed as in LOOP_PUT
 * (v2_voice_rec_put); copied. Empty: no longer. */
int v2c_voice_loop(v2c *c, unsigned nth, uint32_t freq_khz, const uint8_t *site, size_t nsites, slice rec,
                   uint64_t now);

typedef struct {
    int offered;               /* this network has voice: 1, 0, or -1 before it said */
    int state;                 /* V2_VOICE_*; -1: not online, or not said yet */
    uint32_t seconds;          /* of VOICE_STATE, */
    uint64_t said_at;          /* which came then */
    uint8_t gen;               /* of the radios set last: what is spoken on them carries it */
    int copies;                /* own datagrams get lost: send each frame twice */
    uint32_t loss;             /* per mille of them, over the last seconds of talking */
    uint32_t rtt_us;           /* to the server; 0: not known */
} v2c_voice_info;
void v2c_voice_get(const v2c *c, v2c_voice_info *out);
int v2c_voice_on(const v2c *c); /* online, and both sides have voice */

/* One datagram of the own voice, now or never: 1 sent, 0 dropped. gen: of the
 * radios it was spoken on. */
int v2c_voice_send(v2c *c, uint32_t radios, uint8_t gen, const v2_voice_audio *a, uint64_t now);
/* tp_config.on_voice of an endpoint shared by several clients. */
void v2c_voice_dispatch(void *ud, const tp_voice_rx *v);

/* ---- peer to peer ------------------------------------------------------------------- */

/* The user's choice, changeable at any time: V2_P2P_OFF, V2_P2P_GROUP (with a
 * group code shared by the members) or V2_P2P_NEARBY. Sent at once when
 * online, and again after every login. 0, or -1 (invalid, or no device key). */
int v2c_p2p_set(v2c *c, uint8_t mode, const char *group);
uint8_t v2c_p2p_mode(const v2c *c);
/* Whether this network offers peer to peer at all: 1, 0 (the choice then has
 * no effect), or -1 before the server has said (it does before the login). */
int v2c_p2p_offered(const v2c *c);
/* What the server supports: V2_CAP_* (0 while this connection has not heard). */
uint64_t v2c_server_caps(const v2c *c);
/* What the server calls its network: "" before it has said (as above), or
 * when it has no name. Text from the server: at most V2_NETWORK_MAX bytes of
 * valid UTF-8 without control characters, and that is all that is known of
 * it. */
const char *v2c_network_name(const v2c *c);
/* Block (on = 1) or unblock the account behind a session: the server never
 * pairs the two accounts again. 0 or -1 (offline). */
int v2c_block(v2c *c, uint64_t session, int on);

/* What getting a direct connection takes from the network besides the one
 * socket. v2c_attach provides all of it on a real network (attach.c), once the
 * user takes part; the tests, on a simulated one. Without it peers still
 * connect where the server's view of both addresses is enough. */
typedef struct {
    /* Another UDP socket, on a port of its own: its tp_addr.via, or -1. */
    int (*open)(void *ud, uint8_t family);
    void (*close)(void *ud, int via);
    /* Find the addresses of some STUN servers, others than before, and give
     * them to v2c_p2p_set_stun, at once or later. */
    void (*stun)(void *ud);
    void *ud;
} v2c_sockets;
void v2c_p2p_set_sockets(v2c *c, const v2c_sockets *s);
/* This host's own addresses to offer peers, the best first, each with the
 * port of the socket it belongs to and that socket's via. */
int v2c_p2p_set_local(v2c *c, const tp_addr *addrs, size_t n);
/* The public address a router forwards to our IPv4 socket (NULL: none). */
int v2c_p2p_set_mapped(v2c *c, const tp_addr *ext);
/* STUN servers to ask, IPv4. */
int v2c_p2p_set_stun(v2c *c, const tp_addr *addrs, size_t n);
/* This host is on another network: what is known of the NAT is void. */
void v2c_p2p_network_changed(v2c *c);
/* Whether a received datagram goes on to the own endpoint: only from a
 * server or an address of a ticketed peer (any port: peers behind NAT).
 * Everything else ends here, so the client does not answer strangers.
 * Answers to STUN requests are taken here too. A tp_filter_fn (ud: the
 * v2c); v2c_attach applies it. */
int v2c_filter(void *ud, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len);

typedef struct {
    uint64_t ticket_id, session;
    int path;                 /* V2_PATH_* */
    int initiator;            /* this side starts the Noise handshake */
    tp_addr addr;             /* the peer's address on the direct path */
    uint64_t established_us;  /* time from the rendezvous to the direct path, 0 if none */
    unsigned long long states_tx, states_rx, rejected, attempts;
    v2_demand demand;         /* what this client owes that peer (its distance) */
} v2c_peer_info;
size_t v2c_peers(const v2c *c, v2c_peer_info *out, size_t cap);

typedef struct {
    unsigned long long states_sent, states_resent, states_rx, records_rx, records_dropped;
    unsigned long long binds, unbinds, messages_rx, messages_tx, demands_rx;
    unsigned long long logins, resumes, reconnects;
    unsigned long long busy_retries;      /* logins refused UNAVAILABLE and tried again later */
    /* peer to peer */
    unsigned long long p2p_tickets, p2p_revoked, p2p_direct, p2p_relayed, p2p_states_tx, p2p_states_rx;
    unsigned long long p2p_rejected;      /* datagrams from peers refused (another aircraft, a type the
                                           * ticket does not allow, implausible) */
    unsigned long long p2p_fresher;       /* P2P states newer than what the server path had shown */
} v2c_stats;
void v2c_get_stats(const v2c *c, v2c_stats *out);
/* The server connection's transport statistics (round-trip time, packets
 * sent and lost, the server it reached): 0, or -1 while no connection is
 * established. */
int v2c_conn_stats(const v2c *c, tp_conn_stats *out);

#endif
