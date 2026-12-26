/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ChaCha20-Poly1305 (RFC 8439) for many messages at once, each with its own
 * key and packet number (aead_seal_many, aead_open_many in aead.h).
 *
 * A voice packet is two or three ChaCha20 blocks and six to ten Poly1305
 * blocks: too short for code that is parallel inside one message. So the
 * parallelism here is across messages:
 *
 *   ChaCha20   Each vector lane computes another block: any block of any
 *              message, the block 0 that gives the Poly1305 key included.
 *              Lanes are filled from all messages in turn, so none is idle but
 *              in the last vector of a chunk. AVX2 has 8 lanes; NEON has 4, and
 *              two vectors of 4 are interleaved, because one alone waits
 *              for its own results half of the time.
 *   Poly1305   Four messages in step, a message that ends making room for the
 *              next. With AVX2 in vectors, a message per lane, 26-bit limbs;
 *              otherwise in 64-bit registers, 64x64 to 128-bit products,
 *              where the interleaving is what keeps the multiplier busy.
 *
 * Whatever has no vector code (core/cpu.h) runs a loop over aead_seal and
 * aead_open, and so does a message too long for the keystream buffer.
 *
 * Constant time: secrets go through additions, xors, shifts by constants, masks
 * and 32- and 64-bit multiplications only. Branches and addresses depend on
 * lengths, the number of jobs and on whether a tag matched: all public.
 * See docs/crypto.md. */
#include "crypto/aead_many.h"

#include <string.h>

#include "core/cpu.h"

/* Not on 64-bit Windows with GCC, which has a history of misplacing 32-byte
 * vectors on the stack there (GCC bug 54412). Windows builds are mostly clients
 * with one connection: they take the portable path. */
#if defined(CPU_X86) && !(defined(_WIN32) && !defined(__clang__))
#define MANY_AVX2 1
#elif defined(CPU_NEON) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define MANY_NEON 1
#endif

/* ---- portable ------------------------------------------------------------- */

static void seal_portable(const aead_job *job, size_t njobs)
{
    size_t i;
    for (i = 0; i < njobs; i++)
        aead_seal(job[i].key, job[i].n, job[i].ad, job[i].ad_len, job[i].pt, job[i].len, job[i].ct, job[i].tag);
}

static void open_portable(const aead_job *job, size_t njobs, uint8_t *ok)
{
    size_t i;
    for (i = 0; i < njobs; i++)
        ok[i] = aead_open(job[i].key, job[i].n, job[i].ad, job[i].ad_len, job[i].pt, job[i].len, job[i].tag,
                          job[i].ct) == 0;
}

#if defined(MANY_AVX2) || defined(MANY_NEON)

/* ---- helpers -------------------------------------------------------------- */

#define INLINE static inline __attribute__((always_inline))
#define NOINLINE static __attribute__((noinline))

__extension__ typedef unsigned __int128 u128;

INLINE uint64_t ld64(const uint8_t *p)
{
    uint64_t x;
    memcpy(&x, p, 8);
    return x;
}

INLINE uint32_t ld32(const uint8_t *p)
{
    uint32_t x;
    memcpy(&x, p, 4);
    return x;
}

INLINE void st64(uint8_t *p, uint64_t x) { memcpy(p, &x, 8); }
INLINE void st32(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }

/* memset the compiler must assume somebody reads. crypto_wipe_mem writes
 * byte by byte, which is slow for kilobytes. */
INLINE void wipe(void *p, size_t n)
{
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
}

/* The functions below leave keys and cipher states in their stack frames. This
 * frame lies where theirs were (neither they nor this one is inlined) and is
 * larger than any of them with what it calls. */
#define BURN 2560
NOINLINE void burn_stack(void)
{
    uint8_t frame[BURN];
    wipe(frame, sizeof frame);
}

/* The n bytes at p, 1 to 15, as a block padded with zeros. */
INLINE void ld_part(uint64_t b[2], const uint8_t *p, size_t n)
{
    b[1] = 0;
    if (n > 8) {
        b[0] = ld64(p);
        b[1] = ld64(p + n - 8) >> (8 * (16 - n));
    } else if (n >= 4) {
        b[0] = ld32(p) | (uint64_t)ld32(p + n - 4) << (8 * (n - 4));
    } else {
        b[0] = p[0] | (uint64_t)p[n / 2] << (8 * (n / 2)) | (uint64_t)p[n - 1] << (8 * (n - 1));
    }
}

INLINE void st_part(uint8_t *p, const uint64_t b[2], size_t n)
{
    if (n > 8) {
        /* the last 8 bytes first: they may overlap the first 8 */
        st64(p + n - 8, b[0] >> (8 * (n - 8)) | b[1] << (8 * (16 - n)));
        st64(p, b[0]);
    } else if (n >= 4) {
        st32(p + n - 4, (uint32_t)(b[0] >> (8 * (n - 4))));
        st32(p, (uint32_t)b[0]);
    } else {
        p[n - 1] = (uint8_t)(b[0] >> (8 * (n - 1)));
        p[n / 2] = (uint8_t)(b[0] >> (8 * (n / 2)));
        p[0] = (uint8_t)b[0];
    }
}

/* How many ChaCha20 blocks a message takes: block 0 for its Poly1305 key and
 * those of its data. */
INLINE size_t job_blocks(const aead_job *j) { return 1 + j->len / 64 + ((j->len & 63) != 0); }

/* ---- ChaCha20, a block per lane -------------------------------------------- */

/* What one lane computes: block ctr of the message n under key. */
typedef struct {
    const uint8_t *key;
    uint64_t n;
    uint32_t ctr;
} lane;

#define LANES 8 /* of the widest kernel */

#define C0 0x61707865u /* "expand 32-byte k" */
#define C1 0x3320646eu
#define C2 0x79622d32u
#define C3 0x6b206574u

#if defined(MANY_NEON)
#include <arm_neon.h>

#define VECFN
#define MANY_NAME "neon"
typedef uint32x4_t vec;

#define ADD(a, b) vaddq_u32(a, b)
#define XOR(a, b) veorq_u32(a, b)
#define SET1(x) vdupq_n_u32(x)
#define ROT16(x) vreinterpretq_u32_u16(vrev32q_u16(vreinterpretq_u16_u32(x)))
#define ROT12(x) vsriq_n_u32(vshlq_n_u32(x, 12), x, 20)
#define ROT8(x) vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(x), rot8))
#define ROT7(x) vsriq_n_u32(vshlq_n_u32(x, 7), x, 25)
#define ROT8_TABLE const uint8x16_t rot8 = vld1q_u8(rot8_bytes)

static const uint8_t rot8_bytes[16] = {3, 0, 1, 2, 7, 4, 5, 6, 11, 8, 9, 10, 15, 12, 13, 14};

INLINE vec ld_vec(const uint8_t *p) { return vreinterpretq_u32_u8(vld1q_u8(p)); }
INLINE void st_vec(uint8_t *p, vec v) { vst1q_u8(p, vreinterpretq_u8_u32(v)); }

/* 4x4 words, rows to columns */
INLINE void transpose(vec *a, vec *b, vec *c, vec *d)
{
    const uint64x2_t t0 = vreinterpretq_u64_u32(vtrn1q_u32(*a, *b)), t1 = vreinterpretq_u64_u32(vtrn2q_u32(*a, *b));
    const uint64x2_t t2 = vreinterpretq_u64_u32(vtrn1q_u32(*c, *d)), t3 = vreinterpretq_u64_u32(vtrn2q_u32(*c, *d));
    *a = vreinterpretq_u32_u64(vtrn1q_u64(t0, t2));
    *b = vreinterpretq_u32_u64(vtrn1q_u64(t1, t3));
    *c = vreinterpretq_u32_u64(vtrn2q_u64(t0, t2));
    *d = vreinterpretq_u32_u64(vtrn2q_u64(t1, t3));
}

/* s: the key, counter and nonce of four lanes, a word per vector */
INLINE void chacha_load(vec s[12], const lane *l)
{
    const uint64x2_t n01 = vcombine_u64(vcreate_u64(l[0].n), vcreate_u64(l[1].n));
    const uint64x2_t n23 = vcombine_u64(vcreate_u64(l[2].n), vcreate_u64(l[3].n));
    s[0] = ld_vec(l[0].key), s[4] = ld_vec(l[0].key + 16);
    s[1] = ld_vec(l[1].key), s[5] = ld_vec(l[1].key + 16);
    s[2] = ld_vec(l[2].key), s[6] = ld_vec(l[2].key + 16);
    s[3] = ld_vec(l[3].key), s[7] = ld_vec(l[3].key + 16);
    transpose(&s[0], &s[1], &s[2], &s[3]);
    transpose(&s[4], &s[5], &s[6], &s[7]);
    s[8] = vcombine_u32(vcreate_u32(l[0].ctr | (uint64_t)l[1].ctr << 32),
                        vcreate_u32(l[2].ctr | (uint64_t)l[3].ctr << 32));
    s[9] = vdupq_n_u32(0);
    s[10] = vuzp1q_u32(vreinterpretq_u32_u64(n01), vreinterpretq_u32_u64(n23));
    s[11] = vuzp2q_u32(vreinterpretq_u32_u64(n01), vreinterpretq_u32_u64(n23));
}

/* The state after the rounds and the feedforward, a lane's 64 bytes together. */
INLINE void chacha_store(uint8_t *out, vec v[16])
{
    transpose(&v[0], &v[1], &v[2], &v[3]);
    transpose(&v[4], &v[5], &v[6], &v[7]);
    transpose(&v[8], &v[9], &v[10], &v[11]);
    transpose(&v[12], &v[13], &v[14], &v[15]);
    st_vec(out + 0, v[0]), st_vec(out + 16, v[4]), st_vec(out + 32, v[8]), st_vec(out + 48, v[12]);
    st_vec(out + 64, v[1]), st_vec(out + 80, v[5]), st_vec(out + 96, v[9]), st_vec(out + 112, v[13]);
    st_vec(out + 128, v[2]), st_vec(out + 144, v[6]), st_vec(out + 160, v[10]), st_vec(out + 176, v[14]);
    st_vec(out + 192, v[3]), st_vec(out + 208, v[7]), st_vec(out + 224, v[11]), st_vec(out + 240, v[15]);
}

#else /* MANY_AVX2 */
#include <immintrin.h>

#define VECFN CPU_AVX2
#define MANY_NAME "avx2"
typedef __m256i vec;

#define ADD(a, b) _mm256_add_epi32(a, b)
#define XOR(a, b) _mm256_xor_si256(a, b)
#define SET1(x) _mm256_set1_epi32((int)(x))
#define ROT16(x) _mm256_shuffle_epi8(x, rot16)
#define ROT12(x) rotl32_avx2(x, 12)
#define ROT8(x) _mm256_shuffle_epi8(x, rot8)
#define ROT7(x) rotl32_avx2(x, 7)
#define rotl32_avx2(x, k) _mm256_or_si256(_mm256_slli_epi32(x, k), _mm256_srli_epi32(x, 32 - (k)))
#define ROT8_TABLE                                                                                             \
    const __m256i rot8 = _mm256_setr_epi8(3, 0, 1, 2, 7, 4, 5, 6, 11, 8, 9, 10, 15, 12, 13, 14, 3, 0, 1, 2, 7, 4, \
                                          5, 6, 11, 8, 9, 10, 15, 12, 13, 14);                                 \
    const __m256i rot16 = _mm256_setr_epi8(2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13, 2, 3, 0, 1, 6, 7, \
                                           4, 5, 10, 11, 8, 9, 14, 15, 12, 13)

/* 16 bytes of one lane below, 16 of another above */
INLINE CPU_AVX2 vec ld_pair(const uint8_t *lo, const uint8_t *hi)
{
    return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)lo)),
                                   _mm_loadu_si128((const __m128i *)(const void *)hi), 1);
}

INLINE CPU_AVX2 void st_pair(uint8_t *lo, uint8_t *hi, vec v)
{
    _mm_storeu_si128((__m128i *)(void *)lo, _mm256_castsi256_si128(v));
    _mm_storeu_si128((__m128i *)(void *)hi, _mm256_extracti128_si256(v, 1));
}

/* 4x4 words, rows to columns, in both halves */
INLINE CPU_AVX2 void transpose(vec *a, vec *b, vec *c, vec *d)
{
    const vec t0 = _mm256_unpacklo_epi32(*a, *b), t1 = _mm256_unpackhi_epi32(*a, *b);
    const vec t2 = _mm256_unpacklo_epi32(*c, *d), t3 = _mm256_unpackhi_epi32(*c, *d);
    *a = _mm256_unpacklo_epi64(t0, t2);
    *b = _mm256_unpackhi_epi64(t0, t2);
    *c = _mm256_unpacklo_epi64(t1, t3);
    *d = _mm256_unpackhi_epi64(t1, t3);
}

/* s: the key, counter and nonce of eight lanes, a word per vector; lanes 0
 * to 3 are the lower half */
INLINE CPU_AVX2 void chacha_load(vec s[12], const lane *l)
{
    s[0] = ld_pair(l[0].key, l[4].key), s[4] = ld_pair(l[0].key + 16, l[4].key + 16);
    s[1] = ld_pair(l[1].key, l[5].key), s[5] = ld_pair(l[1].key + 16, l[5].key + 16);
    s[2] = ld_pair(l[2].key, l[6].key), s[6] = ld_pair(l[2].key + 16, l[6].key + 16);
    s[3] = ld_pair(l[3].key, l[7].key), s[7] = ld_pair(l[3].key + 16, l[7].key + 16);
    transpose(&s[0], &s[1], &s[2], &s[3]);
    transpose(&s[4], &s[5], &s[6], &s[7]);
    s[8] = _mm256_setr_epi32((int)l[0].ctr, (int)l[1].ctr, (int)l[2].ctr, (int)l[3].ctr, (int)l[4].ctr,
                             (int)l[5].ctr, (int)l[6].ctr, (int)l[7].ctr);
    s[9] = _mm256_setzero_si256();
    s[10] = _mm256_setr_epi32((int)(uint32_t)l[0].n, (int)(uint32_t)l[1].n, (int)(uint32_t)l[2].n,
                              (int)(uint32_t)l[3].n, (int)(uint32_t)l[4].n, (int)(uint32_t)l[5].n,
                              (int)(uint32_t)l[6].n, (int)(uint32_t)l[7].n);
    s[11] = _mm256_setr_epi32((int)(uint32_t)(l[0].n >> 32), (int)(uint32_t)(l[1].n >> 32),
                              (int)(uint32_t)(l[2].n >> 32), (int)(uint32_t)(l[3].n >> 32),
                              (int)(uint32_t)(l[4].n >> 32), (int)(uint32_t)(l[5].n >> 32),
                              (int)(uint32_t)(l[6].n >> 32), (int)(uint32_t)(l[7].n >> 32));
}

/* The state after the rounds and the feedforward, a lane's 64 bytes together.
 * Halves are stored one by one: that needs no shuffle across them. */
INLINE CPU_AVX2 void chacha_store(uint8_t *out, vec v[16])
{
    transpose(&v[0], &v[1], &v[2], &v[3]);
    transpose(&v[4], &v[5], &v[6], &v[7]);
    transpose(&v[8], &v[9], &v[10], &v[11]);
    transpose(&v[12], &v[13], &v[14], &v[15]);
    st_pair(out + 0, out + 256, v[0]), st_pair(out + 16, out + 272, v[4]);
    st_pair(out + 32, out + 288, v[8]), st_pair(out + 48, out + 304, v[12]);
    st_pair(out + 64, out + 320, v[1]), st_pair(out + 80, out + 336, v[5]);
    st_pair(out + 96, out + 352, v[9]), st_pair(out + 112, out + 368, v[13]);
    st_pair(out + 128, out + 384, v[2]), st_pair(out + 144, out + 400, v[6]);
    st_pair(out + 160, out + 416, v[10]), st_pair(out + 176, out + 432, v[14]);
    st_pair(out + 192, out + 448, v[3]), st_pair(out + 208, out + 464, v[7]);
    st_pair(out + 224, out + 480, v[11]), st_pair(out + 240, out + 496, v[15]);
}
#endif

/* Two quarter rounds in step, four steps  x += y; z = rotl(z ^ x, k)  each. A
 * round is two such pairs. All four in step would be the obvious order, but the
 * 16 words and what is in the making do not fit the registers, and in pairs the
 * compilers move much less to the stack and back. */
#define STEP(v, ROT, x0, x1, y0, y1, z0, z1)              \
    v[x0] = ADD(v[x0], v[y0]), v[x1] = ADD(v[x1], v[y1]); \
    v[z0] = ROT(XOR(v[z0], v[x0])), v[z1] = ROT(XOR(v[z1], v[x1]))

#define PAIR(v, a0, a1, b0, b1, c0, c1, d0, d1) \
    STEP(v, ROT16, a0, a1, b0, b1, d0, d1);     \
    STEP(v, ROT12, c0, c1, d0, d1, b0, b1);     \
    STEP(v, ROT8, a0, a1, b0, b1, d0, d1);      \
    STEP(v, ROT7, c0, c1, d0, d1, b0, b1)

#define COLUMNS_01(v) PAIR(v, 0, 1, 4, 5, 8, 9, 12, 13)
#define COLUMNS_23(v) PAIR(v, 2, 3, 6, 7, 10, 11, 14, 15)
#define DIAGONALS_01(v) PAIR(v, 0, 1, 5, 6, 10, 11, 15, 12)
#define DIAGONALS_23(v) PAIR(v, 2, 3, 7, 4, 8, 9, 13, 14)

INLINE VECFN void chacha_start(vec v[16], const vec s[12])
{
    v[0] = SET1(C0), v[1] = SET1(C1), v[2] = SET1(C2), v[3] = SET1(C3);
    v[4] = s[0], v[5] = s[1], v[6] = s[2], v[7] = s[3];
    v[8] = s[4], v[9] = s[5], v[10] = s[6], v[11] = s[7];
    v[12] = s[8], v[13] = s[9], v[14] = s[10], v[15] = s[11];
}

INLINE VECFN void chacha_finish(uint8_t *out, vec v[16], const vec s[12])
{
    v[0] = ADD(v[0], SET1(C0)), v[1] = ADD(v[1], SET1(C1)), v[2] = ADD(v[2], SET1(C2)), v[3] = ADD(v[3], SET1(C3));
    v[4] = ADD(v[4], s[0]), v[5] = ADD(v[5], s[1]), v[6] = ADD(v[6], s[2]), v[7] = ADD(v[7], s[3]);
    v[8] = ADD(v[8], s[4]), v[9] = ADD(v[9], s[5]), v[10] = ADD(v[10], s[6]), v[11] = ADD(v[11], s[7]);
    v[12] = ADD(v[12], s[8]), v[14] = ADD(v[14], s[10]), v[15] = ADD(v[15], s[11]); /* s[9] is zero */
    chacha_store(out, v);
}

/* One vector of lanes: 4 with NEON, 8 with AVX2. */
NOINLINE VECFN void chacha_1(uint8_t *out, const lane *l)
{
    ROT8_TABLE;
    vec s[12], v[16];
    int i;
    chacha_load(s, l);
    chacha_start(v, s);
    for (i = 0; i < 10; i++) {
        COLUMNS_01(v);
        COLUMNS_23(v);
        DIAGONALS_01(v);
        DIAGONALS_23(v);
    }
    chacha_finish(out, v, s);
}

#if defined(MANY_NEON)
/* Two vectors of 4 lanes in turn, a pair of quarter rounds each. */
NOINLINE void chacha_2(uint8_t *out, const lane *l)
{
    ROT8_TABLE;
    vec s[12], v[16], t[12], w[16];
    int i;
    chacha_load(s, l);
    chacha_load(t, l + 4);
    chacha_start(v, s);
    chacha_start(w, t);
    for (i = 0; i < 10; i++) {
        COLUMNS_01(v);
        COLUMNS_01(w);
        COLUMNS_23(v);
        COLUMNS_23(w);
        DIAGONALS_01(v);
        DIAGONALS_01(w);
        DIAGONALS_23(v);
        DIAGONALS_23(w);
    }
    chacha_finish(out, v, s);
    chacha_finish(out + 256, w, t);
}
#endif

/* The first n of LANES lanes; writes up to 64 * LANES bytes at out. */
static void chacha_lanes(uint8_t *out, lane l[LANES], size_t n)
{
    size_t i;
    for (i = n; i < LANES; i++)
        l[i] = l[0]; /* idle, but it needs a key to read */
#if defined(MANY_NEON)
    if (n > 4)
        chacha_2(out, l);
    else
#endif
        chacha_1(out, l);
}

/* out = in ^ ks. out may equal in. */
INLINE VECFN void xor_stream(uint8_t *out, const uint8_t *in, const uint8_t *ks, size_t len)
{
#if defined(MANY_AVX2)
    for (; len >= 32; len -= 32, in += 32, ks += 32, out += 32)
        _mm256_storeu_si256((__m256i *)(void *)out,
                            _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(const void *)in),
                                             _mm256_loadu_si256((const __m256i *)(const void *)ks)));
    if (len >= 16) {
        _mm_storeu_si128((__m128i *)(void *)out, _mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)in),
                                                               _mm_loadu_si128((const __m128i *)(const void *)ks)));
        len -= 16, in += 16, ks += 16, out += 16;
    }
#else
    for (; len >= 16; len -= 16, in += 16, ks += 16, out += 16)
        st_vec(out, XOR(ld_vec(in), ld_vec(ks)));
#endif
    if (len > 0) {
        uint64_t b[2];
        ld_part(b, in, len);
        b[0] ^= ld64(ks);
        b[1] ^= ld64(ks + 8);
        st_part(out, b, len);
    }
}

/* ---- Poly1305 ------------------------------------------------------------- */

/* h and r in 64-bit limbs, h below 2^130 plus a little: h2 is at most 4
 * between blocks. 2^130 is 5 modulo 2^130 - 5, and r1 is a multiple of 4, so
 * 2^128 * r1 is 5 * (r1 / 4): that is s1. */
typedef struct {
    uint64_t r0, r1, s1, h0, h1, h2;
} poly;

INLINE void poly_init(poly *p, const uint8_t *otk)
{
    p->r0 = ld64(otk) & 0x0ffffffc0fffffffu;
    p->r1 = ld64(otk + 8) & 0x0ffffffc0ffffffcu;
    p->s1 = p->r1 + (p->r1 >> 2);
    p->h0 = p->h1 = p->h2 = 0;
}

/* h = (h + block + 2^128) * r.
 *
 * Carries are the upper halves of 128-bit sums. Never get one from a comparison
 * (sum < block): GCC for x86-64 makes that a jump on the carry, which is
 * secret. */
INLINE void poly_block(poly *p, const uint8_t *m)
{
    u128 a, b;
    uint64_t h0, h1, h2, c;

    a = (u128)p->h0 + ld64(m);
    b = (u128)p->h1 + ld64(m + 8) + (uint64_t)(a >> 64);
    h0 = (uint64_t)a;
    h1 = (uint64_t)b;
    h2 = p->h2 + (uint64_t)(b >> 64) + 1; /* at most 6: h2 * s1 stays below 2^64 */

    a = (u128)h0 * p->r0 + (u128)h1 * p->s1;
    b = (u128)h0 * p->r1 + (u128)h1 * p->r0 + h2 * p->s1 + (uint64_t)(a >> 64);
    h2 = h2 * p->r0 + (uint64_t)(b >> 64);

    /* What is above 2^130 comes back times 5: c = 4 * (h2 / 4) + h2 / 4. */
    c = (h2 & ~(uint64_t)3) + (h2 >> 2);
    a = (u128)(uint64_t)a + c;
    b = (u128)(uint64_t)b + (uint64_t)(a >> 64);
    p->h0 = (uint64_t)a;
    p->h1 = (uint64_t)b;
    p->h2 = (h2 & 3) + (uint64_t)(b >> 64);
}

/* tag = (h mod 2^130 - 5) + the second half of the key, modulo 2^128. Not
 * inlined, so that its compiled code is easy to look at. */
NOINLINE void poly_finish(const poly *p, const uint8_t *otk, uint8_t *tag)
{
    u128 a, b;
    uint64_t g0, g1, mask;

    /* h + 5 reaches 2^130 exactly when h >= 2^130 - 5; its low 128 bits are
     * then those of the reduced h. */
    a = (u128)p->h0 + 5;
    b = (u128)p->h1 + (uint64_t)(a >> 64);
    mask = 0 - ((p->h2 + (uint64_t)(b >> 64)) >> 2);
    g0 = (p->h0 & ~mask) | ((uint64_t)a & mask);
    g1 = (p->h1 & ~mask) | ((uint64_t)b & mask);

    a = (u128)g0 + ld64(otk + 16);
    b = (u128)g1 + ld64(otk + 24) + (uint64_t)(a >> 64);
    st64(tag, (uint64_t)a);
    st64(tag + 8, (uint64_t)b);
}

/* One message on its way through Poly1305. RFC 8439 authenticates the
 * associated data and the ciphertext, each padded with zeros to whole blocks, and
 * the two lengths. Those are four runs of whole blocks, some empty: the
 * whole blocks of the two where they lie, their ends and the lengths in pad.
 * A short message is copied to pad as a whole, one run: that costs less than
 * going from run to run. */
#define SHORT_AD 16
#define SHORT_LEN 128
typedef struct {
    poly p;
    const uint8_t *m; /* the current run: what is left of it */
    size_t left;      /* in blocks */
    int run;          /* the next one */
    const uint8_t *ad, *data;
    size_t ad_len, len;
    const uint8_t *otk;
    uint8_t *tag;
    uint8_t pad[SHORT_AD + SHORT_LEN + 16];
} mac;

/* To the next run that is not empty; 0 when there is none. */
#define LAST_RUN 4
INLINE int mac_next(mac *m)
{
    for (;;) {
        switch (m->run++) {
        case 0:
            m->m = m->ad;
            m->left = m->ad_len / 16;
            break;
        case 1:
            m->m = m->pad;
            m->left = (m->ad_len & 15) != 0;
            break;
        case 2:
            m->m = m->data;
            m->left = m->len / 16;
            break;
        case 3:
            m->left = (m->len & 15) != 0 ? 2 : 1;
            m->m = m->pad + 48 - 16 * m->left; /* 16: end of the data, 32: lengths */
            break;
        default:
            return 0;
        }
        if (m->left > 0)
            return 1;
    }
}

/* Copies n bytes and pads them with zeros to whole blocks; where that ends. */
INLINE uint8_t *copy_blocks(uint8_t *out, const uint8_t *in, size_t n)
{
    uint64_t b[2];
    for (; n >= 16; n -= 16, in += 16, out += 16)
        memcpy(out, in, 16);
    if (n == 0)
        return out;
    ld_part(b, in, n);
    memcpy(out, b, 16);
    return out + 16;
}

INLINE void mac_start(mac *m, const aead_job *j, const uint8_t *data, const uint8_t *otk, uint8_t *tag)
{
    uint8_t *end;
    poly_init(&m->p, otk);
    m->otk = otk;
    m->tag = tag;
    if (j->ad_len <= SHORT_AD && j->len <= SHORT_LEN) {
        end = copy_blocks(m->pad, j->ad, j->ad_len);
        end = copy_blocks(end, data, j->len);
        m->m = m->pad;
        m->left = (size_t)(end - m->pad) / 16 + 1;
        m->run = LAST_RUN;
    } else {
        m->ad = j->ad;
        m->ad_len = j->ad_len;
        m->data = data;
        m->len = j->len;
        if (j->ad_len & 15)
            (void)copy_blocks(m->pad, j->ad + (j->ad_len & ~(size_t)15), j->ad_len & 15);
        if (j->len & 15)
            (void)copy_blocks(m->pad + 16, data + (j->len & ~(size_t)15), j->len & 15);
        end = m->pad + 32;
        m->run = 0;
        m->left = 0;
    }
    st64(end, j->ad_len);
    st64(end + 8, j->len);
    if (m->left == 0)
        (void)mac_next(m); /* the lengths are always there */
}

/* n blocks of one message, and of two and four in step. */
NOINLINE void mac_rows1(mac *const m[1], size_t n)
{
    poly a = m[0]->p;
    const uint8_t *x = m[0]->m;
    for (; n > 0; n--, x += 16)
        poly_block(&a, x);
    m[0]->p = a;
}

NOINLINE void mac_rows2(mac *const m[2], size_t n)
{
    poly a = m[0]->p, b = m[1]->p;
    const uint8_t *x = m[0]->m, *y = m[1]->m;
    for (; n > 0; n--, x += 16, y += 16) {
        poly_block(&a, x);
        poly_block(&b, y);
    }
    m[0]->p = a;
    m[1]->p = b;
}

NOINLINE void mac_rows4(mac *const m[4], size_t n)
{
    poly a = m[0]->p, b = m[1]->p, c = m[2]->p, d = m[3]->p;
    const uint8_t *x = m[0]->m, *y = m[1]->m, *z = m[2]->m, *w = m[3]->m;
    for (; n > 0; n--, x += 16, y += 16, z += 16, w += 16) {
        poly_block(&a, x);
        poly_block(&b, y);
        poly_block(&c, z);
        poly_block(&d, w);
    }
    m[0]->p = a;
    m[1]->p = b;
    m[2]->p = c;
    m[3]->p = d;
}

#if defined(MANY_AVX2)
/* Four messages in the 64-bit lanes of vectors, h and r in limbs of 26 bits;
 * s = 5 * r. Between blocks the limbs of h are below 2^26 plus a little. */
typedef struct {
    uint64_t h[5][4], r[5][4], s[5][4];
} __attribute__((aligned(32))) poly4;

#define M26 0x3ffffffu

/* A message enters lane i, its h still zero, and leaves it. */
INLINE void poly4_put(poly4 *v, size_t i, const poly *p)
{
    int k;
    v->r[0][i] = p->r0 & M26;
    v->r[1][i] = (p->r0 >> 26) & M26;
    v->r[2][i] = (p->r0 >> 52 | p->r1 << 12) & M26;
    v->r[3][i] = (p->r1 >> 14) & M26;
    v->r[4][i] = p->r1 >> 40;
    for (k = 0; k < 5; k++) {
        v->s[k][i] = 5 * v->r[k][i];
        v->h[k][i] = 0;
    }
}

INLINE void poly4_get(const poly4 *v, size_t i, poly *p)
{
    const u128 lo = (u128)v->h[0][i] + ((u128)v->h[1][i] << 26) + ((u128)v->h[2][i] << 52) + ((u128)v->h[3][i] << 78);
    const u128 hi = (lo >> 64) + ((u128)v->h[4][i] << 40);
    p->h0 = (uint64_t)lo;
    p->h1 = (uint64_t)hi;
    p->h2 = (uint64_t)(hi >> 64);
}

INLINE CPU_AVX2 vec ld4(const uint64_t *p) { return _mm256_load_si256((const __m256i *)(const void *)p); }
INLINE CPU_AVX2 void st4(uint64_t *p, vec v) { _mm256_store_si256((__m256i *)(void *)p, v); }

#define ADD64(a, b) _mm256_add_epi64(a, b)
#define MUL(a, b) _mm256_mul_epu32(a, b)
#define SHR(a, k) _mm256_srli_epi64(a, k)
#define SHL(a, k) _mm256_slli_epi64(a, k)
#define AND(a, b) _mm256_and_si256(a, b)
#define OR(a, b) _mm256_or_si256(a, b)
#define SUM5(a, b, c, d, e) ADD64(ADD64(ADD64(a, b), ADD64(c, d)), e)

NOINLINE CPU_AVX2 void poly4_rows(poly4 *v, mac *const m[4], size_t n)
{
    const vec mask = _mm256_set1_epi64x(M26), top = _mm256_set1_epi64x(1 << 24);
    const vec r0 = ld4(v->r[0]), r1 = ld4(v->r[1]), r2 = ld4(v->r[2]), r3 = ld4(v->r[3]), r4 = ld4(v->r[4]);
    const vec s1 = ld4(v->s[1]), s2 = ld4(v->s[2]), s3 = ld4(v->s[3]), s4 = ld4(v->s[4]);
    vec h0 = ld4(v->h[0]), h1 = ld4(v->h[1]), h2 = ld4(v->h[2]), h3 = ld4(v->h[3]), h4 = ld4(v->h[4]);
    const uint8_t *x = m[0]->m, *y = m[1]->m, *z = m[2]->m, *w = m[3]->m;

    for (; n > 0; n--, x += 16, y += 16, z += 16, w += 16) {
        const vec xz = ld_pair(x, z), yw = ld_pair(y, w);
        const vec lo = _mm256_unpacklo_epi64(xz, yw), hi = _mm256_unpackhi_epi64(xz, yw);
        vec d0, d1, d2, d3, d4, c, e;

        h0 = ADD64(h0, AND(lo, mask));
        h1 = ADD64(h1, AND(SHR(lo, 26), mask));
        h2 = ADD64(h2, AND(OR(SHR(lo, 52), SHL(hi, 12)), mask));
        h3 = ADD64(h3, AND(SHR(hi, 14), mask));
        h4 = ADD64(h4, OR(SHR(hi, 40), top));

        /* limbs of h below 2^28, of s below 2^29: each sum is below 2^60 */
        d0 = SUM5(MUL(h0, r0), MUL(h1, s4), MUL(h2, s3), MUL(h3, s2), MUL(h4, s1));
        d1 = SUM5(MUL(h0, r1), MUL(h1, r0), MUL(h2, s4), MUL(h3, s3), MUL(h4, s2));
        d2 = SUM5(MUL(h0, r2), MUL(h1, r1), MUL(h2, r0), MUL(h3, s4), MUL(h4, s3));
        d3 = SUM5(MUL(h0, r3), MUL(h1, r2), MUL(h2, r1), MUL(h3, r0), MUL(h4, s4));
        d4 = SUM5(MUL(h0, r4), MUL(h1, r3), MUL(h2, r2), MUL(h3, r1), MUL(h4, r0));

        /* Two chains of carries at once, from limb 0 and from limb 3. */
        c = SHR(d0, 26), e = SHR(d3, 26);
        h0 = AND(d0, mask), h3 = AND(d3, mask);
        d1 = ADD64(d1, c), d4 = ADD64(d4, e);
        c = SHR(d1, 26), e = SHR(d4, 26);
        h1 = AND(d1, mask), h4 = AND(d4, mask);
        d2 = ADD64(d2, c), h0 = ADD64(h0, ADD64(e, SHL(e, 2)));
        c = SHR(d2, 26), e = SHR(h0, 26);
        h2 = AND(d2, mask), h0 = AND(h0, mask);
        h3 = ADD64(h3, c), h1 = ADD64(h1, e);
        c = SHR(h3, 26);
        h3 = AND(h3, mask);
        h4 = ADD64(h4, c);
    }
    st4(v->h[0], h0), st4(v->h[1], h1), st4(v->h[2], h2), st4(v->h[3], h3), st4(v->h[4], h4);
}
#endif

/* The tags of a chunk. ks has the keystreams of its messages one after the
 * other, whole blocks, each from its block 0 on. The ciphertext is what a job
 * wrote when sealing and what it reads when opening. Opening gives tags, where
 * to put them; sealing puts them where the jobs say. */
static void mac_all(const aead_job *job, size_t njobs, const uint8_t *ks, uint8_t (*tags)[16], int vectors)
{
    mac m[4];
    mac *at[4]; /* the messages in work; at[i] is in lane i of the vectors */
    size_t next, active, i, w, n;
#if defined(MANY_AVX2)
    poly4 v;
#endif

#define START(m)                                                                      \
    do {                                                                              \
        const aead_job *j_ = &job[next];                                              \
        mac_start(m, j_, tags ? j_->pt : j_->ct, ks, tags ? tags[next] : j_->tag);    \
        ks += 64 * job_blocks(j_);                                                    \
        next++;                                                                       \
    } while (0)

    next = 0;
    for (active = 0; active < 4 && next < njobs; active++) {
        at[active] = &m[active];
        START(at[active]);
    }
#if defined(MANY_AVX2)
    vectors = vectors && active == 4;
    for (i = 0; vectors && i < 4; i++)
        poly4_put(&v, i, &at[i]->p);
#else
    (void)vectors;
#endif

    while (active > 0) {
        w = active == 4 ? 4 : active >= 2 ? 2 : 1;
        n = at[0]->left;
        for (i = 1; i < w; i++)
            n = at[i]->left < n ? at[i]->left : n;
#if defined(MANY_AVX2)
        if (vectors)
            poly4_rows(&v, at, n);
        else
#endif
            if (w == 4)
            mac_rows4(at, n);
        else if (w == 2)
            mac_rows2(at, n);
        else
            mac_rows1(at, n);

        for (i = w; i-- > 0;) {
            mac *d = at[i];
            d->m += 16 * n;
            d->left -= n;
            if (d->left > 0 || mac_next(d))
                continue;
#if defined(MANY_AVX2)
            if (vectors)
                poly4_get(&v, i, &d->p);
#endif
            poly_finish(&d->p, d->otk, d->tag);
            if (next < njobs) {
                START(d);
#if defined(MANY_AVX2)
                if (vectors)
                    poly4_put(&v, i, &d->p);
#endif
                continue;
            }
            /* Nobody takes its place. */
#if defined(MANY_AVX2)
            if (vectors) {
                size_t k;
                for (k = 0; k < 4; k++)
                    if (k != i)
                        poly4_get(&v, k, &at[k]->p);
                vectors = 0;
            }
#endif
            active--;
            at[i] = at[active];
        }
    }
#undef START
    for (i = 0; i < 4; i++)
        wipe(&m[i].p, sizeof m[i].p);
#if defined(MANY_AVX2)
    wipe(&v, sizeof v);
#endif
}

/* ---- batches -------------------------------------------------------------- */

/* A batch is worked off in chunks: first the keystream of all its messages, then
 * the rest. The buffer leaves room for the messages in a first-level cache
 * of 32 KB. */
#define KS_BLOCKS 176 /* a multiple of LANES; eight messages of 1,300 bytes */
#define CHUNK_JOBS 64

/* How many of the jobs make the next chunk; at least one, which must fit. */
INLINE size_t chunk_take(const aead_job *job, size_t njobs)
{
    size_t n = 0, blocks = 0;
    while (n < njobs && n < CHUNK_JOBS && job[n].len <= 64 * (KS_BLOCKS - 1)) {
        blocks += job_blocks(&job[n]);
        if (blocks > KS_BLOCKS)
            break;
        n++;
    }
    /* If more follow, stop where the lanes are full when all have one length. */
    if (n < njobs && n > LANES)
        n -= n % LANES;
    else if (n < njobs && n > 4)
        n = 4;
    return n;
}

/* All blocks of the n messages at ks. Returns how many. */
static size_t chunk_stream(const aead_job *job, size_t n, uint8_t *ks)
{
    lane l[LANES];
    size_t i, k = 0, done = 0;
    for (i = 0; i < n; i++) {
        const size_t blocks = job_blocks(&job[i]);
        size_t b;
        for (b = 0; b < blocks; b++) {
            l[k].key = job[i].key;
            l[k].n = job[i].n;
            l[k].ctr = (uint32_t)b;
            if (++k == LANES) {
                chacha_lanes(ks + 64 * done, l, LANES);
                done += LANES;
                k = 0;
            }
        }
    }
    if (k > 0)
        chacha_lanes(ks + 64 * done, l, k);
    return done + k;
}

static VECFN void chunk_seal(const aead_job *job, size_t n, const uint8_t *ks)
{
    size_t i;
    for (i = 0; i < n; i++) {
        xor_stream(job[i].ct, job[i].pt, ks + 64, job[i].len);
        ks += 64 * job_blocks(&job[i]);
    }
}

/* Decrypts what has the right tag and wipes the output of what has not. */
static VECFN void chunk_open(const aead_job *job, size_t n, const uint8_t *ks, uint8_t (*tags)[16], uint8_t *ok)
{
    size_t i;
    for (i = 0; i < n; i++) {
        const uint64_t diff = (ld64(tags[i]) ^ ld64(job[i].tag)) | (ld64(tags[i] + 8) ^ ld64(job[i].tag + 8));
        ok[i] = (uint8_t)(1 & (((diff >> 32 | (diff & 0xffffffffu)) - 1) >> 32));
        if (ok[i])
            xor_stream(job[i].ct, job[i].pt, ks + 64, job[i].len);
        else if (job[i].len > 0)
            wipe(job[i].ct, job[i].len);
        ks += 64 * job_blocks(&job[i]);
    }
}

static void seal_vectors(const aead_job *job, size_t njobs, int poly_vectors)
{
    uint8_t ks[64 * KS_BLOCKS] __attribute__((aligned(64)));
    size_t used = 0;
    while (njobs > 0) {
        size_t n = chunk_take(job, njobs), blocks;
        if (n == 0) { /* longer than the buffer */
            n = 1;
            seal_portable(job, 1);
        } else {
            blocks = chunk_stream(job, n, ks);
            used = blocks > used ? blocks : used;
            chunk_seal(job, n, ks);
            mac_all(job, n, ks, NULL, poly_vectors);
        }
        job += n;
        njobs -= n;
    }
    wipe(ks, 64 * ((used + LANES - 1) & ~(size_t)(LANES - 1)));
    burn_stack();
}

static void open_vectors(const aead_job *job, size_t njobs, uint8_t *ok, int poly_vectors)
{
    uint8_t ks[64 * KS_BLOCKS] __attribute__((aligned(64)));
    uint8_t tags[CHUNK_JOBS][16]; /* the right ones: a forger must not see them */
    size_t used = 0, most = 0;
    while (njobs > 0) {
        size_t n = chunk_take(job, njobs), blocks;
        if (n == 0) {
            n = 1;
            open_portable(job, 1, ok);
        } else {
            blocks = chunk_stream(job, n, ks);
            used = blocks > used ? blocks : used;
            most = n > most ? n : most;
            mac_all(job, n, ks, tags, poly_vectors);
            chunk_open(job, n, ks, tags, ok);
        }
        job += n;
        njobs -= n;
        ok += n;
    }
    wipe(ks, 64 * ((used + LANES - 1) & ~(size_t)(LANES - 1)));
    wipe(tags, 16 * most);
    burn_stack();
}

static void seal_vec(const aead_job *job, size_t njobs) { seal_vectors(job, njobs, 1); }
static void open_vec(const aead_job *job, size_t njobs, uint8_t *ok) { open_vectors(job, njobs, ok, 1); }

#if defined(MANY_AVX2)
/* The same with Poly1305 in 64-bit registers, four messages in step: for the
 * tests, and to measure which is faster on a new processor. */
static void seal_vec_poly64(const aead_job *job, size_t njobs) { seal_vectors(job, njobs, 0); }
static void open_vec_poly64(const aead_job *job, size_t njobs, uint8_t *ok) { open_vectors(job, njobs, ok, 0); }
#endif

#endif /* MANY_AVX2 || MANY_NEON */

/* ---- which one ------------------------------------------------------------ */

static const aead_many_impl IMPLS[] = {
#if defined(MANY_AVX2)
    {MANY_NAME, seal_vec, open_vec},
    {MANY_NAME "+poly64", seal_vec_poly64, open_vec_poly64},
#elif defined(MANY_NEON)
    {MANY_NAME, seal_vec, open_vec},
#endif
    {"portable", seal_portable, open_portable},
};

#define NIMPLS (sizeof IMPLS / sizeof IMPLS[0])

size_t aead_many_impls(const aead_many_impl **list)
{
    size_t skip = 0;
#if defined(MANY_AVX2) && !defined(OPENFSD_ASSUME_AVX2) /* for tests under an emulator that runs AVX2 but hides it */
    if (!cpu_has_avx2())
        skip = NIMPLS - 1;
#endif
    *list = IMPLS + skip;
    return NIMPLS - skip;
}

void aead_seal_many(const aead_job *job, size_t njobs)
{
    const aead_many_impl *impl;
    (void)aead_many_impls(&impl);
    impl->seal(job, njobs);
}

void aead_open_many(const aead_job *job, size_t njobs, uint8_t *ok)
{
    const aead_many_impl *impl;
    (void)aead_many_impls(&impl);
    impl->open(job, njobs, ok);
}
