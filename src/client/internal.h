/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Client core internals shared by client.c, peer.c and voice.c. Single thread. */
#ifndef OPENFSD_CLIENT_INTERNAL_H
#define OPENFSD_CLIENT_INTERNAL_H

#include "client/client.h"
#include "core/buf.h"
#include "transport/driver.h"

#define SENT_RING 16u /* own states remembered for acks */

/* Cookies of queued datagrams: what kind of datagram it was in the top byte,
 * so that the fate of one kind is never taken for that of another. Every
 * kind has a number here; 0 is for those whose fate nobody asks about. */
#define V2C_COOKIE_KIND(cookie) ((unsigned)((cookie) >> 56))
#define V2C_COOKIE_NONE 0u
#define V2C_COOKIE_STATE 1u /* low 16 bits: the sequence number of the state */
#define V2C_COOKIE(kind, value) ((uint64_t)(kind) << 56 | (uint64_t)(value))

#define V2C_NAMES 128u /* sessions out of view whose names are kept (at least V2_SESSION_NAMES) */

/* Told by SESSION_NAME. */
typedef struct {
    uint64_t session; /* 0: unused */
    uint32_t at;      /* order of arrival: the oldest makes room */
    uint8_t kind;
    char label[V2_LABEL_MAX + 1];
} v2c_name;

enum { C_IDLE, C_CONNECTING, C_LOGIN, C_ONLINE, C_WAIT, C_STOPPED };

typedef struct {
    int used;
    v2_motion m;
} sent_rec;

struct v2c {
    v2c_config cfg;
    char secret[2048];
    size_t secret_len;
    char label[V2_LABEL_MAX + 1];
    char real_name[65];
    char client_name[33];
    tp_endpoint *ep;
    int own_ep;
    tp_driver *drv;
    tp_conn *conn;
    int state;
    int p2p_offered; /* the server's SERVER_INFO: 1, 0, or -1 before it came */
    char network[V2_NETWORK_MAX + 1]; /* its name for the network, "" none (yet) */
    char language[V2_LANGUAGE_MAX + 1u]; /* the user's, "" not known; chosen: by them, in this program */
    uint8_t language_chosen;
    uint8_t account_known;            /* a server said which one the account has: account_language, "" none */
    char account_language[V2_LANGUAGE_MAX + 1u];
    uint8_t login_due;                /* connected; the login waits for SERVER_INFO */
    uint64_t session;
    uint8_t token[TP_MAX_RESUME];
    size_t token_len;
    int token_refused;       /* the last resume attempt was refused: log in normally */
    uint32_t token_life_s;   /* RESUME_TOKEN.lifetime_s: valid this long after a drop */
    uint64_t token_at;       /* when it arrived (endpoint clock) */
    tp_peer token_peer;      /* the server that issued it */
    uint64_t lost_at;        /* the connection dropped (0: online, or never was) */
    unsigned busy;           /* logins refused UNAVAILABLE in a row (the server busy): retried later */
    uint8_t dev_secret[64];  /* device key: seed || public */
    char dev_name[33];
    int have_dev, dev_login, dev_register, dev_refused;
    int dev_sent;            /* DEVICE_KEY_REGISTER sent in this session */
    uint8_t login_auth;      /* the V2_AUTH_* of the LOGIN in flight */
    uint64_t retry_at, retry_us;
    uint64_t next_poll;      /* what the last v2c_poll asked for */
    /* network time (client.c) */
    v2c_clock clk;
    int time_known;          /* clk is an estimate, of this connection or an earlier one */
    int time_set;            /* and settled on this connection */
    int time_kept;           /* clk is still an earlier connection's */
    unsigned time_samples;   /* on this connection */
    uint64_t time_err_us, time_at; /* clk was at most this wrong then */
    buf mb;
    /* own aircraft */
    v2_filter f;
    v2_demand demand;
    uint16_t demand_seq;     /* of the newest DEMAND on this connection */
    int have_demand, have_demand_seq;
    v2_motion newest;        /* the newest state sent */
    int have_newest, newest_lost;
    uint16_t seq;
    uint64_t server_caps;    /* SERVER_INFO.caps of this connection */
    int32_t pd_want, pd_sent; /* own pressure altitude difference (v2c_set_pressure_delta) */
    int pd_known;            /* the server holds pd_sent */
    uint64_t pd_at;          /* when it was sent, 0: not on this connection */
    /* the terrain below the own aircraft (v2c_set_ground), the same way */
    int32_t gr_want, gr_sent;
    int gr_want_known, gr_sent_known, gr_known;
    uint64_t gr_at;
    v2_discrete acked_disc;
    int have_acked_disc;
    sent_rec sent[SENT_RING];
    /* view */
    v2c_aircraft **ac;       /* dense */
    size_t nac, capac;
    uint32_t *hk;            /* handle -> index+1 (open addressing) */
    size_t hcap;
    v2c_name *names;         /* V2C_NAMES of them, NULL until the first */
    uint32_t name_at;
    /* EDGE_LIST: the servers to fail over to */
    uint32_t edge_serial;
    int have_edges;
    int migrate;             /* the current edge is draining: move at the next poll */
    /* names of servers (v2c_home) */
    uint64_t home_at;        /* look them up then, 0: a server answers */
    uint64_t home_wait;      /* and then again after this long */
    tp_peer cur;             /* the server of the established connection */
    v2c_stats st;
    /* the server said that it restarts or moves (SERVER_AWAY; "away" in client.c) */
    uint8_t away;            /* and the connection to it is still there: it is told nothing more */
    uint64_t quiet_until;    /* the owner is told nothing before that, 0: as always */
    uint64_t kick_at;        /* try again then */
    uint64_t migrate_by;     /* own messages have until then to arrive before we move */
    buf later;               /* own messages for the next server: length (2 bytes), message */
    size_t later_off;
    uint64_t later_at;       /* the time that the ones sent stand for */
    uint64_t later_from;     /* not before: the server finds out first who is around us, and hears a radio call */
    size_t nstale;           /* aircraft that the server has not bound again since a resume */
    uint64_t stale_at, stale_end; /* those are gone then */
    uint64_t shown_caps;     /* server_caps, for the owner: also while there is no server */
    tp_conn_stats last;      /* of the last connection */
    int have_last;
    /* peer to peer (peer.c) */
    uint8_t own_pub[32];     /* this client's transport static key (own endpoint) */
    int have_own_pub;
    struct v2c_p2p *p2p;     /* NULL until v2c_new sets it up */
    struct v2c_voice *voice; /* voice.c; NULL without on_voice */
    int voice_offered;       /* as p2p_offered */
    struct v2c_net *net;     /* attach.c: NULL without real sockets */
};

/* attach.c */
void v2c_net_free(v2c *c);
/* The socket that reaches servers of this address family: a tp_addr's via, or
 * -1: this host has none. Opens it if there is none yet. */
int v2c_net_via(v2c *c, uint8_t family);
/* The family of the main socket, 0 without real sockets. A 6 reaches IPv4 too. */
uint8_t v2c_net_family(const v2c *c);

/* client.c */
/* Logged in, and there is a connection (v2c_online: for all that the owner is told). */
int v2c_up(const v2c *c);
int v2c_send_msg(v2c *c, const v2_msg *m);
/* Register the device key in this session (after a password or token
 * login; once per session). 0 sent, -1 not now. */
int v2c_register_device(v2c *c);
void v2c_emit(v2c *c, v2c_event *ev);
/* Apply a newer state of aircraft a (blend from what is shown), emit STATE.
 * 0 applied, 1 not newer than what a shows. */
int v2c_apply_state(v2c *c, v2c_aircraft *a, const v2_motion *m, uint32_t nowms);

/* peer.c: peer to peer (docs/p2p.md) */
int v2c_p2p_new(v2c *c);
void v2c_p2p_free(v2c *c);
/* Logged in (or resumed): register the device key, send the choice and
 * local candidates. Called after the ONLINE event. */
void v2c_p2p_online(v2c *c, uint64_t now);
/* The server connection is gone: every peer link ends. */
void v2c_p2p_offline(v2c *c);
/* A P2P message from the server: 1 if consumed. */
int v2c_p2p_on_message(v2c *c, const v2_msg *m, uint64_t now);
/* An event on a peer connection (user is a peer link). */
void v2c_p2p_event(v2c *c, const tp_event *ev, uint64_t now);
/* tp_config.on_accept of the own endpoint: only a ticketed peer gets in. */
int v2c_p2p_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                   void **user);
/* One simulator frame: the per-peer filters, after the uplink's (uplinked:
 * it sent this frame as c->seq, which peers then share). */
void v2c_p2p_frame(v2c *c, const v2_motion *truth, int uplinked, uint64_t now);
/* Tests: send a raw datagram to a peer on the direct path (a misbehaving
 * peer). 0 or -1. */
int v2c_p2p_send_raw(v2c *c, uint64_t session, uint8_t type, const void *body, size_t n);
/* Timers (attempt deadlines, retries, samples); returns the next time. */
uint64_t v2c_p2p_poll(v2c *c, uint64_t now);

/* voice.c */
int v2c_voice_new(v2c *c);
void v2c_voice_free(v2c *c);
void v2c_voice_reset(v2c *c);                 /* another connection: its server knows nothing yet */
void v2c_voice_forget(v2c *c);                /* nor does the owner any more (v2c_voice_get) */
void v2c_voice_tell(v2c *c, uint64_t now);    /* logged in, or SERVER_INFO came */
void v2c_voice_said(v2c *c, const v2_voice_state *s, uint64_t now);
void v2c_voice_own(void *ud, const tp_voice_rx *v); /* tp_config.on_voice of the own endpoint */
uint64_t v2c_voice_poll(v2c *c, uint64_t now);

#endif
