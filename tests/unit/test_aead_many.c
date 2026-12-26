/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* aead_seal_many and aead_open_many (src/crypto/aead.h) against aead_seal and
 * aead_open, message by message, for every implementation this processor can
 * run (src/crypto/aead_many.h): the vector code and the portable one. On x86-64
 * under an emulator that runs AVX2 without saying so, build with
 * -DOPENFSD_ASSUME_AVX2; -DOPENFSD_NO_SIMD leaves only the portable one.
 *
 * AEAD_MANY_ROUNDS=N runs N random batches in place of a few hundred (a batch
 * is 50 jobs on average), AEAD_MANY_SEED=N others. */
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "harness.h"
#include "suites.h"

#include "crypto/aead_many.h"

#define MAX_JOBS 100
#define MAX_LEN 1300
#define MAX_AD 40
#define GUARD 16
#define ROOM (GUARD + 16 + MAX_LEN + GUARD) /* guard, up to 15 of misalignment, data, guard */
#define DEFAULT_ROUNDS 300

/* ---- numbers -------------------------------------------------------------- */

static uint64_t rng_state;

static uint64_t rnd(void) /* splitmix64 */
{
    uint64_t z = (rng_state += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

static size_t below(size_t n) { return (size_t)(rnd() % n); }

static void rnd_bytes(uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)rnd();
}

static uint64_t env_number(const char *name, uint64_t otherwise)
{
    const char *s = getenv(name);
    uint64_t n = 0;
    if (s == NULL || *s == 0)
        return otherwise;
    for (; *s >= '0' && *s <= '9'; s++)
        n = n * 10 + (uint64_t)(*s - '0');
    return n;
}

/* ---- known answers -------------------------------------------------------- */

typedef struct {
    const char *name, *key;
    uint64_t n;
    const char *ad, *ct, *tag;
} known;

/* RFC 8439 appendix A.5, whose nonce is laid out as Noise's. Its plaintext is
 * checked in test_aead.c; here aead_open gives it. */
static const known A5 = {
    "RFC 8439 A.5", "1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0", 0x0807060504030201u,
    "f33388860000000000004e91",
    "64a0861575861af460f062c79be643bd5e805cfd345cf389f108670ac76c8cb24c6cfc18755d43eea09ee94e382d26b0bdb7b73c32"
    "1b0100d4f03b7f355894cf332f830e710b97ce98c8a84abd0b948114ad176e008d33bd60f982b1ff37c8559797a06ef4f0ef61c186"
    "324e2b3506383606907b6a7c02b0f9f6157b53c867e4b9166c767b804d46a59b5216cde7a4e99040c5a40433225ee282a1b0a06c52"
    "3eaf4534d7f83fa1155b0047718cbc546a0d072b04b3564eea1b422273f548271a0bb2316053fa76991955ebd63159434ecebb4e46"
    "6dae5a1073a6727627097a1049e617d91d361094fa68f0ff77987130305beaba2eda04df997b714d6c6f2c29a6ad5cb4022b02709b",
    "eead9d67890cbb22392336fea1851f38"};

/* Messages made so that Poly1305's sum, before the last addition, is the value
 * named (p = 2^130 - 5). For 0, 1 and 4 an implementation holds p more than that
 * before its final reduction, which random messages never bring about. Made
 * and checked with an implementation in Python that shares nothing with ours. */
static const known EDGES[] = {
    {"0", "a315d222b5326ff2051b6bb5c600f951fc10bf4654651fed37bdfddf29d5dcb1",
     0xfbf5bc87f9053393u, "6c250018e35a6eee1528f06013",
     "1528f06013807a4136ec13622909af9731b2e7b24db0bdb46bce7694904265fd933305f987bcf5fb6c250018e35a6eee",
     "0957eb884fe6a66e59f8f0962683621c"},
    {"1", "8fb9ae7a9a0561cb25a5503b349d55cd1e7d46c47337be2450d9c340610d7769",
     0xe330336a9a1eb563u, "291aa4d3f6b44c69d7fb50791c",
     "d7fb50791c3427054c934abe929fd780a8fbbdd3db88fe09553e7addcf882cf963b51e9a6a3330e3291aa4d3f6b44c69",
     "aee7c3f555240523566f0133685137c7"},
    {"4", "c5dbefd24ad1b12ac25c2d4e3230cc5ec5b8a4be5f38c77c8b9fa3f5279d2519",
     0xa88a8ced5b913ac3u, "a4a28414bb9424904099b1d0f8",
     "4099b1d0f8a4244f9077b3b13113cf98025609530c0cdbff599540fdafbb9c88c33a915bed8c8aa8a4a28414bb942490",
     "a059d9d8ff86e3e4fd9c04b4b4f5df3f"},
    {"5", "ce7a87020bc2030cfd3da159fab3fd672dc00ab3e7ec8d2a612b37b3b5c71957",
     0xf8e865fc4b149ee9u, "55e5d5bf3c5af53b009cc7ec37",
     "009cc7ec37c8a3d56efb184c0ac563c805f9f3725ee5665e00127969e00b7b24e99e144bfc65e8f855e5d5bf3c5af53b",
     "652b708c7ef2c2d6f753c64bce022ffd"},
    {"2^128 - 1", "d3f4a3947d3e4ee6e880566023d72d4663a09fca7e807828e1871a87141d1d57",
     0x27a8397288e6738eu, "3e7a8b315525b469ae4834e0c7",
     "ae4834e0c7b958676148be869859dfef38ef46df92e5db11007751cbf4a339ec8e73e6887239a8273e7a8b315525b469",
     "5edb7caa8600837f2b845c645494c622"},
    {"2^128", "b7d79c458c304567bae479d68520dc6f72db586065231bb4480cb2a6fb3595ce",
     0xa180c479fbf1b2c3u, "ad6e512be4e63493017d1b3a17",
     "017d1b3a17470dce1aa331de8b365cdae044ce4e706fc53833b5201745a228c1c3b2f1fb79c480a1ad6e512be4e63493",
     "14ad055886e1233e88ebbdceef8984a2"},
    {"2^129", "2b537ff78b60f43c7b41300b6adefe2daef174325ec1677d1e27e2af9d564eab",
     0xf21ec71161351c13u, "b4985834f47ba3f0c0b63156b6",
     "c0b63156b6da3f9f0f51ddd30a2a8a755b1ccd43546a6abdf73d0c3e94bce14a131c356111c71ef2b4985834f47ba3f0",
     "b229c543e05a347ea61b702b270544e3"},
    {"p - 1", "bfd643b97c0ad45d2b10292a14d919ebabf5bbaffd3e94fbaa6b25748a8af55a",
     0xa15348931f4df160u, "3b6cce49efedb26709c1c00e9f",
     "09c1c00e9f2963a60d6c0ec347611ea4ae30da9b938c3d77a6992edd44c87bfc60f14d1f934853a13b6cce49efedb267",
     "3d038e28c5d63f453f6cf0e3db7d28c0"},
    {"p - 5", "d8c126ca779662862d8ddf4c9f0bbdcf4efe1071a53a78119c6b60f2cc7fc71a",
     0x5825bfb58f0ee35du, "868a00db51d38e606343367c3f",
     "6343367c3faa47808d0c7e2f57674e75f3b104e7f5d9134e65b77cbb3b3e100d5de30e8fb5bf2558868a00db51d38e60",
     "71223b4c036898142f3424a80dbb2350"},
    {"2^130 - 2^64", "8dc7c6e4261b1b17b81d271b740c4df218ef6e7d3aeb1514064e96ccfb850987",
     0x4fc077f77eb77584u, "06b9751aa24247fad4465d25ef",
     "d4465d25efeb97d1c03c1e8eaeb170b078f2ec53df5bdb9757386f3b2f431ecd8475b77ef777c04f06b9751aa24247fa",
     "29d47c5b4bd3ee9424f14da7f46637a8"}
};

/* A known message in every place of a batch among others, sealed and opened. */
static void check_known(const aead_many_impl *im, const known *v)
{
    static uint8_t out[21][300], back[21][300];
    uint8_t key[32], other[32], ad[32], ct[300], pt[300], tag[16], tags[21][16], ok[21];
    aead_job j[21];
    const size_t adn = t_unhex(v->ad, ad, sizeof ad), n = t_unhex(v->ct, ct, sizeof ct);
    size_t count, at, i;

    T_ASSERT(t_unhex(v->key, key, sizeof key) == 32 && t_unhex(v->tag, tag, sizeof tag) == 16);
    T_ASSERT(adn != (size_t)-1 && n != (size_t)-1);
    T_EQ_INT(aead_open(key, v->n, ad, adn, ct, n, tag, pt), 0);
    memset(other, 7, sizeof other);
    for (count = 1; count <= 21; count += count < 9 ? 1 : 6) {
        for (at = 0; at < count; at++) {
            for (i = 0; i < count; i++) {
                j[i].key = i == at ? key : other;
                j[i].n = i == at ? v->n : i;
                j[i].ad = ad;
                j[i].ad_len = i == at ? adn : i;
                j[i].pt = pt;
                j[i].len = i == at ? n : (i * 37) % n;
                j[i].ct = out[i];
                j[i].tag = tags[i];
            }
            im->seal(j, count);
            T_ASSERT(memcmp(out[at], ct, n) == 0 && memcmp(tags[at], tag, 16) == 0);
            for (i = 0; i < count; i++) {
                j[i].pt = out[i];
                j[i].ct = back[i];
            }
            im->open(j, count, ok);
            T_ASSERT(ok[at] == 1 && memcmp(back[at], pt, n) == 0);
            tags[at][at % 16] ^= 1;
            im->open(j, count, ok);
            T_ASSERT(ok[at] == 0);
        }
    }
}

/* ---- random batches ------------------------------------------------------- */

static uint8_t keys[MAX_JOBS][33], ads[MAX_JOBS][MAX_AD + 16], src[MAX_JOBS][ROOM], dst[MAX_JOBS][ROOM];
static uint8_t back[MAX_JOBS][ROOM], tagbuf[MAX_JOBS][GUARD + 32], want_ct[MAX_JOBS][MAX_LEN], want_tag[MAX_JOBS][16];
static uint8_t text[MAX_JOBS][MAX_LEN];
static aead_job jobs[MAX_JOBS];

/* Whether a buffer is untouched outside the n bytes that start at from. */
static int guards_ok(const uint8_t *buf, size_t room, size_t from, size_t n)
{
    size_t i;
    for (i = 0; i < room; i++)
        if ((i < from || i >= from + n) && buf[i] != 0xa5)
            return 0;
    return 1;
}

static int all_zero(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != 0)
            return 0;
    return 1;
}

/* Lengths as they come: all alike (one frame to many), short ones, anything. */
static size_t pick_len(unsigned kind, size_t common)
{
    static const size_t edges[] = {0,  1,  15, 16,  17,  31,  32,  63,  64,  65,  79,   80,   127,
                                   128, 129, 143, 144, 191, 192, 193, 255, 256, 1100, 1199, 1200, 1300};
    switch (kind) {
    case 0: return common;
    case 1: return 60 + below(61);
    case 2: return edges[below(sizeof edges / sizeof edges[0])];
    default: return below(MAX_LEN + 1);
    }
}

/* One batch: sealed, compared, damaged here and there, opened, compared.
 * Returns the number of messages. */
static size_t random_batch(const aead_many_impl *im)
{
    const size_t n = 1 + below(MAX_JOBS), common = rnd() & 1 ? 60 + below(61) : below(MAX_LEN + 1);
    const unsigned kind = (unsigned)below(4), damage = (unsigned)below(3);
    const int shared = below(4) == 0; /* one plaintext for all */
    uint8_t ok[MAX_JOBS + 1], bad[MAX_JOBS];
    size_t at[MAX_JOBS], tag_at[MAX_JOBS], out_at[MAX_JOBS], i;
    int in_place[MAX_JOBS];

    memset(src, 0xa5, sizeof src[0] * n);
    memset(dst, 0xa5, sizeof dst[0] * n);
    memset(tagbuf, 0xa5, sizeof tagbuf[0] * n);
    for (i = 0; i < n; i++) {
        aead_job *j = &jobs[i];
        const size_t key_at = below(2), ad_at = below(16);
        at[i] = GUARD + below(16);
        out_at[i] = GUARD + below(16);
        tag_at[i] = GUARD + below(16);
        in_place[i] = !shared && (rnd() & 1);
        rnd_bytes(keys[i], sizeof keys[i]);
        rnd_bytes(ads[i], sizeof ads[i]);
        j->key = keys[i] + key_at;
        j->n = below(4) == 0 ? rnd() : below(1000);
        j->ad = ads[i] + ad_at;
        j->ad_len = kind == 0 ? 11 + below(3) : below(MAX_AD + 1);
        j->len = pick_len(kind, common);
        if (shared && i > 0) {
            j->len = j->len < jobs[0].len ? j->len : jobs[0].len;
            j->pt = jobs[0].pt;
        } else {
            uint8_t *p = src[i] + at[i];
            const size_t fill = below(8);
            if (fill < 2)
                memset(p, fill == 0 ? 0 : 0xff, j->len);
            else
                rnd_bytes(p, j->len);
            j->pt = p;
        }
        if (j->len > 0) /* jobs[0].pt may be NULL then */
            memcpy(text[i], j->pt, j->len);
        j->ct = in_place[i] ? src[i] + at[i] : dst[i] + out_at[i];
        j->tag = tagbuf[i] + tag_at[i];
        if (j->len == 0 && (rnd() & 1))
            j->pt = NULL, j->ct = NULL;
        if (j->ad_len == 0 && (rnd() & 1))
            j->ad = NULL;
        aead_seal(j->key, j->n, j->ad, j->ad_len, j->pt, j->len, want_ct[i], want_tag[i]);
    }

    im->seal(jobs, n);
    for (i = 0; i < n; i++) {
        const aead_job *j = &jobs[i];
        int good = memcmp(tagbuf[i] + tag_at[i], want_tag[i], 16) == 0;
        good = good && (j->len == 0 || memcmp(j->ct, want_ct[i], j->len) == 0);
        good = good && guards_ok(tagbuf[i], sizeof tagbuf[i], tag_at[i], 16);
        good = good && (shared && i > 0 ? 1 : guards_ok(src[i], ROOM, at[i], j->len));
        good = good && guards_ok(dst[i], ROOM, out_at[i], in_place[i] ? 0 : j->len);
        good = good && (in_place[i] || j->len == 0 || memcmp(j->pt, text[i], j->len) == 0);
        if (!good) {
            t_fail(__FILE__, __LINE__, "%s: seal: job %u of %u, %u bytes, ad %u, differs", im->name, (unsigned)i,
                   (unsigned)n, (unsigned)j->len, (unsigned)j->ad_len);
            return n;
        }
    }

    /* Open them: none, one or a third damaged, each in one of five ways. */
    memset(back, 0xa5, sizeof back[0] * n);
    memset(bad, 0, sizeof bad);
    if (damage == 1)
        bad[below(n)] = 1;
    for (i = 0; i < n; i++) {
        aead_job *j = &jobs[i];
        in_place[i] = (int)(rnd() & 1);
        if (damage == 2)
            bad[i] = below(3) == 0;
        memcpy(dst[i] + out_at[i], want_ct[i], j->len);
        j->pt = dst[i] + out_at[i];
        j->ct = in_place[i] ? dst[i] + out_at[i] : back[i] + at[i];
        if (!bad[i])
            continue;
        switch (below(5)) {
        case 0: j->n ^= (uint64_t)1 << below(64); break;
        case 1: keys[i][1 + below(31)] ^= (uint8_t)(1u << below(8)); break;
        case 2:
            if (j->ad_len > 0) {
                ads[i][(size_t)(j->ad - ads[i]) + below(j->ad_len)] ^= (uint8_t)(1u << below(8));
                break;
            } /* fall through */
        case 3:
            if (j->len > 0) {
                dst[i][out_at[i] + below(j->len)] ^= (uint8_t)(1u << below(8));
                break;
            } /* fall through */
        default: tagbuf[i][tag_at[i] + below(16)] ^= (uint8_t)(1u << below(8)); break;
        }
        T_ASSERT(aead_open(j->key, j->n, j->ad, j->ad_len, j->pt, j->len, j->tag, want_ct[i]) == -1);
    }
    memset(ok, 0xa5, sizeof ok);
    im->open(jobs, n, ok);
    for (i = 0; i < n; i++) {
        const aead_job *j = &jobs[i];
        const int good = ok[i] == !bad[i] &&
                         (bad[i] ? all_zero(j->ct, j->len) : memcmp(j->ct, text[i], j->len) == 0) &&
                         guards_ok(back[i], ROOM, at[i], in_place[i] ? 0 : j->len);
        if (!good) {
            t_fail(__FILE__, __LINE__, "%s: open: job %u of %u, %u bytes, ad %u, damaged %u: ok is %u", im->name,
                   (unsigned)i, (unsigned)n, (unsigned)j->len, (unsigned)j->ad_len, bad[i], ok[i]);
            return n;
        }
    }
    T_ASSERT(ok[n] == 0xa5);
    return n;
}

/* ---- forgeries ------------------------------------------------------------ */

/* Nine voice frames, one damaged: every bit of its tag, data and ad in turn. */
static void check_every_bit(const aead_many_impl *im)
{
    enum { N = 9, LEN = 61, AD = 13, BITS = 8 * (LEN + AD + 16) };
    uint8_t key[N][32], ad[N][AD], pt[LEN], ct[N][LEN], tag[N][16], out[N][LEN], ok[N];
    aead_job j[N];
    size_t i, b, wrong = 0;
    rnd_bytes(key[0], sizeof key);
    rnd_bytes(ad[0], sizeof ad);
    rnd_bytes(pt, sizeof pt);
    for (i = 0; i < N; i++) {
        j[i].key = key[i], j[i].n = i, j[i].ad = ad[i], j[i].ad_len = AD;
        j[i].pt = pt, j[i].len = LEN, j[i].ct = ct[i], j[i].tag = tag[i];
    }
    im->seal(j, N);
    for (i = 0; i < N; i++)
        j[i].pt = ct[i], j[i].ct = out[i];
    for (b = 0; b < BITS; b++) {
        const size_t who = b % N, byte = b / 8;
        uint8_t *p = byte < LEN ? &ct[who][byte] : byte < LEN + AD ? &ad[who][byte - LEN] : &tag[who][byte - LEN - AD];
        *p ^= (uint8_t)(1u << (b % 8));
        memset(out, 0x55, sizeof out);
        im->open(j, N, ok);
        for (i = 0; i < N; i++)
            wrong += i == who ? ok[i] != 0 || !all_zero(out[i], LEN) : ok[i] != 1 || memcmp(out[i], pt, LEN) != 0;
        *p ^= (uint8_t)(1u << (b % 8));
    }
    T_EQ_INT(wrong, 0);
}

/* A message longer than any buffer inside, between short ones; and none. */
static void check_odd_batches(const aead_many_impl *im)
{
    enum { BIG = 12000 };
    static uint8_t pt[BIG], ct[7][BIG], want[BIG], out[BIG];
    static const size_t lens[7] = {60, BIG, 11200, 11201, 0, 11199, 120};
    uint8_t key[32], tag[7][16], want_t[16], ok[7];
    aead_job j[7];
    size_t i;
    rnd_bytes(key, sizeof key);
    rnd_bytes(pt, sizeof pt);
    for (i = 0; i < 7; i++) {
        j[i].key = key, j[i].n = ~(uint64_t)0 - i, j[i].ad = pt, j[i].ad_len = i == 3 ? 5000 : i;
        j[i].pt = pt, j[i].len = lens[i], j[i].ct = ct[i], j[i].tag = tag[i];
    }
    im->seal(j, 7);
    for (i = 0; i < 7; i++) {
        aead_seal(key, j[i].n, pt, j[i].ad_len, pt, lens[i], want, want_t);
        T_ASSERT(memcmp(want, ct[i], lens[i]) == 0 && memcmp(want_t, tag[i], 16) == 0);
        j[i].pt = j[i].ct; /* in place */
    }
    tag[1][3] ^= 4;
    im->open(j, 7, ok);
    for (i = 0; i < 7; i++) {
        memcpy(out, pt, lens[i]);
        T_EQ_INT(ok[i], i != 1);
        T_ASSERT(i == 1 ? all_zero(ct[i], lens[i]) : memcmp(ct[i], out, lens[i]) == 0);
    }
    im->seal(NULL, 0);
    im->open(NULL, 0, NULL);
}

/* The two functions everything else calls. */
static void check_public(void)
{
    uint8_t key[2][32], ct[2][90], tag[2][16], want[90], want_t[16], pt[90], ok[2];
    aead_job j[2];
    size_t i;
    rnd_bytes(key[0], sizeof key);
    rnd_bytes(pt, sizeof pt);
    for (i = 0; i < 2; i++) {
        j[i].key = key[i], j[i].n = 5 + i, j[i].ad = pt, j[i].ad_len = 12;
        j[i].pt = pt, j[i].len = 90, j[i].ct = ct[i], j[i].tag = tag[i];
    }
    aead_seal_many(j, 2);
    for (i = 0; i < 2; i++) {
        aead_seal(key[i], 5 + i, pt, 12, pt, 90, want, want_t);
        T_ASSERT(memcmp(ct[i], want, 90) == 0 && memcmp(tag[i], want_t, 16) == 0);
        j[i].pt = ct[i];
    }
    tag[0][0] ^= 1;
    aead_open_many(j, 2, ok);
    T_ASSERT(ok[0] == 0 && ok[1] == 1 && all_zero(ct[0], 90) && memcmp(ct[1], pt, 90) == 0);
}

void suite_aead_many(void)
{
    const aead_many_impl *impls;
    const size_t n = aead_many_impls(&impls);
    const uint64_t rounds = env_number("AEAD_MANY_ROUNDS", DEFAULT_ROUNDS);
    const uint64_t seed = env_number("AEAD_MANY_SEED", 8439);
    size_t i, k;

    T_ASSERT(n >= 1 && strcmp(impls[n - 1].name, "portable") == 0);
    for (i = 0; i < n; i++) {
        const aead_many_impl *im = &impls[i];
        uint64_t r, messages = 0;
        const int before = t_failures;

        rng_state = seed;
        T_CASE("aead_many: known answers");
        check_known(im, &A5);
        for (k = 0; k < sizeof EDGES / sizeof EDGES[0]; k++)
            check_known(im, &EDGES[k]);
        T_CASE("aead_many: every single bit changed");
        check_every_bit(im);
        T_CASE("aead_many: long messages, empty batches");
        check_odd_batches(im);
        T_CASE("aead_many: random batches");
        for (r = 0; r < rounds && t_failures < before + 5; r++)
            messages += random_batch(im);
        if (rounds != DEFAULT_ROUNDS)
            printf("aead_many: %s: %.0f messages\n", im->name, (double)messages);
    }
    T_CASE("aead_many: the functions in aead.h");
    check_public();
}
