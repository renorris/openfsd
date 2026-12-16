/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer-to-peer rules. See p2p.h and docs/p2p.md. */
#include "v2/p2p.h"

#include <string.h>

#include "v2/state.h"

static int group_ok(uint8_t mode, slice mine, slice theirs)
{
    if (mode != V2_P2P_GROUP)
        return 1;
    return mine.n > 0 && mine.n == theirs.n && memcmp(mine.p, theirs.p, mine.n) == 0;
}

int v2_p2p_pair_allowed(uint8_t mode_a, slice group_a, uint8_t mode_b, slice group_b)
{
    if (mode_a == V2_P2P_OFF || mode_b == V2_P2P_OFF || mode_a > V2_P2P_NEARBY || mode_b > V2_P2P_NEARBY)
        return 0;
    return group_ok(mode_a, group_a, group_b) && group_ok(mode_b, group_b, group_a);
}

int v2_ticket_signed_len(const uint8_t *p, size_t n, size_t *len)
{
    v2_msg m;
    if (v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK || m.type != V2_MSG_PEER_TICKET ||
        m.u.ticket.sig.n != V2_SIG_LEN)
        return -1;
    /* sig is the last field: only extension bytes may follow it. */
    if (n < m.ext.n + V2_SIG_LEN)
        return -1;
    *len = n - m.ext.n - V2_SIG_LEN;
    return 0;
}

int v2_p2p_state_check(const uint8_t *p, size_t n)
{
    v2_state_reader r;
    v2_state_rec rec;
    int k, count = 0;
    if (v2_state_open(&r, p, n) != 0)
        return -1;
    while ((k = v2_state_next(&r, &rec)) == 1) {
        if (rec.handle != 0 || rec.delta)
            return -1;
        count++;
    }
    return k < 0 || count == 0 ? -1 : count;
}
