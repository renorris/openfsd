/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Radio path benchmark: what one path from src/radio/ costs.
 *
 *   build/bench-radio [terrain.bin ...]
 *
 * On another machine, from the tree alone (-DOPENFSD_NO_SIMD: without vectors):
 *
 *   cc -O2 -std=c99 -D_POSIX_C_SOURCE=200809L -Isrc -o bench-radio \
 *      tests/bench/bench_radio.c src/radio/[!.]*.c src/crypto/sha256.c -lm
 *
 * Without a file, on made-up mountains. For each kind of path, in ns:
 *   median, p99   one path through radio_path, repeated until all it touches
 *                 is in the cache
 *   sweep         mean over all paths in turn, each seen once: what a server
 *                 pays whose caches hold other things
 *   many          the same through radio_path_many, a talker to 32 listeners
 *   nodes, cells  of the terrain looked at, mean per path
 * Then a crowded channel: which part of the paths ends where in the
 * calculation, and what those cost.
 * One thread; some seconds in all. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "crypto/crypto.h"
#include "radio/path.h"
#include "radio/terrain.h"

/* The engine once more under other names, with counters in it. */
#define RADIO_STATS 1
#define radio_knot_at counted_knot_at
#define radio_course_between counted_course_between
#define radio_course_piece counted_course_piece
#define radio_profile_search counted_profile_search
#define radio_profile_top counted_profile_top
#define radio_profile_fit counted_profile_fit
#define radio_sea_share counted_sea_share
#define radio_lowest_near counted_lowest_near
#define radio_mean_near counted_mean_near
#define radio_over_all counted_over_all
#define radio_path counted_path
#define radio_path_many counted_path_many
#define radio_reach_cm counted_reach_cm
#define radio_quality counted_quality
#define radio_snr counted_snr
#define radio_quality_relay counted_quality_relay
unsigned long radio_stat_nodes, radio_stat_cells, radio_stat_boxes, radio_stat_parts;
void radio_path(const terrain *, const radio_env *, const radio_pos *, const radio_pos *, uint32_t, radio_link *);
void radio_path_many(const terrain *, const radio_env *, const radio_pos *, uint32_t, const radio_pos *, size_t, radio_link *);
uint32_t radio_reach_cm(const radio_pos *, int32_t, int, uint32_t);
uint8_t radio_quality(float, int);
float radio_snr(uint8_t);
uint8_t radio_quality_relay(uint8_t, uint8_t);
#include "radio/profile.c"
#include "radio/path.c"
#undef radio_path
#undef radio_path_many
#undef radio_reach_cm

#define FREQ 127500000u
#define TALKERS 1024u
#define EACH 32u
#define PATHS (TALKERS * EACH)
#define SWEEPS 5u     /* the best counts: a busy machine only makes it slower */
#define TIMED 1500u /* of them one by one */

static unsigned long long g_rng = 0x2545F4914F6CDD1Dull;

static double rnd(double lo, double hi)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return lo + (hi - lo) * (double)((g_rng * 2685821657736338717ull) >> 11) / 9007199254740992.0;
}

static double now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

/* ---- places ------------------------------------------------------------------ */

#define PER_DEG (4294967296.0 / 360.0)
#define FT 0.3048

static radio_pos spot(double lat, double lon, double alt_m, int ground)
{
    radio_pos p;
    p.lat = (uint32_t)((lat + 90.0) * PER_DEG);
    p.lon = (uint32_t)(int64_t)(lon * PER_DEG);
    p.alt_cm = (int32_t)(alt_m * 100.0);
    p.ground = (uint8_t)(ground != 0);
    return p;
}

static radio_pos beside(const terrain *t, const radio_pos *p, double nm, double msl_m, double agl_m, int ground)
{
    double lat = p->lat / PER_DEG - 90.0, lon = p->lon / PER_DEG, way = rnd(0.0, 6.283185307);
    radio_pos q;
    lat += nm / 60.0 * cos(way);
    lat = lat > 89.0 ? 89.0 : lat < -89.0 ? -89.0 : lat;
    lon += nm / 60.0 * sin(way) / cos(lat * 0.017453292);
    q = spot(lat, lon > 180.0 ? lon - 360.0 : lon, msl_m, ground);
    if (msl_m <= 0.0)
        q.alt_cm = (int32_t)((terrain_height(t, q.lat, q.lon) + agl_m) * 100.0);
    return q;
}

typedef struct {
    const char *name;
    double lat0, lat1, lon0, lon1;  /* the talker is on land in this box */
    double msl, agl; int ground;    /* talker: msl 0 for a height above ground */
    double nm0, nm1;
    double msl0, msl1, agl2;        /* listeners */
    int ground2;
} scene;

/* Europe with the Alps, but for the world and the Alps alone. */
static const scene SCENES[] = {
    {"FL300-400 to a mast at 100 NM", 36, 58, -8, 28, 0, 15, 1, 100, 100, 30000 * FT, 40000 * FT, 0, 0},
    {"FL300-400 to a mast at 200 NM", 36, 58, -8, 28, 0, 15, 1, 200, 200, 30000 * FT, 40000 * FT, 0, 0},
    {"pattern at 1,000 ft, 3 NM", 36, 58, -8, 28, 0, 15, 1, 3, 3, 0, 0, 1000 * FT, 0},
    {"1,500 ft over the Alps, 20-60 NM", 44.5, 47.5, 6, 14, 0, 1500 * FT, 0, 20, 60, 0, 0, 1500 * FT, 0},
    {"5,000 ft to 3,000 ft, 30-90 NM", 36, 58, -8, 28, 5000 * FT, 0, 0, 30, 90, 3000 * FT, 3000 * FT, 0, 0},
    {"FL350-400 both, 400-500 NM", 36, 58, -8, 28, 37000 * FT, 0, 0, 400, 500, 35000 * FT, 40000 * FT, 0, 0},
    {"world, any height, within reach", -60, 72, -180, 180, 0, 0, 0, 0, -1, 0, 0, 0, 0},
};

static void fill(const terrain *t, const scene *s, radio_pos *tx, radio_pos *rx)
{
    size_t i, k;
    for (i = 0; i < TALKERS; i++) {
        double msl = s->msl, agl = s->agl;
        int any = s->nm1 < 0.0;
        do
            tx[i] = spot(rnd(s->lat0, s->lat1), rnd(s->lon0, s->lon1), msl, s->ground);
        while (terrain_height(t, tx[i].lat, tx[i].lon) == 0);
        if (any)
            agl = pow(10.0, rnd(1.0, 4.1));
        if (msl <= 0.0)
            tx[i].alt_cm = (int32_t)((terrain_height(t, tx[i].lat, tx[i].lon) + agl) * 100.0);
        for (k = 0; k < EACH; k++) {
            radio_pos *q = &rx[i * EACH + k];
            if (any) {
                double h = pow(10.0, rnd(1.0, 4.1));
                double most = radio_reach_cm(&tx[i], (int32_t)(h * 100.0), 0, FREQ) / 185200.0;
                *q = beside(t, &tx[i], most * sqrt(rnd(0.0, 1.0)), 0.0, h, 0);
            } else {
                *q = beside(t, &tx[i], rnd(s->nm0, s->nm1), s->msl0 > 0.0 ? rnd(s->msl0, s->msl1) : 0.0, s->agl2, s->ground2);
            }
        }
    }
}

/* ---- timing -------------------------------------------------------------------- */

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static volatile float g_sink;

static void run(const terrain *t, const scene *s, radio_pos *tx, radio_pos *rx, radio_link *out)
{
    static double one[TIMED];
    double from, sweep = 1e30, many = 1e30;
    size_t i, k, heard = 0, shaded = 0;
    fill(t, s, tx, rx);
    for (k = 0; k < SWEEPS; k++) {
        from = now_ns();
        for (i = 0; i < PATHS; i++)
            radio_path(t, NULL, &tx[i / EACH], &rx[i], FREQ, &out[i]);
        from = (now_ns() - from) / PATHS;
        sweep = from < sweep ? from : sweep;
        from = now_ns();
        for (i = 0; i < TALKERS; i++)
            radio_path_many(t, NULL, &tx[i], FREQ, &rx[i * EACH], EACH, &out[i * EACH]);
        from = (now_ns() - from) / PATHS;
        many = from < many ? from : many;
    }
    for (i = 0; i < PATHS; i++) {
        heard += out[i].quality != RADIO_Q_NONE;
        shaded += out[i].terrain_db > 3.0f;
    }
    for (i = 0; i < TIMED; i++) {
        size_t at = i * (PATHS / TIMED);
        radio_link l;
        double best = 1e30;
        for (k = 0; k < 4; k++) {
            int n;
            from = now_ns();
            for (n = 0; n < 256; n++) {
                radio_path(t, NULL, &tx[at / EACH], &rx[at], FREQ, &l);
                g_sink = l.snr_db;
            }
            from = (now_ns() - from) / 256.0;
            best = from < best ? from : best;
        }
        one[i] = best;
    }
    qsort(one, TIMED, sizeof one[0], by_value);
    radio_stat_nodes = radio_stat_cells = 0;
    for (i = 0; i < PATHS; i++)
        counted_path(t, NULL, &tx[i / EACH], &rx[i], FREQ, &out[i]);
    printf("  %-33s %6.0f %6.0f %6.0f %6.0f %7.1f %6.1f   %3.0f%% %3.0f%%\n", s->name, one[TIMED / 2], one[TIMED * 99 / 100], sweep, many,
           (double)radio_stat_nodes / PATHS, (double)radio_stat_cells / PATHS, 100.0 * (double)heard / PATHS,
           100.0 * (double)shaded / PATHS);
}

/* ---- a crowded channel -------------------------------------------------------------- */

/* Aircraft at cruise that share a channel, as tests/bench/bench_router.c has
 * them: where in the calculation a path ends, and what it costs up to there. */
enum { BEYOND, OVER_WORLD, OVER_BOX, OVER_PART, SEARCHED, SHADED, STAGES };
static const char *const STAGE[STAGES] = {
    "beyond the horizon, whatever is there", "over the highest cell of the earth",       "over the highest ground around it",
    "over the highest where it is low",      "searched, and no ground was in the way", "the terrain counts",
};

static int stage_of(const terrain *t, const radio_pos *a, const radio_pos *b)
{
    radio_link l, bare;
    int over;
    radio_stat_nodes = radio_stat_boxes = radio_stat_parts = 0;
    counted_path(t, NULL, a, b, FREQ, &l);
    radio_path(NULL, NULL, a, b, FREQ, &bare);
    over = radio_stat_nodes > 0;
    if (!over && radio_stat_boxes > 0)
        return OVER_BOX;
    if (!over && radio_stat_parts > 0)
        return OVER_PART;
    if (!over)
        return bare.snr_db < RADIO_SNR_EDGE - RADIO_SNR_HYST ? BEYOND : OVER_WORLD;
    return l.terrain_db == 0.0f ? SEARCHED : SHADED;
}

static radio_pos cruising(int region)
{
    static const double box[4][4] = {{36, 60, -10, 30}, {25, 50, -125, -70}, {0, 45, 70, 140}, {-40, 60, -180, 180}};
    return spot(rnd(box[region][0], box[region][1]), rnd(box[region][2], box[region][3]), rnd(30000, 40000) * FT, 0);
}

static void crowd(const terrain *t, radio_pos *tx, radio_pos *rx, radio_link *out)
{
    size_t share[STAGES] = {0}, all = 0, i, k;
    double sum = 0.0;
    int s;
    for (i = 0; i < 200000; i++) {
        double u = rnd(0.0, 1.0);
        radio_pos a = cruising(u < 0.35 ? 0 : u < 0.7 ? 1 : u < 0.85 ? 2 : 3);
        radio_pos b = beside(t, &a, 480.0 * sqrt(rnd(0.0, 1.0)), rnd(30000, 40000) * FT, 0.0, 0);
        share[stage_of(t, &a, &b)]++;
        all++;
    }
    printf("  a crowded channel, FL300-400 within 480 NM, 32 listeners a call\n");
    for (s = 0; s < STAGES; s++) {
        double best = 1e30;
        size_t talkers = 0;
        if (share[s] * 100 < all) { /* so rare on this grid that a set of them is not to be had */
            printf("  %-40s %5.1f%%      -\n", STAGE[s], 100.0 * (double)share[s] / (double)all);
            continue;
        }
        while (talkers < TALKERS) {
            double u = rnd(0.0, 1.0);
            tx[talkers] = cruising(u < 0.35 ? 0 : u < 0.7 ? 1 : u < 0.85 ? 2 : 3);
            for (i = 0, k = 0; i < 2000 && k < EACH; i++) {
                radio_pos b = beside(t, &tx[talkers], 480.0 * sqrt(rnd(0.0, 1.0)), rnd(30000, 40000) * FT, 0.0, 0);
                if (stage_of(t, &tx[talkers], &b) == s)
                    rx[talkers * EACH + k++] = b;
            }
            talkers += k == EACH;
        }
        for (k = 0; k < SWEEPS; k++) {
            double from = now_ns();
            for (i = 0; i < TALKERS; i++)
                radio_path_many(t, NULL, &tx[i], FREQ, &rx[i * EACH], EACH, &out[i * EACH]);
            from = (now_ns() - from) / PATHS;
            best = from < best ? from : best;
        }
        sum += best * (double)share[s] / (double)all;
        printf("  %-40s %5.1f%% %6.0f ns\n", STAGE[s], 100.0 * (double)share[s] / (double)all, best);
    }
    printf("  %-40s        %6.0f ns\n", "mean", sum);
}

/* ---- terrain --------------------------------------------------------------------- */

static uint8_t *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p = NULL;
    long n;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && (p = malloc((size_t)n)) != NULL) {
        rewind(f);
        *len = fread(p, 1, (size_t)n, f);
        if (*len != (size_t)n) {
            free(p);
            p = NULL;
        }
    }
    fclose(f);
    return p;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* Every block 8 bits wide, on every continent and sea. */
static uint8_t *made_up(size_t *len)
{
    const unsigned bits = 13;
    const uint32_t cols = 1u << (bits - 8u), tiles = cols * cols / 2u, units = (3424u + 65536u) / 32u;
    uint32_t n, b, i, side, k;
    uint8_t *f = calloc(1, *len = 64u + (size_t)tiles * (16u + 32u * units));
    if (f == NULL)
        return NULL;
    memcpy(f, "OFSDTERR\2\0\15\4\10", 13);
    put16(f + 16, (uint32_t)*len);
    put16(f + 18, (uint32_t)*len >> 16);
    for (n = 0; n < tiles; n++) {
        uint32_t off = (64u + 16u * tiles) / 32u + n * units;
        uint8_t *d = f + 64 + 16 * (size_t)n, *p = f + 32 * (size_t)off, *from = p, *to = p + 1024;
        put16(d, off);
        put16(d + 2, off >> 16);
        put16(d + 4, units);
        for (b = 0; b < 256; b++) {
            uint8_t *e = p + 1376 + 8 * b, *c = p + 3424 + 256 * b;
            uint32_t row = (n / cols * 16u + b / 16u) * 16u, col = (n % cols * 16u + b % 16u) * 16u, max = 0, sum = 0;
            e[2] = 14;
            e[3] = 8;
            put16(e + 4, 8 * b);
            for (i = 0; i < 256; i++) {
                double y = (double)(row + i / 16), x = (double)(col + i % 16);
                double h = 0.5 + 0.25 * sin(x * 0.03 + 2.0 * sin(y * 0.011)) + 0.25 * sin(y * 0.041);
                h *= 0.3 + 0.7 * fabs(sin(x * 0.61 + 1.7 * sin(y * 0.17)) * cos(y * 0.53 + sin(x * 0.29)));
                c[i] = (uint8_t)(255.0 * h);
                max = c[i] > max ? c[i] : max;
                sum += c[i];
            }
            put16(p + 4 * b, 14 * max);
            put16(p + 4 * b + 2, (14 * sum + 255) / 256);
        }
        for (side = 8; side > 0; side /= 2) { /* the nodes above, and the tile's own in the directory */
            uint8_t *at = side > 1 ? to : d + 10;
            for (i = 0; i < side * side; i++) {
                uint32_t max = 0, sum = 3;
                for (k = 0; k < 4; k++) {
                    const uint8_t *q = from + 4 * ((2 * (i / side) + k / 2) * 2 * side + 2 * (i % side) + k % 2);
                    uint32_t v = q[0] | (uint32_t)q[1] << 8;
                    max = v > max ? v : max;
                    sum += q[2] | (uint32_t)q[3] << 8;
                }
                put16(at + 4 * i, max);
                put16(at + 4 * i + 2, sum / 4);
            }
            from = to;
            to += 4 * side * side;
        }
    }
    sha256(f + 64, *len - 64, f + 32);
    return f;
}

static int bench(const char *path, radio_pos *tx, radio_pos *rx, radio_link *out)
{
    size_t len = 0, i;
    uint8_t *data = path != NULL ? load(path, &len) : made_up(&len);
    char err[96] = "";
    double from;
    terrain *t;
    if (data == NULL) {
        fprintf(stderr, "cannot read %s\n", path != NULL ? path : "nothing");
        return 1;
    }
    from = now_ns();
    t = terrain_open(data, len, err, sizeof err);
    if (t == NULL) {
        fprintf(stderr, "%s: %s\n", path, err);
        free(data);
        return 1;
    }
    printf("%s: %u bits, file %.1f MB + %.2f MB of our own, opened in %.0f ms\n", path != NULL ? path : "made-up mountains",
           terrain_bits(t), (double)len / 1e6, (double)terrain_memory(t) / 1e6, (now_ns() - from) / 1e6);
    printf("  %-33s %6s %6s %6s %6s %7s %6s   %4s %s\n", "ns per path", "median", "p99", "sweep", "many", "nodes", "cells", "heard",
           ">3 dB of terrain");
    for (i = 0; i < sizeof SCENES / sizeof SCENES[0]; i++)
        run(t, &SCENES[i], tx, rx, out);
    crowd(t, tx, rx, out);
    terrain_close(t);
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    radio_pos *tx = malloc(TALKERS * sizeof *tx), *rx = malloc(PATHS * sizeof *rx);
    radio_link *out = malloc(PATHS * sizeof *out);
    int i, bad = 0;
    if (tx == NULL || rx == NULL || out == NULL)
        return 1;
    if (argc < 2)
        bad = bench(NULL, tx, rx, out);
    for (i = 1; i < argc; i++)
        bad |= bench(argv[i], tx, rx, out);
    free(tx);
    free(rx);
    free(out);
    return bad;
}
