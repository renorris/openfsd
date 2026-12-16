/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Primitives in src/crypto/aead.h against published vectors: RFC 8439
 * (ChaCha20-Poly1305), RFC 7748 (X25519), RFC 8032 (Ed25519), RFC 7693
 * (BLAKE2b) and a Wycheproof subset (tests/fixtures/crypto/). */
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "harness.h"
#include "suites.h"

#include "crypto/aead.h"

#define FIX "tests/fixtures/crypto/"
#define ACCEPTABLE_ED25519_OK 10

static void check_hex(const uint8_t *d, size_t n, const char *want)
{
    char hex[2 * 1024 + 1];
    if (n > 1024) {
        t_fail(__FILE__, __LINE__, "check_hex: %u bytes is too long", (unsigned)n);
        return;
    }
    t_hex(d, n, hex);
    T_EQ_MEM(hex, 2 * n, want);
}

static size_t unhex(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = t_unhex(hex, out, cap);
    T_ASSERT(n != (size_t)-1);
    return n == (size_t)-1 ? 0 : n;
}

/* ---- ChaCha20-Poly1305 ---------------------------------------------------- */

static const char RFC8439_PT[] =
    "4c616469657320616e642047656e746c656d656e206f662074686520636c617373206f66202739393a204966204920636f756c642"
    "06f6666657220796f75206f6e6c79206f6e652074697020666f7220746865206675747572652c2073756e73637265656e20776f75"
    "6c642062652069742e";
static const char RFC8439_CT[] =
    "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e"
    "060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576"
    "d26586cec64b6116";

static const char A5_CT[] =
    "64a0861575861af460f062c79be643bd5e805cfd345cf389f108670ac76c8cb24c6cfc18755d43eea09ee94e382d26b0bdb7b73c32"
    "1b0100d4f03b7f355894cf332f830e710b97ce98c8a84abd0b948114ad176e008d33bd60f982b1ff37c8559797a06ef4f0ef61c186"
    "324e2b3506383606907b6a7c02b0f9f6157b53c867e4b9166c767b804d46a59b5216cde7a4e99040c5a40433225ee282a1b0a06c52"
    "3eaf4534d7f83fa1155b0047718cbc546a0d072b04b3564eea1b422273f548271a0bb2316053fa76991955ebd63159434ecebb4e46"
    "6dae5a1073a6727627097a1049e617d91d361094fa68f0ff77987130305beaba2eda04df997b714d6c6f2c29a6ad5cb4022b02709b";
static const char A5_PT[] =
    "496e7465726e65742d4472616674732061726520647261667420646f63756d656e74732076616c696420666f722061206d6178696d"
    "756d206f6620736978206d6f6e74687320616e64206d617920626520757064617465642c207265706c616365642c206f72206f6273"
    "6f6c65746564206279206f7468657220646f63756d656e747320617420616e792074696d652e20497420697320696e617070726f70"
    "726961746520746f2075736520496e7465726e65742d447261667473206173207265666572656e6365206d6174657269616c206f72"
    "20746f2063697465207468656d206f74686572207468616e206173202fe2809c776f726b20696e2070726f67726573732e2fe2809d";

static void test_aead_rfc8439(void)
{
    uint8_t key[32], nonce[12], ad[16], pt[300], ct[300], tag[16], out[300];
    size_t adn, ptn, ctn;

    T_CASE("chacha20-poly1305 RFC 8439 2.8.2");
    unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key, sizeof key);
    unhex("070000004041424344454647", nonce, sizeof nonce);
    adn = unhex("50515253c0c1c2c3c4c5c6c7", ad, sizeof ad);
    ptn = unhex(RFC8439_PT, pt, sizeof pt);
    aead_seal_ietf(key, nonce, ad, adn, pt, ptn, ct, tag);
    check_hex(ct, ptn, RFC8439_CT);
    check_hex(tag, 16, "1ae10b594f09e26a7e902ecbd0600691");
    T_EQ_INT(aead_open_ietf(key, nonce, ad, adn, ct, ptn, tag, out), 0);
    T_ASSERT(memcmp(out, pt, ptn) == 0);

    T_CASE("chacha20-poly1305 RFC 8439 A.5 (Noise nonce layout)");
    unhex("1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0", key, sizeof key);
    adn = unhex("f33388860000000000004e91", ad, sizeof ad);
    ctn = unhex(A5_CT, ct, sizeof ct);
    unhex("eead9d67890cbb22392336fea1851f38", tag, sizeof tag);
    /* The RFC's nonce 00000000 0102030405060708 is exactly 4 zero bytes and
     * a little-endian 64-bit counter. */
    T_EQ_INT(aead_open(key, 0x0807060504030201ull, ad, adn, ct, ctn, tag, out), 0);
    check_hex(out, ctn, A5_PT);
    aead_seal(key, 0x0807060504030201ull, ad, adn, out, ctn, out, pt); /* in place */
    T_ASSERT(memcmp(out, ct, ctn) == 0);
    T_ASSERT(memcmp(pt, tag, 16) == 0);
    T_EQ_INT(aead_open(key, 0x0807060504030200ull, ad, adn, ct, ctn, tag, out), -1);
}

static void test_aead_misuse(void)
{
    uint8_t key[32], ad[5] = {1, 2, 3, 4, 5}, pt[64], ct[64], tag[16], out[64], zero[64];
    size_t i, bit;
    memset(key, 7, sizeof key);
    memset(zero, 0, sizeof zero);
    for (i = 0; i < sizeof pt; i++)
        pt[i] = (uint8_t)(i * 31u + 1u);

    T_CASE("aead: every bit flip of ciphertext, tag and ad is rejected and wipes");
    aead_seal(key, 42, ad, sizeof ad, pt, sizeof pt, ct, tag);
    for (bit = 0; bit < 8 * (sizeof ct + sizeof tag + sizeof ad); bit++) {
        uint8_t c2[64], t2[16], a2[5];
        memcpy(c2, ct, sizeof c2);
        memcpy(t2, tag, sizeof t2);
        memcpy(a2, ad, sizeof a2);
        if (bit < 8 * sizeof ct)
            c2[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        else if (bit < 8 * (sizeof ct + sizeof tag))
            t2[bit / 8 - sizeof ct] ^= (uint8_t)(1u << (bit % 8));
        else
            a2[bit / 8 - sizeof ct - sizeof tag] ^= (uint8_t)(1u << (bit % 8));
        memset(out, 0xee, sizeof out);
        if (aead_open(key, 42, a2, sizeof a2, c2, sizeof c2, t2, out) != -1 || memcmp(out, zero, sizeof out) != 0) {
            t_fail(__FILE__, __LINE__, "bit %u accepted or not wiped", (unsigned)bit);
            break;
        }
        t_checks++;
    }
    T_CASE("aead: wrong nonce or key rejected");
    T_EQ_INT(aead_open(key, 43, ad, sizeof ad, ct, sizeof ct, tag, out), -1);
    key[0] ^= 1;
    T_EQ_INT(aead_open(key, 42, ad, sizeof ad, ct, sizeof ct, tag, out), -1);
    key[0] ^= 1;

    T_CASE("aead: in place, and failure wipes the in-place buffer");
    memcpy(out, pt, sizeof out);
    aead_seal(key, 42, ad, sizeof ad, out, sizeof out, out, tag);
    T_ASSERT(memcmp(out, ct, sizeof out) == 0);
    T_EQ_INT(aead_open(key, 42, ad, sizeof ad, out, sizeof out, tag, out), 0);
    T_ASSERT(memcmp(out, pt, sizeof out) == 0);
    aead_seal(key, 42, ad, sizeof ad, out, sizeof out, out, tag);
    tag[0] ^= 0x80;
    T_EQ_INT(aead_open(key, 42, ad, sizeof ad, out, sizeof out, tag, out), -1);
    T_ASSERT(memcmp(out, zero, sizeof out) == 0);

    T_CASE("aead: empty plaintext and ad, NULL pointers");
    aead_seal(key, 0, NULL, 0, NULL, 0, NULL, tag);
    T_EQ_INT(aead_open(key, 0, NULL, 0, NULL, 0, tag, NULL), 0);
    T_EQ_INT(aead_open(key, 1, NULL, 0, NULL, 0, tag, NULL), -1);
    T_EQ_INT(aead_open(key, 0, ad, 1, NULL, 0, tag, NULL), -1);
    T_CASE("aead: max nonce");
    aead_seal(key, UINT64_MAX, ad, sizeof ad, pt, sizeof pt, ct, tag);
    T_EQ_INT(aead_open(key, UINT64_MAX, ad, sizeof ad, ct, sizeof ct, tag, out), 0);
    T_ASSERT(memcmp(out, pt, sizeof pt) == 0);
}

static void test_aead_wycheproof(void)
{
    char *text = t_read_file(FIX "wycheproof_chacha20_poly1305.txt", NULL), *cur = text, *f[9];
    uint8_t key[32], nonce[12], ad[128], msg[1024], ct[1024], tag[16], out[1024];
    int nf, total = 0, valid = 0;
    T_CASE("chacha20-poly1305 Wycheproof subset");
    T_ASSERT(text != NULL);
    while (text && (nf = t_next_record(&cur, f, 9)) >= 0) {
        size_t adn, mn, cn;
        int want_ok, r;
        if (nf != 9 || t_unhex(f[3], key, 32) != 32 || t_unhex(f[4], nonce, 12) != 12 ||
            t_unhex(f[8], tag, 16) != 16) {
            t_fail(__FILE__, __LINE__, "bad record tcId %s", nf > 0 ? f[0] : "?");
            continue;
        }
        adn = t_unhex(f[5], ad, sizeof ad);
        mn = t_unhex(f[6], msg, sizeof msg);
        cn = t_unhex(f[7], ct, sizeof ct);
        if (adn == (size_t)-1 || mn == (size_t)-1 || cn != mn) {
            t_fail(__FILE__, __LINE__, "bad record tcId %s", f[0]);
            continue;
        }
        want_ok = strcmp(f[1], "valid") == 0;
        r = aead_open_ietf(key, nonce, ad, adn, ct, cn, tag, out);
        if ((r == 0) != want_ok || (r == 0 && memcmp(out, msg, mn) != 0))
            t_fail(__FILE__, __LINE__, "tcId %s (%s): open returned %d", f[0], f[2], r);
        if (want_ok) {
            uint8_t c2[1024], t2[16];
            aead_seal_ietf(key, nonce, ad, adn, msg, mn, c2, t2);
            if (memcmp(c2, ct, cn) != 0 || memcmp(t2, tag, 16) != 0)
                t_fail(__FILE__, __LINE__, "tcId %s: seal differs", f[0]);
            valid++;
        }
        t_checks++;
        total++;
    }
    T_ASSERT(total >= 30 && valid >= 10);
    free(text);
}

/* ---- X25519 -------------------------------------------------------------------- */

static void test_x25519(void)
{
    uint8_t k[32], u[32], out[32], a[32], b[32], pa[32], pb[32], s1[32], s2[32];
    int i;

    T_CASE("x25519 RFC 7748 5.2");
    unhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", k, 32);
    unhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u, 32);
    T_EQ_INT(x25519_shared(out, k, u), 0);
    check_hex(out, 32, "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    unhex("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d", k, 32);
    /* The high bit of u must be masked (RFC 7748 section 5). */
    unhex("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493", u, 32);
    T_EQ_INT(x25519_shared(out, k, u), 0);
    check_hex(out, 32, "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957");

    T_CASE("x25519 RFC 7748 5.2 iterated 1 and 1000");
    memset(k, 0, 32);
    k[0] = 9;
    memcpy(u, k, 32);
    for (i = 1; i <= 1000; i++) {
        T_EQ_INT(x25519_shared(out, k, u), 0);
        memcpy(u, k, 32);
        memcpy(k, out, 32);
        if (i == 1)
            check_hex(k, 32, "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079");
    }
    check_hex(k, 32, "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51");

    T_CASE("x25519 RFC 7748 6.1");
    unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a, 32);
    unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b, 32);
    x25519_public(pa, a);
    x25519_public(pb, b);
    check_hex(pa, 32, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    check_hex(pb, 32, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    T_EQ_INT(x25519_shared(s1, a, pb), 0);
    T_EQ_INT(x25519_shared(s2, b, pa), 0);
    check_hex(s1, 32, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    T_ASSERT(memcmp(s1, s2, 32) == 0);

    T_CASE("x25519 low-order points give -1 and a wiped output");
    memset(u, 0, 32); /* 0 */
    memset(out, 0xaa, 32);
    T_EQ_INT(x25519_shared(out, a, u), -1);
    T_ASSERT(crypto_ct_equal(out, u, 32));
    u[0] = 1; /* 1 */
    T_EQ_INT(x25519_shared(out, a, u), -1);
    /* order 8: e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800 */
    unhex("e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800", u, 32);
    T_EQ_INT(x25519_shared(out, a, u), -1);
    /* p - 1, p, p + 1 (non-canonical encodings of low-order points) */
    unhex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", u, 32);
    T_EQ_INT(x25519_shared(out, a, u), -1);
    unhex("edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", u, 32);
    T_EQ_INT(x25519_shared(out, a, u), -1);
    unhex("eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", u, 32);
    T_EQ_INT(x25519_shared(out, a, u), -1);
}

static void test_x25519_wycheproof(void)
{
    char *text = t_read_file(FIX "wycheproof_x25519.txt", NULL), *cur = text, *f[6];
    uint8_t pub[32], priv[32], shared[32], out[32];
    int nf, total = 0, zero = 0;
    T_CASE("x25519 Wycheproof subset");
    T_ASSERT(text != NULL);
    while (text && (nf = t_next_record(&cur, f, 6)) >= 0) {
        int r, want_zero;
        if (nf != 6 || t_unhex(f[3], pub, 32) != 32 || t_unhex(f[4], priv, 32) != 32 ||
            t_unhex(f[5], shared, 32) != 32) {
            t_fail(__FILE__, __LINE__, "bad record tcId %s", nf > 0 ? f[0] : "?");
            continue;
        }
        /* Every X25519 vector has a defined result ("acceptable" only marks
         * inputs some libraries reject); ours rejects exactly the all-zero
         * shared secret. */
        want_zero = strstr(f[2], "ZeroSharedSecret") != NULL;
        r = x25519_shared(out, priv, pub);
        if (want_zero ? r != -1 : (r != 0 || memcmp(out, shared, 32) != 0))
            t_fail(__FILE__, __LINE__, "tcId %s (%s): returned %d", f[0], f[2], r);
        zero += want_zero;
        t_checks++;
        total++;
    }
    T_ASSERT(total >= 30 && zero >= 3);
    free(text);
}

/* ---- Ed25519 ------------------------------------------------------------------- */

static void test_ed25519_rfc8032(void)
{
    char *text = t_read_file(FIX "rfc8032_ed25519.txt", NULL), *cur = text, *f[5];
    uint8_t seed[32], pub[32], want_pub[32], secret[64], sig[64], want_sig[64], msg[1024];
    int nf, total = 0;
    T_CASE("ed25519 RFC 8032 7.1");
    T_ASSERT(text != NULL);
    while (text && (nf = t_next_record(&cur, f, 5)) >= 0) {
        size_t mn;
        uint8_t seed_copy[32];
        if (nf != 5 || t_unhex(f[1], seed, 32) != 32 || t_unhex(f[2], want_pub, 32) != 32 ||
            (mn = t_unhex(f[3], msg, sizeof msg)) == (size_t)-1 || t_unhex(f[4], want_sig, 64) != 64) {
            t_fail(__FILE__, __LINE__, "bad record %s", nf > 0 ? f[0] : "?");
            continue;
        }
        memcpy(seed_copy, seed, 32);
        ed25519_keypair(pub, secret, seed);
        T_ASSERT(memcmp(seed, seed_copy, 32) == 0); /* seed is const */
        if (memcmp(pub, want_pub, 32) != 0)
            t_fail(__FILE__, __LINE__, "TEST %s: public key differs", f[0]);
        T_ASSERT(memcmp(secret, seed, 32) == 0 && memcmp(secret + 32, pub, 32) == 0);
        ed25519_sign(sig, secret, msg, mn);
        if (memcmp(sig, want_sig, 64) != 0)
            t_fail(__FILE__, __LINE__, "TEST %s: signature differs", f[0]);
        T_EQ_INT(ed25519_verify(want_sig, want_pub, msg, mn), 0);
        want_sig[mn % 64] ^= 0x10;
        T_EQ_INT(ed25519_verify(want_sig, want_pub, msg, mn), -1);
        want_sig[mn % 64] ^= 0x10;
        if (mn > 0) {
            msg[mn - 1] ^= 1;
            T_EQ_INT(ed25519_verify(want_sig, want_pub, msg, mn), -1);
            msg[mn - 1] ^= 1;
        }
        want_pub[3] ^= 4;
        T_EQ_INT(ed25519_verify(want_sig, want_pub, msg, mn), -1);
        total++;
    }
    T_EQ_INT(total, 5);
    free(text);
}

static void test_ed25519_bitflips(void)
{
    uint8_t seed[32], pub[32], secret[64], sig[64], msg[3] = {'a', 'b', 'c'};
    size_t bit;
    int accepted = 0;
    T_CASE("ed25519: every bit flip of the signature is rejected");
    memset(seed, 0x42, sizeof seed);
    ed25519_keypair(pub, secret, seed);
    ed25519_sign(sig, secret, msg, sizeof msg);
    T_EQ_INT(ed25519_verify(sig, pub, msg, sizeof msg), 0);
    for (bit = 0; bit < 512; bit++) {
        sig[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        accepted += ed25519_verify(sig, pub, msg, sizeof msg) == 0;
        sig[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    }
    T_EQ_INT(accepted, 0);
    T_CASE("ed25519: empty message with NULL pointer");
    ed25519_sign(sig, secret, NULL, 0);
    T_EQ_INT(ed25519_verify(sig, pub, NULL, 0), 0);
    T_EQ_INT(ed25519_verify(sig, pub, msg, 1), -1);
}

static void test_ed25519_wycheproof(void)
{
    char *text = t_read_file(FIX "wycheproof_ed25519.txt", NULL), *cur = text, *f[6];
    uint8_t pub[32], msg[2048], sig[128];
    int nf, total = 0, acceptable_ok = 0, acceptable = 0;
    T_CASE("ed25519 Wycheproof subset");
    T_ASSERT(text != NULL);
    while (text && (nf = t_next_record(&cur, f, 6)) >= 0) {
        size_t mn, sn;
        int r;
        if (nf != 6 || t_unhex(f[3], pub, 32) != 32 || (mn = t_unhex(f[4], msg, sizeof msg)) == (size_t)-1 ||
            (sn = t_unhex(f[5], sig, sizeof sig)) == (size_t)-1) {
            t_fail(__FILE__, __LINE__, "bad record tcId %s", nf > 0 ? f[0] : "?");
            continue;
        }
        /* A signature that is not 64 bytes cannot be passed at all: the API
         * takes uint8_t[64], so the caller's length check rejects it. */
        r = sn == 64 ? ed25519_verify(sig, pub, msg, mn) : -1;
        if (strcmp(f[1], "valid") == 0) {
            if (r != 0)
                t_fail(__FILE__, __LINE__, "tcId %s (%s): valid signature rejected", f[0], f[2]);
        } else if (strcmp(f[1], "invalid") == 0) {
            if (r != -1)
                t_fail(__FILE__, __LINE__, "tcId %s (%s): invalid signature accepted", f[0], f[2]);
        } else {
            acceptable++;
            acceptable_ok += r == 0;
        }
        t_checks++;
        total++;
    }
    /* The "acceptable" cases are small- and mixed-order public keys.
     * Monocypher does not check the order of public keys, so it accepts all
     * of them. Pinned so an upgrade that changes this is noticed; see
     * docs/crypto.md for the policy question. */
    T_ASSERT(total >= 40);
    T_EQ_INT(acceptable, 10);
    T_EQ_INT(acceptable_ok, ACCEPTABLE_ED25519_OK);
    free(text);
}

/* ---- BLAKE2b, HMAC-BLAKE2b, cookies --------------------------------------------- */

static void selftest_seq(uint8_t *out, size_t len, uint32_t seed)
{
    size_t i;
    uint32_t t, a = 0xDEAD4BADu * seed, b = 1;
    for (i = 0; i < len; i++) {
        t = a + b;
        a = b;
        b = t;
        out[i] = (uint8_t)(t >> 24);
    }
}

static void test_blake2b(void)
{
    static const size_t md_len[4] = {20, 32, 48, 64};
    static const size_t in_len[6] = {0, 3, 128, 129, 255, 1024};
    uint8_t in[1024], md[64], key[64], all[2 * 6 * (20 + 32 + 48 + 64)], out[64];
    size_t i, j, n = 0;

    T_CASE("blake2b RFC 7693 appendix A");
    blake2b(md, 64, NULL, 0, (const uint8_t *)"abc", 3);
    check_hex(md, 64,
              "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc95"
              "18d38aa8dbf1925ab92386edd4009923");

    T_CASE("blake2b RFC 7693 appendix E self-test (keyed and unkeyed)");
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 6; j++) {
            selftest_seq(in, in_len[j], (uint32_t)in_len[j]);
            blake2b(all + n, md_len[i], NULL, 0, in, in_len[j]);
            n += md_len[i];
            selftest_seq(key, md_len[i], (uint32_t)md_len[i]);
            blake2b(all + n, md_len[i], key, md_len[i], in, in_len[j]);
            n += md_len[i];
        }
    }
    T_EQ_INT(n, sizeof all);
    blake2b(md, 32, NULL, 0, all, n);
    check_hex(md, 32, "c23a7800d98123bd10f506c61e29da5603d763b8bbad2e737f5e765a7bccd475");

    T_CASE("blake2b keyed KAT (last entry of the reference blake2b-kat)");
    for (i = 0; i < 255; i++)
        in[i] = (uint8_t)i;
    for (i = 0; i < 64; i++)
        key[i] = (uint8_t)i;
    blake2b(md, 64, key, 64, in, 255);
    check_hex(md, 64,
              "142709d62e28fcccd0af97fad0f8465b971e82201dc51070faa0372aa43e92484be1c1e73ba10906d5d1853db6a4106e"
              "0a7bf9800d373d6dee2d46d62ef2a461");

    T_CASE("blake2b_cat equals blake2b of the concatenation, aliasing out");
    blake2b(md, 64, NULL, 0, in, 200);
    memcpy(out, in, 64);
    blake2b_cat(out, out, 64, in + 64, 136);
    T_ASSERT(memcmp(out, md, 64) == 0);
    blake2b_cat(out, NULL, 0, NULL, 0);
    blake2b(md, 64, NULL, 0, NULL, 0);
    T_ASSERT(memcmp(out, md, 64) == 0);

    /* Reference values: Python's hmac.new(key, msg, hashlib.blake2b) and
     * hashlib.blake2b(digest_size=16, key=...). */
    T_CASE("hmac-blake2b against Python's hmac module");
    hmac_blake2b(md, key, 32, (const uint8_t *)"what do ya want for nothing?", 28);
    check_hex(md, 64,
              "9ba08aa7f1ca427a11a0401c11fff5d92b79f0270ea921b62b1167a157cbb2cbc5923e4827fce96566befa90ea9a2d96"
              "8a9d5652f6cf4e62eebfa7012d1a24c8");
    hmac_blake2b(md, NULL, 0, NULL, 0);
    check_hex(md, 64,
              "198cd2006f66ff83fbbd913f78aca2251caf4f19fe9475aade8cf2091b99a68466775177424f58286886cbae822964"
              "4cec747237d4b721735485e17372fdf59c");
    {
        uint8_t k128[128], k131[131];
        memset(k128, 0x0b, sizeof k128);
        memset(k131, 0xaa, sizeof k131);
        hmac_blake2b(md, k128, sizeof k128, (const uint8_t *)"Hi There", 8);
        check_hex(md, 64,
                  "72de85b5dfc13a4a2e72ad43b491621cf6f5c43b532c49e140b2e9640d271e9fd199c7aed0f8e81341f12e870d0fe2"
                  "47de7ee1d21f12406098b2fe4ad4b8cdb9");
        hmac_blake2b(md, k131, sizeof k131, (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First",
                     54);
        check_hex(md, 64,
                  "a54b2943b2a20227d41ca46c0945af09bc1faefb2f49894c23aebc557fb79c4889dca74408dc865086667aedee4a31"
                  "85c53a49c80b814c4c5813ea0c8b38a8f8");
        hmac_blake2b_cat(out, k131, sizeof k131, (const uint8_t *)"Test Using Larger", 17,
                         (const uint8_t *)" Than Block-Size Key - Hash Key First", 37);
        T_ASSERT(memcmp(out, md, 64) == 0);
    }

    T_CASE("cookie_mac is keyed BLAKE2b-128");
    cookie_mac(md, key, (const uint8_t *)"198.51.100.7:6809|1767225600", 28);
    check_hex(md, 16, "27486e1fe6df529e14fe107b055efdd8");
    cookie_mac(md, key, NULL, 0);
    check_hex(md, 16, "3daf97bce7888fd59773c66bf647459c");
}

static void test_helpers(void)
{
    uint8_t a[33], b[33];
    size_t i;
    T_CASE("crypto_ct_equal and crypto_wipe_mem");
    for (i = 0; i < sizeof a; i++)
        a[i] = b[i] = (uint8_t)i;
    T_EQ_INT(crypto_ct_equal(a, b, sizeof a), 1);
    T_EQ_INT(crypto_ct_equal(a, b, 0), 1);
    for (i = 0; i < sizeof a * 8; i++) {
        b[i / 8] ^= (uint8_t)(1u << (i % 8));
        if (crypto_ct_equal(a, b, sizeof a) != 0)
            t_fail(__FILE__, __LINE__, "bit %u not noticed", (unsigned)i);
        b[i / 8] ^= (uint8_t)(1u << (i % 8));
    }
    crypto_wipe_mem(a, sizeof a);
    for (i = 0; i < sizeof a; i++)
        T_EQ_INT(a[i], 0);
    crypto_wipe_mem(NULL, 0);
}

void suite_aead(void)
{
    test_aead_rfc8439();
    test_aead_misuse();
    test_aead_wycheproof();
    test_x25519();
    test_x25519_wycheproof();
    test_ed25519_rfc8032();
    test_ed25519_bitflips();
    test_ed25519_wycheproof();
    test_blake2b();
    test_helpers();
}
