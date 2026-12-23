/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* MD5, RFC 1321. Straightforward implementation; not used for anything
 * security-relevant beyond the VATSIM client-auth handshake it is defined by. */
#include "crypto/crypto.h"

#include <string.h>

static uint32_t rol(uint32_t x, unsigned s) { return (x << s) | (x >> (32u - s)); }

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static const uint32_t K[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};

static const unsigned char S[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

static void md5_block(md5_ctx *c, const unsigned char *blk)
{
    uint32_t m[16], a = c->state[0], b = c->state[1], cc = c->state[2], d = c->state[3];
    unsigned i;
    for (i = 0; i < 16; i++)
        m[i] = le32(blk + 4 * i);
    for (i = 0; i < 64; i++) {
        uint32_t f, t;
        unsigned g;
        if (i < 16) {
            f = (b & cc) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & cc);
            g = (5 * i + 1) & 15u;
        } else if (i < 48) {
            f = b ^ cc ^ d;
            g = (3 * i + 5) & 15u;
        } else {
            f = cc ^ (b | ~d);
            g = (7 * i) & 15u;
        }
        t = d;
        d = cc;
        cc = b;
        b = b + rol(a + f + K[i] + m[g], S[i]);
        a = t;
    }
    c->state[0] += a;
    c->state[1] += b;
    c->state[2] += cc;
    c->state[3] += d;
}

void md5_init(md5_ctx *c)
{
    c->state[0] = 0x67452301u;
    c->state[1] = 0xefcdab89u;
    c->state[2] = 0x98badcfeu;
    c->state[3] = 0x10325476u;
    c->bytes = 0;
}

void md5_update(md5_ctx *c, const void *data, size_t n)
{
    const unsigned char *p = data;
    size_t have = (size_t)(c->bytes & 63u);
    c->bytes += n;
    if (have) {
        size_t take = 64u - have < n ? 64u - have : n;
        memcpy(c->block + have, p, take);
        p += take;
        n -= take;
        if (have + take < 64u)
            return;
        md5_block(c, c->block);
    }
    for (; n >= 64u; p += 64, n -= 64u)
        md5_block(c, p);
    memcpy(c->block, p, n);
}

void md5_final(md5_ctx *c, unsigned char out[16])
{
    unsigned char pad[72];
    uint64_t bits = c->bytes * 8u;
    size_t have = (size_t)(c->bytes & 63u), padlen = have < 56u ? 56u - have : 120u - have;
    unsigned i;
    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    for (i = 0; i < 8; i++)
        pad[padlen + i] = (unsigned char)(bits >> (8 * i));
    md5_update(c, pad, padlen + 8u);
    for (i = 0; i < 4; i++) {
        out[4 * i] = (unsigned char)c->state[i];
        out[4 * i + 1] = (unsigned char)(c->state[i] >> 8);
        out[4 * i + 2] = (unsigned char)(c->state[i] >> 16);
        out[4 * i + 3] = (unsigned char)(c->state[i] >> 24);
    }
}

void md5(const void *data, size_t n, unsigned char out[16])
{
    md5_ctx c;
    md5_init(&c);
    md5_update(&c, data, n);
    md5_final(&c, out);
}
