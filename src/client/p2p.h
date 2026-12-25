/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer to peer inside the client core (docs/p2p.md), shared by
 *   peer.c    the user's choice, tickets, which connection is used, states;
 *   direct.c  getting a direct connection: addresses, attempts, NATs.
 * Single thread. */
#ifndef OPENFSD_CLIENT_P2P_H
#define OPENFSD_CLIENT_P2P_H

#include "client/internal.h"
#include "client/nat.h"
#include "v2/p2p.h"

#define P2P_MAX_PEERS 16u
#define P2P_MAX_TRIES 20u /* connections to one peer at a time, both directions */
#define P2P_MAX_CANDS 12u /* addresses of one peer */
#define P2P_MAX_HEARD 4u  /* and of those, ones it turned out to send from */
#define P2P_MAX_LOCAL 12u /* our own addresses */
#define P2P_REPORT 3u     /* what the server keeps of one report */
#define P2P_MAX_SOCKS 256u

typedef struct {
    tp_conn *conn;
    tp_addr addr;
    uint8_t outgoing;    /* we opened it */
    uint8_t established;
    uint8_t kicks;
    uint64_t kick_at;
} p2p_try;

typedef struct {
    tp_addr a;
    uint32_t seen;       /* v2c_peer.nrdv when the server last named it */
    uint8_t heard;       /* not from the server: the peer sent to us from it */
} p2p_cand;

/* How an attempt looks for a way when the addresses alone gave none. */
enum { HUNT_NONE, HUNT_SOCKETS, HUNT_PORTS, HUNT_BOTH };

typedef struct v2c_peer v2c_peer;
struct v2c_peer {
    v2c *c;
    uint64_t ticket_id;
    uint64_t session;            /* the other party */
    uint8_t key[32];             /* its transport static key (from the ticket) */
    int initiator;               /* we are session_a */
    uint32_t not_after;
    p2p_try tries[P2P_MAX_TRIES];
    uint8_t ntries;
    tp_conn *conn;               /* the established connection in use */
    int path;                    /* V2_PATH_*: how we receive the peer */
    int reported;                /* the path the server was last told (-1: none) */
    uint64_t rdv_us, direct_us, sample_at;
    /* direct.c: its addresses */
    p2p_cand cand[P2P_MAX_CANDS];
    uint8_t ncand;
    uint32_t nrdv;               /* RENDEZVOUS messages for this ticket */
    tp_addr pub;                 /* its public IPv4 address as the server sees it, family 0: none */
    uint16_t ports[P2P_REPORT + 1u]; /* more ports it has had there, the newest first, then pub's */
    uint8_t nports;              /* over 1: a hard NAT */
    uint8_t claimed;             /* pub may be only what the peer says, not what the server sees */
    /* direct.c: the attempt */
    unsigned attempt;            /* attempts since something changed: the wait after each grows */
    uint8_t active;
    uint8_t punch_i;
    int hunt;                    /* HUNT_* under way */
    uint64_t start_us, deadline, retry_at; /* retry_at UINT64_MAX: never again */
    uint64_t punch_at, hunt_at, settle_at;
    unsigned hunt_n;             /* datagrams the hunt has sent */
    uint32_t hunt_a, hunt_b;     /* the order it takes the ports in */
    uint8_t moved;               /* our network changed: what we have over IPv4 is gone */
    uint64_t doubt_us;           /* direct, but the peer called: until then silence counts early; 0: no */
    uint64_t call_at;            /* then tell the peer, through the server, that we are trying; 0: no */
    /* sending to the peer */
    v2_filter f;
    v2_demand demand;
    v2_motion newest;
    int have_newest, newest_lost;
    /* receiving from the peer */
    v2_validator val;
    v2_motion rx;
    int have_rx;
    unsigned long long states_tx, states_rx, rejected, attempts;
};

/* A socket of its own for one NAT mapping. */
typedef struct {
    int via;
    uint64_t drop_at;            /* unused since then plus a moment; 0: in use */
} p2p_sock;

struct v2c_p2p {
    uint8_t mode;
    char group[V2_P2P_GROUP_MAX + 1];
    v2c_peer *peers[P2P_MAX_PEERS];
    uint8_t npeers;
    /* direct.c */
    tp_addr local[P2P_MAX_LOCAL]; /* .via: the socket it belongs to */
    uint8_t nlocal;
    tp_addr mapped;              /* the port a router forwards to us, family 0: none */
    v2c_sockets so;
    tp_addr stun[NAT_TARGETS];
    uint8_t nstun;
    nat_check nat;               /* of the socket peers connect to */
    uint8_t nat_open;            /* its verdict is still to be read */
    int nat_kind;                /* NAT_*: the last verdict, and what it saw */
    tp_addr nat_seen;
    unsigned nat_tries;          /* checks without a verdict: other servers may do better */
    uint64_t nat_ok_at;          /* when the last verdict came */
    uint64_t nat_at;             /* ask for STUN servers then, 0: no */
    nat_check fresh;             /* of a socket just opened, for the port a hard NAT gives now */
    int fresh_via;
    uint16_t ports[NAT_TARGETS]; /* a hard NAT: the ports it gave us, the newest first */
    uint8_t nports;
    uint8_t tell_ports;          /* a peer has a hard NAT too: report ports rather than addresses */
    p2p_sock socks[P2P_MAX_SOCKS];
    unsigned nsocks;
    uint64_t hunter;             /* the ticket they are open for, 0: none */
    double hunt_tok;             /* datagrams all hunts together may send now */
    uint64_t hunt_tok_at;
    unsigned block_used;         /* mappings hunts took of the block of ports our NAT gives us, */
    uint64_t block_at;           /* and when the last one */
    double claim_tok;            /* datagrams hunts may send now to addresses that peers only claim */
    uint64_t claim_tok_at;
    /* reports to the server */
    int want_report, force_report;
    unsigned report_round;
    double report_tok;           /* the server refuses more than 3 at once and 1 in 5 s */
    uint64_t report_tok_at;
    uint64_t report_session;     /* the session that limit belongs to */
    tp_addr sent[P2P_REPORT];
    uint8_t nsent;
};

/* ---- peer.c, for direct.c ---- */
void p2p_set_path(v2c *c, v2c_peer *p, int path, uint64_t now);
/* Close one attempt quietly (no event comes back for it). */
void p2p_close_try(v2c_peer *p, unsigned i, const char *why);

/* ---- direct.c, for peer.c ---- */
/* The session is online (again) and the user takes part: find out about our
 * NAT, report our addresses. */
void direct_online(v2c *c, uint64_t now);
/* A new peer: the server should have the best of our addresses. */
void direct_new_peer(v2c *c, uint64_t now);
/* The server refused a report: one too many. */
void direct_refused(v2c *c, uint64_t now);
/* The server named addresses of p. */
void direct_rendezvous(v2c *c, v2c_peer *p, const v2_rendezvous *r, uint64_t now);
/* p's connections are all gone: find another at once. */
void direct_lost(v2c *c, v2c_peer *p, uint64_t now);
/* tries[ti] of p is established. */
void direct_found(v2c *c, v2c_peer *p, unsigned ti, uint64_t now);
/* No attempt for p any more: it is relayed for good, or going away. */
void direct_end(v2c *c, v2c_peer *p);
uint64_t direct_poll(v2c *c, uint64_t now);
/* Before the endpoint goes. */
void direct_free(v2c *c);

#endif
