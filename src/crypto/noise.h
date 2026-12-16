/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Noise IK handshake: Noise_IK_25519_ChaChaPoly_BLAKE2b (Noise rev. 34).
 *
 *   <- s
 *   ...
 *   -> e, es, s, ss
 *   <- e, ee, se
 *
 * The initiator knows the responder's static key in advance; one round trip
 * gives mutual authentication and forward secrecy. BLAKE2b, not BLAKE2s,
 * because that is what Monocypher provides (docs/crypto.md).
 *
 * Pure: all state is inline in noise_handshake, nothing allocates, no I/O
 * except noise_keypair_generate (and an ephemeral key in write_message),
 * which read the OS CSPRNG. Every function returns 0 on success and -1 on
 * any error, never aborts on input, and wipes the secrets it is done with.
 *
 * Errors: a call rejected for its arguments (wrong role or step, a buffer too
 * small, a message of impossible length) leaves the handshake unchanged.
 * Any other failure (authentication, an all-zero DH result, no randomness)
 * wipes the handshake: it reports failure from then on and must be thrown
 * away.
 */
#ifndef OPENFSD_CRYPTO_NOISE_H
#define OPENFSD_CRYPTO_NOISE_H

#include <stddef.h>
#include <stdint.h>

#include "crypto/aead.h"

#define NOISE_PROTOCOL_NAME "Noise_IK_25519_ChaChaPoly_BLAKE2b"
#define NOISE_PUB_LEN 32
#define NOISE_HASH_LEN 64
#define NOISE_MAX_MSG 65535       /* Noise's limit on any message */
#define NOISE_IK_MSG1_OVERHEAD 96 /* e(32) + enc s(32+16) + payload tag(16) */
#define NOISE_IK_MSG2_OVERHEAD 48 /* e(32) + payload tag(16) */

typedef struct {
    uint8_t pub[32];
    uint8_t priv[32];
} noise_keypair;

enum { NOISE_INITIATOR = 1, NOISE_RESPONDER = 2 };

/* Do not touch the fields; they are here so the struct can live inline. */
typedef struct noise_handshake {
    uint8_t ck[NOISE_HASH_LEN]; /* chaining key */
    uint8_t h[NOISE_HASH_LEN];  /* handshake hash */
    uint8_t k[32];              /* cipher key, valid when has_key */
    uint64_t n;                 /* cipher nonce */
    noise_keypair s;            /* local static */
    noise_keypair e;            /* local ephemeral */
    uint8_t rs[32];             /* remote static */
    uint8_t re[32];             /* remote ephemeral */
    int role;
    int step;  /* 0: message 1 next, 1: message 2 next, 2: complete, -1: failed */
    int has_key;
    int e_set; /* ephemeral given by noise_ik_set_ephemeral */
    int prepared; /* responder: message 2's key work done (noise_ik_write_prepare) */
} noise_handshake;

/* Fresh X25519 key pair from the OS CSPRNG. 0 ok, -1 if no randomness. */
int noise_keypair_generate(noise_keypair *kp);
/* Derive the public half from a stored private key. */
void noise_keypair_from_private(noise_keypair *kp, const uint8_t priv[32]);

/* rs: the responder's static public key for the initiator; NULL for the
 * responder (it learns the initiator's from message 1). s must be a
 * consistent pair (noise_keypair_from_private). prologue may be NULL if 0. */
int noise_ik_init(noise_handshake *hs, int role, const noise_keypair *s, const uint8_t *rs,
                  const uint8_t *prologue, size_t prologue_len);
/* Use a fixed ephemeral instead of a random one. Tests and vectors only;
 * call before the write that sends it. */
void noise_ik_set_ephemeral(noise_handshake *hs, const noise_keypair *e);

/* Write the next handshake message (initiator: message 1, responder: message
 * 2) carrying `payload` (encrypted; may be NULL if len is 0). Needs
 * cap >= len + overhead and len + overhead <= NOISE_MAX_MSG. payload and out
 * must not overlap. */
int noise_ik_write_message(noise_handshake *hs, const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                           size_t *out_len);
/* Responder, after reading message 1: do message 2's key work now (its
 * ephemeral and the ee and se DH, three X25519 operations), so that the
 * noise_ik_write_message that follows only encrypts the payload. Lets a
 * server run the expensive part on a worker thread before it knows its
 * reply. The message is byte for byte the same either way. 0 ok, -1 on a
 * wrong step or role (handshake unchanged) or a DH failure (wiped). */
int noise_ik_write_prepare(noise_handshake *hs);

/* Read the next handshake message (responder: message 1, initiator: message
 * 2); its payload goes to `payload` (cap >= len - overhead). msg and payload
 * must not overlap. On failure the payload buffer holds no plaintext. */
int noise_ik_read_message(noise_handshake *hs, const uint8_t *msg, size_t len, uint8_t *payload, size_t cap,
                          size_t *payload_len);

/* 1 once both messages are done, else 0. */
int noise_ik_complete(const noise_handshake *hs);
/* The peer's static public key: the initiator's after the responder reads
 * message 1; the responder's (as given) for the initiator. NULL otherwise. */
const uint8_t *noise_ik_remote_static(const noise_handshake *hs);
/* h, for channel binding: identical on both sides once complete. */
void noise_ik_handshake_hash(const noise_handshake *hs, uint8_t out[64]);
/* Transport keys once complete: send_key encrypts what this side sends.
 * Both start at nonce 0 (aead_seal/aead_open n). Wipes hs; 0 ok, -1 if the
 * handshake is not complete. */
int noise_ik_split(noise_handshake *hs, uint8_t send_key[32], uint8_t recv_key[32]);

/* Noise HKDF(ck, ikm) with HMAC-BLAKE2b: 64-byte outputs; out3 may be NULL.
 * out1 may alias ck. */
void noise_hkdf(const uint8_t ck[64], const uint8_t *ikm, size_t ikm_len, uint8_t out1[64], uint8_t out2[64],
                uint8_t out3[64]);

#endif
