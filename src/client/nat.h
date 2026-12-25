/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What kind of NAT is this client behind? (docs/p2p.md)
 *
 * One socket asks several public STUN servers which address they see it at.
 * The same answer everywhere: the NAT keeps one public port per socket
 * ("easy": a peer can reach that port once both sides have sent). Different
 * ports: a new one per destination ("hard": nobody can know in advance the
 * port a peer will see).
 *
 * No I/O of its own: requests go out through the endpoint, time is passed in. */
#ifndef OPENFSD_CLIENT_NAT_H
#define OPENFSD_CLIENT_NAT_H

#include <stddef.h>
#include <stdint.h>

#include "client/stun.h"
#include "transport/transport.h"

#define NAT_TARGETS 8u

enum { NAT_UNKNOWN, NAT_EASY, NAT_HARD };

typedef struct {
    tp_addr to;
    tp_addr seen; /* the answer */
    uint8_t txid[STUN_TXID_LEN];
    uint8_t answered;
} nat_probe;

typedef struct {
    nat_probe pr[NAT_TARGETS];
    uint8_t n, tries, running;
    uint64_t next;
    /* the result, once not running */
    unsigned answers;
    int kind;       /* NAT_*; UNKNOWN with fewer than two answers */
    tp_addr mapped; /* the public address (hard: the newest seen); family 0: no answer */
} nat_check;

typedef void (*nat_random_fn)(void *ud, void *out, size_t n);

/* Ask these from now on: at most NAT_TARGETS, all through one socket. */
void nat_start(nat_check *k, const tp_addr *targets, size_t n, uint64_t now, nat_random_fn rnd, void *ud);
/* Send what is due. When to call again, UINT64_MAX: not running (any more). */
uint64_t nat_poll(nat_check *k, tp_endpoint *ep, uint64_t now);
/* A datagram that is no v2 packet. 1 if it answered this check. */
int nat_answer(nat_check *k, const tp_addr *from, const uint8_t *data, size_t len);

#endif
