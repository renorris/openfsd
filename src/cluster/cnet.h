/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Cluster messages over the v2 transport: framing, the connection hello,
 * and the operator's peer list. Pure: no I/O, no clocks.
 *
 * Members talk over v2 transport connections (Noise IK, pinned keys): each
 * node opens one connection to every other member it knows and accepts
 * theirs, and sends on whichever of the two heard from the peer last. A
 * cluster message is a kind byte and a payload of up to CNET_MAX_MSG bytes;
 * the transport's reliable messages are at most TP_MAX_MESSAGE bytes, so a
 * cluster message travels as consecutive fragments of one stream:
 *
 *     u8 kind | 0x80 if more fragments follow, then up to
 *     TP_MAX_MESSAGE - 1 bytes of the payload
 *
 * The hello (Noise message 1 payload) says who is connecting:
 *
 *     "OFCL" u8 version(1) u8 kind(1 peer, 2 admin) u64 node id (LE)
 *     u8 n, n bytes of cluster id
 *
 * A server accepts a peer only if the cluster id matches and the Noise
 * static key is the one its directory pins for that node id; an admin
 * connection (the `openfsd cluster` command, drill drivers) only if its key
 * is a member's or an operator-listed admin key.
 */
#ifndef OPENFSD_CLUSTER_CNET_H
#define OPENFSD_CLUSTER_CNET_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "transport/transport.h"

#define CNET_MAX_MSG ((size_t)17 << 20)
#define CNET_FRAG (TP_MAX_MESSAGE - 1u)
#define CNET_CLUSTER_ID_MAX 64u
#define CNET_HOST_MAX 100u

enum {
    CNET_RAFT = 1,      /* a Raft message (raft_wire.c) */
    CNET_FWD_REQ,       /* follower -> leader: u64 request id, operation record */
    CNET_FWD_RESP,      /* leader -> follower: u64 request id, i64 status, result */
    CNET_DIR,           /* leader -> members: the directory, for witnesses (no state machine) */
    CNET_ADMIN_REQ,     /* admin -> node: u64 request id, u8 command, arguments */
    CNET_ADMIN_RESP,    /* node -> admin: u64 request id, i64 status, payload */
    CNET_KIND_MAX = CNET_ADMIN_RESP
};

enum { CNET_HELLO_PEER = 1, CNET_HELLO_ADMIN = 2 };

/* Admin commands (CNET_ADMIN_REQ: u64 request id, u8 command, arguments;
 * the answer: u64 request id, i64 status (0 ok, GROUP_* codes), payload).
 * Integers little-endian, text as u32 length + bytes. */
enum {
    CNET_ADM_STATUS = 1,  /* -> JSON (group_status_json) */
    CNET_ADM_ADD,         /* text peer "id@ip:port#key/role" -> nothing */
    CNET_ADM_REMOVE,      /* u64 id -> nothing */
    CNET_ADM_TRANSFER,    /* u64 to -> text; GROUP_ENOTLEADER: u64 leader id */
    CNET_ADM_ROTATE_KEY,  /* -> nothing */
    /* Drills (tests/cluster): an audit row "drill.write" with detail
     * "d<seq>", proposed with the caller's (origin, seq) so a retry at any
     * node applies once. -> i64 audit id */
    CNET_ADM_DRILL_WRITE, /* u64 origin, u64 seq */
    /* u8 local (1: this node's copy as is; 0: linearizable), i64 after id
     * -> u32 n, i64 last id scanned, n x (i64 id, u64 seq) */
    CNET_ADM_DRILL_SCAN,
    CNET_ADM_DIGEST       /* u8 local -> JSON {"applied":N,"<table>":"<rows>:<sha256>",...} */
};

#define CNET_VERSION_MAX 40u

/* The hello a connection opens with (and, from the accepting side, its
 * reply). After the cluster id it may carry the sender's compatibility
 * levels and version (core/compat.h): encoded when compat or version is set.
 * Releases before levels refuse a hello longer than the cluster id, so a
 * connection opens with the short form and the reply carries them. A hello
 * without them counts as level 1. Fields appended later are skipped, never
 * refused: a newer peer may say more. */
typedef struct {
    int kind;
    uint64_t node_id;
    char cluster[CNET_CLUSTER_ID_MAX + 1];
    int compat, compat_min;            /* 0: not said (a release before levels: 1) */
    char version[CNET_VERSION_MAX + 1]; /* "" if not said */
} cnet_hello;

/* Returns the length, 0 if the cluster id is too long or cap too small. */
size_t cnet_hello_encode(const cnet_hello *h, uint8_t *out, size_t cap);
int cnet_hello_decode(const uint8_t *p, size_t n, cnet_hello *h);

/* Queue one cluster message on an established connection, all fragments or
 * none. room is the number of bytes the connection's reliable buffer may
 * still take (the caller knows its configured limit). 0 queued, -1 not. */
int cnet_send(tp_conn *c, int kind, const void *p, size_t n, size_t room);

/* Reassembly of one connection's messages. */
typedef struct {
    buf b;
    int kind; /* 0 while no message is in progress */
    int done;
} cnet_rx;

void cnet_rx_init(cnet_rx *r);
void cnet_rx_free(cnet_rx *r);
/* Feed one transport message. 1: a whole message is in r->b with r->kind
 * (valid until the next feed); 0: more fragments needed; -1: a protocol
 * error (the connection should be closed). */
int cnet_rx_feed(cnet_rx *r, const uint8_t *p, size_t n);

/* ---- peer lists ---- */

enum { CNET_ROLE_VOTER = 1, CNET_ROLE_WITNESS = 2, CNET_ROLE_SPARE = 3 };

typedef struct {
    uint64_t id;
    int role;
    char host[CNET_HOST_MAX + 1]; /* numeric IPv4 or IPv6 (no brackets) */
    uint16_t port;
    uint8_t pub[32];
} cnet_peer;

/* "id@host:port#key[/voter|/witness|/spare]" entries separated by commas
 * (IPv6 hosts in brackets). 0 ok, -1 malformed (err says why). */
int cnet_parse_peers(const char *spec, cnet_peer *out, size_t cap, size_t *n, char *err, size_t err_cap);
int cnet_parse_peer(const char *spec, size_t len, cnet_peer *out);
/* "host:port" or "[v6]:port" (numeric) into an address. 0 ok. */
int cnet_parse_hostport(const char *s, size_t len, char *host, size_t host_cap, uint16_t *port);
int cnet_addr(const char *host, uint16_t port, tp_addr *out);
/* "host:port" / "[v6]:port" text. */
void cnet_format_hostport(const char *host, uint16_t port, char *out, size_t cap);
const char *cnet_role_name(int role);
int cnet_role_parse(const char *s, size_t n);

#endif
