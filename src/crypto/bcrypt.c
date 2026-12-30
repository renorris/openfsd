/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* bcrypt (Provos & Mazières, 1999): EksBlowfish password hashing.
 *
 * Written from the published algorithm. Compatible with OpenBSD $2b$, the
 * $2a$ hashes produced by golang.org/x/crypto/bcrypt (every legacy openfsd
 * deployment), and PHP/Apache $2y$. All three are computed identically:
 * the key is the password bytes plus a terminating NUL, truncated to 72 bytes
 * (bcrypt_key).
 */
#include "crypto/crypto.h"

#include <string.h>

#include "crypto/blowfish_tables.h"

typedef struct {
    uint32_t P[18];
    uint32_t S[4][256];
} blf_ctx;

static uint32_t blf_f(const blf_ctx *c, uint32_t x)
{
    return ((c->S[0][x >> 24] + c->S[1][(x >> 16) & 0xffu]) ^ c->S[2][(x >> 8) & 0xffu]) +
           c->S[3][x & 0xffu];
}

static void blf_encipher(const blf_ctx *c, uint32_t *xl, uint32_t *xr)
{
    uint32_t L = *xl, R = *xr;
    unsigned i;
    L ^= c->P[0];
    for (i = 1; i <= 16; i += 2) {
        R ^= blf_f(c, L) ^ c->P[i];
        L ^= blf_f(c, R) ^ c->P[i + 1];
    }
    *xl = R ^ c->P[17];
    *xr = L;
}

/* Next 32-bit big-endian word from a cyclic byte stream. */
static uint32_t stream_word(const unsigned char *data, size_t len, size_t *pos)
{
    uint32_t w = 0;
    unsigned i;
    for (i = 0; i < 4; i++) {
        w = (w << 8) | data[*pos];
        *pos = (*pos + 1u) % len;
    }
    return w;
}

/* ExpandKey(state, salt, key). salt may be NULL for the "expand0" variant. */
static void blf_expand(blf_ctx *c, const unsigned char *salt, size_t salt_len,
                       const unsigned char *key, size_t key_len)
{
    size_t kpos = 0, spos = 0;
    uint32_t L = 0, R = 0;
    unsigned i, k;
    for (i = 0; i < 18; i++)
        c->P[i] ^= stream_word(key, key_len, &kpos);
    for (i = 0; i < 18; i += 2) {
        if (salt) {
            L ^= stream_word(salt, salt_len, &spos);
            R ^= stream_word(salt, salt_len, &spos);
        }
        blf_encipher(c, &L, &R);
        c->P[i] = L;
        c->P[i + 1] = R;
    }
    for (i = 0; i < 4; i++) {
        for (k = 0; k < 256; k += 2) {
            if (salt) {
                L ^= stream_word(salt, salt_len, &spos);
                R ^= stream_word(salt, salt_len, &spos);
            }
            blf_encipher(c, &L, &R);
            c->S[i][k] = L;
            c->S[i][k + 1] = R;
        }
    }
}

/* bcrypt's own base64 alphabet (not RFC 4648 order). */
static const char BC64[] = "./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";

static size_t bc64_encode(const unsigned char *in, size_t n, char *out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned c1 = in[i++], c2;
        out[o++] = BC64[c1 >> 2];
        c1 = (c1 & 3u) << 4;
        if (i >= n) {
            out[o++] = BC64[c1];
            break;
        }
        c2 = in[i++];
        out[o++] = BC64[c1 | (c2 >> 4)];
        c1 = (c2 & 15u) << 2;
        if (i >= n) {
            out[o++] = BC64[c1];
            break;
        }
        c2 = in[i++];
        out[o++] = BC64[c1 | (c2 >> 6)];
        out[o++] = BC64[c2 & 63u];
    }
    return o;
}

static int bc64_value(char c)
{
    const char *p = c ? strchr(BC64, c) : NULL;
    return p ? (int)(p - BC64) : -1;
}

/* Decode exactly `outlen` bytes. Returns 0 on success. */
static int bc64_decode(const char *in, size_t inlen, unsigned char *out, size_t outlen)
{
    size_t i = 0, o = 0;
    while (o < outlen) {
        int c1, c2, c3, c4;
        if (i + 2u > inlen)
            return -1;
        c1 = bc64_value(in[i]);
        c2 = bc64_value(in[i + 1u]);
        if (c1 < 0 || c2 < 0)
            return -1;
        out[o++] = (unsigned char)((c1 << 2) | ((c2 & 0x30) >> 4));
        if (o >= outlen)
            break;
        if (i + 3u > inlen || (c3 = bc64_value(in[i + 2u])) < 0)
            return -1;
        out[o++] = (unsigned char)(((c2 & 0x0f) << 4) | ((c3 & 0x3c) >> 2));
        if (o >= outlen)
            break;
        if (i + 4u > inlen || (c4 = bc64_value(in[i + 3u])) < 0)
            return -1;
        out[o++] = (unsigned char)(((c3 & 0x03) << 6) | c4);
        i += 4u;
    }
    return 0;
}

void bcrypt_key(slice password, unsigned char key[BCRYPT_KEY_LEN])
{
    size_t n = password.n < BCRYPT_KEY_LEN ? password.n : BCRYPT_KEY_LEN, i;
    if (n)
        memcpy(key, password.p, n);
    if (n < BCRYPT_KEY_LEN)
        key[n++] = 0;
    for (i = n; i < BCRYPT_KEY_LEN; i++)
        key[i] = key[i - n];
}

int bcrypt_hash_with_salt(slice password, int cost, const unsigned char salt[16], char minor,
                          char out[BCRYPT_HASH_LEN + 1])
{
    static const char MAGIC[] = "OrpheanBeholderScryDoubt";
    unsigned char key[BCRYPT_KEY_LEN], ctext_bytes[24];
    uint32_t ctext[6];
    blf_ctx c;
    size_t pos = 0, o;
    uint64_t rounds, r;
    unsigned i, j;

    if (cost < 4 || cost > 31 || (minor != 'a' && minor != 'b' && minor != 'y'))
        return -1;
    bcrypt_key(password, key);

    memcpy(c.P, BLF_INIT_P, sizeof c.P);
    memcpy(c.S, BLF_INIT_S, sizeof c.S);
    blf_expand(&c, salt, 16, key, sizeof key);
    rounds = (uint64_t)1 << cost;
    for (r = 0; r < rounds; r++) {
        blf_expand(&c, NULL, 0, key, sizeof key);
        blf_expand(&c, NULL, 0, salt, 16);
    }

    for (i = 0; i < 6; i++)
        ctext[i] = stream_word((const unsigned char *)MAGIC, 24, &pos);
    for (i = 0; i < 64; i++)
        for (j = 0; j < 6; j += 2)
            blf_encipher(&c, &ctext[j], &ctext[j + 1]);
    for (i = 0; i < 6; i++) {
        ctext_bytes[4 * i] = (unsigned char)(ctext[i] >> 24);
        ctext_bytes[4 * i + 1] = (unsigned char)(ctext[i] >> 16);
        ctext_bytes[4 * i + 2] = (unsigned char)(ctext[i] >> 8);
        ctext_bytes[4 * i + 3] = (unsigned char)ctext[i];
    }

    out[0] = '$';
    out[1] = '2';
    out[2] = minor;
    out[3] = '$';
    out[4] = (char)('0' + cost / 10);
    out[5] = (char)('0' + cost % 10);
    out[6] = '$';
    o = 7u + bc64_encode(salt, 16, out + 7);
    o += bc64_encode(ctext_bytes, 23, out + o);
    out[o] = '\0';

    memset(key, 0, sizeof key);
    memset(&c, 0, sizeof c);
    return o == BCRYPT_HASH_LEN ? 0 : -1;
}

int bcrypt_hash(slice password, int cost, char out[BCRYPT_HASH_LEN + 1])
{
    unsigned char salt[16];
    if (crypto_random(salt, sizeof salt) != 0)
        return -1;
    return bcrypt_hash_with_salt(password, cost, salt, 'b', out);
}

int bcrypt_cost(slice hash)
{
    if (hash.n != BCRYPT_HASH_LEN || hash.p[0] != '$' || hash.p[1] != '2' || hash.p[3] != '$' ||
        hash.p[6] != '$' || hash.p[4] < '0' || hash.p[4] > '3' || hash.p[5] < '0' || hash.p[5] > '9')
        return -1;
    return (hash.p[4] - '0') * 10 + (hash.p[5] - '0');
}

int bcrypt_verify(slice password, slice hash)
{
    unsigned char salt[16];
    char computed[BCRYPT_HASH_LEN + 1];
    int cost = bcrypt_cost(hash);
    if (cost < 0 || cost > BCRYPT_MAX_VERIFY_COST)
        return 0;
    if (bc64_decode(hash.p + 7, 22, salt, 16) != 0)
        return 0;
    if (bcrypt_hash_with_salt(password, cost, salt, hash.p[2], computed) != 0)
        return 0;
    /* Compare only the 31-char checksum. The salt's last character carries 4
     * unused bits; Go (and OpenBSD) accept a hash whose salt sets them, but
     * re-encoding the salt clears them, so a full-string compare would not. */
    return crypto_equal(computed + 29, hash.p + 29, BCRYPT_HASH_LEN - 29);
}
