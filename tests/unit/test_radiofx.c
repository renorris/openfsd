/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sound of a received transmission: the ratio of speech to noise, the
 * audio band, two carriers, SSB, the squelch, and what must hold for any
 * input: bounds, no clicks, no denormal numbers. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "radio/path.h"
#include "voice/radiofx.h"

#define PI_D 3.14159265358979323846
#define B VOICE_FX_BLOCK_MAX
#define RATE ((size_t)VOICE_FX_RATE)
#define LONG (4 * RATE)

static voice_fx g_fx;
static float g_in[LONG], g_in2[LONG], g_a[LONG], g_b[LONG];
static const float g_none[B];

static uint32_t g_rng = 1;

static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static uint8_t q_of(double db)
{
    return (uint8_t)(26.5 + (db - 6.0) * 229.0 / 34.0);
}

static double to_db(double amplitude)
{
    return 20.0 * log10(amplitude + 1e-12);
}

static void sine(float *x, size_t n, double hz, double rms)
{
    size_t i;
    for (i = 0; i < n; i++)
        x[i] = (float)(rms * sqrt(2.0) * sin(2.0 * PI_D * hz * (double)i / RATE));
}

/* Like speech for what is measured here: a voice of 140 Hz, strongest below
 * 600 Hz and with a second formant; strong and weak syllables, each with a
 * hiss like an s at its end; and a gap after every few of them. Behind the
 * compressor it is as loud as four voices from a speech synthesiser were on
 * average (-23.3 dBFS, spread 1 dB). */
static void speech(float *x, size_t n)
{
    static const double syllable[] = {1.0, 0.35, 0.7, 0.2, 0.8, 0.25, 0.45};
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        double t = (double)i / RATE, v = 0.0, e, part = fmod(4.3 * t, 1.0);
        for (k = 1; k <= 18; k++) {
            double f = 140.0 * k, near = (f - 350.0) / 280.0, far = (f - 1600.0) / 400.0;
            v += (exp(-near * near) + 0.35 * exp(-far * far)) * sin(2.0 * PI_D * f * t + 1.7 * k * k);
        }
        e = part < 0.75 ? sin(PI_D * part / 0.75) * syllable[(size_t)(4.3 * t) % 7] : 0.0;
        v *= e;
        if (part >= 0.75)
            v = 0.3 * ((double)(rnd() >> 16) / 32768.0 - 1.0);
        x[i] = (float)(0.12 * v * (fmod(t, 1.4) < 1.15 ? 1.0 : 0.0));
    }
}

static double rms(const float *x, size_t n)
{
    double p = 0.0;
    size_t i;
    for (i = 0; i < n; i++)
        p += (double)x[i] * x[i];
    return sqrt(p / (double)n);
}

/* RMS of one frequency (Goertzel). */
static double tone(const float *x, size_t n, double hz)
{
    double c = 2.0 * cos(2.0 * PI_D * hz / RATE), s1 = 0.0, s2 = 0.0;
    size_t i;
    for (i = 0; i < n; i++) {
        double s = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    return sqrt(2.0 * fabs(s1 * s1 + s2 * s2 - c * s1 * s2)) / (double)n;
}

static double steepest(const float *x, size_t n)
{
    double d = 0.0;
    size_t i;
    for (i = 1; i < n; i++)
        if (fabs((double)x[i] - x[i - 1]) > d)
            d = fabs((double)x[i] - x[i - 1]);
    return d;
}

static double furthest(const float *x, const float *y, size_t n)
{
    double d = 0.0;
    size_t i;
    for (i = 0; i < n; i++)
        if (fabs((double)x[i] - y[i]) > d)
            d = fabs((double)x[i] - y[i]);
    return d;
}

static int all_zero(const float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (x[i] != 0.0f)
            return 0;
    return 1;
}

static void run(const float *x, const float *y, uint8_t qx, uint8_t qy, float *out, size_t n)
{
    size_t i;
    for (i = 0; i + B <= n; i += B) {
        voice_fx_begin(&g_fx, B);
        if (x != NULL)
            voice_fx_add(&g_fx, x + i, qx, 1.0f);
        if (y != NULL)
            voice_fx_add(&g_fx, y + i, qy, 1.0f);
        voice_fx_end(&g_fx, out + i);
    }
}

/* Speech and noise apart, from two receptions. AM: other noise, so that what
 * they have in common is speech. SSB, where every reception fades in its own
 * way: the same noise and the speech with the opposite sign. Both levels are
 * taken while there is speech: the noise of SSB comes up in the gaps. */
static double measured_snr(voice_fx_mode mode, uint8_t q, uint32_t seed, double *level)
{
    double noise = 0.0, power[LONG / B], hiss[LONG / B], active = 1e-12;
    size_t i, j, k, from = RATE / B, blocks = LONG / B;
    for (i = 0; i < LONG; i++)
        g_in2[i] = mode == VOICE_FX_VHF ? g_in[i] : -g_in[i];
    voice_fx_init(&g_fx, mode, seed);
    run(g_in, NULL, q, 0, g_a, LONG);
    voice_fx_init(&g_fx, mode, seed);
    if (mode == VOICE_FX_VHF)
        for (i = 0; i < 4; i++)
            g_fx.noise[i] ^= 0x5a5a5a50u; /* the same transmitter */
    run(g_in2, NULL, q, 0, g_b, LONG);
    for (i = from; i < blocks; i++) {
        power[i] = hiss[i] = 0.0;
        for (j = i * B; j < (i + 1) * B; j++) {
            double a = g_a[j], b = g_b[j];
            power[i] += (mode == VOICE_FX_VHF ? a * b : 0.25 * (a - b) * (a - b)) / B;
            hiss[i] += (mode == VOICE_FX_VHF ? 0.5 * (a - b) * (a - b) : 0.25 * (a + b) * (a + b)) / B;
        }
    }
    for (k = 0; k < 12; k++) { /* the level of speech while there is any (as ITU-T P.56): 16 dB down is a pause */
        double p = 0.0, count = 1e-9;
        noise = 0.0;
        for (i = from; i < blocks; i++)
            if (power[i] > active * 0.025) {
                p += power[i];
                noise += hiss[i];
                count += 1.0;
            }
        active = p / count;
        noise /= count;
    }
    *level = 10.0 * log10(active);
    return 10.0 * log10(active / noise);
}

/* ---- the ratio ---------------------------------------------------------------------- */

static void test_byte(void)
{
    int q;
    float last = 0.0f;
    T_CASE("radiofx: the byte is the server's");
    T_ASSERT(VOICE_FX_Q_EDGE == RADIO_Q_EDGE);
    T_ASSERT(VOICE_FX_SNR_EDGE <= RADIO_SNR_EDGE && VOICE_FX_SNR_EDGE >= RADIO_SNR_EDGE);
    T_ASSERT(VOICE_FX_SNR_CLEAN <= RADIO_SNR_CLEAN && VOICE_FX_SNR_CLEAN >= RADIO_SNR_CLEAN);

    T_CASE("radiofx: ratio for effects of others");
    T_ASSERT(voice_fx_ratio(0) <= 0.0f);
    for (q = 1; q < 256; q++) {
        float r = voice_fx_ratio((uint8_t)q);
        T_ASSERT(r >= last && r >= 0.1f && r <= 1.0f);
        last = r;
    }
    T_ASSERT(fabsf(voice_fx_ratio(26) - 0.415f) < 0.001f);
    T_ASSERT(fabsf(voice_fx_ratio(q_of(20.0)) - 0.57f) < 0.003f);
    T_ASSERT(voice_fx_ratio(255) >= 1.0f);
}

static void test_snr(void)
{
    static const double at[] = {6.0, 10.0, 20.0, 30.0, 40.0};
    double level, clean = 0.0;
    size_t i;
    speech(g_in, LONG);

    T_CASE("radiofx: AM has the ratio that the byte says");
    for (i = 5; i-- > 0;) {
        double snr = measured_snr(VOICE_FX_VHF, q_of(at[i]), 7, &level);
        if (at[i] > 39.0)
            clean = level;
        T_ASSERT(fabs(snr - at[i]) < 1.0);
        T_ASSERT(level > -26.0 && level < -20.0);
        T_ASSERT(fabs(level - clean) < 1.0); /* the gain control holds the speech */
    }

    /* less by the lightning, and by the gain control in weak syllables */
    T_CASE("radiofx: SSB is near it");
    for (i = 1; i < 3; i++) {
        double sum = 0.0;
        uint32_t seed;
        for (seed = 1; seed <= 6; seed++)
            sum += measured_snr(VOICE_FX_HF, q_of(at[i]), seed, &level) / 6.0;
        T_ASSERT(sum > at[i] - 5.0 && sum < at[i] + 1.0);
    }
}

static void test_noise(void)
{
    double last = 0.0, level;
    int q;
    T_CASE("radiofx: noise rises all the way to the edge");
    for (q = 255; q >= 26; q -= q > 40 ? 20 : 9) {
        voice_fx_init(&g_fx, VOICE_FX_VHF, 3);
        memset(g_in2, 0, sizeof g_in2);
        run(g_in2, NULL, (uint8_t)q, 0, g_a, RATE);
        level = rms(g_a + RATE / 2, RATE / 2);
        T_ASSERT(level > last * 1.1);
        last = level;
    }
    T_ASSERT(to_db(last) > -31.0 && to_db(last) < -28.0);
}

/* ---- band ------------------------------------------------------------------------------ */

static double passed(voice_fx_mode mode, double hz)
{
    double f, p = 0.0;
    sine(g_in, 2 * RATE, hz, 0.1);
    voice_fx_init(&g_fx, mode, 5);
    run(g_in, NULL, 255, 0, g_a, 2 * RATE);
    if (mode == VOICE_FX_VHF)
        return to_db(tone(g_a + RATE, RATE, hz));
    for (f = hz - 25.0; f <= hz + 25.0; f += 1.0) { /* mistuned and fading */
        double t = tone(g_a + RATE, RATE, f);
        p += t * t;
    }
    return 10.0 * log10(p + 1e-24);
}

static void test_band(void)
{
    double mid = passed(VOICE_FX_VHF, 1000.0);
    T_CASE("radiofx: AM passes 350 to 2500 Hz");
    T_ASSERT(mid > -21.0 && mid < -17.0);
    T_ASSERT(passed(VOICE_FX_VHF, 100.0) < mid - 35.0);
    T_ASSERT(passed(VOICE_FX_VHF, 350.0) > mid - 4.0);
    T_ASSERT(passed(VOICE_FX_VHF, 2500.0) > mid - 4.0);
    T_ASSERT(passed(VOICE_FX_VHF, 3200.0) < mid - 18.0);
    T_ASSERT(passed(VOICE_FX_VHF, 4000.0) < mid - 40.0);
    T_ASSERT(passed(VOICE_FX_VHF, 9000.0) < mid - 40.0);
    T_ASSERT(passed(VOICE_FX_VHF, 11000.0) < mid - 40.0); /* 1000 Hz if it came back at 12 kHz */

    T_CASE("radiofx: SSB passes 300 to 2700 Hz, a few Hz off");
    mid = passed(VOICE_FX_HF, 1000.0);
    T_ASSERT(mid > -28.0 && mid < -16.0);
    T_ASSERT(passed(VOICE_FX_HF, 100.0) < -40.0);
    T_ASSERT(passed(VOICE_FX_HF, 4000.0) < -45.0);
}

/* ---- two stations -------------------------------------------------------------------------- */

static double beat_hz(void) /* of the stations in the first two places */
{
    double a = atan2(g_fx.slot[0].turn_im, g_fx.slot[0].turn_re);
    double b = atan2(g_fx.slot[1].turn_im, g_fx.slot[1].turn_re);
    return fabs(a - b) * 12000.0 / (2.0 * PI_D);
}

static void test_beat(void)
{
    static const double weak[] = {40.0, 28.0, 20.0, 14.0};
    double hz = 0.0, level[4], alone;
    uint32_t seed;
    size_t i;
    memset(g_in2, 0, sizeof g_in2);
    for (seed = 1; seed < 200; seed++) { /* a pair whose offset is well inside the band */
        voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
        run(g_in2, g_in2, 255, 255, g_a, 2 * B);
        hz = beat_hz();
        if (hz > 600.0 && hz < 900.0)
            break;
    }
    T_CASE("radiofx: carriers within 5 ppm");
    T_ASSERT(hz > 600.0 && hz < 900.0);
    for (seed = 200; seed < 300; seed++) {
        voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
        run(g_in2, g_in2, 255, 255, g_a, B);
        T_ASSERT(beat_hz() < 1280.0);
    }

    for (seed = 1; seed < 200; seed++) {
        voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
        run(g_in2, g_in2, 255, 255, g_a, 2 * B);
        hz = beat_hz();
        if (hz > 600.0 && hz < 900.0)
            break;
    }
    T_CASE("radiofx: the beat is as deep as the weaker carrier is strong");
    for (i = 0; i < 4; i++) {
        voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
        run(g_in2, g_in2, 255, q_of(weak[i]), g_a, 2 * RATE);
        level[i] = to_db(tone(g_a + RATE, RATE, hz));
    }
    voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
    run(g_in2, NULL, 255, 0, g_a, 2 * RATE);
    alone = to_db(tone(g_a + RATE, RATE, hz));
    T_ASSERT(alone < -70.0); /* no beat with one */
    T_ASSERT(level[0] > -20.0 && level[0] < -12.0);
    T_ASSERT(level[0] > level[1] + 6.0);
    T_ASSERT(fabs(level[1] - level[2] - 8.0) < 1.0);
    T_ASSERT(fabs(level[2] - level[3] - 6.0) < 1.0);
    T_ASSERT(level[3] > alone + 6.0);

    T_CASE("radiofx: both are heard, each as strong as its carrier");
    sine(g_in, 2 * RATE, 1000.0, 0.1);
    sine(g_in2, 2 * RATE, 1510.0, 0.1);
    voice_fx_init(&g_fx, VOICE_FX_VHF, seed);
    run(g_in, g_in2, q_of(36.0), q_of(30.0), g_a, 2 * RATE);
    T_ASSERT(tone(g_a + RATE, RATE, 1000.0) > 0.05);
    level[0] = to_db(tone(g_a + RATE, RATE, 1000.0));
    level[1] = to_db(tone(g_a + RATE, RATE, 1510.0));
    T_ASSERT(level[1] < level[0] - 6.0 && level[1] > level[0] - 24.0);
    memset(g_in2, 0, sizeof g_in2);
}

/* ---- stations with a key -------------------------------------------------------------------- */

/* How far the carrier of a station is off, in Hz; on HF from the middle of the
 * band. 9999 when it is not there. */
static double offset_of(uint64_t station)
{
    size_t i;
    for (i = 0; i < VOICE_FX_SLOTS; i++)
        if (g_fx.slot[i].live && g_fx.slot[i].station == station)
            return atan2(g_fx.slot[i].turn_im, g_fx.slot[i].turn_re) * 12000.0 / (2.0 * PI_D) +
                   (g_fx.mode == VOICE_FX_VHF ? 0.0 : 1500.0);
    return 9999.0;
}

/* Two stations; swap: which comes first changes, 1 always, 2 from block to
 * block. The qualities cross on the way when across is set. */
static void run_keys(const float *x, uint64_t kx, uint8_t qx, const float *y, uint64_t ky, uint8_t qy, int across,
                     int swap, float *out, size_t n)
{
    size_t i;
    for (i = 0; i + B <= n; i += B) {
        uint8_t a = across && i > n / 2 ? qy : qx, b = across && i > n / 2 ? qx : qy;
        int second_first = swap == 1 || (swap == 2 && i / B % 2 == 1);
        voice_fx_begin(&g_fx, B);
        if (second_first)
            voice_fx_add_from(&g_fx, y + i, b, 0.5f, ky);
        voice_fx_add_from(&g_fx, x + i, a, 1.0f, kx);
        if (!second_first)
            voice_fx_add_from(&g_fx, y + i, b, 0.5f, ky);
        voice_fx_end(&g_fx, out + i);
    }
}

static double beat_heard(const float *x, double around) /* the strongest frequency near it, to 0.5 Hz */
{
    double f, best = 0.0, at = 0.0;
    for (f = around - 40.0; f <= around + 40.0; f += 0.5) {
        double t = tone(x, RATE, f);
        if (t > best) {
            best = t;
            at = f;
        }
    }
    return at;
}

static void test_keys(void)
{
    static const uint64_t some[] = {1, 2, 77, 0xffffffffu, 0x100000001u, 0xfedcba9876543210u};
    static float third[RATE];
    double sum = 0.0, square = 0.0, most = 0.0, first, hz = 0.0;
    uint64_t k, a = 1, b;
    size_t i;
    int mode, swap;

    memset(g_in2, 0, sizeof g_in2);
    T_CASE("radiofx: a station's carrier is the same for everybody, every time");
    for (mode = VOICE_FX_VHF; mode <= VOICE_FX_HF_SQUELCH; mode++)
        for (i = 0; i < sizeof some / sizeof some[0]; i++) {
            voice_fx_init(&g_fx, (voice_fx_mode)mode, 1);
            run_keys(g_in2, some[i], 255, g_in2, 5, 90, 0, 0, g_a, B);
            first = offset_of(some[i]);
            T_ASSERT(fabs(first) <= (mode == VOICE_FX_VHF ? 640.5 : 20.5));
            run(NULL, NULL, 0, 0, g_a, 10 * B);
            T_ASSERT(offset_of(some[i]) > 9000.0);
            run_keys(g_in2, some[i], 100, g_in2, 6, 255, 0, 1, g_a, B); /* the next transmission */
            T_ASSERT(fabs(offset_of(some[i]) - first) < 0.01);
            voice_fx_init(&g_fx, (voice_fx_mode)(mode == VOICE_FX_HF ? VOICE_FX_HF_SQUELCH : mode), 999);
            run_keys(g_in2, some[i], 40, g_in2, 7, 90, 0, 0, g_a, B);
            T_ASSERT(fabs(offset_of(some[i]) - first) < 0.01);
        }

    T_CASE("radiofx: keys spread the carriers over the tolerance");
    for (k = 1; k <= 2000; k++) {
        double f;
        voice_fx_init(&g_fx, VOICE_FX_VHF, 1);
        voice_fx_begin(&g_fx, 40);
        voice_fx_add_from(&g_fx, g_in2, 255, 1.0f, k % 2 ? k : k << 32);
        f = offset_of(k % 2 ? k : k << 32);
        sum += f;
        square += f * f;
        most = fabs(f) > most ? fabs(f) : most;
    }
    T_ASSERT(fabs(sum / 2000.0) < 20.0);
    T_ASSERT(fabs(sqrt(square / 2000.0) - 640.0 / 3.0) < 15.0);
    T_ASSERT(most > 450.0 && most <= 640.5);

    T_CASE("radiofx: two listeners hear the same beat");
    for (b = 2; b < 200; b++) { /* a pair whose offset is well inside the band */
        voice_fx_init(&g_fx, VOICE_FX_VHF, 1);
        run_keys(g_in2, a, 255, g_in2, b, 255, 0, 0, g_a, B);
        hz = fabs(offset_of(a) - offset_of(b));
        if (hz > 500.0 && hz < 800.0)
            break;
    }
    T_ASSERT(hz > 500.0 && hz < 800.0);
    voice_fx_init(&g_fx, VOICE_FX_VHF, 21); /* near the first */
    run_keys(g_in2, a, q_of(40.0), g_in2, b, q_of(14.0), 0, 0, g_a, 2 * RATE);
    voice_fx_init(&g_fx, VOICE_FX_VHF, 22); /* between them */
    run_keys(g_in2, a, q_of(24.0), g_in2, b, q_of(24.0), 0, 1, g_b, 2 * RATE);
    T_ASSERT(fabs(beat_heard(g_a + RATE, hz) - hz) <= 1.0);
    T_ASSERT(fabs(beat_heard(g_b + RATE, hz) - hz) <= 1.0);
    T_ASSERT(tone(g_b + RATE, RATE, hz) > 5.0 * tone(g_a + RATE, RATE, hz));

    T_CASE("radiofx: the order of stations does not matter");
    speech(g_in, RATE);
    sine(g_in2, RATE, 900.0, 0.1);
    for (mode = VOICE_FX_OFF; mode <= VOICE_FX_HF_SQUELCH; mode++) {
        int across;
        for (across = 0; across < 2; across++) {
            voice_fx_init(&g_fx, (voice_fx_mode)mode, 8);
            run_keys(g_in, 3, 200, g_in2, 4, across ? 90 : 200, across, 0, g_a, RATE);
            for (swap = 1; swap <= 2; swap++) {
                voice_fx_init(&g_fx, (voice_fx_mode)mode, 8);
                run_keys(g_in, 3, 200, g_in2, 4, across ? 90 : 200, across, swap, g_b, RATE);
                T_ASSERT(furthest(g_a, g_b, RATE / B * B) < 1e-5); /* sums round in another order */
            }
        }
    }

    T_CASE("radiofx: stations with a key and without keep apart");
    sine(third, RATE, 1300.0, 0.1);
    voice_fx_init(&g_fx, VOICE_FX_VHF, 8);
    for (i = 0; i + B <= RATE; i += B) {
        double now;
        voice_fx_begin(&g_fx, B);
        if (i / B % 2)
            voice_fx_add(&g_fx, third + i, 150, 1.0f);
        voice_fx_add_from(&g_fx, g_in + i, 150, 1.0f, 3);
        if (i / B % 2 == 0)
            voice_fx_add(&g_fx, third + i, 150, 1.0f);
        voice_fx_end(&g_fx, g_a + i);
        now = offset_of(0);
        if (i == 0)
            first = now;
        T_ASSERT(now < 9000.0 && fabs(now - first) < 0.01);
    }
    memset(g_in2, 0, sizeof g_in2);
}

/* ---- squelch --------------------------------------------------------------------------------- */

static void test_squelch(void)
{
    double strong, weak;
    size_t n = 10 * B;
    int mode;
    memset(g_in2, 0, sizeof g_in2);
    speech(g_in, RATE);

    T_CASE("radiofx: nobody transmits, nothing is heard");
    for (mode = VOICE_FX_OFF; mode <= VOICE_FX_HF_SQUELCH; mode++) {
        voice_fx_init(&g_fx, (voice_fx_mode)mode, 1);
        run(NULL, NULL, 0, 0, g_a, RATE);
        T_EQ_INT(all_zero(g_a, RATE), mode != VOICE_FX_HF);
        voice_fx_begin(&g_fx, B);
        voice_fx_add(&g_fx, g_in, 0, 1.0f); /* not received */
        voice_fx_end(&g_fx, g_b);
        T_EQ_INT(all_zero(g_b, B), mode != VOICE_FX_HF);
    }

    T_CASE("radiofx: the tail");
    for (mode = VOICE_FX_VHF; mode <= VOICE_FX_HF_SQUELCH; mode++) {
        voice_fx_init(&g_fx, (voice_fx_mode)mode, 1);
        run(g_in, NULL, 120, 0, g_a, n);
        run(NULL, NULL, 0, 0, g_a, n);
        if (mode == VOICE_FX_HF) { /* goes on */
            T_ASSERT(rms(g_a + n - B, B) > 0.005);
            continue;
        }
        T_ASSERT(!all_zero(g_a + VOICE_FX_TAIL - 100, 90));
        T_ASSERT(all_zero(g_a + VOICE_FX_TAIL, n - VOICE_FX_TAIL));
        T_ASSERT(rms(g_a, VOICE_FX_TAIL) > 0.005);
        run(g_in, NULL, 120, 0, g_a, n); /* and once more */
        run(NULL, NULL, 0, 0, g_a, n);
        T_ASSERT(!all_zero(g_a, VOICE_FX_TAIL));
        T_ASSERT(all_zero(g_a + VOICE_FX_TAIL, n - VOICE_FX_TAIL));
    }

    T_CASE("radiofx: the noise of the tail comes sooner after a weak signal");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 1);
    run(g_in2, NULL, 255, 0, g_a, n);
    run(NULL, NULL, 0, 0, g_a, n);
    strong = rms(g_a + 480, 960); /* 10 to 30 ms, behind the click */
    voice_fx_init(&g_fx, VOICE_FX_VHF, 1);
    run(g_in2, NULL, 53, 0, g_a, n);
    run(NULL, NULL, 0, 0, g_a, n);
    weak = rms(g_a + 480, 960);
    T_ASSERT(weak > 4.0 * strong);

    T_CASE("radiofx: a gap within the tail does not shut the squelch");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 1);
    run(g_in2, NULL, 120, 0, g_a, n);
    run(NULL, NULL, 0, 0, g_a, 2 * B);
    run(g_in2, NULL, 120, 0, g_a, n);
    T_ASSERT(!all_zero(g_a, B / 2));
}

/* x, or nothing (NULL), in blocks of n until total: the peak of the first 40 ms. */
static double in_blocks(const float *x, size_t n, size_t total)
{
    double peak = 0;
    size_t at, i;
    for (at = 0; at < total; at += n) {
        voice_fx_begin(&g_fx, n);
        if (x != NULL)
            voice_fx_add(&g_fx, x + at, 255, 1.0f);
        voice_fx_end(&g_fx, g_b);
        for (i = 0; i < n && at + i < 1920u; i++)
            peak = fabs((double)g_b[i]) > peak ? fabs((double)g_b[i]) : peak;
    }
    return peak;
}

static void test_again(void)
{
    static const size_t block[] = {960, 480, 441, 512, 240, 128};
    size_t k;
    int mode;
    sine(g_in, RATE + B, 440.0, 0.07);
    T_CASE("radiofx: a transmission after a pause begins like the first");
    for (mode = VOICE_FX_VHF; mode <= VOICE_FX_HF_SQUELCH; mode++) {
        if (mode == VOICE_FX_HF) /* never shut */
            continue;
        for (k = 0; k < sizeof block / sizeof *block; k++) {
            double first, second;
            voice_fx_init(&g_fx, (voice_fx_mode)mode, 1);
            first = in_blocks(g_in, block[k], RATE);
            (void)in_blocks(NULL, block[k], VOICE_FX_TAIL); /* no block more, as voice_mixer does */
            T_ASSERT(!(g_fx.gate > 0.0f)); /* shut, whatever the steps add up to */
            T_EQ_INT(g_fx.fresh, 1);       /* the gain no longer that of bare noise */
            second = in_blocks(g_in, block[k], RATE);
            T_ASSERT(first > 0.05 && second < 2.0 * first);
        }
    }
}

/* ---- off --------------------------------------------------------------------------------------- */

static void test_off(void)
{
    size_t i;
    int same = 1;
    T_CASE("radiofx: off is a plain mix");
    sine(g_in, RATE, 700.0, 0.2);
    sine(g_in2, RATE, 90.0, 0.1);
    voice_fx_init(&g_fx, VOICE_FX_OFF, 1);
    for (i = 0; i + B <= RATE; i += B) {
        voice_fx_begin(&g_fx, B);
        voice_fx_add(&g_fx, g_in + i, 40, 1.0f);
        voice_fx_add(&g_fx, g_in2 + i, 255, 0.5f);
        voice_fx_end(&g_fx, g_a + i);
    }
    for (i = 0; i < RATE; i++)
        if (fabsf(g_a[i] - (g_in[i] + 0.5f * g_in2[i])) > 1e-6f)
            same = 0;
    T_ASSERT(same);
    sine(g_in, RATE, 700.0, 2.0); /* too loud: bent, not cut */
    voice_fx_init(&g_fx, VOICE_FX_OFF, 1);
    run(g_in, NULL, 255, 0, g_a, RATE);
    T_ASSERT(rms(g_a, RATE) > 0.6);
    T_ASSERT(steepest(g_a, RATE) < 0.3);
    memset(g_in2, 0, sizeof g_in2);
}

/* ---- any input ----------------------------------------------------------------------------------- */

static float nasty(void)
{
    uint32_t r = rnd() % 64;
    if (r == 0)
        return NAN;
    if (r == 1)
        return INFINITY;
    if (r == 2)
        return -INFINITY;
    if (r == 3)
        return 1e-42f;
    if (r < 8)
        return ((float)(rnd() >> 16) - 32768.0f) * 1e6f;
    return ((float)(rnd() >> 16) - 32768.0f) / 32768.0f;
}

static void test_bounds(void)
{
    size_t i, j;
    int bad = 0;
    T_CASE("radiofx: any input, any block, within -1..1");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 9);
    for (i = 0; i < 3000; i++) {
        size_t n = i % 3 == 0 ? rnd() % 12 : rnd() % (B + 40), k, stations = rnd() % 4;
        if (rnd() % 100 == 0)
            stations = 12;
        if (rnd() % 20 == 0)
            voice_fx_set_mode(&g_fx, (voice_fx_mode)(rnd() % 6));
        voice_fx_begin(&g_fx, n);
        n = n < B ? n : B;
        for (k = 0; k < stations; k++) {
            for (j = 0; j < B; j++)
                g_in[j] = nasty();
            voice_fx_add_from(&g_fx, g_in, (uint8_t)rnd(), rnd() % 4 == 0 ? nasty() : 1.0f, rnd() % 5);
        }
        g_a[n] = 7.0f;
        voice_fx_end(&g_fx, g_a);
        for (j = 0; j < n; j++)
            if (!(g_a[j] >= -1.0f && g_a[j] <= 1.0f))
                bad++;
        if (!(g_a[n] > 6.0f))
            bad++; /* wrote too far */
    }
    T_EQ_INT(bad, 0);

    T_CASE("radiofx: sound again after all that");
    voice_fx_set_mode(&g_fx, VOICE_FX_VHF);
    sine(g_in, RATE, 1000.0, 0.1);
    run(g_in, NULL, 255, 0, g_a, RATE);
    T_ASSERT(tone(g_a + RATE / 2, RATE / 2, 1000.0) > 0.08);
}

static void test_same(void)
{
    T_CASE("radiofx: a seed gives one sound");
    speech(g_in, RATE);
    voice_fx_init(&g_fx, VOICE_FX_HF, 11);
    run(g_in, g_in, 100, 80, g_a, RATE);
    voice_fx_init(&g_fx, VOICE_FX_HF, 11);
    run(g_in, g_in, 100, 80, g_b, RATE);
    T_ASSERT(memcmp(g_a, g_b, RATE * sizeof *g_a) == 0);
    voice_fx_init(&g_fx, VOICE_FX_HF, 12);
    run(g_in, g_in, 100, 80, g_b, RATE);
    T_ASSERT(memcmp(g_a, g_b, RATE * sizeof *g_a) != 0);
}

/* A band up to 2700 Hz at this level moves by less than 0.1 from one sample
 * to the next; a step in it would be seen. */
static void test_steps(void)
{
    static const int modes[] = {1, 0, 2, 1, 3, 0, 3, 2, 0, 1};
    size_t i;
    sine(g_in, LONG, 440.0, 0.1);

    T_CASE("radiofx: no click when the quality steps");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 2);
    for (i = 0; i + B <= RATE; i += B) {
        voice_fx_begin(&g_fx, B);
        voice_fx_add(&g_fx, g_in + i, i / B % 10 < 5 ? 255 : 120, 1.0f);
        voice_fx_end(&g_fx, g_a + i);
    }
    T_ASSERT(rms(g_a, RATE) > 0.05);
    T_ASSERT(steepest(g_a, RATE) < 0.035);

    T_CASE("radiofx: no click when the mode steps");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 2);
    for (i = 0; i + B <= LONG; i += B) {
        if (i / B % 20 == 7)
            voice_fx_set_mode(&g_fx, (voice_fx_mode)modes[i / B / 20]);
        voice_fx_begin(&g_fx, B);
        voice_fx_add(&g_fx, g_in + i, 255, 1.0f);
        voice_fx_end(&g_fx, g_a + i);
    }
    T_ASSERT(rms(g_a, LONG) > 0.05);
    T_ASSERT(steepest(g_a, LONG) < 0.05);

    T_CASE("radiofx: no click between blocks of any size");
    voice_fx_init(&g_fx, VOICE_FX_VHF, 2);
    for (i = 0; i < RATE;) {
        size_t n = 1 + rnd() % (rnd() % 2 ? B : 9);
        n = n < RATE - i ? n : RATE - i;
        voice_fx_begin(&g_fx, n);
        voice_fx_add(&g_fx, g_in + i, 255, 1.0f);
        voice_fx_end(&g_fx, g_a + i);
        i += n;
    }
    T_ASSERT(tone(g_a + RATE / 2, RATE / 2, 440.0) > 0.08);
    T_ASSERT(steepest(g_a, RATE) < 0.035);
}

static int tiny(float x)
{
    return fabsf(x) < 1.2e-38f && (x < 0.0f || x > 0.0f);
}

static int tiny_filters(const voice_biquad *f, size_t n)
{
    int count = 0;
    for (; n > 0; n--, f++)
        count += tiny(f->z1) + tiny(f->z2);
    return count;
}

static void test_denormals(void)
{
    size_t i;
    int mode, count;
    T_CASE("radiofx: silence does not end in denormal numbers");
    speech(g_in, RATE);
    for (mode = VOICE_FX_VHF; mode <= VOICE_FX_HF_SQUELCH; mode++) {
        voice_fx_init(&g_fx, (voice_fx_mode)mode, 4);
        run(g_in, NULL, 200, 0, g_a, RATE);
        count = 0;
        for (i = 0; i < 200; i++) {
            size_t k;
            run(g_none, NULL, 200, 0, g_a, B);
            count += tiny_filters(g_fx.rf[0], 3) + tiny_filters(g_fx.rf[1], 3) + tiny_filters(g_fx.af, 5) +
                     tiny_filters(g_fx.slot[0].tx, 2);
            for (k = 0; k < 24; k++)
                count += tiny(g_fx.slot[0].past[k]);
            for (k = 0; k < 32; k++)
                count += tiny(g_fx.slot[0].in[k]);
        }
        T_EQ_INT(count, 0);
    }
}

void suite_radiofx(void)
{
    test_byte();
    test_snr();
    test_noise();
    test_band();
    test_beat();
    test_keys();
    test_squelch();
    test_again();
    test_off();
    test_bounds();
    test_same();
    test_steps();
    test_denormals();
}
