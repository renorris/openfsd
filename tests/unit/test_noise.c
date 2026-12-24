/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Noise_IK_25519_ChaChaPoly_BLAKE2b (src/crypto/noise.c) against the
 * cacophony and snow vectors, plus tampering, misuse and limits. */
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "harness.h"
#include "suites.h"

#include "crypto/crypto.h"
#include "crypto/noise.h"

#define FIX "tests/fixtures/crypto/"

static void check_hex(const uint8_t *d, size_t n, const char *want)
{
    static char hex[2 * 2048 + 1];
    if (n > 2048) {
        t_fail(__FILE__, __LINE__, "check_hex: %u bytes is too long", (unsigned)n);
        return;
    }
    t_hex(d, n, hex);
    T_EQ_MEM(hex, 2 * n, want);
}

/* ---- vectors --------------------------------------------------------------- */

typedef struct {
    char *source, *prologue, *init_static, *init_ephemeral, *init_remote_static, *resp_static, *resp_ephemeral,
        *handshake_hash;
    char *payload[16], *ciphertext[16];
    int nmsg;
} noise_vector;

/* prep: the responder does message 2's key work first (noise_ik_write_prepare);
 * the bytes must not change. */
static void run_vector(const noise_vector *v, int prep)
{
    noise_handshake ini, res;
    noise_keypair is, ie, rsk, re;
    uint8_t prologue[256], key[32], rs[32], buf[1024], pt[1024], hh1[64], hh2[64];
    uint8_t ik_send[32], ik_recv[32], rk_send[32], rk_recv[32];
    uint64_t n_ir = 0, n_ri = 0;
    size_t pn, len, plen, i;
    int m;

    pn = t_unhex(v->prologue, prologue, sizeof prologue);
    T_ASSERT(pn != (size_t)-1);
    T_ASSERT(t_unhex(v->init_static, key, 32) == 32);
    noise_keypair_from_private(&is, key);
    T_ASSERT(t_unhex(v->init_ephemeral, key, 32) == 32);
    noise_keypair_from_private(&ie, key);
    T_ASSERT(t_unhex(v->resp_static, key, 32) == 32);
    noise_keypair_from_private(&rsk, key);
    T_ASSERT(t_unhex(v->resp_ephemeral, key, 32) == 32);
    noise_keypair_from_private(&re, key);
    T_ASSERT(t_unhex(v->init_remote_static, rs, 32) == 32);
    T_ASSERT(memcmp(rs, rsk.pub, 32) == 0);
    T_ASSERT(v->nmsg >= 2);

    T_EQ_INT(noise_ik_init(&ini, NOISE_INITIATOR, &is, rs, prologue, pn), 0);
    T_EQ_INT(noise_ik_init(&res, NOISE_RESPONDER, &rsk, NULL, prologue, pn), 0);
    noise_ik_set_ephemeral(&ini, &ie);
    noise_ik_set_ephemeral(&res, &re);

    for (m = 0; m < v->nmsg; m++) {
        size_t want_ct;
        int from_initiator = m % 2 == 0;
        plen = t_unhex(v->payload[m], pt, sizeof pt);
        T_ASSERT(plen != (size_t)-1);
        if (plen == (size_t)-1)
            return;
        if (m == 0) {
            T_EQ_INT(noise_ik_write_message(&ini, pt, plen, buf, sizeof buf, &len), 0);
            T_EQ_INT(len, plen + NOISE_IK_MSG1_OVERHEAD);
        } else if (m == 1) {
            if (prep) {
                T_EQ_INT(noise_ik_write_prepare(&res), 0);
                T_EQ_INT(noise_ik_write_prepare(&res), -1); /* once */
                T_EQ_INT(noise_ik_write_prepare(&ini), -1); /* responder only */
            }
            T_EQ_INT(noise_ik_write_message(&res, pt, plen, buf, sizeof buf, &len), 0);
            T_EQ_INT(len, plen + NOISE_IK_MSG2_OVERHEAD);
        } else {
            uint64_t *n = from_initiator ? &n_ir : &n_ri;
            aead_seal(from_initiator ? ik_send : rk_send, (*n)++, NULL, 0, pt, plen, buf, buf + plen);
            len = plen + AEAD_TAG_LEN;
        }
        want_ct = strlen(v->ciphertext[m]) / 2;
        T_EQ_INT(len, want_ct);
        check_hex(buf, len < want_ct ? len : want_ct, v->ciphertext[m]);

        if (m < 2) {
            uint8_t got[1024];
            size_t got_len = 0;
            T_EQ_INT(noise_ik_read_message(m == 0 ? &res : &ini, buf, len, got, sizeof got, &got_len), 0);
            T_EQ_INT(got_len, plen);
            T_ASSERT(memcmp(got, pt, plen) == 0);
        } else {
            uint8_t got[1024];
            uint64_t n = (from_initiator ? n_ir : n_ri) - 1;
            T_EQ_INT(aead_open(from_initiator ? rk_recv : ik_recv, n, NULL, 0, buf, plen, buf + plen, got), 0);
            T_ASSERT(memcmp(got, pt, plen) == 0);
        }
        if (m == 0) {
            const uint8_t *seen = noise_ik_remote_static(&res);
            T_ASSERT(seen != NULL && memcmp(seen, is.pub, 32) == 0);
        }
        if (m == 1) {
            T_ASSERT(noise_ik_complete(&ini) && noise_ik_complete(&res));
            noise_ik_handshake_hash(&ini, hh1);
            noise_ik_handshake_hash(&res, hh2);
            T_ASSERT(memcmp(hh1, hh2, 64) == 0);
            if (v->handshake_hash)
                check_hex(hh1, 64, v->handshake_hash);
            T_EQ_INT(noise_ik_split(&ini, ik_send, ik_recv), 0);
            T_EQ_INT(noise_ik_split(&res, rk_send, rk_recv), 0);
            T_ASSERT(memcmp(ik_send, rk_recv, 32) == 0 && memcmp(ik_recv, rk_send, 32) == 0);
            T_ASSERT(memcmp(ik_send, ik_recv, 32) != 0);
            /* split wiped the handshakes */
            T_EQ_INT(noise_ik_complete(&ini), 0);
            for (i = 0; i < sizeof ini.ck; i++)
                if (ini.ck[i] != 0 || res.ck[i] != 0)
                    break;
            T_EQ_INT(i, sizeof ini.ck);
        }
    }
}

static void test_noise_vectors(void)
{
    char *text = t_read_file(FIX "noise_ik_25519_chachapoly_blake2b.txt", NULL), *cur = text, *f[3];
    noise_vector v;
    int nf, vectors = 0, with_hash = 0;
    T_CASE("Noise_IK_25519_ChaChaPoly_BLAKE2b cacophony and snow vectors");
    T_ASSERT(text != NULL);
    memset(&v, 0, sizeof v);
    while (text && (nf = t_next_record(&cur, f, 3)) >= 0) {
        if (nf == 1 && strcmp(f[0], "end") == 0) {
            run_vector(&v, 0);
            run_vector(&v, 1);
            vectors++;
            with_hash += v.handshake_hash != NULL;
            memset(&v, 0, sizeof v);
        } else if (nf == 3 && strcmp(f[0], "msg") == 0 && v.nmsg < 16) {
            v.payload[v.nmsg] = f[1];
            v.ciphertext[v.nmsg++] = f[2];
        } else if (nf == 2) {
            if (strcmp(f[0], "source") == 0)
                v.source = f[1];
            else if (strcmp(f[0], "protocol_name") == 0)
                T_ASSERT(strcmp(f[1], NOISE_PROTOCOL_NAME) == 0);
            else if (strcmp(f[0], "prologue") == 0)
                v.prologue = f[1];
            else if (strcmp(f[0], "init_static") == 0)
                v.init_static = f[1];
            else if (strcmp(f[0], "init_ephemeral") == 0)
                v.init_ephemeral = f[1];
            else if (strcmp(f[0], "init_remote_static") == 0)
                v.init_remote_static = f[1];
            else if (strcmp(f[0], "resp_static") == 0)
                v.resp_static = f[1];
            else if (strcmp(f[0], "resp_ephemeral") == 0)
                v.resp_ephemeral = f[1];
            else if (strcmp(f[0], "handshake_hash") == 0)
                v.handshake_hash = f[1];
            else
                t_fail(__FILE__, __LINE__, "unknown key %s", f[0]);
        } else {
            t_fail(__FILE__, __LINE__, "bad record %s", nf > 0 ? f[0] : "?");
        }
    }
    T_EQ_INT(vectors, 2);
    T_EQ_INT(with_hash, 1);
    free(text);
}

/* ---- helpers for live handshakes ------------------------------------------------- */

typedef struct {
    noise_keypair is, rsk;
    noise_handshake ini, res;
    uint8_t m1[256], m2[256];
    size_t m1n, m2n;
} pair;

static const uint8_t PROLOGUE[] = "openfsd test";
static const uint8_t P1[8] = {'h', 'e', 'l', 'l', 'o', ' ', 'v', '2'};
static const uint8_t P2[8] = {'w', 'e', 'l', 'c', 'o', 'm', 'e', '!'};

/* Run message 1 (and message 2 if both) with random keys. */
static int pair_run(pair *p, int both)
{
    uint8_t got[64];
    size_t n;
    if (noise_keypair_generate(&p->is) != 0 || noise_keypair_generate(&p->rsk) != 0)
        return -1;
    if (noise_ik_init(&p->ini, NOISE_INITIATOR, &p->is, p->rsk.pub, PROLOGUE, sizeof PROLOGUE) != 0 ||
        noise_ik_init(&p->res, NOISE_RESPONDER, &p->rsk, NULL, PROLOGUE, sizeof PROLOGUE) != 0)
        return -1;
    if (noise_ik_write_message(&p->ini, P1, sizeof P1, p->m1, sizeof p->m1, &p->m1n) != 0)
        return -1;
    if (!both)
        return 0;
    if (noise_ik_read_message(&p->res, p->m1, p->m1n, got, sizeof got, &n) != 0 || n != sizeof P1 ||
        memcmp(got, P1, n) != 0)
        return -1;
    return noise_ik_write_message(&p->res, P2, sizeof P2, p->m2, sizeof p->m2, &p->m2n);
}

/* After a failed read the payload buffer holds no plaintext: each byte is
 * either untouched (0xcc) or wiped. */
static int no_plaintext(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != 0 && p[i] != 0xcc)
            return 0;
    return 1;
}

static int all_zero(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}

static void test_noise_roundtrip(void)
{
    pair p;
    uint8_t got[64], k1[32], k2[32], k3[32], k4[32], hh1[64], hh2[64], ct[64], tag[16];
    size_t n;
    T_CASE("noise: random keys round trip; split keys agree");
    T_EQ_INT(pair_run(&p, 1), 0);
    T_EQ_INT(p.m1n, sizeof P1 + NOISE_IK_MSG1_OVERHEAD);
    T_EQ_INT(p.m2n, sizeof P2 + NOISE_IK_MSG2_OVERHEAD);
    T_ASSERT(noise_ik_remote_static(&p.res) != NULL && memcmp(noise_ik_remote_static(&p.res), p.is.pub, 32) == 0);
    T_ASSERT(memcmp(noise_ik_remote_static(&p.ini), p.rsk.pub, 32) == 0);
    T_EQ_INT(noise_ik_complete(&p.ini), 0);
    T_EQ_INT(noise_ik_complete(&p.res), 1);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof got, &n), 0);
    T_ASSERT(n == sizeof P2 && memcmp(got, P2, n) == 0);
    T_EQ_INT(noise_ik_complete(&p.ini), 1);
    noise_ik_handshake_hash(&p.ini, hh1);
    noise_ik_handshake_hash(&p.res, hh2);
    T_ASSERT(memcmp(hh1, hh2, 64) == 0);
    T_EQ_INT(noise_ik_split(&p.ini, k1, k2), 0);
    T_EQ_INT(noise_ik_split(&p.res, k3, k4), 0);
    T_ASSERT(memcmp(k1, k4, 32) == 0 && memcmp(k2, k3, 32) == 0 && memcmp(k1, k2, 32) != 0);
    aead_seal(k1, 0, NULL, 0, P1, sizeof P1, ct, tag);
    T_EQ_INT(aead_open(k4, 0, NULL, 0, ct, sizeof P1, tag, got), 0);
    T_EQ_INT(aead_open(k2, 0, NULL, 0, ct, sizeof P1, tag, got), -1); /* directions differ */
    T_EQ_INT(noise_ik_split(&p.ini, k1, k2), -1);                     /* already split */

    T_CASE("noise: two handshakes with the same statics get different keys");
    T_EQ_INT(pair_run(&p, 1), 0);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof got, &n), 0);
    T_EQ_INT(noise_ik_split(&p.ini, k3, k4), 0);
    T_ASSERT(memcmp(k1, k3, 32) != 0);

    T_CASE("noise: empty payloads, NULL buffers");
    T_EQ_INT(noise_keypair_generate(&p.is), 0);
    T_EQ_INT(noise_keypair_generate(&p.rsk), 0);
    T_EQ_INT(noise_ik_init(&p.ini, NOISE_INITIATOR, &p.is, p.rsk.pub, NULL, 0), 0);
    T_EQ_INT(noise_ik_init(&p.res, NOISE_RESPONDER, &p.rsk, NULL, NULL, 0), 0);
    T_EQ_INT(noise_ik_write_message(&p.ini, NULL, 0, p.m1, sizeof p.m1, &p.m1n), 0);
    T_EQ_INT(p.m1n, NOISE_IK_MSG1_OVERHEAD);
    T_EQ_INT(noise_ik_read_message(&p.res, p.m1, p.m1n, NULL, 0, &n), 0);
    T_EQ_INT(n, 0);
    T_EQ_INT(noise_ik_write_message(&p.res, NULL, 0, p.m2, sizeof p.m2, &p.m2n), 0);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, NULL, 0, &n), 0);
    T_ASSERT(noise_ik_complete(&p.ini) && noise_ik_complete(&p.res));
}

static void test_noise_tamper(void)
{
    pair p;
    noise_handshake r, i2;
    uint8_t bad[256], got[64];
    size_t bit, n;
    int accepted = 0, unwiped = 0;

    T_CASE("noise: every bit flip of message 1 is rejected");
    T_EQ_INT(pair_run(&p, 0), 0);
    for (bit = 0; bit < 8 * p.m1n; bit++) {
        memcpy(bad, p.m1, p.m1n);
        bad[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        T_EQ_INT(noise_ik_init(&r, NOISE_RESPONDER, &p.rsk, NULL, PROLOGUE, sizeof PROLOGUE), 0);
        memset(got, 0xcc, sizeof got);
        n = 99;
        if (noise_ik_read_message(&r, bad, p.m1n, got, sizeof got, &n) == 0)
            accepted++;
        else if (n != 0 || noise_ik_remote_static(&r) != NULL || !no_plaintext(got, sizeof got))
            unwiped++;
    }
    T_EQ_INT(accepted, 0);
    T_EQ_INT(unwiped, 0);
    t_checks += (int)(8 * p.m1n);

    T_CASE("noise: every bit flip of message 2 is rejected");
    T_EQ_INT(pair_run(&p, 1), 0);
    accepted = unwiped = 0;
    for (bit = 0; bit < 8 * p.m2n; bit++) {
        memcpy(bad, p.m2, p.m2n);
        bad[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        i2 = p.ini; /* the initiator as it was after sending message 1 */
        memset(got, 0xcc, sizeof got);
        if (noise_ik_read_message(&i2, bad, p.m2n, got, sizeof got, &n) == 0)
            accepted++;
        else if (noise_ik_complete(&i2) || !no_plaintext(got, sizeof got))
            unwiped++;
    }
    T_EQ_INT(accepted, 0);
    T_EQ_INT(unwiped, 0);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof got, &n), 0); /* the original still works */

    T_CASE("noise: a failed read poisons the handshake");
    T_EQ_INT(pair_run(&p, 0), 0);
    memcpy(bad, p.m1, p.m1n);
    bad[p.m1n - 1] ^= 1;
    T_EQ_INT(noise_ik_read_message(&p.res, bad, p.m1n, got, sizeof got, &n), -1);
    T_EQ_INT(noise_ik_read_message(&p.res, p.m1, p.m1n, got, sizeof got, &n), -1);
    T_EQ_INT(noise_ik_write_message(&p.res, NULL, 0, p.m2, sizeof p.m2, &n), -1);
    T_ASSERT(noise_ik_remote_static(&p.res) == NULL);
}

static void test_noise_wrong_keys(void)
{
    pair p;
    noise_keypair other;
    noise_handshake r;
    uint8_t got[64], prologue2[] = "openfsd tesT";
    size_t n;

    T_EQ_INT(noise_keypair_generate(&other), 0);
    T_CASE("noise: initiator with the wrong server key is rejected");
    T_EQ_INT(pair_run(&p, 0), 0);
    T_EQ_INT(noise_ik_init(&r, NOISE_RESPONDER, &other, NULL, PROLOGUE, sizeof PROLOGUE), 0);
    T_EQ_INT(noise_ik_read_message(&r, p.m1, p.m1n, got, sizeof got, &n), -1);

    T_CASE("noise: a different prologue is rejected");
    T_EQ_INT(noise_ik_init(&r, NOISE_RESPONDER, &p.rsk, NULL, prologue2, sizeof prologue2), 0);
    T_EQ_INT(noise_ik_read_message(&r, p.m1, p.m1n, got, sizeof got, &n), -1);

    T_CASE("noise: message 2 from a server with another static key is rejected");
    T_EQ_INT(pair_run(&p, 1), 0);
    {
        /* A responder that knows the initiator's message 1 but holds another
         * static key cannot even read it, so forge message 2 from scratch:
         * the "se" DH uses the real server's static, which the forger lacks. */
        noise_handshake fake;
        uint8_t m2[128];
        size_t m2n;
        noise_handshake i2 = p.ini;
        T_EQ_INT(noise_ik_init(&fake, NOISE_RESPONDER, &other, NULL, PROLOGUE, sizeof PROLOGUE), 0);
        /* Give the forger everything public: it still fails to read msg 1. */
        T_EQ_INT(noise_ik_read_message(&fake, p.m1, p.m1n, got, sizeof got, &n), -1);
        /* A random 56-byte message 2 is rejected too. */
        T_EQ_INT(crypto_random(m2, sizeof m2), 0);
        m2n = sizeof P2 + NOISE_IK_MSG2_OVERHEAD;
        T_EQ_INT(noise_ik_read_message(&i2, m2, m2n, got, sizeof got, &n), -1);
    }

    T_CASE("noise: a low-order ephemeral key is rejected");
    T_EQ_INT(pair_run(&p, 0), 0);
    memset(p.m1, 0, 32);
    T_EQ_INT(noise_ik_init(&r, NOISE_RESPONDER, &p.rsk, NULL, PROLOGUE, sizeof PROLOGUE), 0);
    T_EQ_INT(noise_ik_read_message(&r, p.m1, p.m1n, got, sizeof got, &n), -1);
    {
        noise_keypair zero;
        memset(&zero, 0, sizeof zero); /* pub = 0: a low-order point */
        T_EQ_INT(noise_ik_init(&r, NOISE_INITIATOR, &p.is, zero.pub, NULL, 0), 0);
        T_EQ_INT(noise_ik_write_message(&r, NULL, 0, p.m1, sizeof p.m1, &n), -1);
        T_EQ_INT(noise_ik_complete(&r), 0);
    }
}

static void test_noise_replay(void)
{
    pair p;
    noise_handshake r2;
    uint8_t got[64], m2b[128], k1[32], k2[32], k3[32], k4[32];
    size_t n, m2bn;

    T_CASE("noise: message 1 replayed to a fresh responder yields a dead session");
    T_EQ_INT(pair_run(&p, 1), 0);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof got, &n), 0);
    /* IK message 1 carries no freshness of its own (Noise section 7.7):
     * a responder accepts a replay. It answers with a new ephemeral, so the
     * replayed session's keys share nothing with the original, and only the
     * real initiator, which has moved on, could derive them. The transport
     * must not act on a replayed payload before the session confirms
     * (a timestamp in the payload or the cookie exchange). */
    T_EQ_INT(noise_ik_init(&r2, NOISE_RESPONDER, &p.rsk, NULL, PROLOGUE, sizeof PROLOGUE), 0);
    T_EQ_INT(noise_ik_read_message(&r2, p.m1, p.m1n, got, sizeof got, &n), 0);
    T_ASSERT(n == sizeof P1 && memcmp(got, P1, n) == 0);
    T_EQ_INT(noise_ik_write_message(&r2, P2, sizeof P2, m2b, sizeof m2b, &m2bn), 0);
    T_ASSERT(memcmp(m2b, p.m2, 32) != 0);
    T_EQ_INT(noise_ik_split(&p.ini, k1, k2), 0);
    T_EQ_INT(noise_ik_split(&r2, k3, k4), 0);
    T_ASSERT(memcmp(k1, k4, 32) != 0 && memcmp(k2, k3, 32) != 0);
    T_EQ_INT(noise_ik_split(&p.res, k3, k4), 0);
    T_ASSERT(memcmp(k1, k4, 32) == 0);
}

static void test_noise_limits(void)
{
    static uint8_t big[NOISE_MAX_MSG + 64], out[NOISE_MAX_MSG + 64];
    pair p;
    noise_handshake saved;
    uint8_t got[64];
    size_t n, len, max1 = NOISE_MAX_MSG - NOISE_IK_MSG1_OVERHEAD;
    int bad = 0;

    T_CASE("noise: truncated message 1, every length");
    T_EQ_INT(pair_run(&p, 0), 0);
    T_EQ_INT(noise_ik_init(&p.res, NOISE_RESPONDER, &p.rsk, NULL, PROLOGUE, sizeof PROLOGUE), 0);
    for (len = 0; len < p.m1n; len++) {
        noise_handshake r;
        memcpy(&r, &p.res, sizeof r);
        if (noise_ik_read_message(&r, p.m1, len, got, sizeof got, &n) != -1)
            bad++;
        /* Shorter than the overhead: refused up front, state unchanged. */
        if (len < NOISE_IK_MSG1_OVERHEAD && memcmp(&r, &p.res, sizeof r) != 0)
            bad++;
    }
    T_EQ_INT(bad, 0);
    T_EQ_INT(noise_ik_read_message(&p.res, p.m1, 10, got, sizeof got, &n), -1);
    T_EQ_INT(noise_ik_read_message(&p.res, p.m1, p.m1n, got, sizeof got, &n), 0); /* still usable */

    T_CASE("noise: truncated and extended message 2");
    T_EQ_INT(noise_ik_write_message(&p.res, P2, sizeof P2, p.m2, sizeof p.m2, &p.m2n), 0);
    for (len = 0; len < p.m2n + 2; len++) {
        noise_handshake i2;
        memcpy(&i2, &p.ini, sizeof i2);
        if (len == p.m2n)
            continue;
        p.m2[p.m2n] = p.m2[p.m2n + 1] = 0;
        if (noise_ik_read_message(&i2, p.m2, len, got, sizeof got, &n) != -1)
            bad++;
    }
    T_EQ_INT(bad, 0);

    T_CASE("noise: payload buffer too small is refused without harm");
    memcpy(&saved, &p.ini, sizeof saved);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof P2 - 1, &n), -1);
    T_ASSERT(memcmp(&saved, &p.ini, sizeof saved) == 0);
    T_EQ_INT(noise_ik_read_message(&p.ini, p.m2, p.m2n, got, sizeof P2, &n), 0);

    T_CASE("noise: largest payload works, one byte more is refused");
    T_EQ_INT(pair_run(&p, 0), 0);
    T_EQ_INT(noise_ik_init(&p.ini, NOISE_INITIATOR, &p.is, p.rsk.pub, NULL, 0), 0);
    memcpy(&saved, &p.ini, sizeof saved);
    T_EQ_INT(noise_ik_write_message(&p.ini, big, max1 + 1, out, sizeof out, &n), -1);
    T_EQ_INT(noise_ik_write_message(&p.ini, big, 10, out, 10 + NOISE_IK_MSG1_OVERHEAD - 1, &n), -1);
    T_ASSERT(memcmp(&saved, &p.ini, sizeof saved) == 0);
    memset(big, 0x5a, max1);
    T_EQ_INT(noise_ik_write_message(&p.ini, big, max1, out, sizeof out, &n), 0);
    T_EQ_INT(n, NOISE_MAX_MSG);
    T_EQ_INT(noise_ik_init(&p.res, NOISE_RESPONDER, &p.rsk, NULL, NULL, 0), 0);
    T_EQ_INT(noise_ik_read_message(&p.res, out, NOISE_MAX_MSG + 1, big, sizeof big, &n), -1);
    T_EQ_INT(noise_ik_read_message(&p.res, out, NOISE_MAX_MSG, big, sizeof big, &n), 0);
    T_EQ_INT(n, max1);
    T_ASSERT(big[0] == 0x5a && big[max1 - 1] == 0x5a);
}

static void test_noise_misuse(void)
{
    noise_keypair a, b;
    noise_handshake hs;
    uint8_t buf[256], k1[32], k2[32], hh[64];
    size_t n;
    T_CASE("noise: arguments, roles and order");
    T_EQ_INT(noise_keypair_generate(&a), 0);
    T_EQ_INT(noise_keypair_generate(&b), 0);
    T_EQ_INT(noise_ik_init(&hs, 0, &a, b.pub, NULL, 0), -1);
    T_EQ_INT(noise_ik_init(&hs, NOISE_INITIATOR, &a, NULL, NULL, 0), -1);  /* initiator needs rs */
    T_EQ_INT(noise_ik_init(&hs, NOISE_RESPONDER, &a, b.pub, NULL, 0), -1); /* responder must not */
    T_EQ_INT(noise_ik_init(&hs, NOISE_INITIATOR, NULL, b.pub, NULL, 0), -1);
    T_EQ_INT(noise_ik_init(&hs, NOISE_INITIATOR, &a, b.pub, NULL, 3), -1);
    T_EQ_INT(noise_ik_init(NULL, NOISE_INITIATOR, &a, b.pub, NULL, 0), -1);
    T_EQ_INT(noise_ik_write_message(&hs, NULL, 0, buf, sizeof buf, &n), -1); /* failed init */

    T_EQ_INT(noise_ik_init(&hs, NOISE_INITIATOR, &a, b.pub, NULL, 0), 0);
    T_EQ_INT(noise_ik_read_message(&hs, buf, 100, buf, sizeof buf, &n), -1); /* reads before writing */
    T_EQ_INT(noise_ik_split(&hs, k1, k2), -1);
    T_EQ_INT(noise_ik_write_message(&hs, NULL, 5, buf, sizeof buf, &n), -1);
    T_EQ_INT(noise_ik_write_message(&hs, NULL, 0, buf, sizeof buf, &n), 0);
    T_EQ_INT(noise_ik_write_message(&hs, NULL, 0, buf, sizeof buf, &n), -1); /* writes twice */

    T_EQ_INT(noise_ik_init(&hs, NOISE_RESPONDER, &b, NULL, NULL, 0), 0);
    T_ASSERT(noise_ik_remote_static(&hs) == NULL);
    T_EQ_INT(noise_ik_write_message(&hs, NULL, 0, buf, sizeof buf, &n), -1); /* writes before reading */
    T_EQ_INT(noise_ik_complete(&hs), 0);
    T_EQ_INT(noise_ik_complete(NULL), 0);
    T_ASSERT(noise_ik_remote_static(NULL) == NULL);
    hs.step = -1;
    noise_ik_handshake_hash(&hs, hh);
    T_ASSERT(all_zero(hh, sizeof hh));
}

static void test_noise_hkdf(void)
{
    uint8_t ck[64], ikm[32], o1[64], o2[64], o3[64], t[64], w1[64], w2[64], w3[64], c[65];
    size_t i;
    T_CASE("noise_hkdf follows the Noise definition");
    for (i = 0; i < 64; i++)
        ck[i] = (uint8_t)(i * 3u);
    for (i = 0; i < 32; i++)
        ikm[i] = (uint8_t)(255u - i);
    noise_hkdf(ck, ikm, sizeof ikm, o1, o2, o3);
    hmac_blake2b(t, ck, 64, ikm, sizeof ikm);
    c[0] = 1;
    hmac_blake2b(w1, t, 64, c, 1);
    memcpy(c, w1, 64);
    c[64] = 2;
    hmac_blake2b(w2, t, 64, c, 65);
    memcpy(c, w2, 64);
    c[64] = 3;
    hmac_blake2b(w3, t, 64, c, 65);
    T_ASSERT(memcmp(o1, w1, 64) == 0 && memcmp(o2, w2, 64) == 0 && memcmp(o3, w3, 64) == 0);
    noise_hkdf(ck, ikm, sizeof ikm, ck, o2, NULL); /* out1 aliases ck */
    T_ASSERT(memcmp(ck, w1, 64) == 0 && memcmp(o2, w2, 64) == 0);
}

void suite_noise(void)
{
    test_noise_vectors();
    test_noise_roundtrip();
    test_noise_tamper();
    test_noise_wrong_keys();
    test_noise_replay();
    test_noise_limits();
    test_noise_misuse();
    test_noise_hkdf();
}
