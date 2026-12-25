/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STUN Binding (RFC 8489), the client's side of it: "which address do you
 * see me at?", asked of public STUN servers (stun_servers.c). openfsd servers
 * take no part in it. Who uses the answers: nat.h.
 *
 * PURE: no I/O, no globals, no allocation.
 *
 * STUN and v2 share the client's socket: the top two bits of a STUN message
 * are 0, those of a v2 packet never are. */
#ifndef OPENFSD_CLIENT_STUN_H
#define OPENFSD_CLIENT_STUN_H

#include <stddef.h>
#include <stdint.h>

#define STUN_TXID_LEN 12u
#define STUN_REQUEST_LEN 20u

/* host:port each, sorted (tools/stun-servers.py). */
extern const char *const stun_servers[];
extern const size_t stun_nservers;

/* A Binding request without attributes: it says nothing about who asks. */
void stun_write_request(uint8_t out[STUN_REQUEST_LEN], const uint8_t txid[STUN_TXID_LEN]);
/* 1 and the address (ip: 16 bytes, IPv4 in the first 4, rest zero) if p is
 * a Binding success response with an XOR-MAPPED-ADDRESS (or, from an old
 * server, only a MAPPED-ADDRESS); else 0. */
int stun_read_response(const uint8_t *p, size_t n, uint8_t txid[STUN_TXID_LEN], uint8_t *family, uint8_t ip[16],
                       uint16_t *port);

#endif
