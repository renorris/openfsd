/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Wrappers over the vendored Monocypher 4.0.3. The only file that includes
 * its headers. Each wrapper adds what our API promises on top of Monocypher:
 * Noise's nonce layout, the all-zero X25519 check, a const Ed25519 seed,
 * HMAC-BLAKE2b, and NULL-safe zero-length buffers.
 *
 * Nothing here branches on or indexes by secret data; see docs/crypto.md. */
#include "crypto/aead.h"

#include <assert.h>
#include <string.h>

#include "monocypher.h"
#include "optional/monocypher-ed25519.h"

/* Monocypher loops over (pointer, size) pairs; with size 0 it never reads, but
 * arithmetic on a NULL pointer is still undefined, so hand it a real address. */
static const uint8_t EMPTY[1] = {0};

static const uint8_t *nz(const uint8_t *p) { return p ? p : EMPTY; }

void crypto_wipe_mem(void *p, size_t n)
{
    if (p != NULL && n > 0)
        crypto_wipe(p, n);
}

int crypto_ct_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    unsigned d = 0;
    size_t i;
    for (i = 0; i < n; i++)
        d |= (unsigned)(x[i] ^ y[i]);
    /* d is 0..255; d - 1 wraps to all ones only when d == 0. */
    return (int)(((d - 1u) >> 8) & 1u);
}

/* ---- ChaCha20-Poly1305 ---------------------------------------------------- */

static void noise_nonce(uint8_t nonce[12], uint64_t n)
{
    int i;
    memset(nonce, 0, 4);
    for (i = 0; i < 8; i++)
        nonce[4 + i] = (uint8_t)(n >> (8 * i));
}

void aead_seal_ietf(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *ad, size_t ad_len,
                    const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16])
{
    crypto_aead_ctx ctx;
    uint8_t none[1];
    /* One message per context: the rekeying Monocypher does after a message
     * is discarded with the context, so this is plain RFC 8439. Its first
     * block counter is the nonce's first word << 32, which with the 64-bit
     * block counter equals RFC 8439's 32-bit counter and 96-bit nonce for any
     * message under 256 GiB. */
    crypto_aead_init_ietf(&ctx, key, nonce);
    crypto_aead_write(&ctx, len ? ct : none, tag, nz(ad), ad_len, nz(pt), len);
    crypto_wipe(&ctx, sizeof ctx);
}

int aead_open_ietf(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *ad, size_t ad_len,
                   const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt)
{
    crypto_aead_ctx ctx;
    uint8_t none[1];
    int r;
    crypto_aead_init_ietf(&ctx, key, nonce);
    /* Monocypher computes the tag over the ciphertext and compares it in
     * constant time before it decrypts anything, so in place is safe. */
    r = crypto_aead_read(&ctx, len ? pt : none, tag, nz(ad), ad_len, nz(ct), len);
    crypto_wipe(&ctx, sizeof ctx);
    if (r != 0) {
        crypto_wipe_mem(pt, len);
        return -1;
    }
    return 0;
}

void aead_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_len, const uint8_t *pt, size_t len,
               uint8_t *ct, uint8_t tag[16])
{
    uint8_t nonce[12];
    noise_nonce(nonce, n);
    aead_seal_ietf(key, nonce, ad, ad_len, pt, len, ct, tag);
}

int aead_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_len, const uint8_t *ct, size_t len,
              const uint8_t tag[16], uint8_t *pt)
{
    uint8_t nonce[12];
    noise_nonce(nonce, n);
    return aead_open_ietf(key, nonce, ad, ad_len, ct, len, tag, pt);
}

/* ---- X25519 --------------------------------------------------------------- */

void x25519_public(uint8_t pub[32], const uint8_t priv[32])
{
    crypto_x25519_public_key(pub, priv);
}

int x25519_shared(uint8_t shared[32], const uint8_t priv[32], const uint8_t pub[32])
{
    static const uint8_t zero[32] = {0};
    crypto_x25519(shared, priv, pub);
    /* Whether the result is zero depends only on pub (a low-order point),
     * so this branch reveals nothing about priv. */
    if (crypto_ct_equal(shared, zero, 32)) {
        crypto_wipe(shared, 32);
        return -1;
    }
    return 0;
}

/* ---- Ed25519 -------------------------------------------------------------- */

void ed25519_keypair(uint8_t pub[32], uint8_t secret[64], const uint8_t seed[32])
{
    uint8_t s[32];
    memcpy(s, seed, 32); /* Monocypher wipes the seed it is given */
    crypto_ed25519_key_pair(secret, pub, s);
    crypto_wipe(s, sizeof s);
}

void ed25519_sign(uint8_t sig[64], const uint8_t secret[64], const uint8_t *msg, size_t len)
{
    crypto_ed25519_sign(sig, secret, nz(msg), len);
}

int ed25519_verify(const uint8_t sig[64], const uint8_t pub[32], const uint8_t *msg, size_t len)
{
    return crypto_ed25519_check(sig, pub, nz(msg), len) == 0 ? 0 : -1;
}

/* ---- BLAKE2b and HMAC-BLAKE2b ---------------------------------------------- */

void blake2b(uint8_t *out, size_t out_len, const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len)
{
    assert(out_len >= 1 && out_len <= BLAKE2B_MAX_LEN && key_len <= BLAKE2B_MAX_LEN);
    if (out_len < 1 || out_len > BLAKE2B_MAX_LEN || key_len > BLAKE2B_MAX_LEN) {
        if (out != NULL && out_len > 0)
            memset(out, 0, out_len);
        return;
    }
    crypto_blake2b_keyed(out, out_len, nz(key), key_len, nz(msg), len);
}

void blake2b_cat(uint8_t out[64], const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len)
{
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, nz(a), a_len);
    crypto_blake2b_update(&c, nz(b), b_len);
    crypto_blake2b_final(&c, out); /* wipes c */
}

#define HMAC_BLOCK 128

void hmac_blake2b_cat(uint8_t out[64], const uint8_t *key, size_t key_len, const uint8_t *a, size_t a_len,
                      const uint8_t *b, size_t b_len)
{
    uint8_t pad[HMAC_BLOCK], inner[64];
    crypto_blake2b_ctx c;
    size_t i;

    memset(pad, 0, sizeof pad);
    if (key_len > HMAC_BLOCK)
        crypto_blake2b(pad, 64, nz(key), key_len);
    else if (key_len > 0)
        memcpy(pad, key, key_len);

    for (i = 0; i < HMAC_BLOCK; i++)
        pad[i] ^= 0x36;
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, pad, HMAC_BLOCK);
    crypto_blake2b_update(&c, nz(a), a_len);
    crypto_blake2b_update(&c, nz(b), b_len);
    crypto_blake2b_final(&c, inner);

    for (i = 0; i < HMAC_BLOCK; i++)
        pad[i] ^= 0x36 ^ 0x5c;
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, pad, HMAC_BLOCK);
    crypto_blake2b_update(&c, inner, sizeof inner);
    crypto_blake2b_final(&c, out);

    crypto_wipe(pad, sizeof pad);
    crypto_wipe(inner, sizeof inner);
}

void hmac_blake2b(uint8_t out[64], const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len)
{
    hmac_blake2b_cat(out, key, key_len, msg, len, NULL, 0);
}

void cookie_mac(uint8_t out[16], const uint8_t key[32], const uint8_t *data, size_t len)
{
    crypto_blake2b_keyed(out, COOKIE_MAC_LEN, key, COOKIE_KEY_LEN, nz(data), len);
}
