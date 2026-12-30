/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Control-plane and edge-to-edge wire format (network v2, phase 6).
 *
 * PURE: no I/O, no clocks, no globals. Every message between the roles of
 * a multi-server network travels over the v2 transport (Noise IK with
 * pinned keys) as reliable messages or datagrams; this module encodes and
 * decodes them. docs/deployment.md describes the protocol.
 *
 * Connections. A role opens a connection with a hello in Noise message 1:
 *
 *     "OFCT" u8 version(1) u8 role u8 link u16 id u64 incarnation u32 caps
 *
 * role: CTL_ROLE_* of the connecting node; link: CTL_LINK_* (what the
 * connection is for); id: its edge (or relay) number; incarnation: random
 * per process start, so a peer can tell a restart from a reconnect; caps:
 * CTL_CAP_*, what it takes on this connection. The other end answers with its
 * own caps in Noise message 2: u32 caps. Neither end needs them: an older one
 * leaves them out and does not look at them, and both then count as 0.
 *
 * Reliable messages are `u8 type || fields`; integers are big-endian,
 * strings are u16 length + bytes, byte strings likewise. A reader that
 * runs out of bytes or meets a length beyond its limit fails the whole
 * message (sticky error). Unknown trailing bytes are ignored, so a newer
 * peer may append fields.
 */
#ifndef OPENFSD_CTL_WIRE_H
#define OPENFSD_CTL_WIRE_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"

#define CTL_VERSION 1u
#define CTL_HELLO_LEN 21u
#define CTL_HELLO_MIN 17u  /* without caps */
#define CTL_CAPS_LEN 4u    /* the answer */
#define CTL_MSG_MAX 16000u /* one reliable message (below TP_MAX_MESSAGE) */

enum { CTL_ROLE_EDGE = 1, CTL_ROLE_RELAY = 2, CTL_ROLE_CORE = 3, CTL_ROLE_CANARY = 4 };
enum {
    CTL_LINK_CORE = 1,  /* edge or relay -> core: registration and the control plane */
    CTL_LINK_PEER = 2,  /* edge -> edge: the data plane (the opener sends on it) */
    CTL_LINK_RELAY = 3  /* edge -> relay: the data plane through a relay */
};

/* VOICE frames (transport.h): sent only when both ends say this, since an
 * older one closes the connection that brings one. */
#define CTL_CAP_VOICE 0x01u
/* An edge that takes CT_ACCOUNT. To one that does not, the core sends a CT_KILL
 * for each session of the account. */
#define CTL_CAP_ACCOUNT 0x02u

typedef struct {
    uint8_t role, link;
    uint16_t id;
    uint64_t inc;
    uint32_t caps;
} ctl_hello;

size_t ctl_hello_encode(const ctl_hello *h, uint8_t *out, size_t cap);
/* 0, or -1 if it is not a control-plane hello. */
int ctl_hello_decode(const uint8_t *p, size_t n, ctl_hello *h);
void ctl_caps_encode(uint32_t caps, uint8_t out[CTL_CAPS_LEN]);
uint32_t ctl_caps_decode(const uint8_t *p, size_t n); /* 0: none said */

/* ---- message types ------------------------------------------------------------ */

enum {
    /* edge (or relay) -> core */
    CT_REGISTER = 1,   /* u16 id, u64 inc, u8 flags (CTL_EF_*), str region, str host, u16 port, u32 max_sessions */
    CT_SESSION = 2,    /* u8 op (CTL_SES_*), u64 id, i32 cid, u8 role, u8 rating, str label, u8 facility, u32 age_ms (online there for);
                        * then, for UP and from newer edges only, str ip: where the account is known from (net/pwguard.h) */
    CT_POS = 3,        /* u16 n, n x (u64 id, u32 lat, u32 lon, i32 alt_ft, u16 gs_kt, u16 hdg_deg) */
    CT_AUTH = 4,       /* u32 req, i32 cid, bytes secret, str ip */
    CT_CLAIM = 5,      /* u32 req, sector want, i64 now_ms, i64 takeover */
    CT_RELEASE = 6,    /* u32 req, str name, i64 session (answered by CLAIM_R) */
    CT_HELD = 7,       /* u32 req, i64 session, i64 now_ms */
    CT_FP_PUT = 8,     /* u32 req, flight plan (as in CT_FP_R): store_fp_put, ordered by changed_ms */
    CT_FP_TOUCH = 9,   /* u32 req, i32 cid, str label, i64 session: store_fp_touch */
    CT_FP_GET = 10,    /* u32 req, i32 cid, str label: the stored plan of (cid, label) */
    CT_SUBS = 11,      /* u8 reset, u16 n, n x (u16 cell, u8 on) */
    CT_LOAD = 12,      /* u32 sessions, u32 max_sessions, u32 rx_pps, u8 flags, u32 peers_up; also the lease heartbeat */
    CT_SEARCH = 13,    /* u32 req, str label, u8 max */
    CT_KILL_REQ = 14,  /* u64 target, str reason: a supervisor elsewhere kicks a session (web, API) */
    CT_DEVKEY = 16,    /* u32 req, u32 cid, fix32 key, str name: DEVICE_KEY_REGISTER (proof checked at the edge); appended:
                          u32 epoch of the session's login: refused if the account was changed since (an older edge
                          does not send it) */
    CT_CANARY = 15,    /* str path ("a>b"), u8 ok, u32 latency_ms (canary results, for the core's metrics) */
    /* peer to peer across edges (docs/p2p.md): the core issues, each edge rendezvous */
    CT_P2P_WANT = 17,  /* u64 session (here), u64 other (elsewhere), u64 ticket (0: new; else renew),
                          i32 cid, fix32 transport key, u8 mode, str group, u8 tickets held */
    CT_P2P_END = 18,   /* u64 ticket, u64 other, u8 reason (V2_REVOKE_* for the other) */
    CT_P2P_BLOCKS = 19,/* u32 req, i32 cid: the accounts cid blocked */
    CT_P2P_BLOCK = 20, /* u32 req, i32 cid, i32 blocked, u8 on */
    CT_KILLED = 21,    /* u16 n, n x u64 session: killed there, so that no edge may take its resume tokens
                          (an older core ignores it) */
    /* core -> edge */
    CT_WELCOME = 32,   /* u64 term, u32 lease_ms, u16 id, u8 nkeys, nkeys x fix32 token key, u8 writable */
    CT_DIR = 33,       /* u32 serial, u8 n, n x dir entry */
    CT_EDGELIST = 34,  /* bytes: an encoded v2 EDGE_LIST message for clients */
    CT_SUBS_PUSH = 35, /* u8 reset, u16 n, n x (u16 cell, u16 edge, u8 on) */
    CT_MOVED = 36,     /* u16 n, n x (u64 session, u16 edge (0: gone)): a copy on another edge is closed */
    CT_AUTH_R = 37,    /* u32 req, u8 result (V2SRV_LOGIN_*), i32 max_rating; appended: str language (the
                          account's tag, or empty: also when it is refused after the right password; an older edge ignores it, an older core does not send it),
                          then u8 1 if the result is BUSY because too many wrong passwords came in for the account: this one
                          was not checked (V2SRV_LOGIN_GUESSED; to an older edge it is BUSY),
                          then u32 the account's epoch (v2srv_account; an older core does not send it) */
    CT_CLAIM_R = 38,   /* u32 req, i32 rc, sector row */
    CT_HELD_R = 39,    /* u32 req, u8 n, n x sector row */
    CT_FP_R = 40,      /* u32 req, i32 rc, flight plan (i64 id, u32 cid, i64 session, str callsign,
                          u32 revision, str plan, i64 filed_at, i64 updated_at, i64 active_at,
                          i64 changed_ms) */
    CT_SEARCH_R = 41,  /* u32 req, u8 n, n x (u64 id, u8 kind, str label, u16 edge, u8 has_pos, u32 lat, u32 lon) */
    CT_KILL = 42,      /* u64 session, str reason: close it (ban, supervisor) */
    CT_NOT_LEADER = 43,/* str link of the leader, or empty: try another core */
    CT_CORES = 44,     /* u8 n, n x str join link: every core node, for failover */
    CT_DEVKEY_R = 46,  /* u32 req, u32 V2_EC_* */
    CT_KEYS = 45,      /* u8 nkeys, nkeys x fix32: the token keys changed, the first one signs (v2.0.0-rc.1 and
                          older: an edge takes it, a core never sends it) */
    CT_P2P_TICKET = 47,/* u64 ticket, u64 mine, u64 other, bytes signed PEER_TICKET */
    CT_P2P_REVOKE = 48,/* u64 ticket, u8 reason: the other party's edge ended it */
    CT_P2P_BLOCKS_R = 49, /* u32 req, i32 rc, u16 n, n x i32 cid (BLOCK: rc only) */
    CT_MOVED_ALL = 50, /* as CT_MOVED, every moved session at registration: routes only (a copy on the
                          edge stays until the core has compared it with the one it knows) */
    CT_NETWORK = 51,   /* str: the network's name for the edge's clients, after CT_WELCOME and when it
                          changes (an older edge ignores it and says none) */
    CT_VOID = 52,      /* as CT_KILLED: sessions killed on any edge; the ones still remembered at registration
                          (an older edge ignores it) */
    CT_ACCOUNT = 53,   /* u16 n, n x (u32 cid, u32 epoch, u8 why (V2SRV_ACCOUNT_*), i64 until (Unix s)): accounts that
                          were changed: what is online or has a token of an epoch before is out. The ones still
                          remembered come at registration, before CT_WELCOME. Only to an edge with CTL_CAP_ACCOUNT */
    /* edge <-> edge, inside CT_E2E */
    CT_E2E = 64,       /* u32 inc32, u32 seq, u32 ack, inner message */
    CT_RELAY = 65,     /* u16 edge (to the relay: destination; from it: source), payload */
    PB_BIND = 80,      /* u32 handle, u64 session, u8 kind, u8 flags, str label, u32 cid, u8 rating, u32 sim,
                          str aircraft, str real_name, u8 facility, u32 range_nm, u8 nfreq, nfreq x u32 */
    PB_UNBIND = 81,    /* u32 handle, u8 reason */
    PB_WANT = 82,      /* u32 handle (the sender's), u8 tier, u8 atc, u32 ceiling_mhz, u32 pos_cm, u32 refresh_ms */
    PB_ROUTE = 83,     /* u64 to (0: audience), u8 who, bytes v2 message */
    PB_ACK = 84,       /* nothing: carries the cumulative ack */
    PB_NAME = 85,      /* u64 session, u8 kind, str label: who a session is that the next PB_ROUTE is from or
                        * about and the receiver has no PB_BIND for (an older edge ignores it) */
    PB_SLOW = 86,      /* u32 handle, i32 pressure altitude minus altitude, u8 terrain known, i32 terrain: one of
                        * them changed (an older edge ignores the message, or stops before the terrain) */
    /* voice (vwire.h, voice.c); an older edge ignores all three */
    PB_VOICE_SUBS = 87,/* u16 n, n x (u24 channel_khz, u8 lat cell, u8 lon cell, u8 height): where the sender has
                        * receivers. Cells as below; height: no receiver is above it, in 500 ft, 0: none left,
                        * 255: any height. Cell 255, 255: anywhere. Channel 0: every channel. Said again within
                        * a minute; what is not said for three is forgotten */
    PB_VOICE_COUPLE = 88, /* u64 session, radios: a session of the sender that couples them; no radio: it does no
                        * longer */
    PB_VOICE_TX = 89,  /* u16 tx, info: what does not fit in a CTD_VOICE */
    PB_VOICE_MUTE = 90 /* u16 n, n x (u32 cid, u32 version, u16 by, u32 left_s, u32 keep_s): accounts that a
                        * supervisor muted, for left_s seconds from now, 0: lifted. The newest decision about an
                        * account holds: the higher version (serial numbers, RFC 1982), and of equal ones the
                        * higher by, the edge that decided. Kept for keep_s seconds, as long as an older one could
                        * still be running anywhere. Told by the edge that decided, and by every edge, all it
                        * knows, to one that begins anew */
};

/* Datagram types on control-plane connections. */
enum {
    CTD_STATE = 0x10,  /* u32 inc32, u32 pkt, v2 STATE body (handles are the sender's per-peer handles) */
    CTD_ACK = 0x11,    /* u32 inc32 (acker), u32 for_inc32, u8 any, u32 highest, u64 mask, u32 e2e_ack; from an edge
                        * that got CTD_VOICE also: u32 received, u32 lost of them */
    CTD_PING = 0x12,   /* u32 inc32, u32 id, u64 t_us */
    CTD_PONG = 0x13,   /* u32 inc32, u32 id, u64 t_us (echoed), u64 t_remote_us */
    CTD_RELAY = 0x14,  /* u16 edge, u8 inner type, inner body */
    CTD_VOICE = 0x15   /* u32 inc32, u16 number, records (vwire.h). In a VOICE frame of the transport, not in a
                        * DATAGRAM, and so is the CTD_RELAY around one */
};

enum { CTL_SES_UP = 1, CTL_SES_DOWN = 2, CTL_SES_UPDATE = 3, CTL_SES_HELD = 4 };
#define CTL_EF_DRAINING 0x01u
/* Directory entry flags. */
#define CTL_DF_ALIVE 0x01u
#define CTL_DF_DRAINING 0x02u

/* ---- writing ------------------------------------------------------------------- */

void cw_u8(buf *b, unsigned v);
void cw_u16(buf *b, unsigned v);
void cw_u32(buf *b, uint32_t v);
void cw_u64(buf *b, uint64_t v);
void cw_i64(buf *b, long long v);
void cw_str(buf *b, const char *s);              /* u16 length + bytes */
void cw_bytes(buf *b, const void *p, size_t n);  /* u16 length + bytes */
void cw_fix(buf *b, const void *p, size_t n);    /* raw */

/* ---- reading ------------------------------------------------------------------- */

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    int err;
} cr;

void cr_init(cr *r, const uint8_t *p, size_t n);
unsigned cr_u8(cr *r);
unsigned cr_u16(cr *r);
uint32_t cr_u32(cr *r);
uint64_t cr_u64(cr *r);
long long cr_i64(cr *r);
/* Copy a string into out (cap includes the NUL); longer than cap - 1 is
 * an error. */
void cr_str(cr *r, char *out, size_t cap);
/* Borrow a byte string (at most max bytes). */
const uint8_t *cr_bytes(cr *r, size_t max, size_t *n);
void cr_fix(cr *r, void *out, size_t n);
/* The rest of the message. */
const uint8_t *cr_rest(cr *r, size_t *n);

/* ---- cells ---------------------------------------------------------------------- */

/* Subscription cells: 256 x 256 tiles of the binary-angle grid (lat and
 * lon >> 24): 1.4 degrees of longitude, 0.7 of latitude. */
#define CTL_CELLS 65536u
static inline unsigned ctl_cell(uint32_t lat, uint32_t lon) { return (lat >> 24) << 8 | (lon >> 24); }

#endif
