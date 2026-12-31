/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server-vetted peer to peer (docs/p2p.md), loop thread only.
 *
 * Two halves with a narrow seam between them, so they can run on different
 * nodes once the edge/core split lands:
 *
 *   core  (ticket authority): users' choices, device keys, blocks, standing,
 *         the peer cap and range rules; issues, renews and revokes tickets
 *         and signs them with the token-signing keys (cfg.token_keys: a
 *         cluster's replicated keys, so any node verifies them);
 *   edge  (rendezvous): knows each session's reflexive address (what its
 *         transport sees) and the local candidates the client reported; it
 *         releases a session's addresses to exactly one place, the other
 *         party of a ticket whose signature, validity and parties it checked
 *         itself (p2p_edge_release). It also carries the peer status that
 *         keeps a direct peer out of the sender's Demand, and the spot check.
 *
 * Relay fallback needs no code of its own: a pair without a direct path is
 * served by the edge's normal state path, exactly as without P2P.
 */
#ifndef OPENFSD_V2SRV_P2P_H
#define OPENFSD_V2SRV_P2P_H

#include "v2srv/internal.h"

#define V2S_P2P_MAX_PEERS 16u  /* hard cap; cfg.p2p_peer_cap (default 8) is at most this */
#define V2S_P2P_MAX_LOCAL 3u   /* reported local candidates kept per session */
#define V2S_P2P_MAX_BLOCKS 256u

/* ---- tickets (pure; tests use them directly) ----
 * A ticket is a PEER_TICKET message signed with Ed25519 by a key derived
 * from a token-signing key: seed = BLAKE2b(key = token key, "openfsd p2p
 * ticket key v1"). The newest token key signs; any current one verifies, so
 * a ticket verifies on every node that shares the keys. The signature covers
 * the whole encoded message except the signature itself. */
#define V2S_TICKET_SKEW_S 5u   /* clock skew allowed before not_before */
void v2s_ticket_key(const uint8_t token_key[32], uint8_t pub[32], uint8_t sec[64]);
/* Encode m (a PEER_TICKET; its sig is ignored) into out and sign it; m's sig
 * then points into out. 0 or -1. */
int v2s_ticket_sign(const uint8_t sec[64], v2_msg *m, buf *out);
/* Verify encoded ticket bytes at Unix time now_s against any of pubs: the
 * signature, validity, parties (a < b) and allowed types (STATE only). 0 and
 * the decoded ticket in out, or -1. */
int v2s_ticket_verify(const uint8_t (*pubs)[32], size_t npubs, uint32_t now_s, const uint8_t *p, size_t n,
                      v2_msg *out);

int v2s_p2p_init(v2srv *v);
void v2s_p2p_free(v2srv *v);

/* Session lifecycle (server.c). */
void v2s_p2p_established(v2s_sess *s, const uint8_t *remote_static, const tp_addr *addr);
void v2s_p2p_address(v2s_sess *s, const tp_addr *addr);
/* The client's transport static key on this connection (NULL: unknown). */
const uint8_t *v2s_p2p_conn_key(const v2s_sess *s);
void v2s_p2p_online(v2s_sess *s);
/* A resume took over old: the client's transport key and address are the
 * new connection's (fresh), so everything P2P starts over. */
void v2s_p2p_takeover(v2s_sess *old, v2s_sess *fresh);
void v2s_p2p_leave(v2s_sess *s);
/* The session proved possession of a device key registered to its account
 * (LOGIN auth 3, or DEVICE_KEY_REGISTER accepted: devkey.c). Peer to peer
 * needs one. */
void v2s_p2p_device_ok(v2s_sess *s, const uint8_t pub[32]);
int v2s_p2p_device(const v2s_sess *s, uint8_t pub[32]); /* 0: it has registered none */
void v2s_p2p_sess_free(v2s_sess *s);

/* 1 if the message was a P2P message (handled here). route.c. */
int v2s_p2p_on_message(v2s_sess *s, const v2_msg *m);

/* After every interest pass (range rules, new tickets) and every second
 * (renewal, expiry). */
void v2s_p2p_pass(v2srv *v);
void v2s_p2p_housekeep(v2srv *v);

void v2s_p2p_stats(const v2srv *v, v2srv_stats *out);

#endif
