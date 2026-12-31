/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Transport internals shared by ranges.c, cc.c, conn.c and endpoint.c. */
#ifndef OPENFSD_TRANSPORT_INTERNAL_H
#define OPENFSD_TRANSPORT_INTERNAL_H

#include "core/text.h"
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
    /* First, for voice packets, which look at nothing else here. */
    int64_t budget_tokens;
    uint64_t budget_stamp;
    uint64_t budget_rate;
    int64_t reserve; /* budget tokens data leaves to voice (0: a connection without voice) */
    uint64_t delivered, delivered_time, first_sent_time, lost;
    uint64_t btl_bw;            /* bytes per second, windowed max */
    uint64_t bw_slot[10];       /* max rate per round, last 10 rounds */
    uint64_t round_count, next_round_delivered;
    uint64_t min_rtt, min_rtt_stamp;
    int mode, cycle_idx, filled_pipe, full_bw_cnt;
    uint64_t full_bw, cycle_stamp, probe_rtt_done, mode_stamp;
    uint64_t cwnd, pacing_rate;
    int64_t pace_tokens;
    uint64_t pace_stamp;
    uint64_t app_limited_until; /* delivered mark; samples before it are app-limited */
    uint64_t srtt_hint;
    uint64_t data_at; /* the last packet with data */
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

/* The budget bucket's size. */
int64_t cc_budget_cap(uint64_t rate);
/* Fill the budget bucket up to now. Inline for voice packets; rate is
 * cc->budget_rate (not 0) and cap the bucket's size. */
static inline void cc_budget_refill(tp_cc *cc, uint64_t now, uint64_t rate, int64_t cap)
{
    if (now > cc->budget_stamp) {
        uint64_t dt = now - cc->budget_stamp, add;
        if (dt > TP_US)
            dt = TP_US;
        /* no overflow below 2^44 bytes per second */
        add = rate >> 44 ? rate / TP_US * dt : rate * dt / TP_US;
        if (add > (uint64_t)INT64_MAX / 2u)
            add = (uint64_t)INT64_MAX / 2u;
        cc->budget_tokens += (int64_t)add;
        if (cc->budget_tokens > cap)
            cc->budget_tokens = cap;
        cc->budget_stamp = now;
    }
}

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
#define TP_UNKNOWN_US 100000u /* UNKNOWN counts after this long at the earliest */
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

/* ---- voice (voice.c) ---- */

#define TP_LINE 64u /* bytes of a cache line (Apple's 128 are two of them) */
/* Voice alone asks for an ACK about every 500 ms. Each connection a little
 * more or less often, by its ID: all listeners get their first PING in the
 * same frame, and their ACKs should not go on coming back all at once. */
#define TP_VOICE_PING_MIN_US 436000u
#define TP_VOICE_PING_SPREAD 128u /* ms */
/* An ACK comes at most the max ACK delay (25 ms) after what asked for it, so
 * the largest number in it is that of a packet sent this soon after that. */
#define TP_VOICE_TIMED_US 40000u
#define TP_VOICE_TIMES 16u
#define TP_VOICE_WINDOW 128u /* packet numbers whose fate is followed: 0.5 s of four voices, and a round trip */
/* Data stops this short of the end of the budget on a connection with
 * voice, so a transfer that lives at the budget's edge leaves the next
 * voice frames their turn. The budget itself stays the same. */
#define TP_VOICE_RESERVE (2 * (int64_t)TP_MSS)
/* And where voice alone would use up the budget, waiting data has its turn all
 * the same: a packet this long after the last one, or when that was an
 * eighth of the budget if that is later. It overdraws the budget, and voice
 * waits until that is made up for. */
#define TP_DATA_TURN_US 50000u
#define TP_DATA_TURN_SHARE 8u
/* Voice leaves this much of an unvalidated address's allowance to the
 * PATH_CHALLENGE and the ACKs that end the validation. */
#define TP_VOICE_PATH_KEEP 128u

/* What sending voice needs besides the hot lines: used by one packet in 25. */
typedef struct {
    uint64_t ping_pn; /* the last voice packet with a PING */
    struct {
        uint64_t pn, at;
    } sent[TP_VOICE_TIMES]; /* by pn: send times just after something asked for an ACK */
} tp_voice;

struct tp_conn {
    /* The first two cache lines are all that a voice packet touches (24 out
     * of 25, those without a PING): passing one frame on to thousands of
     * listeners is mostly fetching these. voice.c checks the layout. */
    uint8_t tx_key[32];
    uint64_t remote_cid;
    uint64_t next_pn, largest_acked; /* largest_acked: by the peer, UINT64_MAX none */
    uint64_t last_eliciting_sent;
    /* the second */
    tp_addr addr;
    uint8_t state;             /* CS_* */
    uint8_t voice_on;          /* both sides announced it: voice is not NULL (tp_conn_set_caps) */
    uint8_t path_validating;
    uint8_t ack_pending;
    uint8_t time_resp_pending;
    uint8_t own_budget;        /* cc.budget_rate is not the endpoint's (tp_conn_set_budget) */
    uint32_t v_bytes;          /* voice bytes sent since the last ACK, not yet in st_bytes_sent */
    uint64_t v_out[2];         /* bit pn % 128: a voice packet whose fate is not known */
    tp_cc cc;                  /* begins with the budget: the end of the line */

    /* Then the other hot fields: what receiving a packet, acknowledging it
     * and building the next one touch (the rest is handshake, stream,
     * migration and close state, most of it idle on a motion connection).
     * Order affects speed only. */
    tp_endpoint *ep;
    int initiator;
    uint64_t local_cid;
    void *user;

    /* keys and packet numbers */
    uint8_t rx_key[32];
    uint64_t largest_rx, largest_rx_time, replay_floor;
    rset rx_pns;
    int ack_immediate;
    unsigned unacked_eliciting;
    unsigned ack_threshold; /* acknowledge at once after this many eliciting packets (peer's ACK_FREQUENCY) */
    uint64_t ack_deadline;
    /* tp_conn_set_rx_limits */
    uint32_t rx_each;       /* us a packet; 0: no limit */
    uint64_t rx_paid;       /* the packets so far take until then */
    uint64_t rx_over;       /* dropping them since then; 0: not now */
    uint64_t rx_junk;       /* the same as rx_paid for packets that were not the peer's */
    uint64_t rx_stream_max; /* 0: no limit */

    /* liveness */
    uint64_t last_rx, last_tx, last_probe;
    uint64_t unk_at;        /* client: the first UNKNOWN since last_rx ... */
    unsigned unk_n;         /* ... and how many there were */

    /* bookkeeping */
    uint64_t deadline;          /* when the timer is due (UINT64_MAX: none) */
    tp_conn *tw_next, *tw_prev; /* the timer wheel slot's list */
    int in_wheel;
    tp_conn *rnext, *rprev;
    int in_ready;
    int half_open;  /* counted in the endpoint's nhalf, and in its list: */
    tp_conn *hnext, *hprev;
    tp_conn *gnext; /* graveyard */
    tp_conn *tnext; /* expired-timer batch */

    /* sent ack-eliciting packets, a deque in packet-number order */
    tp_sent *sent;
    uint32_t sent_cap, sent_head, sent_n;
    uint32_t eliciting_in_flight;
    uint64_t bytes_in_flight;
    uint64_t rec_retry; /* no data before: there was no room for a record of it */
    uint64_t loss_time;
    unsigned pto_count;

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
    int path_chal_pending, path_resp_pending;
    uint8_t probe_pending, ping_pending;
    int rtok_state; /* 0 none, 1 pending, 2 in flight, 3 acknowledged */
    int close_send, close_resends;
    uint64_t time_next_req;

    /* reliable stream, sending (the ranges' storage is further down) */
    uint8_t *sbuf;
    size_t scap, shead, slen;
    uint64_t sbase, snext;
    rset sacked, sretx;

    /* voice (voice.c) */
    tp_voice *voice;     /* NULL: off, and nothing can send a voice packet */
    uint64_t st_v_acked, st_v_lost, st_v_unknown, st_v_recv, st_v_budget, st_v_path, st_v_refused;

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
    tp_conn *inext, *iprev; /* the endpoint's connections that this side began */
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
    void *raw; /* what conn_new allocated: the struct lies in it on a line boundary */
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

/* Addresses that had handshakes lately, in sets of TP_IPSET: 32 bytes each. The
 * table grows while more of them come than it holds, up to TP_IPSLOTS_MAX, and
 * shrinks when they are gone (looked at every TP_IPSLOTS_KEEP_US at most). */
#define TP_IPSLOTS 4096u
#define TP_IPSLOTS_MAX 32768u
#define TP_IPSLOTS_KEEP_US (120u * TP_US)
#define TP_IPSET 8u
typedef struct {
    uint64_t key; /* keyed hash of the address group; 0 = empty */
    uint64_t stamp;
    float tokens;
    float first;  /* handshakes with which it is a new address still (TP_FIRST_HS) */
    uint16_t port;  /* when it has more than it may: most of them come from this port, */
    uint16_t votes; /* by so many more than from all others (port_is_it) */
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
    tp_conn *half_head, *half_tail; /* half-open connections, the oldest first */
    /* timers: connections by deadline millisecond, O(1) to set or move */
    tp_conn **tw_slot;                          /* TP_WHEEL_SLOTS lists */
    uint64_t tw_bits[TP_WHEEL_SLOTS / 64u];     /* non-empty slots */
    uint64_t tw_cursor;                         /* first millisecond not yet passed */
    size_t ntimers;
    tp_conn *ready_head, *ready_tail;
    tp_conn *begun;       /* connections this side began: a client's, a server's links to others */
    tp_conn *graveyard;
    tp_stateless stl[TP_STATELESS_Q];
    size_t stl_head, stl_n;
    double hs_known, hs_new, hs_any; /* handshakes_per_s: who may have how many now (hs_fill) */
    uint64_t hs_refill;
    double unk_tokens;    /* unknown_per_s bucket */
    uint64_t unk_refill;
    uint8_t knock[32];    /* key of the knocks at this endpoint (knock_key) */
    uint8_t marks[32];    /* key of its marks on what it gives out (mark_key) */
    uint8_t ck_secret[2][32];
    uint8_t ck_kid[2];
    uint64_t ck_rotated;
    tp_ipslot *iptab;
    size_t ipslots;
    uint64_t ip_grown; /* when it grew last */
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

/* knock.c: who gets an answer without a connection. A knock is the token of a
 * client's first INITIAL: a MAC of its header, under a key that anybody can work
 * out who has the server's public key. */
#define TP_KNOCK_KIND 0x01u
#define TP_KNOCK_LEN 17u /* kind, MAC. What follows in the token is for later, and covered by the MAC */
void knock_key(uint8_t key[32], const uint8_t server_pub[32]);
int knock_make(uint8_t out[TP_KNOCK_LEN], const uint8_t server_pub[32], uint32_t version, uint64_t scid);
/* A whole datagram, of any version: is it an INITIAL with a knock for this key? */
int knock_ok(const uint8_t key[32], const uint8_t *pkt, size_t len);
/* Marks on what this server gave out: whoever brings one back got it from us, also
 * before a restart, because the key comes from the static private key. At most 16
 * bytes of mark, and V2_MAX_TOKEN of data. */
#define TP_MARK_COOKIE 1u
#define TP_MARK_CID 2u
void mark_key(uint8_t key[32], const uint8_t static_priv[32]);
void mark_make(uint8_t *out, size_t out_len, const uint8_t key[32], uint8_t what, const uint8_t *data, size_t n);
int mark_ok(const uint8_t *mark, size_t mark_len, const uint8_t key[32], uint8_t what, const uint8_t *data, size_t n);

/* endpoint.c services used by conn.c */
void ep_random(tp_endpoint *ep, void *out, size_t n);
uint64_t ep_new_cid(tp_endpoint *ep);
void ep_emit(tp_conn *c, tp_event *ev);
/* Recompute c's timer and whether it wants to send; call after any change. */
void ep_update(tp_conn *c);
void ep_ready(tp_conn *c);
void ep_kill(tp_conn *c); /* CS_DEAD and queue for freeing */
void ep_not_half_open(tp_conn *c);
int ep_rekey_cid(tp_conn *c, uint64_t new_cid);

/* conn.c */
tp_conn *conn_new(tp_endpoint *ep, int initiator, uint64_t now);
void conn_free(tp_conn *c);
void conn_reset_transport(tp_conn *c, uint64_t now); /* fresh pn spaces, stream, cc */
/* UNKNOWN came from c's server. Anybody could have sent it, so it only makes
 * c look: if nothing from the server itself follows, c connects anew. */
void conn_unknown(tp_conn *c, uint64_t now);
void conn_receive_short(tp_conn *c, uint64_t now, const tp_addr *from, const uint8_t *pkt, size_t len,
                        const v2_header *h);
int conn_wants_send(tp_conn *c, uint64_t now);
uint64_t conn_deadline(tp_conn *c, uint64_t now);
void conn_on_timer(tp_conn *c, uint64_t now);
size_t conn_produce(tp_conn *c, uint64_t now, uint8_t *out, size_t cap, tp_addr *to);
void conn_set_established(tp_conn *c, uint64_t now);
void conn_close_local(tp_conn *c, uint64_t now, uint64_t code, const char *reason, size_t rlen);
/* With a reason of our own. The side that connects is one person's program, and shows it in that language; the
 * other side does not know here what its peer reads: English. */
void conn_close_why(tp_conn *c, uint64_t now, uint64_t code, text_ref why);
void conn_drop_datagrams(tp_conn *c); /* every queued and in-flight datagram -> LOST */
uint64_t conn_pto(const tp_conn *c);
/* The acknowledgment that is owed, as many ranges as fit (at least the
 * newest). 1: written, 0: no room for it. */
int conn_put_owed_ack(const tp_conn *c, uint64_t now, v2_writer *w);

/* voice.c */
void voice_off(tp_conn *c); /* no more voice, until tp_conn_set_caps allows it again */
/* An ACK on a connection with voice: what it says about voice packets.
 * *newly = 1 if it is the first word of a PING in one. Returns when the
 * packet with its largest number was sent, if that is known, was a voice
 * packet and this is the first word of it; else 0. */
uint64_t voice_on_ack(tp_conn *c, const v2_frame *f, int *newly);
uint64_t voice_sent(const tp_conn *c);
/* Packet number pn went to a packet that is not voice. */
static inline void voice_slot_clear(tp_conn *c, uint64_t pn)
{
    uint64_t *w = &c->v_out[(pn >> 6) & 1u], bit = (uint64_t)1 << (pn & 63u);
    if (*w & bit) {
        c->st_v_unknown++; /* the voice packet 128 before it */
        *w &= ~bit;
    }
}

/* client handshake, in endpoint.c */
size_t ep_client_initial(tp_conn *c, uint64_t now, uint8_t *out, size_t cap);
void ep_client_failover(tp_conn *c, uint64_t now);
/* The server no longer knows the connection: a new one, with the same server first. */
void ep_client_again(tp_conn *c, uint64_t now);

#endif
