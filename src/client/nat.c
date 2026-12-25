/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The NAT check. See nat.h. */
#include "client/nat.h"

#include <string.h>

#include "crypto/crypto.h"

/* After each round of requests: how long until the next, or the verdict. */
static const uint32_t wait_us[] = {250000u, 500000u, 750000u};
#define TRIES (sizeof wait_us / sizeof wait_us[0])

void nat_start(nat_check *k, const tp_addr *targets, size_t n, uint64_t now, nat_random_fn rnd, void *ud)
{
    size_t i;
    memset(k, 0, sizeof *k);
    for (i = 0; i < n && k->n < NAT_TARGETS; i++) {
        nat_probe *p = &k->pr[k->n++];
        p->to = targets[i];
        /* Unguessable: only who gets the request can answer it. */
        rnd(ud, p->txid, sizeof p->txid);
    }
    k->next = now;
    k->running = k->n > 0;
}

static void finish(nat_check *k)
{
    const tp_addr *best = NULL;
    unsigned i, j, most = 0;
    k->running = 0;
    for (i = 0; i < k->n; i++) {
        unsigned same = 0;
        if (!k->pr[i].answered)
            continue;
        k->answers++;
        for (j = 0; j < k->n; j++)
            same += k->pr[j].answered && tp_addr_eq(&k->pr[i].seen, &k->pr[j].seen);
        /* Of equals the last: the newest mapping of a hard NAT. */
        if (same >= most) {
            most = same;
            best = &k->pr[i].seen;
        }
    }
    if (best != NULL)
        k->mapped = *best;
    /* Most must agree, not all: one server may be wrong, and these are
     * strangers' servers. */
    if (k->answers >= 2u)
        k->kind = most * 2u > k->answers ? NAT_EASY : NAT_HARD;
}

uint64_t nat_poll(nat_check *k, tp_endpoint *ep, uint64_t now)
{
    unsigned i;
    if (!k->running)
        return UINT64_MAX;
    if (now < k->next)
        return k->next;
    if (k->tries >= TRIES) {
        finish(k);
        return UINT64_MAX;
    }
    for (i = 0; i < k->n; i++) {
        uint8_t req[STUN_REQUEST_LEN];
        if (k->pr[i].answered)
            continue;
        stun_write_request(req, k->pr[i].txid);
        (void)tp_endpoint_send_raw(ep, &k->pr[i].to, req, sizeof req);
    }
    k->next = now + wait_us[k->tries++];
    return k->next;
}

int nat_answer(nat_check *k, const tp_addr *from, const uint8_t *data, size_t len)
{
    uint8_t txid[STUN_TXID_LEN];
    tp_addr seen;
    unsigned i, open = 0;
    int mine = 0;
    memset(&seen, 0, sizeof seen);
    if (!k->running || !stun_read_response(data, len, txid, &seen.family, seen.ip, &seen.port))
        return 0;
    for (i = 0; i < k->n; i++) {
        nat_probe *p = &k->pr[i];
        if (!p->answered && k->tries > 0 && tp_addr_eq(&p->to, from) && crypto_ct_equal(p->txid, txid, sizeof txid)) {
            p->answered = 1;
            p->seen = seen;
            mine = 1;
        }
        open += !p->answered;
    }
    if (mine && open == 0)
        finish(k);
    return mine;
}
