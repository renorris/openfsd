/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Modern primitives for the v2 transport: ChaCha20-Poly1305, X25519,
 * Ed25519, BLAKE2b. Thin wrappers over the vendored Monocypher
 * (third_party/monocypher); nothing else in openfsd includes its headers.
 *
 * Every function is pure, allocation-free and safe on any input bytes. Pointers
 * with a zero length may be NULL. Secret intermediates are wiped before
 * returning. See docs/crypto.md for the constant-time notes.
 */
#ifndef OPENFSD_CRYPTO_AEAD_H
#define OPENFSD_CRYPTO_AEAD_H

#include <stddef.h>
#include <stdint.h>

#define AEAD_KEY_LEN 32
#define AEAD_TAG_LEN 16
#define AEAD_NONCE_LEN 12
#define X25519_LEN 32
#define ED25519_PUB_LEN 32
#define ED25519_SECRET_LEN 64 /* seed || public key, as Monocypher and libsodium store it */
#define ED25519_SEED_LEN 32
#define ED25519_SIG_LEN 64
#define BLAKE2B_MAX_LEN 64     /* longest digest and longest key */
#define COOKIE_MAC_LEN 16
#define COOKIE_KEY_LEN 32

/* ---- ChaCha20-Poly1305 (RFC 8439) ---------------------------------------- */

/* 96-bit nonce = 4 zero bytes || 64-bit little-endian n (Noise ChaChaPoly).
 * ct may equal pt (in place); otherwise they must not overlap. */
void aead_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_len,
               const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]);
/* 0 ok, -1 forged. The tag is checked before anything is decrypted; on -1
 * the len bytes at pt are wiped (in place: the ciphertext is destroyed). */
int aead_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_len,
              const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt);

/* The same with an arbitrary 12-byte nonce (RFC 8439 section 2.8). For test
 * vectors and protocols that build their own nonces. */
void aead_seal_ietf(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *ad, size_t ad_len,
                    const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]);
int aead_open_ietf(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *ad, size_t ad_len,
                   const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt);

/* ---- many messages at once ------------------------------------------------ */

/* aead_seal and aead_open for a batch of messages, each with its own key,
 * packet number and length: one voice frame to many listeners, or what one
 * read of a socket brought. Results are byte for byte those of the
 * single calls. Where the processor has the vector instructions
 * (core/cpu.h) the ChaCha20 blocks of all messages share the vectors, which
 * takes a fraction of the time; elsewhere this is a loop over the single
 * calls. Any number of jobs; nothing is allocated, but the vector code uses
 * about 16 KB of stack.
 *
 * A job's ct may equal its pt. Apart from that no job's output may overlap
 * anything another job of the batch reads or writes; what is only read (a
 * key, the plaintext of a frame that goes to everyone) may be shared. */
typedef struct {
    const uint8_t *key; /* 32 bytes */
    uint64_t n;
    const uint8_t *ad;
    size_t ad_len;
    const uint8_t *pt; /* what is read: plaintext to seal, ciphertext to open */
    size_t len;
    uint8_t *ct;  /* what is written: ciphertext when sealing, plaintext when opening */
    uint8_t *tag; /* 16 bytes: written when sealing, only read when opening */
} aead_job;

void aead_seal_many(const aead_job *job, size_t njobs);
/* ok[i] = 1, or 0 when job i is forged; its len bytes at ct are wiped then.
 * One forged message does not affect the others. No message is decrypted
 * before its tag was checked. */
void aead_open_many(const aead_job *job, size_t njobs, uint8_t *ok);

/* ---- X25519 (RFC 7748) --------------------------------------------------- */

/* Any 32 bytes are a valid private key (clamped internally). */
void x25519_public(uint8_t pub[32], const uint8_t priv[32]);
/* 0 ok; -1 (shared wiped) if the result is all zero, i.e. pub is a
 * low-order point (RFC 7748 section 6.1). */
int x25519_shared(uint8_t shared[32], const uint8_t priv[32], const uint8_t pub[32]);

/* ---- Ed25519 (RFC 8032, pure, SHA-512) ----------------------------------- */

/* secret = seed || pub. The seed is not modified. */
void ed25519_keypair(uint8_t pub[32], uint8_t secret[64], const uint8_t seed[32]);
void ed25519_sign(uint8_t sig[64], const uint8_t secret[64], const uint8_t *msg, size_t len);
/* 0 ok, -1 bad signature, non-canonical S, or a public key that does not
 * decode. Cofactorless check; small-order keys are not rejected (see docs). */
int ed25519_verify(const uint8_t sig[64], const uint8_t pub[32], const uint8_t *msg, size_t len);

/* ---- BLAKE2b (RFC 7693) -------------------------------------------------- */

/* out_len 1..64, key_len 0..64 (0 = unkeyed). Out-of-range lengths are a
 * programming error: asserted, and out is zeroed if asserts are off. */
void blake2b(uint8_t *out, size_t out_len, const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len);

/* Unkeyed BLAKE2b-512 of a || b (Noise MixHash). out may alias a or b. */
void blake2b_cat(uint8_t out[64], const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len);

/* HMAC (RFC 2104) over BLAKE2b-512, block size 128, as Noise defines it.
 * Keys longer than 128 bytes are hashed first. The _cat form MACs a || b.
 * out may alias any input. */
void hmac_blake2b(uint8_t out[64], const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len);
void hmac_blake2b_cat(uint8_t out[64], const uint8_t *key, size_t key_len, const uint8_t *a, size_t a_len,
                      const uint8_t *b, size_t b_len);

/* Stateless-cookie MAC: keyed BLAKE2b with a 16-byte digest. */
void cookie_mac(uint8_t out[16], const uint8_t key[32], const uint8_t *data, size_t len);

/* ---- helpers ------------------------------------------------------------- */

/* Overwrite n bytes with zeros in a way the compiler cannot elide. */
void crypto_wipe_mem(void *p, size_t n);
/* 1 if equal. Time depends only on n. */
int crypto_ct_equal(const void *a, const void *b, size_t n);

#endif
