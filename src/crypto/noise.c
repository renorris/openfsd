/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Noise_IK_25519_ChaChaPoly_BLAKE2b, following the Noise specification
 * (revision 34) sections 5.1-5.3 and 7.5 literally: CipherState and
 * SymmetricState are folded into noise_handshake. */
#include "crypto/noise.h"

#include <string.h>

#include "crypto/crypto.h"

enum { STEP_MSG1 = 0, STEP_MSG2 = 1, STEP_DONE = 2, STEP_FAILED = -1 };

/* ---- keys ------------------------------------------------------------------ */

int noise_keypair_generate(noise_keypair *kp)
{
    if (crypto_random(kp->priv, sizeof kp->priv) != 0) {
        crypto_wipe_mem(kp, sizeof *kp);
        return -1;
    }
    x25519_public(kp->pub, kp->priv);
    return 0;
}

void noise_keypair_from_private(noise_keypair *kp, const uint8_t priv[32])
{
    if (kp->priv != priv)
        memmove(kp->priv, priv, 32);
    x25519_public(kp->pub, kp->priv);
}

/* ---- HKDF ------------------------------------------------------------------ */

void noise_hkdf(const uint8_t ck[64], const uint8_t *ikm, size_t ikm_len, uint8_t out1[64], uint8_t out2[64],
                uint8_t out3[64])
{
    static const uint8_t one = 1, two = 2, three = 3;
    uint8_t temp[64], o1[64], o2[64];
    hmac_blake2b(temp, ck, 64, ikm, ikm_len);
    hmac_blake2b(o1, temp, 64, &one, 1);
    hmac_blake2b_cat(o2, temp, 64, o1, 64, &two, 1);
    if (out3 != NULL)
        hmac_blake2b_cat(out3, temp, 64, o2, 64, &three, 1);
    memcpy(out1, o1, 64);
    memcpy(out2, o2, 64);
    crypto_wipe_mem(temp, sizeof temp);
    crypto_wipe_mem(o1, sizeof o1);
    crypto_wipe_mem(o2, sizeof o2);
}

/* ---- symmetric state ----------------------------------------------------------- */

static void mix_hash(noise_handshake *hs, const uint8_t *data, size_t n)
{
    blake2b_cat(hs->h, hs->h, sizeof hs->h, data, n);
}

static void mix_key(noise_handshake *hs, const uint8_t ikm[32])
{
    uint8_t temp_k[64];
    noise_hkdf(hs->ck, ikm, 32, hs->ck, temp_k, NULL);
    memcpy(hs->k, temp_k, 32); /* HASHLEN 64: truncate to 32 */
    hs->n = 0;
    hs->has_key = 1;
    crypto_wipe_mem(temp_k, sizeof temp_k);
}

/* MixKey(DH(priv, pub)). -1 on an all-zero result (low-order pub). */
static int mix_dh(noise_handshake *hs, const uint8_t priv[32], const uint8_t pub[32])
{
    uint8_t dh[32];
    int r = x25519_shared(dh, priv, pub);
    if (r == 0)
        mix_key(hs, dh);
    crypto_wipe_mem(dh, sizeof dh);
    return r;
}

/* In IK every encryption follows a MixKey, so k is always set here. The
 * ciphertext is out[0..n) with its tag at out[n..n+16). */
static void encrypt_and_hash(noise_handshake *hs, const uint8_t *pt, size_t n, uint8_t *out)
{
    aead_seal(hs->k, hs->n, hs->h, sizeof hs->h, pt, n, out, out + n);
    hs->n++;
    mix_hash(hs, out, n + AEAD_TAG_LEN);
}

/* ct is n bytes followed by its tag. */
static int decrypt_and_hash(noise_handshake *hs, const uint8_t *ct, size_t n, uint8_t *pt)
{
    if (aead_open(hs->k, hs->n, hs->h, sizeof hs->h, ct, n, ct + n, pt) != 0)
        return -1;
    hs->n++;
    mix_hash(hs, ct, n + AEAD_TAG_LEN);
    return 0;
}

static int fail(noise_handshake *hs)
{
    crypto_wipe_mem(hs, sizeof *hs);
    hs->step = STEP_FAILED;
    return -1;
}

/* ---- handshake ---------------------------------------------------------------- */

int noise_ik_init(noise_handshake *hs, int role, const noise_keypair *s, const uint8_t *rs,
                  const uint8_t *prologue, size_t prologue_len)
{
    static const char name[] = NOISE_PROTOCOL_NAME;
    if (hs == NULL)
        return -1;
    crypto_wipe_mem(hs, sizeof *hs);
    hs->step = STEP_FAILED;
    if (s == NULL || (role == NOISE_INITIATOR) != (rs != NULL) ||
        (role != NOISE_INITIATOR && role != NOISE_RESPONDER) || (prologue == NULL && prologue_len > 0))
        return -1;

    /* InitializeSymmetric: the name (33 bytes) fits in HASHLEN, so h is the
     * name zero-padded, not its hash. */
    memcpy(hs->h, name, sizeof name - 1);
    memcpy(hs->ck, hs->h, sizeof hs->ck);
    mix_hash(hs, prologue, prologue_len);

    hs->role = role;
    hs->s = *s;
    /* Pre-message pattern "<- s": both sides hash the responder's static. */
    if (role == NOISE_INITIATOR) {
        memcpy(hs->rs, rs, 32);
        mix_hash(hs, hs->rs, 32);
    } else {
        mix_hash(hs, hs->s.pub, 32);
    }
    hs->step = STEP_MSG1;
    return 0;
}

void noise_ik_set_ephemeral(noise_handshake *hs, const noise_keypair *e)
{
    /* Only before this side has sent its ephemeral. */
    if (hs == NULL || e == NULL || hs->step < 0 || hs->step == STEP_DONE || hs->prepared ||
        (hs->role == NOISE_INITIATOR && hs->step != STEP_MSG1))
        return;
    hs->e = *e;
    hs->e_set = 1;
}

static int make_ephemeral(noise_handshake *hs)
{
    if (hs->e_set)
        return 0;
    return noise_keypair_generate(&hs->e);
}

/* Responder's message 2 up to its payload: e, ee, se. Afterwards only the
 * ephemeral's public half is needed (it goes into the message). */
static int write2_keys(noise_handshake *hs)
{
    if (make_ephemeral(hs) != 0)
        return -1;
    mix_hash(hs, hs->e.pub, 32);
    if (mix_dh(hs, hs->e.priv, hs->re) != 0 || mix_dh(hs, hs->e.priv, hs->rs) != 0)
        return -1;
    crypto_wipe_mem(hs->e.priv, sizeof hs->e.priv);
    hs->prepared = 1;
    return 0;
}

int noise_ik_write_message(noise_handshake *hs, const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                           size_t *out_len)
{
    size_t over, total;
    uint8_t *p;
    if (hs == NULL || out == NULL || out_len == NULL || (payload == NULL && len > 0))
        return -1;
    if (hs->role == NOISE_INITIATOR && hs->step == STEP_MSG1)
        over = NOISE_IK_MSG1_OVERHEAD;
    else if (hs->role == NOISE_RESPONDER && hs->step == STEP_MSG2)
        over = NOISE_IK_MSG2_OVERHEAD;
    else
        return -1;
    if (len > NOISE_MAX_MSG - over || cap < len + over)
        return -1;
    total = len + over;
    *out_len = 0;

    p = out;
    if (hs->role == NOISE_INITIATOR) {
        if (make_ephemeral(hs) != 0)
            return fail(hs);
        /* e */
        memcpy(p, hs->e.pub, 32);
        mix_hash(hs, hs->e.pub, 32);
        p += 32;
        /* es, s, ss */
        if (mix_dh(hs, hs->e.priv, hs->rs) != 0)
            return fail(hs);
        encrypt_and_hash(hs, hs->s.pub, 32, p);
        p += 32 + AEAD_TAG_LEN;
        if (mix_dh(hs, hs->s.priv, hs->rs) != 0)
            return fail(hs);
        hs->step = STEP_MSG2;
    } else {
        /* e, ee, se (perhaps done already by noise_ik_write_prepare) */
        if (!hs->prepared && write2_keys(hs) != 0)
            return fail(hs);
        memcpy(p, hs->e.pub, 32);
        p += 32;
        hs->step = STEP_DONE;
    }
    encrypt_and_hash(hs, payload, len, p);
    if (hs->step == STEP_DONE)
        crypto_wipe_mem(&hs->e, sizeof hs->e); /* both DHs with it are done */
    *out_len = total;
    return 0;
}

int noise_ik_write_prepare(noise_handshake *hs)
{
    if (hs == NULL || hs->role != NOISE_RESPONDER || hs->step != STEP_MSG2 || hs->prepared)
        return -1;
    if (write2_keys(hs) != 0)
        return fail(hs);
    return 0;
}

int noise_ik_read_message(noise_handshake *hs, const uint8_t *msg, size_t len, uint8_t *payload, size_t cap,
                          size_t *payload_len)
{
    size_t over, plen;
    const uint8_t *p;
    if (hs == NULL || msg == NULL || payload_len == NULL)
        return -1;
    if (hs->role == NOISE_RESPONDER && hs->step == STEP_MSG1)
        over = NOISE_IK_MSG1_OVERHEAD;
    else if (hs->role == NOISE_INITIATOR && hs->step == STEP_MSG2)
        over = NOISE_IK_MSG2_OVERHEAD;
    else
        return -1;
    if (len < over || len > NOISE_MAX_MSG)
        return -1;
    plen = len - over;
    if (cap < plen || (payload == NULL && plen > 0))
        return -1;
    *payload_len = 0;

    p = msg;
    /* e */
    memcpy(hs->re, p, 32);
    mix_hash(hs, hs->re, 32);
    p += 32;

    if (hs->role == NOISE_RESPONDER) {
        /* es, s, ss */
        if (mix_dh(hs, hs->s.priv, hs->re) != 0)
            return fail(hs);
        if (decrypt_and_hash(hs, p, 32, hs->rs) != 0)
            return fail(hs);
        p += 32 + AEAD_TAG_LEN;
        if (mix_dh(hs, hs->s.priv, hs->rs) != 0)
            return fail(hs);
    } else {
        /* ee, se */
        if (mix_dh(hs, hs->e.priv, hs->re) != 0 || mix_dh(hs, hs->s.priv, hs->re) != 0)
            return fail(hs);
    }
    if (decrypt_and_hash(hs, p, plen, payload) != 0)
        return fail(hs);
    hs->step = hs->role == NOISE_RESPONDER ? STEP_MSG2 : STEP_DONE;
    if (hs->step == STEP_DONE) {
        /* The ephemeral private key is not needed once both DHs with it are
         * done; the static is kept only until split. */
        crypto_wipe_mem(&hs->e, sizeof hs->e);
    }
    *payload_len = plen;
    return 0;
}

int noise_ik_complete(const noise_handshake *hs)
{
    return hs != NULL && hs->step == STEP_DONE;
}

const uint8_t *noise_ik_remote_static(const noise_handshake *hs)
{
    if (hs == NULL || hs->step < 0)
        return NULL;
    if (hs->role == NOISE_INITIATOR || (hs->role == NOISE_RESPONDER && hs->step >= STEP_MSG2))
        return hs->rs;
    return NULL;
}

void noise_ik_handshake_hash(const noise_handshake *hs, uint8_t out[64])
{
    if (hs == NULL || hs->step < 0) {
        memset(out, 0, 64);
        return;
    }
    memcpy(out, hs->h, 64);
}

int noise_ik_split(noise_handshake *hs, uint8_t send_key[32], uint8_t recv_key[32])
{
    uint8_t k1[64], k2[64];
    if (hs == NULL || send_key == NULL || recv_key == NULL || hs->step != STEP_DONE)
        return -1;
    noise_hkdf(hs->ck, NULL, 0, k1, k2, NULL);
    if (hs->role == NOISE_INITIATOR) {
        memcpy(send_key, k1, 32);
        memcpy(recv_key, k2, 32);
    } else {
        memcpy(send_key, k2, 32);
        memcpy(recv_key, k1, 32);
    }
    crypto_wipe_mem(k1, sizeof k1);
    crypto_wipe_mem(k2, sizeof k2);
    crypto_wipe_mem(hs, sizeof *hs);
    hs->step = STEP_FAILED;
    return 0;
}
