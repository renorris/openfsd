/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Transport internals shared by ranges.c, cc.c, conn.c and endpoint.c. */
#ifndef OPENFSD_TRANSPORT_INTERNAL_H
#define OPENFSD_TRANSPORT_INTERNAL_H

#include "transport/transport.h"

#define TP_US 1000000u
#define TP_MSS 1200u

/* ---- range sets: sorted, disjoint [s, e) of uint64, at most max ---------- */

typedef struct {
    uint64_t s, e;
} tp_rng;

/* Ranges kept in the struct; more go to the heap while needed (an idle
 * connection's sets hold one range or none). */
#define TP_RSET_INLINE 2u

typedef struct {
    tp_rng *r;      /* in, or the heap */
    uint32_t n, cap, max;
    tp_rng in[TP_RSET_INLINE];
} rset;

/* Empty, at most max ranges (frees what the set held: also a reset). The
 * struct must not move while the set uses its own storage. */
void rset_init(rset *rs, uint32_t max);
void rset_free(rset *rs);
/* Add [s, e). -1 if it would need more than max ranges (set unchanged). */
int rset_add(rset *rs, uint64_t s, uint64_t e);
/* Add [s, e); beyond max merge across the smallest gaps (a superset). */
void rset_add_merge(rset *rs, uint64_t s, uint64_t e);
/* Remove [s, e). If that would split a range and the set is at max, the
 * range is kept whole (a superset remains). */
void rset_remove(rset *rs, uint64_t s, uint64_t e);
int rset_contains(const rset *rs, uint64_t x);
/* Ranges after adding [s, e) (without changing the set). */
uint32_t rset_count_after_add(const rset *rs, uint64_t s, uint64_t e);
void rset_drop_first(rset *rs);

/* ---- congestion control (BBR-like), pacing and the hard budget --------------- */

typedef struct {
    uint64_t delivered, delivered_time, first_sent_time, lost;
    uint64_t btl_bw;            /* bytes per second, windowed max */
    uint64_t bw_slot[10];       /* max rate per round, last 10 rounds */
    uint64_t round_count, next_round_delivered;
    uint64_t min_rtt, min_rtt_stamp;
    int mode, cycle_idx, filled_pipe, full_bw_cnt;
    uint64_t full_bw, cycle_stamp, probe_rtt_done, mode_stamp;
    uint64_t cwnd, pacing_rate;
    int64_t pace_tokens, budget_tokens;
    uint64_t pace_stamp, budget_stamp, budget_rate;
    uint64_t app_limited_until; /* delivered mark; samples before it are app-limited */
    uint64_t srtt_hint;
} tp_cc;

/* What a sent packet remembers for rate sampling. */
typedef struct {
    uint64_t delivered, delivered_time, first_sent_time, time_sent;
    uint32_t size;
    int app_limited;
} tp_cc_pkt;

void cc_init(tp_cc *cc, uint64_t now, uint64_t budget);
/* data: the packet counts against window and pacing (ack-eliciting). */
void cc_on_sent(tp_cc *cc, uint64_t now, uint32_t bytes, int data, uint64_t inflight_before, tp_cc_pkt *rec);
/* Mark the connection app-limited now (it had nothing to send). */
void cc_app_limited(tp_cc *cc, uint64_t inflight);
/* Once per ACK frame, after every newly acknowledged packet was passed to
 * cc_on_packet_acked; newest = the most recently sent of them. */
void cc_on_packet_acked(tp_cc *cc, uint64_t now, const tp_cc_pkt *p);
void cc_on_ack(tp_cc *cc, uint64_t now, const tp_cc_pkt *newest, uint64_t rtt_sample, uint64_t inflight);
void cc_on_lost(tp_cc *cc, uint32_t bytes);
int cc_can_send(tp_cc *cc, uint64_t now, uint64_t inflight);
/* Earliest time cc_can_send could become true without an ACK (UINT64_MAX:
 * the window is full). */
uint64_t cc_ready_at(tp_cc *cc, uint64_t now, uint64_t inflight);

/* ---- connection ------------------------------------------------------------- */

enum {
    CS_CLIENT_INITIAL = 1, /* client: sending INITIAL, waiting for RETRY / HANDSHAKE */
    CS_SERVER_HANDSHAKE,   /* server: sent HANDSHAKE, waiting for the first short packet */
    CS_SERVER_PENDING,     /* server: INITIAL checked, key work out on another thread (tp_hs_job) */
    CS_ESTABLISHED,
    CS_CLOSING,            /* we closed: CLOSE sent, absorbing late packets */
    CS_DRAINING,           /* peer closed: silent until freed */
    CS_DEAD                /* waiting to be freed */
};

#define TP_RX_RANGES 32u
#define TP_ACK_RANGES_SENT 16u
#define TP_STREAM_RANGES 32u
#define TP_RECV_RANGES 64u
#define TP_DGQ_MAX 64u   /* live queued datagrams */
#define TP_DGQ_SLOTS 128u /* plus dropped ones awaiting their LOST event */
#define TP_DGQ_FIRST 8u   /* slots allocated when the queue becomes non-empty */
#define TP_SENT_MIN 8u
#define TP_SENT_MAX 1024u
#define TP_DGREC_MAX 4096u
#define TP_TIME_SAMPLES 32u /* min-RTT filter window (client side only) */
#define TP_PATH_PROBE_US 200000u /* probe interval once the peer has been silent > keepalive */
/* The endpoint's clock went on by more than this at once: nobody was here (a
 * slow disk, a stopped process, a computer that slept). With a connection up
 * it is called at least every 1.25 s, and by the driver every second. What
 * the peer sent meanwhile has not been read yet or never came, so its silence
 * means nothing. From then on it has TP_BACK_US to be heard: a client probes
 * five times in that, and a client that is alive sends to its server. */
#define TP_AWAY_US 1500000u
#define TP_BACK_US 1000000u
/* With less than this left of what an unvalidated address may be sent, it is
 * sent nothing. So every packet has room for 35 bytes of frames, and
 * whatever asks for a packet at once has to fit in there or wait (conn.c,
 * "what can go now"). */
#define TP_PATH_MIN 64u
/* Without room to note what a packet carried, data tries again after this. */
#define TP_REC_RETRY_US 10000u
#define TP_ACK_THRESHOLD_DEFAULT 2u /* eliciting packets per immediate ACK until the peer asks otherwise */

typedef struct {
    uint64_t pn;
    tp_cc_pkt cc;
    uint64_t stream_off;
    uint64_t dg_first;
    uint32_t stream_len;
    uint16_t dg_count;
    uint8_t flags;
} tp_sent;

#define SF_USED 1u
#define SF_ELICITING 2u
#define SF_DATA 4u /* counted in flight for congestion control */
#define SF_TOKEN 8u
#define SF_STREAM 16u
#define SF_ACKFREQ 32u

typedef struct {
    uint64_t cookie, enq;
    uint8_t type, prio, dropped;
    uint16_t len;
    uint8_t *data;
} tp_dgq;

struct tp_conn {
    /* Hot fields first: what receiving a packet, acknowledging it and
     * building the next one touch, packed into the first cache lines (the
     * rest is handshake, stream, migration and close state, most of it
     * idle on a motion connection). Order affects speed only. */
    tp_endpoint *ep;
    int initiator;
    int state;
    uint64_t local_cid, remote_cid;
    tp_addr addr;
    void *user;

    /* keys and packet numbers */
    uint8_t tx_key[32], rx_key[32];
    uint64_t next_pn, largest_acked; /* largest_acked: by the peer, UINT64_MAX none */
    uint64_t largest_rx, largest_rx_time, replay_floor;
    rset rx_pns;
    int ack_pending, ack_immediate;
    unsigned unacked_eliciting;
    unsigned ack_threshold; /* acknowledge at once after this many eliciting packets (peer's ACK_FREQUENCY) */
    uint64_t ack_deadline;

    /* liveness */
    uint64_t last_rx, last_tx, last_probe;

    /* bookkeeping */
    uint64_t deadline;          /* when the timer is due (UINT64_MAX: none) */
    tp_conn *tw_next, *tw_prev; /* the timer wheel slot's list */
    int in_wheel;
    tp_conn *rnext, *rprev;
    int in_ready;
    int half_open;  /* counted in the endpoint's nhalf */
    tp_conn *gnext; /* graveyard */
    tp_conn *tnext; /* expired-timer batch */

    /* sent ack-eliciting packets, a deque in packet-number order */
    tp_sent *sent;
    uint32_t sent_cap, sent_head, sent_n;
    uint32_t eliciting_in_flight;
    uint64_t bytes_in_flight;
    uint64_t rec_retry; /* no data before: there was no room for a record of it */
    uint64_t loss_time, last_eliciting_sent;
    unsigned pto_count;
    int probe_pending, ping_pending;

    /* RTT */
    uint64_t srtt, rttvar, min_rtt, latest_rtt;
    int has_rtt;

    /* ACK_FREQUENCY we ask of the peer */
    uint32_t avg_pkt;       /* moving average size of our eliciting packets */
    uint16_t ackf_want;     /* threshold the congestion window calls for */
    uint16_t ackf_sent;     /* threshold last sent (the peer's default until then) */
    uint8_t ackf_state;     /* 0 settled, 1 to send, 2 in flight */
    uint64_t ackf_seq;      /* next request's sequence number */
    uint64_t ackf_rx_next;  /* lowest sequence number accepted from the peer */

    /* datagrams */
    tp_dgq *dgq; /* dgq_cap (<= TP_DGQ_SLOTS) entries, allocated while anything is queued */
    size_t ndgq, dgq_cap, nlive, dgq_bytes;
    uint64_t *dgrec;
    uint32_t dgrec_cap;
    uint64_t dg_next, dg_floor;

    /* stats */
    uint64_t st_sent, st_recv, st_lost, st_bytes_sent, st_bytes_recv, st_dg_dropped;

    /* flags the packet builder checks on every packet */
    int path_validating, path_chal_pending, path_resp_pending;
    int rtok_state; /* 0 none, 1 pending, 2 in flight, 3 acknowledged */
    int time_resp_pending;
    int close_send, close_resends;
    uint64_t time_next_req;

    /* reliable stream, sending (the ranges' storage is further down) */
    uint8_t *sbuf;
    size_t scap, shead, slen;
    uint64_t sbase, snext;
    rset sacked, sretx;

    tp_cc cc;


    /* ---- colder ---- */
    uint64_t created;
    int app_knows; /* the application has seen this connection: CLOSED is owed */

    /* reliable stream, receiving */
    uint8_t *rring;
    uint64_t rdelivered;
    rset rhave;
    uint8_t mhdr[8];
    unsigned mhdr_len;
    int in_body;
    uint8_t *mbuf;
    size_t mlen, mhave;

    /* network time */
    uint64_t time_t1, time_t2;
    unsigned time_reqs;
    int64_t *tsamp_off;  /* TP_TIME_SAMPLES each, allocated with the first sample */
    uint32_t *tsamp_rtt;
    unsigned ntsamp, tsamp_pos;
    int64_t time_offset;
    int time_valid;

    /* migration */
    tp_addr path_old, path_resp_addr;
    uint8_t path_chal[8], path_resp[8];
    uint64_t path_deadline, path_resend, path_rx, path_tx;

    /* handshake */
    noise_handshake *hs;
    uint8_t *hs_blob; /* client: Noise msg1; server: the whole HANDSHAKE packet */
    size_t hs_blob_len;
    size_t token_len;
    unsigned retries;
    uint64_t hs_next_send;
    uint64_t hs_rto;        /* client: next INITIAL retransmit delay; 0 = start over */
    int hs_send_now;
    int in_eph_tab;
    uint8_t eph[32]; /* server: client's ephemeral, for duplicate INITIALs */
    uint8_t remote_static[32];
    uint8_t hs_hash[64]; /* Noise handshake hash h, for channel binding (tp_conn_handshake_hash) */
    uint8_t *est_payload, *est_resume;
    size_t est_payload_len, est_resume_len;

    /* client */
    tp_peer *servers;
    size_t nservers, server_idx;
    uint8_t *hello;
    size_t hello_len;
    size_t resume_len;

    /* close */
    uint64_t close_code;
    uint64_t drain_until;
    size_t close_reason_len;

    /* resume token (server -> client) */
    size_t rtok_len;

    /* byte arrays */
    uint8_t token[V2_MAX_TOKEN];
    uint8_t resume[TP_MAX_RESUME];
    uint8_t rtok[TP_MAX_RESUME];
    char close_reason[V2_MAX_CLOSE_REASON];
    /* Packets built off the loop thread (tp_conn_packet_begin_mt), booked into
     * the endpoint by tp_conn_packet_settle. */
    uint64_t mt_packets, mt_bytes, mt_now;
};

/* ---- endpoint ------------------------------------------------------------------ */

#define TP_RETIRED 4096u /* ephemerals of ended connections, for INITIAL replays */
#define TP_STATELESS_Q TP_RAW_QUEUE
#define TP_STATELESS_MAX TP_MAX_RAW

typedef struct {
    tp_addr to;
    uint16_t len;
    uint8_t b[TP_STATELESS_MAX];
} tp_stateless;

/* Timer wheel: one slot per millisecond of TP_WHEEL_SLOTS (about 4 s); a
 * deadline further out waits in its slot for the wheel to come round. */
#define TP_WHEEL_BITS 12u
#define TP_WHEEL_SLOTS (1u << TP_WHEEL_BITS)
#define TP_WHEEL_US 1000u

typedef struct {
    uint64_t key; /* keyed hash of the address group; 0 = empty */
    double tokens;
    uint64_t stamp;
} tp_ipslot;

/* A server handshake's key work (see transport.h), built and finished on the
 * endpoint's thread, run anywhere. */
struct tp_hs_job {
    tp_conn *conn;          /* the waiting connection: endpoint thread only */
    /* in */
    noise_keypair static_key;
    uint8_t epriv[32];      /* our ephemeral (the endpoint's random source) */
    uint32_t version;
    uint64_t scid;
    size_t token_len, msg_len;
    uint8_t token[V2_MAX_TOKEN];
    uint8_t msg[V2_MAX_PACKET]; /* Noise message 1 */
    /* out */
    int status;             /* TPJ_* */
    noise_handshake hs;     /* message 1 read, message 2's keys done */
    size_t pll;
    uint8_t pl[V2_MAX_PACKET]; /* message 1's payload */
};

enum { TPJ_OK = 0, TPJ_AUTH = 1, TPJ_MALFORMED = 2 };

struct tp_endpoint {
    tp_config cfg;
    uint64_t start, now;
    uint64_t back; /* when the clock last jumped (TP_AWAY_US); 0: never */
    tp_conn **cid_tab, **eph_tab;
    size_t tab_cap;
    size_t nconns, nhalf;
    /* timers: connections by deadline millisecond, O(1) to set or move */
    tp_conn **tw_slot;                          /* TP_WHEEL_SLOTS lists */
    uint64_t tw_bits[TP_WHEEL_SLOTS / 64u];     /* non-empty slots */
    uint64_t tw_cursor;                         /* first millisecond not yet passed */
    size_t ntimers;
    tp_conn *ready_head, *ready_tail;
    tp_conn *graveyard;
    tp_stateless stl[TP_STATELESS_Q];
    size_t stl_head, stl_n;
    double hs_tokens;     /* handshakes_per_s bucket */
    uint64_t hs_refill;
    uint8_t ck_secret[2][32];
    uint8_t ck_kid[2];
    uint64_t ck_rotated;
    tp_ipslot *iptab;
    size_t ipcap;
    uint64_t hash_key[2];
    uint64_t *retired; /* keyed hashes of retired client ephemerals (server role) */
    size_t retired_pos;
    tp_endpoint_stats st;
    tp_offload_fn offload;
    void *offload_ud;
    size_t hs_jobs, max_hs_jobs; /* out on other threads, and the bound */
    uint64_t busy_until;
};

/* The clock goes on. Every call that is given the time comes by here first. */
static inline void ep_clock(tp_endpoint *ep, uint64_t now)
{
    if (now <= ep->now)
        return;
    if (now - ep->now > TP_AWAY_US)
        ep->back = now;
    ep->now = now;
}

/* endpoint.c services used by conn.c */
void ep_random(tp_endpoint *ep, void *out, size_t n);
uint64_t ep_new_cid(tp_endpoint *ep);
void ep_emit(tp_conn *c, tp_event *ev);
/* Recompute c's timer and whether it wants to send; call after any change. */
void ep_update(tp_conn *c);
void ep_ready(tp_conn *c);
void ep_kill(tp_conn *c); /* CS_DEAD and queue for freeing */
int ep_rekey_cid(tp_conn *c, uint64_t new_cid);

/* conn.c */
tp_conn *conn_new(tp_endpoint *ep, int initiator, uint64_t now);
void conn_free(tp_conn *c);
void conn_reset_transport(tp_conn *c, uint64_t now); /* fresh pn spaces, stream, cc */
void conn_receive_short(tp_conn *c, uint64_t now, const tp_addr *from, const uint8_t *pkt, size_t len,
                        const v2_header *h);
int conn_wants_send(tp_conn *c, uint64_t now);
uint64_t conn_deadline(tp_conn *c, uint64_t now);
void conn_on_timer(tp_conn *c, uint64_t now);
size_t conn_produce(tp_conn *c, uint64_t now, uint8_t *out, size_t cap, tp_addr *to);
void conn_set_established(tp_conn *c, uint64_t now);
void conn_close_local(tp_conn *c, uint64_t now, uint64_t code, const char *reason, size_t rlen);
void conn_drop_datagrams(tp_conn *c); /* every queued and in-flight datagram -> LOST */
uint64_t conn_pto(const tp_conn *c);

/* client handshake, in endpoint.c */
size_t ep_client_initial(tp_conn *c, uint64_t now, uint8_t *out, size_t cap);
void ep_client_failover(tp_conn *c, uint64_t now);

#endif
