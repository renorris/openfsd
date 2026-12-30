/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Hashes, MACs, encodings, randomness and bcrypt.
 *
 * Everything except crypto_random() is pure and deterministic. None of it
 * allocates. Constant-time comparison is provided for secrets.
 */
#ifndef OPENFSD_CRYPTO_H
#define OPENFSD_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

/* ---- MD5 (RFC 1321): used only by VATSIM client authentication ---------- */

typedef struct {
    uint32_t state[4];
    uint64_t bytes;
    unsigned char block[64];
} md5_ctx;

void md5_init(md5_ctx *c);
void md5_update(md5_ctx *c, const void *data, size_t n);
void md5_final(md5_ctx *c, unsigned char out[16]);
void md5(const void *data, size_t n, unsigned char out[16]);

/* ---- SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104) -------------------- */

typedef struct {
    uint32_t state[8];
    uint64_t bytes;
    unsigned char block[64];
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t n);
void sha256_final(sha256_ctx *c, unsigned char out[32]);
void sha256(const void *data, size_t n, unsigned char out[32]);
void hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len,
                 unsigned char out[32]);

/* ---- encodings ----------------------------------------------------------- */

/* Lowercase hex. `out` must hold 2*n bytes; no NUL is written. */
void hex_encode(const unsigned char *in, size_t n, char *out);

/* Base64 (RFC 4648). url=1 selects the URL-safe alphabet and omits padding.
 * Encoded length for n bytes: base64_encoded_len(n, url). */
size_t base64_encoded_len(size_t n, int url);
size_t base64_encode(const unsigned char *in, size_t n, char *out, int url);
/* Decodes standard or URL alphabet, with or without padding. Returns the
 * decoded length, or (size_t)-1 on malformed input or if out_cap is too small. */
size_t base64_decode(slice in, unsigned char *out, size_t out_cap);

/* ---- misc ---------------------------------------------------------------- */

/* 1 if equal. Runs in time independent of where the inputs differ. */
int crypto_equal(const void *a, const void *b, size_t n);
/* Fill with cryptographically secure random bytes from the OS. 0 on success. */
int crypto_random(void *out, size_t n);

/* ---- bcrypt -------------------------------------------------------------- */

#define BCRYPT_HASH_LEN 60   /* "$2b$10$" + 22 salt + 31 hash */
#define BCRYPT_DEFAULT_COST 10
/* bcrypt_verify refuses stored hashes above this cost. Each step doubles the
 * work: cost 16 is ~2.5 s, cost 31 would be ~a day per login attempt, so a
 * planted or imported hash could pin every worker thread. */
#define BCRYPT_MAX_VERIFY_COST 16
#define BCRYPT_KEY_LEN 72

/* All that bcrypt takes from a password: its bytes and a NUL, over and over
 * until there are 72. Every hash here is computed from this and nothing else
 * of the password, so two passwords with the same key fit the same hashes: a
 * long one and its first 72 bytes, or "ab" and "ab", NUL, "ab". */
void bcrypt_key(slice password, unsigned char key[BCRYPT_KEY_LEN]);

/* Hash `password` with a fresh random salt. Writes a NUL-terminated
 * "$2b$<cost>$..." string into out[BCRYPT_HASH_LEN + 1]. 0 on success. */
int bcrypt_hash(slice password, int cost, char out[BCRYPT_HASH_LEN + 1]);
/* Hash with a given 16-byte salt and version letter ('a', 'b' or 'y'). */
int bcrypt_hash_with_salt(slice password, int cost, const unsigned char salt[16], char minor,
                          char out[BCRYPT_HASH_LEN + 1]);
/* 1 if `password` matches a $2a$/$2b$/$2y$ hash; 0 otherwise, if the hash is
 * malformed, or if its cost exceeds BCRYPT_MAX_VERIFY_COST. Passwords longer
 * than 72 bytes are truncated, as every bcrypt implementation does. */
int bcrypt_verify(slice password, slice hash);
/* Cost field of a well-formed bcrypt hash, or -1. */
int bcrypt_cost(slice hash);

/* ---- VATSIM client authentication (challenge/response) ------------------ */

typedef struct {
    unsigned char init[16];
    unsigned char curr[16];
    uint16_t client_id;
} vatsim_auth;

/* Whether the server knows the shared key for a client id ($ID field 2, hex). */
int vatsim_auth_known_client(uint16_t client_id);
/* Seed from the client's initial challenge ($ID field 8). 0 ok, -1 unknown client. */
int vatsim_auth_init(vatsim_auth *a, uint16_t client_id, slice initial_challenge);
/* Response to a $ZC challenge: 32 lowercase hex chars (no NUL). Also advances
 * the rolling state, as the client does after each exchange. */
void vatsim_auth_respond(vatsim_auth *a, slice challenge, char out[32]);

#endif
