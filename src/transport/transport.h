/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 transport: connections over UDP with Noise IK, AEAD per packet, a
 * reliable ordered message stream, unreliable datagrams with ack/loss
 * reporting, network time, migration, congestion control and failover.
 *
 * Pure and deterministic: no I/O, no clocks, no threads. Every entry point
 * takes `now` in microseconds from any monotonic clock (each endpoint may
 * use its own; for a server it is also the network time it serves).
 * Randomness comes from the config's `random` callback. The caller moves
 * datagrams: it feeds received ones to tp_endpoint_receive, pulls outgoing
 * ones with tp_endpoint_send (or per connection with tp_conn_packet_*), and
 * calls tp_endpoint_on_timeout at tp_endpoint_next_timeout. See
 * transport/driver.h for the event-loop glue and docs/protocol-v2-transport.md
 * for the wire protocol.
 *
 * One endpoint may accept connections (server role), open them (client
 * role), or both. Not thread-safe: one thread owns an endpoint and all its
 * connections.
 *
 * Events are delivered through one callback, synchronously, from inside
 * tp_endpoint_receive / _send / _on_timeout / _connect and from the
 * tp_conn_* calls that can drop queued datagrams. Pointers in an event are
 * valid only during the callback. The callback may call tp_conn_* functions
 * (send, queue, close) but not tp_endpoint_receive/_send/_on_timeout/_free.
 * TP_EV_CLOSED is the last event for a connection: forget the tp_conn
 * pointer when it arrives.
 */
#ifndef OPENFSD_TRANSPORT_H
#define OPENFSD_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "crypto/noise.h"
#include "v2/packet.h"

/* ---- limits ------------------------------------------------------------- */

#define TP_MAX_HELLO 600u        /* application payload in Noise message 1 */
#define TP_MAX_REPLY 600u        /* application payload in Noise message 2 */
#define TP_MAX_RESUME 128u       /* resume token (opaque) */
#define TP_MAX_MESSAGE 16384u    /* one reliable message */
#define TP_STREAM_WINDOW 32768u  /* reliable bytes in flight beyond the oldest unacknowledged */
/* Largest datagram body: 1200 - short header (13) - tag (16) - frame header (4). */
#define TP_MAX_DATAGRAM 1167u
/* Largest voice frame body: leaves room for a PING and an ACK in the packet. */
#define TP_MAX_VOICE 1024u
#define TP_PN_NONE UINT64_MAX    /* DGRAM_LOST for a datagram dropped before it was sent */

/* ---- addresses ----------------------------------------------------------- */

typedef struct {
    uint8_t family; /* 4 or 6 */
    uint8_t ip[16]; /* IPv4 in the first 4 bytes, rest zero */
    uint8_t local;  /* udp_addr's: which of our addresses they wrote to; no part of the path's name */
    uint16_t port;
    uint16_t via;   /* our own socket the address is reached through: 0 the endpoint's, else one of
                       the owner's more sockets (tp_driver_sock_add; peer to peer opens some). The
                       same remote address through two sockets is two paths: behind a NAT each
                       socket has a public port of its own */
} tp_addr;

/* The same remote address through the same socket. */
int tp_addr_eq(const tp_addr *a, const tp_addr *b);

/* A server a client may connect to: address and pinned static public key. */
typedef struct {
    tp_addr addr;
    uint8_t pub[NOISE_PUB_LEN];
} tp_peer;

/* ---- close codes ---------------------------------------------------------- */

enum {
    TP_CLOSE_NORMAL = 0,
    TP_CLOSE_INTERNAL = 1,
    TP_CLOSE_PROTOCOL = 2,
    TP_CLOSE_IDLE = 3,          /* local only: peer silent too long */
    TP_CLOSE_STREAM_LIMIT = 4,  /* reliable send buffer overflow */
    TP_CLOSE_BUSY = 5,
    TP_CLOSE_VERSION = 6,       /* local only: no common version */
    TP_CLOSE_HANDSHAKE_TIMEOUT = 7, /* local only */
    TP_CLOSE_APP = 0x100        /* first application-defined code */
};

/* A time sample that took longer than this may be far off: while a connection
 * is new, the next request follows at once. */
#define TP_TIME_SLOW_US 100000u

/* ---- events --------------------------------------------------------------- */

typedef struct tp_endpoint tp_endpoint;
typedef struct tp_conn tp_conn;

typedef enum {
    TP_EV_ESTABLISHED,    /* data = peer's handshake payload; remote_static; addr; resume (server side);
                             server_index (client side) */
    TP_EV_MESSAGE,        /* data = one reliable message, in order, exactly once */
    TP_EV_DATAGRAM,       /* data = body, dgram_type */
    TP_EV_DGRAM_ACKED,    /* cookie, pn: the packet carrying it was acknowledged */
    TP_EV_DGRAM_LOST,     /* cookie, pn (TP_PN_NONE: dropped unsent, queue full or too old) */
    TP_EV_ADDRESS_CHANGED, /* addr = the peer's new, validated address */
    TP_EV_TIME_SAMPLE,    /* client: offset_us (server clock - ours, min-RTT filtered), rtt_us; raw sample.
                             The offset is wrong by at most rtt_us / 2 */
    TP_EV_RESUME_TOKEN,   /* client: data = token the server issued (also kept for failover) */
    TP_EV_FAILOVER,       /* client: silence, failed handshake, or a server that no longer knows the
                             connection; now trying server_index (in the last case the same one again).
                             The reliable stream and datagram state were reset. */
    TP_EV_CLOSED          /* code, remote (1 if the peer closed), data = reason */
} tp_event_type;

typedef struct {
    tp_event_type type;
    tp_conn *conn;
    void *user; /* tp_conn_user(conn) */
    const uint8_t *data;
    size_t len;
    uint8_t dgram_type;
    uint64_t pn;
    uint64_t cookie;
    const uint8_t *remote_static;
    const uint8_t *resume;
    size_t resume_len;
    tp_addr addr;
    int64_t offset_us;
    uint64_t rtt_us;
    int64_t sample_offset_us;
    uint64_t sample_rtt_us;
    uint64_t code;
    int remote;
    size_t server_index;
} tp_event;

typedef void (*tp_event_fn)(void *ud, const tp_event *ev);

/* A received VOICE frame (tp_config.on_voice). data points into the packet
 * being read: copy what is needed later. */
typedef struct {
    tp_conn *conn;
    void *user; /* tp_conn_user(conn) */
    uint64_t pn; /* of the packet that brought it */
    uint8_t type;
    const uint8_t *data;
    size_t len;
} tp_voice_rx;

typedef void (*tp_voice_fn)(void *ud, const tp_voice_rx *v);

/* Server side, after the client's static key and payload decrypt and before
 * any connection state exists. Return 0 to accept (optionally writing up to
 * cap bytes of reply payload and choosing the connection's user pointer) or
 * -1 to refuse (nothing is sent; the client fails over after its timeout). */
typedef struct {
    const uint8_t *remote_static;
    const tp_addr *addr;
    const uint8_t *payload;
    size_t len;
    const uint8_t *resume;
    size_t resume_len;
} tp_accept_info;

typedef int (*tp_accept_fn)(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap,
                            size_t *reply_len, void **user);

/* ---- configuration --------------------------------------------------------- */

typedef struct {
    noise_keypair static_key;     /* this endpoint's identity */
    int accept_incoming;          /* server role */
    /* Server role: whoever does not show that they have this endpoint's public
     * key gets no answer at all, as if nobody listened (default 1). 0: an
     * INITIAL without a knock is answered too, and so is every packet of an
     * unknown connection. Peers of releases before the knock need that. */
    int hidden;
    uint32_t version;             /* V2_VERSION; tests may change it */
    size_t max_conns;             /* all connections, half-open included */
    size_t max_half_open;         /* past it the oldest one goes (server) */
    double handshake_rate;        /* new connections per second per address (IPv6: per /64, and all of a
                                     /48 together TP_NET_TIMES as many); 0: no limit. What is beyond
                                     comes last (known); without handshakes_per_s it is dropped */
    double handshake_burst;
    /* Server: new handshakes per second from everyone together (0: no
     * limit). Each costs several X25519 operations on the loop thread; past
     * this rate INITIALs are dropped (clients retry), so a reconnect storm
     * cannot starve the connections already up. Under a flood parts of
     * them are kept for whoever is likely to be a person: see known. */
    double handshakes_per_s;
    double handshakes_burst;
    /* Server: UNKNOWN replies per second to packets of connections it does
     * not have (this server was restarted, or gave the client up), to
     * everyone together, so that a client need not wait until failover_us of
     * silence are over. Default 20000; 0: none, they are dropped. */
    double unknown_per_s;
    /* After more than 1.5 s in which nobody called the endpoint (the process
     * was away), no peer is given up for its silence for another second. */
    uint64_t idle_timeout_us;     /* server: close after this much silence (default 10 s) */
    uint64_t handshake_timeout_us;/* server: forget a half-open connection (default 5 s) */
    uint64_t keepalive_us;        /* send something at least this often (default 1 s) */
    uint64_t failover_us;         /* client: next server after this much silence (default 3 s) */
    uint64_t max_ack_delay_us;    /* default 25 ms */
    unsigned max_ack_threshold;   /* most ack-eliciting packets the peer may let pile up before it
                                     acknowledges (asked with ACK_FREQUENCY as the congestion window
                                     allows; default 16, <= 2 never asks; at most V2_MAX_ACK_THRESHOLD) */
    uint64_t budget_bytes_per_s;  /* hard per-connection send cap (default 512 KiB/s) */
    uint64_t dgram_max_age_us;    /* queued datagrams older than this are dropped (default 100 ms) */
    size_t dgram_queue_bytes;     /* queued datagram bytes per connection (default 8 KiB) */
    size_t stream_send_max;       /* reliable bytes buffered per connection (default 256 KiB) */
    uint64_t time_sync_interval_us; /* client: TIME_REQUEST at least this often (default 4 s) */
    uint64_t cookie_rotate_us;    /* cookie secret lifetime (default 60 s) */
    int64_t time_offset_us;       /* server: network time = the clock + this (TIME_RESPONSE times); 0 */
    void (*random)(void *ud, void *out, size_t n); /* NULL: crypto_random */
    void *random_ud;
    tp_event_fn on_event;
    tp_accept_fn on_accept;       /* NULL: accept everyone, empty reply */
    /* Voice, optional: called for every VOICE frame while its packet is
     * being processed, under the same rules as on_event (tp_conn_* calls
     * are allowed). It should only take the frame in; passing it on to many
     * listeners belongs in the driver's hook (tp_driver_on_round). Whose
     * frame it is and whether they may speak is the owner's to check: it
     * may come on any connection, also just before the message with the
     * peer's capabilities (packets overtake each other). An owner
     * that announces V2_CAP_VOICE must set it: without it this endpoint
     * does not know the frame, sends none, and closes a connection that
     * brings one (TP_CLOSE_PROTOCOL). */
    tp_voice_fn on_voice;
    /* Server, optional: asked for every INITIAL whose cookie checked out
     * (the address is real), before any key work or connection state and
     * before the per-address rate is spent. Nonzero drops it unanswered
     * (rx_admit_refused); the client retries with backoff. For cheap limits
     * by address, e.g. sessions per address. */
    int (*admit)(void *ud, const tp_addr *from);
    /* Server, optional: do people come from this address (somebody is logged
     * in from there, or was lately)? When there are more handshakes than
     * handshakes_per_s a quarter of them is only for these, a quarter only
     * for addresses that had no more than TP_FIRST_HS lately, and half for
     * both; all others get what those leave, and an address over its own
     * handshake_rate comes after everybody. The last quarter of the key work
     * that may wait (tp_endpoint_set_offload) is for these too, and an
     * overloaded endpoint (tp_endpoint_set_busy) still answers them.
     * Asked for unproven addresses too: cheap, and no more than an order. */
    int (*known)(void *ud, const tp_addr *from);
    /* Optional, for debugging only: told each connection's packet keys once
     * they are derived, as "packets whose destination CID is dcid are
     * protected with key" (twice: our CID with our receive key, the peer's
     * CID with our send key), so a key log can decrypt a capture
     * (OPENFSD_KEYLOG, tools/wireshark/). Whoever reads the keys can read and
     * forge the connection's traffic. NULL: never called. */
    void (*keylog)(void *ud, uint64_t dcid, const uint8_t key[32]);
    void *ud;                     /* passed to on_event, on_accept, on_voice, admit and keylog */
} tp_config;

void tp_config_default(tp_config *c);

#define TP_NET_TIMES 16u    /* an IPv6 /48 may do this many times what a /64 may */
#define TP_FIRST_HS 2u      /* handshakes with which an address is a new one, in a minute (see known) */

/* ---- endpoint -------------------------------------------------------------- */

typedef struct {
    uint64_t rx_packets, rx_bytes, tx_packets, tx_bytes;
    uint64_t unknown_sent;        /* UNKNOWN replies (unknown_per_s) */
    uint64_t unknown_moves;       /* client: connections made anew because of such replies */
    uint64_t rx_malformed, rx_unknown_cid, rx_auth_failed, rx_replayed, rx_bad_version;
    uint64_t rx_no_key;           /* INITIALs without a knock, not answered (hidden) */
    uint64_t rx_bad_cookie, rx_rate_limited, rx_refused, aead_opens;
    uint64_t rx_shed;             /* INITIALs dropped: handshakes_per_s, offload queue full, or busy */
    uint64_t rx_admit_refused;    /* INITIALs the admit callback dropped */
    uint64_t rx_conn_limited;     /* packets over a connection's own limit (tp_conn_set_rx_limits), not decrypted */
    uint64_t half_open_ended;     /* half-open connections that made room for newer ones */
    size_t hs_pending;            /* handshakes out on other threads (offload) */
    uint64_t retries_sent, versions_sent, stateless_dropped;
    uint64_t handshakes_started, handshakes_completed, conns_closed;
    size_t conns, half_open;
} tp_endpoint_stats;

tp_endpoint *tp_endpoint_new(const tp_config *cfg, uint64_t now);
/* Frees every connection without events. */
void tp_endpoint_free(tp_endpoint *ep);

void tp_endpoint_receive(tp_endpoint *ep, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len);
/* Next datagram to send: writes it to out (cap >= V2_MAX_PACKET) and its
 * destination to *to; returns its length, or 0 when nothing more is due now. */
size_t tp_endpoint_send(tp_endpoint *ep, uint64_t now, uint8_t *out, size_t cap, tp_addr *to);
/* Absolute time of the next timer, UINT64_MAX if none. */
uint64_t tp_endpoint_next_timeout(const tp_endpoint *ep);
/* Run every timer due at `now` (harmless to call early or often). */
void tp_endpoint_on_timeout(tp_endpoint *ep, uint64_t now);
void tp_endpoint_get_stats(const tp_endpoint *ep, tp_endpoint_stats *st);
/* The `now` of the latest call into the endpoint (event handlers use it:
 * events carry no time of their own). */
uint64_t tp_endpoint_now(const tp_endpoint *ep);
/* Send a small datagram (<= TP_MAX_RAW) that belongs to no connection: one
 * that only opens a NAT for a peer. It goes out before any packet. 0, or -1
 * (too long, or TP_RAW_QUEUE wait already: try later). */
#define TP_MAX_RAW 96u
#define TP_RAW_QUEUE 64u
int tp_endpoint_send_raw(tp_endpoint *ep, const tp_addr *to, const void *data, size_t len);
/* How many more tp_endpoint_send_raw takes now. */
size_t tp_endpoint_raw_room(const tp_endpoint *ep);

/* Client role: open a connection to servers[0], failing over in order. The
 * hello payload (<= TP_MAX_HELLO) and resume token (<= TP_MAX_RESUME, may be
 * empty) go in Noise message 1 and are re-sent on failover (with the newest
 * token the server issued, if any). NULL on bad arguments or when full. */
tp_conn *tp_endpoint_connect(tp_endpoint *ep, uint64_t now, const tp_peer *servers, size_t nservers,
                             const void *hello, size_t hello_len, const void *resume, size_t resume_len,
                             void *user);

/* Client role: replace the failover list (an EDGE_LIST from the server).
 * The server now connected stays current if it is in the new list (same
 * key and address), else the list starts over at its first entry on the
 * next failover. 0, or -1 (not a client connection, or a bad list). */
int tp_conn_set_servers(tp_conn *c, const tp_peer *servers, size_t nservers);
/* Client role: move to the next server now, as on silence (a draining
 * server asked its clients to migrate). TP_EV_FAILOVER follows. */
void tp_conn_migrate(tp_conn *c, uint64_t now);
/* Client role, still in its handshake: send the INITIAL again now and start
 * its retransmission over at the fast rate. For a caller that has just learned
 * that the way is open (a peer's datagram came through both NATs). */
void tp_conn_kick(tp_conn *c, uint64_t now);

/* ---- connection -------------------------------------------------------------- */

void tp_conn_set_user(tp_conn *c, void *user);
/* Is there a connection with a user that `is` says yes to? It may look at all. */
int tp_endpoint_any(const tp_endpoint *ep, int (*is)(const void *user));
void *tp_conn_user(const tp_conn *c);
int tp_conn_established(const tp_conn *c);

/* Queue one reliable message (<= TP_MAX_MESSAGE). 0 ok; -1 if not
 * established, too large, or the send buffer is full (the caller decides:
 * retry later or close). */
int tp_conn_send_message(tp_conn *c, const void *data, size_t len);
/* Bytes of reliable data buffered and not yet acknowledged. */
size_t tp_conn_stream_pending(const tp_conn *c);

/* Queue a datagram (<= TP_MAX_DATAGRAM). priority: 0 is the most important.
 * Never retransmitted. Exactly one of DGRAM_ACKED / DGRAM_LOST follows for
 * the cookie, unless this returns -1 (not established or too large). When
 * the queue is over its byte limit the least important (then oldest)
 * datagram is dropped with DGRAM_LOST, possibly before this returns. */
int tp_conn_queue_datagram(tp_conn *c, uint8_t type, const void *body, size_t len, uint8_t priority,
                           uint64_t cookie);

/* Server: give the client a resume token (opaque, <= TP_MAX_RESUME); sent
 * until acknowledged. The client presents it on failover. */
int tp_conn_set_resume_token(tp_conn *c, const void *token, size_t len);

/* Close with a code and reason (<= 256 bytes). TP_EV_CLOSED is delivered
 * before this returns. */
void tp_conn_close(tp_conn *c, uint64_t code, const char *reason);

/* The Noise handshake hash of this connection (64 bytes, the same on both
 * ends): channel binding for signatures that must not be replayed on
 * another session, such as a device key's proof (docs/protocol-v2.md,
 * DEVICE_KEY_REGISTER and LOGIN auth 3). 0, or -1 before the handshake
 * completed. */
int tp_conn_handshake_hash(const tp_conn *c, uint8_t out[64]);

/* Network time at `now` on this endpoint's clock: for a client the server's
 * clock (once a TIME_SAMPLE has arrived), for a server its own. */
uint64_t tp_conn_network_time(const tp_conn *c, uint64_t now);

typedef struct {
    uint64_t srtt_us, rttvar_us, min_rtt_us, latest_rtt_us;
    uint64_t cwnd, pacing_rate, btl_bw, bytes_in_flight;
    uint64_t packets_sent, packets_received, packets_lost, bytes_sent, bytes_received;
    uint64_t dgrams_dropped;
    /* Voice, one frame per packet. Sent ones become acked or lost when an
     * ACK tells (about twice a second); the difference is still under way,
     * or nobody will say. The share that is lost: lost / (acked + lost). */
    uint64_t voice_sent, voice_acked, voice_lost, voice_received;
    uint64_t voice_dropped_budget; /* not sent: over the per-connection budget */
    uint64_t voice_dropped_path;   /* not sent: over the allowance of an unvalidated address */
    uint64_t voice_refused;        /* not sent: not negotiated, not established or too large */
    uint64_t last_rx_us;       /* when the newest packet arrived (the endpoint's clock) */
    int64_t time_offset_us;
    int time_valid;
    tp_addr addr;
    size_t server_index;
} tp_conn_stats;

void tp_conn_get_stats(const tp_conn *c, tp_conn_stats *st);

/* ---- pull building (snapshot builders) ------------------------------------------
 *
 * tp_conn_packet_begin starts the next packet for c at `now`: it writes what
 * the transport owes (acknowledgments, control frames, reliable data). Then
 * the caller adds datagrams while there is room, and tp_conn_packet_finish
 * encrypts it into out. Queued datagrams (tp_conn_queue_datagram) are added
 * by finish after the caller's, space permitting. Room is 0 when congestion
 * control, pacing or the budget allow no data now. */
typedef struct {
    tp_conn *c;
    uint64_t now, pn;
    unsigned pn_len;
    uint8_t hdr[16];
    size_t hdr_len;
    uint8_t pt[V2_MAX_PACKET];
    v2_writer w;
    size_t max_pt;
    int ack_eliciting, has_data, data_allowed, has_ack, has_token, has_stream, has_time_req, has_time_resp;
    uint64_t stream_off;
    size_t stream_len;
    uint64_t dg_first;
    unsigned dg_count;
    int has_ackf; /* carries ACK_FREQUENCY */
    int mt; /* begun with tp_conn_packet_begin_mt */
} tp_packet;

/* 0: begun; -1: nothing can be sent now (not established, or nothing owed
 * and no data allowed). */
int tp_conn_packet_begin(tp_conn *c, uint64_t now, tp_packet *p);
size_t tp_packet_room(const tp_packet *p);
/* 0 added; -1 no room (or too many datagrams in flight). */
int tp_packet_add_datagram(tp_packet *p, uint8_t type, const void *body, size_t len, uint64_t cookie);
/* Encrypt into out (cap >= V2_MAX_PACKET). Returns the length, or 0 if the
 * packet is empty (no packet number used). *to is the destination. */
size_t tp_conn_packet_finish(tp_packet *p, uint8_t *out, size_t cap, tp_addr *to);
/* Snapshot builders: the same as tp_conn_packet_begin, but it touches only
 * the connection, never the endpoint (no clock, statistics or timer
 * updates), so builders on several threads may each build packets for
 * different connections of one endpoint at once (fork-join: the thread that
 * owns the endpoint waits meanwhile and runs no transport code). Finish the
 * packet with tp_conn_packet_finish as usual. Afterwards, on the owning
 * thread, call tp_conn_packet_settle once for every connection built this
 * way to book the packets and reschedule its timers. */
int tp_conn_packet_begin_mt(tp_conn *c, uint64_t now, tp_packet *p);
void tp_conn_packet_settle(tp_conn *c);

/* ---- voice ----------------------------------------------------------------------
 *
 * A VOICE frame is DATAGRAM's layout in a frame type of its own that asks
 * for no acknowledgment. It is built, encrypted and sent at once: it does
 * not wait for the congestion window, pacing, the datagram queue or the
 * reliable stream, only the per-connection budget and the allowance of an
 * unvalidated address hold it. A frame that may not go now is dropped and
 * counted, never queued: late sound is worth nothing.
 *
 * The previous release closes a connection that brings an unknown frame.
 * So a connection sends voice only after tp_conn_set_caps was given both
 * sides' capabilities and both have V2_CAP_VOICE: that call alone makes the
 * state that sending needs, and nothing outside voice.c writes the frame.
 *
 * An acknowledgment that is due anyway goes along, and every 500 ms a PING if
 * nothing else asked for an ACK, so that loss and round trip stay known. */

/* What this side and the peer announced (SERVER_INFO.caps and
 * CLIENT_INFO.caps, V2_CAP_*). Call it when the peer's arrive and for every
 * new connection; a failover forgets them. Returns whether voice can be
 * sent on the connection now. */
int tp_conn_set_caps(tp_conn *c, uint64_t ours, uint64_t theirs);
int tp_conn_can_voice(const tp_conn *c);

/* A budget of the connection's own instead of tp_config.budget_bytes_per_s:
 * a link between two servers carries what many users say. Until the
 * connection closes or fails over. */
void tp_conn_set_budget(tp_conn *c, uint64_t bytes_per_s);

/* Server: what a peer may send on this connection. packets_per_s: on average,
 * and one second's worth at once; more is dropped before it is decrypted, and
 * the connection is closed when that goes on for TP_RX_OVER_US. Packets that
 * somebody else forged do not count there: from another address than the peer's
 * TP_RX_JUNK_PER_S of them are looked at, and they close nothing. stream_bytes:
 * of the reliable stream, since it began; a packet with more waits, that is, it
 * is not acknowledged and the peer sends it again. 0: no limit (as at first). */
#define TP_RX_OVER_US 10000000u
#define TP_RX_JUNK_PER_S 1000u
void tp_conn_set_rx_limits(tp_conn *c, unsigned packets_per_s, uint64_t stream_bytes);

/* One frame on one connection (a client's microphone), on the endpoint's
 * thread: builds the packet into out (cap >= V2_MAX_PACKET) and its
 * destination into *to. Returns its length: send it now. 0: dropped and
 * counted (tp_conn_stats.voice_dropped_*, voice_refused). */
size_t tp_conn_voice(tp_conn *c, uint64_t now, uint8_t type, const void *body, size_t len, uint8_t *out,
                     size_t cap, tp_addr *to);

/* One frame to many connections (a server's fan-out). The body is a head
 * that is the listener's own and a tail that is the same for everyone.
 *
 * tp_voice_add writes the packets of up to TP_VOICE_BATCH listeners, still in
 * plain text, one behind the other into the batch; tp_voice_seal encrypts
 * them all together (aead_seal_many), and tp_voice_packets has them for the
 * socket. tp_voice_clear makes room for the next. Afterwards
 * tp_voice_settle books it all, on the endpoint's thread. transport/driver.h does all of
 * it for the owner of a driver (tp_driver_voice_fan). Nothing here allocates
 * but tp_voice_batch_new.
 *
 * Threads: the batch, and each connection given to it, belong to the thread
 * that uses them until the endpoint's thread goes on. Adding touches the connections and
 * the batch, never the endpoint, so several threads may each fill a batch of
 * their own while the endpoint's thread waits, as long as no connection is
 * in two of them. driver.h has the whole rule.
 *
 * The batch points to the keys of its connections until tp_voice_seal: no
 * tp_endpoint_* call between adding and sealing (they free connections). */
#define TP_VOICE_BATCH 128u
#define TP_VOICE_HEAD_MAX 23u

typedef struct {
    tp_conn *conn;
    uint8_t head_len; /* <= TP_VOICE_HEAD_MAX */
    uint8_t head[TP_VOICE_HEAD_MAX];
} tp_voice_to;

typedef struct {
    const uint8_t *data;
    size_t len;
    tp_addr to;
} tp_voice_packet;

typedef struct tp_voice_batch tp_voice_batch;
tp_voice_batch *tp_voice_batch_new(const tp_endpoint *ep); /* for connections of this endpoint; NULL: no memory */
void tp_voice_batch_free(tp_voice_batch *b);
/* Take listeners from to[0..n) until the batch is full; returns how many
 * were taken. Those that may not have the frame now are taken too: dropped
 * and counted in their connection. A listener is best given all frames of a
 * round close together (its cache lines are fetched once). */
size_t tp_voice_add(tp_voice_batch *b, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                    const void *tail, size_t tail_len);
void tp_voice_seal(tp_voice_batch *b); /* once, when nothing more is added */
size_t tp_voice_packets(const tp_voice_batch *b, const tp_voice_packet **p);
void tp_voice_clear(tp_voice_batch *b);
/* The endpoint's thread, after tp_voice_clear: the endpoint's clock and
 * counters. */
void tp_voice_settle(tp_endpoint *ep, tp_voice_batch *b);

/* ---- handshakes on other threads (server role) ---------------------------------------
 *
 * Accepting a connection costs five X25519 operations. With an offload
 * function set, the endpoint's thread does only the cheap part of an
 * INITIAL (cookie, replay and limit checks, the per-address and global
 * rates) and records a half-open connection that waits; the key work
 * becomes a tp_hs_job handed to fn, which runs tp_hs_job_run on any thread.
 * The job holds copies of everything it needs (the static key included,
 * wiped when it is done) and that thread touches nothing else. Back on the
 * endpoint's thread, tp_endpoint_handshake_done finishes the connection:
 * the accept callback, the reply, the HANDSHAKE packet.
 *
 * At most max_pending jobs are out at once; INITIALs beyond that are dropped
 * (rx_shed) like those over handshakes_per_s, and the client retries. A
 * retransmitted INITIAL for a job still out is ignored. fn returns 0 once it
 * has taken the job, -1 to have it run inline. Every job handed out must come
 * back through tp_endpoint_handshake_done, or through tp_hs_job_discard if
 * the endpoint was freed meanwhile. fn NULL (the default): handshakes run
 * inline. */
typedef struct tp_hs_job tp_hs_job;
typedef int (*tp_offload_fn)(void *ud, tp_hs_job *job);
void tp_endpoint_set_offload(tp_endpoint *ep, tp_offload_fn fn, void *ud, size_t max_pending);
/* Any thread; touches only the job. */
void tp_hs_job_run(tp_hs_job *job);
/* The endpoint's thread: finish the connection and free the job. */
void tp_endpoint_handshake_done(tp_endpoint *ep, uint64_t now, tp_hs_job *job);
/* Free a job without its endpoint (which was freed while it was out). */
void tp_hs_job_discard(tp_hs_job *job);
/* Load shedding: until `until` (endpoint time), INITIALs that would start a
 * handshake are dropped (rx_shed) and no RETRY is sent, so the time goes to
 * the connections already up. The driver sets this while its socket has a
 * backlog. */
void tp_endpoint_set_busy(tp_endpoint *ep, uint64_t until);

/* When a data packet may go next: now if one may, a later time for
 * pacing/budget, UINT64_MAX while the window is full or as many packets are
 * under way as can be remembered. */
uint64_t tp_conn_data_ready_at(tp_conn *c, uint64_t now);

/* Tests and fuzzing only: process `pt` as the decrypted payload of the next
 * packet from the peer. Returns 0, or -1 if it closed the connection. */
int tp_conn_inject_plaintext(tp_conn *c, uint64_t now, const uint8_t *pt, size_t len);

#endif
