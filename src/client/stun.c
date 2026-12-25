/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STUN Binding. See stun.h. */
#include "client/stun.h"

#include <string.h>

#define HDR 20u
#define T_REQUEST 0x0001u
#define T_SUCCESS 0x0101u
#define A_MAPPED 0x0001u
#define A_XOR_MAPPED 0x0020u

static const uint8_t cookie[4] = {0x21, 0x12, 0xA4, 0x42};

static unsigned get16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }

void stun_write_request(uint8_t out[STUN_REQUEST_LEN], const uint8_t txid[STUN_TXID_LEN])
{
    memset(out, 0, STUN_REQUEST_LEN);
    out[1] = T_REQUEST;
    memcpy(out + 4, cookie, sizeof cookie);
    memcpy(out + 8, txid, STUN_TXID_LEN);
}

int stun_read_response(const uint8_t *p, size_t n, uint8_t txid[STUN_TXID_LEN], uint8_t *family, uint8_t ip[16],
                       uint16_t *port)
{
    size_t off = HDR;
    int found = 0;
    if (n < HDR || get16(p) != T_SUCCESS || memcmp(p + 4, cookie, sizeof cookie) != 0 || get16(p + 2) != n - HDR)
        return 0;
    while (n - off >= 4u) {
        unsigned type = get16(p + off), len = get16(p + off + 2u);
        const uint8_t *v = p + off + 4u;
        size_t left = n - off - 4u, i;
        if (len > left)
            return 0;
        if (type == A_XOR_MAPPED || (type == A_MAPPED && !found)) {
            int x = type == A_XOR_MAPPED;
            size_t ipn = len >= 4u ? (v[1] == 1 ? 4u : v[1] == 2 ? 16u : 0u) : 0u;
            if (ipn == 0 || len != 4u + ipn)
                return 0;
            memset(ip, 0, 16);
            /* The mask is the cookie and the transaction id, which follow
             * each other in the header. */
            for (i = 0; i < ipn; i++)
                ip[i] = (uint8_t)(x ? v[4u + i] ^ p[4u + i] : v[4u + i]);
            *family = ipn == 4u ? 4 : 6;
            *port = (uint16_t)(get16(v + 2) ^ (x ? 0x2112u : 0u));
            found = 1;
            if (x)
                break;
        }
        len = (len + 3u) & ~3u;
        if (len > left)
            break;
        off += 4u + len;
    }
    if (!found)
        return 0;
    memcpy(txid, p + 8, STUN_TXID_LEN);
    return 1;
}
