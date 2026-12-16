/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer-to-peer rules shared by the server and clients (docs/p2p.md):
 * which pairs may peer, the signed part of a peering ticket, and what a
 * STATE datagram between peers may contain.
 *
 * PURE module, like the rest of src/v2/: no I/O, no globals, no allocation.
 * Signing and verifying happen in the callers (src/v2srv/p2p.c,
 * src/client/peer.c), which may use src/crypto/.
 */
#ifndef OPENFSD_V2_P2P_H
#define OPENFSD_V2_P2P_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"
#include "v2/msg.h"

/* The only datagram type a ticket allows today. */
#define V2_P2P_ALLOWED_STATE (1u << V2_DGRAM_STATE)

/* 1 if two users' choices let them peer: neither is off, and a user who
 * chose "my group" only peers with someone who gave the same, non-empty
 * group code (whatever that one's own mode). Nearby x nearby always may.
 * Symmetric. */
int v2_p2p_pair_allowed(uint8_t mode_a, slice group_a, uint8_t mode_b, slice group_b);

/* The signed part of an encoded PEER_TICKET message: the bytes before the
 * sig field (type byte included). 0 and *len, or -1 if p is not a
 * well-formed PEER_TICKET. */
int v2_ticket_signed_len(const uint8_t *p, size_t n, size_t *len);

/* Check a STATE body received from a peer: every record must be a full
 * record of handle 0 (the sender's own aircraft; peers send no deltas and
 * nobody else's state). Returns the number of records, or -1 (malformed, a
 * delta, or another handle: the whole datagram is refused). */
int v2_p2p_state_check(const uint8_t *p, size_t n);

#endif
