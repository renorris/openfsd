/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The part of a link budget that needs no terrain: the radios and the noise,
 * and for one end against many others the distance, the free-space loss and
 * the loss over a smooth earth. In plain C, and again eight at a time. */
#include <math.h>

#include "core/cpu.h"
#include "radio/internal.h"

#define PI 3.14159265358979323846

/* ---- the radios ----------------------------------------------------------------- */

/* Antenna gains are over an isotropic one; line is everything lost between
 * the antenna and the radio. A transport aircraft's 25 W carrier (ARINC 750;
 * light aircraft have 5 to 16 W) on a blade antenna behind 2 dB of cable and
 * pattern loss, and a ground station's 50 W on a dipole whose 2 dBi go into
 * its cable. ICAO Annex 10 vol. III part II, 2.2.1.2 and 2.3.1.2, asks for
 * 75 uV/m at the aircraft and 20 uV/m at the ground, which these give in free
 * space as far as 279 and 588 NM: the horizon ends a path before that. */
#define AIR_POWER_DBM 44.0
#define AIR_GAIN_DBI 0.0
#define AIR_LINE_DB 2.0
#define GROUND_POWER_DBM 47.0
#define GROUND_GAIN_DBI 0.0
#define GROUND_LINE_DB 0.0

/* Speech to 3 kHz on both sidebands. */
#define NOISE_HZ 6000.0
#define KT0_DBM_HZ (-173.98) /* k T0 at 290 K */
/* Receiver noise figure. With 10 dB a receiver needs 1.1 uV (-106 dBm) for
 * 10 dB (S+N)/N of a tone at 30 %; data sheets guarantee 1 to 5 uV for 6 to
 * 10 dB, so this is a good one. */
#define NOISE_FIGURE_DB 10.0

/* What of the carrier is speech. Transmitters limit the peaks to 85 % (Annex
 * 10 vol. III part II, 2.2.1.3 and 2.3.1.4: at least that), and speech that
 * peaks there is 21 % on average (r.m.s.), like a tone of 30 %, which is also
 * what receivers are measured with. A tone of depth m leaves the detector m^2
 * times as strong against the noise as the carrier was: 10.5 dB less. (Below
 * 10 dB of carrier over noise an envelope detector does worse than that; the
 * squelch has closed by then.) */
#define AM_SPEECH 0.30

/* Outside noise, ITU-R P.372 table 1: Fam = c - d log f(MHz), dB above kT0. */
#define NOISE_MAN_C 67.2 /* rural: receiving sites are chosen for it */
#define NOISE_MAN_D 27.7
#define NOISE_GALAXY_C 52.0
#define NOISE_GALAXY_D 23.0
/* P.372 has it at the ground only. Above, it is that of sources spread evenly
 * over a disc of this radius below: ln(1 + (radius / height)^2). */
#define NOISE_DISC_M 10000.0
#define NOISE_FULL 13.815511557964274 /* ln(1 + (NOISE_DISC_M / RADIO_MAST_M)^2) */

static double db(double x) { return 10.0 * log10(x); }
static double from_db(double x) { return exp(x * (2.302585092994046 / 10.0)); }

double radio_noise(const radio_band *b, int ground, double above)
{
    double r = NOISE_DISC_M / (above > RADIO_MAST_M ? above : RADIO_MAST_M);
    return (ground ? 1.0 : log(1.0 + r * r) / NOISE_FULL) * b->noise_man + b->noise_galaxy;
}

void radio_band_of(radio_band *b, uint32_t freq_hz)
{
    double f = log10(freq_hz * 1e-6), fixed = db(AM_SPEECH * AM_SPEECH) - (KT0_DBM_HZ + db(NOISE_HZ)), air, up, down;
    radio_wave_of(&b->wave, freq_hz, f);
    b->noise_man = from_db(NOISE_MAN_C - NOISE_MAN_D * f);
    b->noise_galaxy = from_db(NOISE_GALAXY_C - NOISE_GALAXY_D * f);
    b->base_db[0] = AIR_POWER_DBM + AIR_GAIN_DBI - AIR_LINE_DB + fixed;
    b->base_db[1] = GROUND_POWER_DBM + GROUND_GAIN_DBI - GROUND_LINE_DB + fixed;
    /* P.372 eq. 5: the line's loss and the receiver's figure add to the
     * outside noise, which came through the antenna with the signal. */
    b->noise_own[0] = from_db(AIR_LINE_DB + NOISE_FIGURE_DB) - 1.0;
    b->noise_own[1] = from_db(GROUND_LINE_DB + NOISE_FIGURE_DB) - 1.0;
    /* noise it cannot do without: high up for an aircraft, as ever at the ground */
    air = AIR_GAIN_DBI - db(b->noise_own[0] + b->noise_galaxy);
    down = b->base_db[0] + GROUND_GAIN_DBI - db(b->noise_own[1] + b->noise_man + b->noise_galaxy);
    up = b->base_db[1] + air;
    fixed = (double)(RADIO_SNR_EDGE - RADIO_SNR_HYST);
    b->most_db[0] = b->base_db[0] + air - fixed;
    b->most_db[1] = (up > down ? up : down) - fixed;
    b->most_db[2] = down - b->base_db[0] + b->base_db[1] - fixed;
}

/* ---- plain ------------------------------------------------------------------------ */

static double turn_sin(uint32_t angle) { return sin(angle * (2.0 * PI / 4294967296.0)); }

/* The angle between two binary angles, 0 .. 2^31. */
static uint32_t between(uint32_t a, uint32_t b) { return a - b < b - a ? a - b : b - a; }

/* Sums and products in an order that is the same from either end. */
void radio_far_plain(const radio_band *b, radio_batch *x)
{
    unsigned i;
    for (i = 0; i < x->n; i++) {
        double s1 = sin(between(x->lat1, x->lat[i]) * (PI / 4294967296.0)), s2 = sin(between(x->lon1, x->lon[i]) * (PI / 4294967296.0));
        double hav = s1 * s1 + turn_sin(x->lat1) * turn_sin(x->lat[i]) * (s2 * s2), h1 = (double)x->alt1, h2 = (double)x->alt[i];
        double low = h1 < h2 ? h1 : h2, high = h1 < h2 ? h2 : h1, length, slant2, bare = 0.0, most;
        hav = hav < 1.0 ? hav : 1.0;
        length = 2.0 * RADIO_EARTH_M * asin(sqrt(hav));
        slant2 = 4.0 * (RADIO_EARTH_M + low) * (RADIO_EARTH_M + high) * hav + (high - low) * (high - low);
        slant2 = slant2 > 100.0 ? slant2 : 100.0;
        if (!radio_smooth_clear(&b->wave, length, low, high))
            bare = radio_spherical(&b->wave, 0.0, length, low, high);
        x->length[i] = (float)length;
        x->free_db[i] = (float)(db(slant2) + b->wave.spread_db);
        x->bare_db[i] = (float)bare;
        most = b->most_db[(x->ground1 != 0) + (x->ground[i] != 0)] - (double)x->free_db[i];
        x->lost[i] = bare > most && radio_spherical(&b->wave, 1.0, length, low, high) > most;
        x->clear[i] = (float)(length > 1.0 ? radio_least_height(&b->wave, length, low, high) : low);
        x->snr_db[i] = (float)(b->base_db[x->ground1 != 0] - db(b->noise_own[x->ground[i] != 0] +
                                                                radio_noise(b, x->ground[i] != 0, (double)x->above[i])));
    }
}

/* ---- eight at a time ----------------------------------------------------------------- */

#if defined(CPU_X86) || defined(CPU_NEON)

/* One text for both: V floats in a register, and what C has no operator for. */
#if defined(CPU_X86)
#include <immintrin.h>
#define V 8u
#define FN static inline CPU_AVX2
typedef __m256 vf;
typedef __m256i vu;
FN vf set(double x) { return _mm256_set1_ps((float)x); }
FN vf load(const float *p) { return _mm256_loadu_ps(p); }
FN void store(float *p, vf x) { _mm256_storeu_ps(p, x); }
FN vu load_u(const uint32_t *p) { return _mm256_loadu_si256((const __m256i *)(const void *)p); }
FN void store_u(uint32_t *p, vu x) { _mm256_storeu_si256((__m256i *)(void *)p, x); }
FN vf add(vf a, vf b) { return _mm256_add_ps(a, b); }
FN vf sub(vf a, vf b) { return _mm256_sub_ps(a, b); }
FN vf mul(vf a, vf b) { return _mm256_mul_ps(a, b); }
FN vf quo(vf a, vf b) { return _mm256_div_ps(a, b); }
FN vf mad(vf a, vf b, vf c) { return _mm256_fmadd_ps(a, b, c); } /* a * b + c */
FN vf min2(vf a, vf b) { return _mm256_min_ps(a, b); }
FN vf max2(vf a, vf b) { return _mm256_max_ps(a, b); }
FN vf root(vf a) { return _mm256_sqrt_ps(a); }
FN vu over(vf a, vf b) { return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_GT_OQ)); } /* a > b */
FN vf pick(vu m, vf a, vf b) { return _mm256_blendv_ps(b, a, _mm256_castsi256_ps(m)); } /* m ? a : b */
FN int any(vu m) { return _mm256_movemask_ps(_mm256_castsi256_ps(m)) != 0; }
FN vu both(vu a, vu b) { return _mm256_and_si256(a, b); }
FN vu set_u(uint32_t x) { return _mm256_set1_epi32((int)x); }
FN vu nonzero(vu a) { return _mm256_xor_si256(_mm256_cmpeq_epi32(a, _mm256_setzero_si256()), _mm256_set1_epi32(-1)); }
FN vu sub_u(vu a, vu b) { return _mm256_sub_epi32(a, b); }
FN vu min_u(vu a, vu b) { return _mm256_min_epu32(a, b); }
/* x is 0 .. 2^31, and that last one comes out as -2^31 */
FN vf from_u(vu x) { return _mm256_andnot_ps(_mm256_set1_ps(-0.0f), _mm256_cvtepi32_ps(x)); }
FN vf exponent(vf x) /* and frac: x = frac * 2^exponent, frac 0.75 .. 1.5 */
{
    __m256i e = _mm256_sub_epi32(_mm256_castps_si256(x), _mm256_set1_epi32(0x3f400000));
    return _mm256_cvtepi32_ps(_mm256_srai_epi32(e, 23));
}
FN vf frac(vf x)
{
    __m256i i = _mm256_castps_si256(x), e = _mm256_sub_epi32(i, _mm256_set1_epi32(0x3f400000));
    return _mm256_castsi256_ps(_mm256_sub_epi32(i, _mm256_and_si256(e, _mm256_set1_epi32((int)0xff800000u))));
}
FN vf nearest(vf x) { return _mm256_round_ps(x, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC); }
FN vf two_to(vf n) /* a whole number, -126 .. 127 */
{
    return _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_add_epi32(_mm256_cvtps_epi32(n), _mm256_set1_epi32(127)), 23));
}
#else
#include <arm_neon.h>
#define V 4u
#define FN static inline
typedef float32x4_t vf;
typedef uint32x4_t vu;
FN vf set(double x) { return vdupq_n_f32((float)x); }
FN vf load(const float *p) { return vld1q_f32(p); }
FN void store(float *p, vf x) { vst1q_f32(p, x); }
FN vu load_u(const uint32_t *p) { return vld1q_u32(p); }
FN void store_u(uint32_t *p, vu x) { vst1q_u32(p, x); }
FN vf add(vf a, vf b) { return vaddq_f32(a, b); }
FN vf sub(vf a, vf b) { return vsubq_f32(a, b); }
FN vf mul(vf a, vf b) { return vmulq_f32(a, b); }
FN vf quo(vf a, vf b) { return vdivq_f32(a, b); }
FN vf mad(vf a, vf b, vf c) { return vfmaq_f32(c, a, b); }
FN vf min2(vf a, vf b) { return vminq_f32(a, b); }
FN vf max2(vf a, vf b) { return vmaxq_f32(a, b); }
FN vf root(vf a) { return vsqrtq_f32(a); }
FN vu over(vf a, vf b) { return vcgtq_f32(a, b); }
FN vf pick(vu m, vf a, vf b) { return vbslq_f32(m, a, b); }
FN int any(vu m) { return vmaxvq_u32(m) != 0; }
FN vu both(vu a, vu b) { return vandq_u32(a, b); }
FN vu set_u(uint32_t x) { return vdupq_n_u32(x); }
FN vu nonzero(vu a) { return vtstq_u32(a, a); }
FN vu sub_u(vu a, vu b) { return vsubq_u32(a, b); }
FN vu min_u(vu a, vu b) { return vminq_u32(a, b); }
FN vf from_u(vu x) { return vcvtq_f32_u32(x); }
FN vf exponent(vf x) { return vcvtq_f32_s32(vshrq_n_s32(vreinterpretq_s32_u32(vsubq_u32(vreinterpretq_u32_f32(x), vdupq_n_u32(0x3f400000u))), 23)); }
FN vf frac(vf x)
{
    uint32x4_t i = vreinterpretq_u32_f32(x), e = vsubq_u32(i, vdupq_n_u32(0x3f400000u));
    return vreinterpretq_f32_u32(vsubq_u32(i, vandq_u32(e, vdupq_n_u32(0xff800000u))));
}
FN vf nearest(vf x) { return vrndnq_f32(x); }
FN vf two_to(vf n) { return vreinterpretq_f32_s32(vshlq_n_s32(vaddq_s32(vcvtq_s32_f32(n), vdupq_n_s32(127)), 23)); }
#endif

/* Natural logarithm of a normal positive number, relative error 2e-7 (the
 * polynomial of Cephes' logf). */
FN vf ln(vf x)
{
    vf e = exponent(x), m = sub(frac(x), set(1.0)), z = mul(m, m), y;
    y = mad(set(7.0376836292e-2), m, set(-1.1514610310e-1));
    y = mad(y, m, set(1.1676998740e-1));
    y = mad(y, m, set(-1.2420140846e-1));
    y = mad(y, m, set(1.4249322787e-1));
    y = mad(y, m, set(-1.6668057665e-1));
    y = mad(y, m, set(2.0000714765e-1));
    y = mad(y, m, set(-2.4999993993e-1));
    y = mad(y, m, set(3.3333331174e-1));
    y = mad(mul(y, m), z, mul(z, set(-0.5)));
    return mad(e, set(0.693147180559945), add(m, y));
}

FN vf db_v(vf x) { return mul(ln(x), set(4.342944819032518)); }

/* e^x, relative error 2e-7 for -80 < x < 80 (Cephes' expf). */
FN vf ex(vf x)
{
    vf n = nearest(mul(x, set(1.44269504088896341))), r = mad(n, set(-0.693359375), x), y;
    r = mad(n, set(2.12194440e-4), r);
    y = mad(set(1.9875691500e-4), r, set(1.3981999507e-3));
    y = mad(y, r, set(8.3334519073e-3));
    y = mad(y, r, set(4.1665795894e-2));
    y = mad(y, r, set(1.6666665459e-1));
    y = mad(y, r, set(5.0000001201e-1));
    y = mad(mul(y, r), r, add(r, set(1.0)));
    return mul(y, two_to(n));
}

/* Sine for 0 .. pi / 2, off by less than 1.2e-7 of itself. */
FN vf sine(vf x)
{
    vf z = mul(x, x), y = mad(set(-2.5052108e-8), z, set(2.7557319e-6));
    y = mad(y, z, set(-1.9841270e-4));
    y = mad(y, z, set(8.3333333e-3));
    y = mad(y, z, set(-1.6666667e-1));
    return mad(mul(y, z), x, x);
}

/* Arc sine for 0 .. 1 (Cephes' asinf), relative error 3e-7. */
FN vf arc_sine(vf x)
{
    vu big = over(x, set(0.5));
    vf z = pick(big, mul(sub(set(1.0), x), set(0.5)), mul(x, x)), s = pick(big, root(z), x), y;
    y = mad(set(4.2163199048e-2), z, set(2.4181311049e-2));
    y = mad(y, z, set(4.5470025998e-2));
    y = mad(y, z, set(7.4953002686e-2));
    y = mad(y, z, set(1.6666752422e-1));
    y = mad(mul(y, z), s, s);
    return pick(big, mad(y, set(-2.0), set(0.5 * PI)), y);
}

/* What radio_spherical needs of one surface. */
FN vf beta_v(const radio_surface *s, vf r2)
{
    vf k2 = mul(set(s->k2), r2);
    if (s->one)
        return set(1.0);
    return quo(mad(k2, mad(k2, set(0.67), set(1.6)), set(1.0)), mad(k2, mad(k2, set(1.53), set(4.5)), set(1.0)));
}

FN vf gain_v(vf b, vf floor)
{
    vu high = over(b, set(2.0));
    vf up = sub(b, set(1.1)), low = mad(mul(mul(b, b), b), set(0.1), b);
    vf l = db_v(pick(high, up, low));
    vf g = pick(high, mad(l, set(-0.5), mad(root(max2(up, set(0.0))), set(17.6), set(-8.0))), add(l, l));
    return max2(g, floor);
}

FN vf spherical_v(const radio_wave *w, const radio_surface *s, vf length, vf low, vf high)
{
    /* 2 RADIO_AE_M (sqrt(low) + sqrt(high))^2 over length^2: under 1 beyond the horizon */
    vf roots = add(root(low), root(high)), t = quo(mul(set(sqrt(2.0 * RADIO_AE_M)), roots), length), t2 = mul(t, t);
    vu los = over(t2, set(1.0));
    vf r = ex(mul(ln(max2(t2, set(1.0))), set(1.0 / 3.0))), r2 = mul(r, r), share = set(1.0);
    vf beta = beta_v(s, r2), x, y, f, a, lx, floor;
    x = mul(mul(mul(beta, r2), length), set(w->x1));
    y = mul(mul(mul(beta, beta), r), set(w->y1));
    lx = ln(x);
    f = pick(over(set(1.6), x), mad(lx, set(-8.685889638065036), mul(ex(mul(lx, set(1.425))), set(-5.6488))),
             mad(lx, set(4.342944819032518), mad(x, set(-17.6), set(11.0))));
    floor = add(set(s->floor), mul(ln(r2), set(4.342944819032518)));
    a = sub(set(0.0), add(f, add(gain_v(mul(y, low), floor), gain_v(mul(y, high), floor))));
    if (any(los)) {
        vf sum = add(low, high), m = quo(mul(length, length), mul(sum, set(4.0 * RADIO_AE_M))), m1 = add(m, set(1.0));
        vf c = quo(sub(high, low), sum), q, b, d1, d2, h, need;
        q = mul(mul(c, set(1.5)), root(quo(mul(m, set(3.0)), mul(mul(m1, m1), m1))));
        /* cos(pi / 3 + acos(q) / 3) */
        b = mul(mul(root(quo(m1, mul(m, set(3.0)))), set(2.0)), sine(mul(arc_sine(min2(q, set(1.0))), set(1.0 / 3.0))));
        d2 = mul(mul(length, set(0.5)), max2(sub(set(1.0), b), set(1e-6)));
        d1 = sub(length, d2);
        h = add(mul(quo(d2, length), mad(mul(d1, d1), set(-0.5 / RADIO_AE_M), high)),
                mul(quo(d1, length), mad(mul(d2, d2), set(-0.5 / RADIO_AE_M), low)));
        need = mul(root(mul(quo(d1, length), mul(d2, set(w->length)))), set(0.552));
        share = pick(los, max2(sub(set(1.0), quo(h, need)), set(0.0)), share);
    }
    return mul(max2(a, set(0.0)), share);
}

/* V lanes of the batch from i on. */
FN void far_v(const radio_band *b, radio_batch *x, unsigned i)
{
    const vu lat1 = set_u(x->lat1), lat2 = load_u(x->lat + i), lon1 = set_u(x->lon1), lon2 = load_u(x->lon + i), half = set_u(0x80000000u);
    const vf unit = set(PI / 2147483648.0), h1 = set((double)x->alt1), h2 = load(x->alt + i);
    const vf low = min2(h1, h2), high = max2(h1, h2), up = sub(high, low), re = set(RADIO_EARTH_M);
    const vu ground = nonzero(load_u(x->ground + i));
    vf s1, s2, c1, c2, hav, length, slant2, spread, bare = set(0.0), bulge, wave = set(b->wave.length), dip, clear, far, most, noise;
    vu grazes, lost;
    s1 = sine(mul(from_u(min_u(sub_u(lat1, lat2), sub_u(lat2, lat1))), mul(unit, set(0.5))));
    s2 = sine(mul(from_u(min_u(sub_u(lon1, lon2), sub_u(lon2, lon1))), mul(unit, set(0.5))));
    c1 = sine(mul(from_u(min_u(lat1, sub_u(half, lat1))), unit)); /* cosines of the latitudes */
    c2 = sine(mul(from_u(min_u(lat2, sub_u(half, lat2))), unit));
    hav = min2(add(mul(s1, s1), mul(mul(c1, c2), mul(s2, s2))), set(1.0));
    length = mul(arc_sine(root(hav)), set(2.0 * RADIO_EARTH_M));
    far = max2(length, set(1.0));
    slant2 = max2(add(mul(mul(mul(add(re, low), add(re, high)), hav), set(4.0)), mul(up, up)), set(100.0));
    spread = add(db_v(slant2), set(b->wave.spread_db));
    bulge = mul(mul(length, length), set(0.5 / RADIO_AE_M));
    dip = max2(sub(mul(length, set(0.5)), quo(mul(up, set(RADIO_AE_M)), far)), set(0.0));
    clear = sub(mad(mul(dip, dip), set(-0.5 / RADIO_AE_M), low), mul(root(mul(wave, length)), set(RADIO_NU_CLEAR * 0.35355339059)));
    store(x->clear + i, clear);
    grazes = over(mul(mul(wave, length), set(RADIO_NU_CLEAR * RADIO_NU_CLEAR)), mul(mul(low, sub(high, bulge)), set(8.0)));
    grazes = both(grazes, over(set(0.0), clear));
    if (any(grazes))
        bare = pick(grazes, spherical_v(&b->wave, &b->wave.land, far, low, high), bare);
    most = sub(pick(ground, set(b->most_db[1u + (x->ground1 != 0)]), set(b->most_db[x->ground1 != 0])), spread);
    lost = over(bare, most);
    if (any(lost))
        lost = both(lost, over(spherical_v(&b->wave, &b->wave.sea, far, low, high), most));
    noise = quo(set(NOISE_DISC_M), max2(load(x->above + i), set(RADIO_MAST_M)));
    noise = mul(ln(mad(noise, noise, set(1.0))), set(b->noise_man / NOISE_FULL));
    noise = pick(ground, set(b->noise_man + b->noise_galaxy + b->noise_own[1]), add(noise, set(b->noise_galaxy + b->noise_own[0])));
    store(x->snr_db + i, sub(set(b->base_db[x->ground1 != 0]), db_v(noise)));
    store(x->length + i, length);
    store(x->free_db + i, spread);
    store(x->bare_db + i, bare);
    store_u(x->lost + i, lost);
}

#if defined(CPU_X86)
CPU_AVX2
#endif
static void far_all(const radio_band *b, radio_batch *x)
{
    unsigned i;
    for (i = 0; i < x->n; i += V)
        far_v(b, x, i);
}
#endif

void radio_far(const radio_band *b, radio_batch *x)
{
#if defined(CPU_X86)
    if (cpu_has_avx2()) {
        far_all(b, x);
        return;
    }
#elif defined(CPU_NEON)
    far_all(b, x);
    return;
#endif
#if !defined(CPU_NEON)
    radio_far_plain(b, x);
#endif
}
