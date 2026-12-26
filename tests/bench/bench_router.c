/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice router benchmark (radio/router.h): who hears whom at full scale.
 *
 * 100,000 stations with two radios each. 20,000 of them are on 122.800 at
 * FL300 to FL400 over the continents, where a signal carries some 480 NM: the
 * main case, since no rule limits the range. The others share 1,600 channels
 * with one controller each, who has five sites. 300 and 1,000 transmissions
 * at a time, all on 122.800 or spread over the channels. Then clients that do
 * their worst: how long a single call takes, and what all of it costs.
 *
 * One command, from the root of the tree, on any machine with a C compiler:
 *
 *   cc -O2 -std=c99 -D_POSIX_C_SOURCE=200809L -Isrc tests/bench/bench_router.c \
 *      src/radio/[!.]*.c src/crypto/sha256.c src/core/thread.c -lm -o /tmp/bench_router && /tmp/bench_router
 *
 *   bench_router [-s] [-x] [-t terrain file] [stations] [on 122.800]
 *   -s: plain C instead of the vector scan; -x: only those who do their worst */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/cpu.h"
#include "radio/router.h"

#define DEG (4294967296.0 / 360.0)
#define UNICOM 122800u
#define CHANNELS 1600u
#define TICK_MS 33u
#define BUDGET 30000u

typedef struct {
    double lat, lon, vn, ve; /* degrees, degrees per second */
    int32_t alt_cm;
    uint32_t number;
    uint32_t khz;
    int ground;
} ac;

static ac *g_ac;
static uint32_t g_n, g_crowd;
static uint32_t g_now = 1000;
static uint64_t g_rng = 88172645463325252ull;

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

/* Of this process alone: for the longest of many, on a machine that does other things. */
static double cpu_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static double uniform(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (double)(g_rng >> 11) / 9007199254740992.0;
}

static uint32_t pick(uint32_t n) { return (uint32_t)(uniform() * n); }

static int position(void *ctx, void *user, radio_pos *out)
{
    const ac *a = user;
    double s = (g_now - 1000u) / 1000.0;
    (void)ctx;
    out->lat = (uint32_t)((a->lat + a->vn * s + 90.0) * DEG);
    out->lon = (uint32_t)(int64_t)((a->lon + a->ve * s) * DEG);
    out->alt_cm = a->alt_cm;
    out->ground = (uint8_t)a->ground;
    return 0;
}

/* Europe and North America, each a third of the traffic, then Asia, then all. */
static void place(ac *a)
{
    static const double BOX[4][4] = {{36, 60, -10, 30}, {25, 50, -125, -70}, {0, 45, 70, 140}, {-40, 60, -180, 180}};
    double u = uniform();
    const double *b = BOX[u < 0.35 ? 0 : u < 0.7 ? 1 : u < 0.85 ? 2 : 3];
    a->lat = b[0] + uniform() * (b[1] - b[0]);
    a->lon = b[2] + uniform() * (b[3] - b[2]);
    a->vn = (uniform() - 0.5) * 0.004;
    a->ve = (uniform() - 0.5) * 0.006;
}

static void die(const char *what)
{
    fprintf(stderr, "bench_router: %s\n", what);
    exit(1);
}

static radio_router *build(const terrain *t, int scalar)
{
    radio_router *r = router_new(t, position, NULL);
    router_radio a[2];
    uint32_t i;
    if (r == NULL)
        die("no memory");
    router_set_scalar(r, scalar);
    memset(a, 0, sizeof a);
    a[0].flags = a[1].flags = ROUTER_RX | ROUTER_TX;
    a[1].index = 1;
    for (i = 0; i < g_n; i++) {
        ac *p = &g_ac[i];
        p->number = router_station(r, p);
        a[0].freq_khz = p->khz;
        a[1].freq_khz = i % 4u ? 118000u + 25u * ((i * 7919u) % CHANNELS % 700u) : 121500u;
        if (a[1].freq_khz == p->khz)
            a[1].freq_khz = 0;
        if (p->number == ROUTER_NONE || router_set_radios(r, p->number, a, 2) != 0)
            die("no memory");
    }
    /* A controller a channel. */
    for (i = 0; i < CHANNELS; i++) {
        static ac owner;
        const ac *on = &g_ac[g_crowd + i];
        radio_pos site[5];
        router_radio c;
        uint32_t number = router_station(r, &owner), k;
        memset(&c, 0, sizeof c);
        memset(site, 0, sizeof site);
        c.freq_khz = on->khz;
        c.flags = ROUTER_RX | ROUTER_TX;
        c.nsites = 5;
        for (k = 0; k < 5; k++) {
            site[k].lat = (uint32_t)((on->lat + uniform() * 2 - 1 + 90.0) * DEG);
            site[k].lon = (uint32_t)(int64_t)((on->lon + uniform() * 2 - 1) * DEG);
            site[k].alt_cm = 15000;
            c.site[k] = (uint8_t)k;
        }
        if (router_set_sites(r, number, site, 5) != 0 || router_set_radios(r, number, &c, 1) != 0)
            die("no memory");
    }
    return r;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* The scan alone: a talker over the south pole, whom nobody hears. */
static void bench_scan(radio_router *r, uint32_t crowd)
{
    static ac far = {-90.0, 0.0, 0.0, 0.0, 1200000, 0, UNICOM, 0};
    static const char *const NAME[2] = {"vector", "plain C"};
    router_radio a;
    double best[3] = {1e9, 1e9, 1e9}; /* the last: on an empty channel */
    int scalar, k;
    memset(&a, 0, sizeof a);
    a.freq_khz = UNICOM;
    a.flags = ROUTER_TX;
    far.number = router_station(r, &far);
    (void)router_set_radios(r, far.number, &a, 1);
    for (scalar = 0; scalar < 3; scalar++) {
        router_set_scalar(r, scalar);
        if (scalar == 2) {
            a.freq_khz = 999000;
            (void)router_set_radios(r, far.number, &a, 1);
        }
        for (k = 0; k < 30; k++) {
            double t = now_us(), d;
            int j;
            for (j = 0; j < 50; j++)
                router_tx_end(r, router_tx_begin(r, far.number, 1, g_now));
            d = (now_us() - t) / 50.0;
            if (d < best[scalar])
                best[scalar] = d;
        }
    }
    router_drop(r, far.number);
    best[0] -= best[2];
    best[1] -= best[2];
    printf("scan of %u receivers with nobody in reach (begin and end take %.2f us beside it):\n", crowd, best[2]);
    for (k = 0; k < 2; k++)
        printf("  %-8s %7.1f us  %5.2f ns a receiver\n", NAME[k], best[k], best[k] * 1000.0 / crowd);
    printf("  %.1f times\n\n", best[1] / best[0]);
}

static void bench_talk(radio_router *r, const char *name, int crowd, uint32_t ntx, size_t budget)
{
    uint32_t *tx = malloc(ntx * sizeof *tx), *who = malloc(ntx * sizeof *who), i, k, ticks = 0;
    double *us = malloc(ntx * sizeof *us), paths, t, total = 0.0, most = 0.0, sum = 0.0, round, walk, retune, rate;
    router_stats s0, s1;
    uint64_t x = 0, heard = 0;
    if (tx == NULL || who == NULL || us == NULL)
        die("no memory");
    /* Lists of this kind once before, so that begin finds the allocator warm. */
    for (i = 0; i < ntx; i++) {
        do {
            who[i] = crowd ? pick(g_crowd) : g_crowd + pick(g_n - g_crowd);
            (void)router_tick(r, g_now, 0); /* one a tick, so that each has all that it may take */
            t = now_us();
            tx[i] = router_tx_begin(r, g_ac[who[i]].number, 1, g_now);
            us[i] = now_us() - t;
        } while (tx[i] == 0); /* talks already */
        sum += us[i];
    }
    qsort(us, ntx, sizeof *us, by_value);
    /* Until every list is complete, in ticks of the budget. */
    for (;;) {
        router_get_stats(r, &s0);
        if (s0.incomplete == 0 || ticks > 5000u)
            break;
        g_now += TICK_MS;
        (void)router_tick(r, g_now, budget);
        ticks++;
    }
    for (i = 0; i < ntx; i++) {
        size_t n;
        (void)router_tx_listeners(r, tx[i], &n);
        heard += n;
    }
    /* All lists once more, whatever it takes: what a second costs. */
    g_now += 1000;
    router_get_stats(r, &s0);
    t = now_us();
    (void)router_tick(r, g_now, SIZE_MAX);
    round = now_us() - t;
    router_get_stats(r, &s1);
    paths = (double)(s1.paths - s0.paths);
    /* Three seconds as a server has them, after one to get there. */
    for (i = 0; i < 1000u / TICK_MS; i++) {
        g_now += TICK_MS;
        (void)router_tick(r, g_now, budget);
    }
    router_get_stats(r, &s1);
    {
        router_stats s2;
        uint32_t n = 3000u / TICK_MS;
        for (i = 0; i < n; i++) {
            g_now += TICK_MS;
            t = now_us();
            (void)router_tick(r, g_now, budget);
            t = now_us() - t;
            total += t;
            most = t > most ? t : most;
        }
        total /= n;
        router_get_stats(r, &s2);
        rate = (double)(s2.refreshes - s1.refreshes) / 3.0 / ntx;
    }
    /* A frame of each: whom to send it to, on which radio, how well. */
    t = now_us();
    for (k = 0; k < 20u; k++)
        for (i = 0; i < ntx; i++) {
            size_t n, j;
            const router_listener *l = router_tx_listeners(r, tx[i], &n);
            for (j = 0; j < n; j++)
                x += (uintptr_t)l[j].user + l[j].quality + l[j].heard[0].radio;
        }
    walk = (now_us() - t) / 20.0;
    /* Somebody else tunes to a channel in use, and away again. */
    {
        router_radio a;
        const ac *b = &g_ac[crowd ? g_n - 1u : 0u];
        memset(&a, 0, sizeof a);
        a.flags = ROUTER_RX;
        for (k = 0, retune = 0.0; k < 50u; k++) {
            (void)router_tick(r, g_now, 0);
            t = now_us();
            a.freq_khz = g_ac[who[k % ntx]].khz;
            (void)router_set_radios(r, b->number, &a, 1);
            a.freq_khz = 0;
            (void)router_set_radios(r, b->number, &a, 1);
            retune += (now_us() - t) / 100.0;
        }
        a.freq_khz = b->khz;
        a.flags = ROUTER_RX | ROUTER_TX;
        (void)router_set_radios(r, b->number, &a, 1);
    }
    router_get_stats(r, &s0);
    printf("%-8s %5u %6.0f | %6.0f %6.0f %6.0f %5u | %7.1f %5.0f | %5.2f %5.2f %5.2f | %6.2f %5.2f | %6.1f | %6.1f\n",
           name, ntx, (double)heard / ntx, sum / ntx, us[ntx * 99u / 100u], us[ntx - 1u], ticks, round / 1000.0,
           round * 1000.0 / (paths > 0.0 ? paths : 1.0), total / 1000.0, most / 1000.0, rate,
           walk / ntx, walk * 1000.0 / (double)(heard ? heard : 1u), retune, (double)s0.memory / 1e6);
    if (x == 1u)
        printf("\n");
    for (i = 0; i < ntx; i++)
        router_tx_end(r, tx[i]);
    free(tx);
    free(who);
    free(us);
}

/* ---- the worst that clients can do ---------------------------------------------- */

enum { C_BEGIN, C_END, C_RADIOS, C_SITES, C_MOVED, C_TICK, CALLS };

typedef struct {
    double most[CALLS], total, ticks;
    double t;
} calls;

static void timed(calls *c) { c->t = cpu_us(); }
static void took(calls *c, int call)
{
    double us = cpu_us() - c->t;
    c->total += us;
    c->ticks += call == C_TICK ? us : 0.0;
    c->most[call] = us > c->most[call] ? us : c->most[call];
}

typedef struct {
    ac at;
    uint32_t tx;
    router_radio a[ROUTER_RADIOS];
    radio_pos site[ROUTER_SITES];
} villain;

/* n sessions with 32 radios each. khz: the first of 32 channels, or 0: all on
 * 122.800. sites: 64 of them for every radio, in two groups that hardly hear
 * each other, so that no pair is good. couple: radios by twos. They key every
 * 400 ms and retune, move their sites or themselves every 200 ms; the server
 * ticks in slices of a millisecond and leaves as much time between them. */
static void bench_worst(radio_router *r, double floor, const char *name, uint32_t n, uint32_t khz, int sites, int couple, double apart)
{
    villain *v = calloc(n, sizeof *v);
    uint32_t i, k, ms;
    double ns = 1000.0; /* a path, as the owner believes */
    calls c;
    router_stats s0, s1;
    if (v == NULL)
        die("no memory");
    memset(&c, 0, sizeof c);
    for (i = 0; i < n; i++) {
        villain *x = &v[i];
        double lat = 46.0 + uniform(), lon = 5.0 + uniform();
        x->at.lat = lat;
        x->at.lon = lon;
        x->at.alt_cm = 100000;
        x->at.ground = 1;
        x->at.number = router_station(r, x);
        for (k = 0; k < ROUTER_SITES; k++) {
            x->site[k].lat = (uint32_t)((lat + (i & 1u ? apart : 0.0) + 0.3 * uniform() + 90.0) * DEG);
            x->site[k].lon = (uint32_t)(int64_t)((lon + 0.3 * uniform()) * DEG);
            x->site[k].alt_cm = 100000;
            x->site[k].ground = 1;
        }
        for (k = 0; k < ROUTER_RADIOS; k++) {
            uint32_t j;
            x->a[k].index = (uint8_t)k;
            x->a[k].freq_khz = khz ? khz + 25u * k : UNICOM;
            x->a[k].flags = ROUTER_RX | ROUTER_TX;
            x->a[k].group = (uint8_t)(couple ? 1u + k / 2u : 0u);
            if (couple && (k & 1u)) /* each its own way to the same crowd */
                x->a[k].freq_khz = UNICOM;
            for (j = 0; sites && j < ROUTER_SITES; j++)
                x->a[k].site[x->a[k].nsites++] = (uint8_t)j;
        }
        if (router_set_sites(r, x->at.number, x->site, ROUTER_SITES) != 0 ||
            router_set_radios(r, x->at.number, x->a, ROUTER_RADIOS) != 0)
            die("no memory");
        (void)router_tick(r, ++g_now, 100);
    }
    router_get_stats(r, &s0);
    for (ms = 0; ms < 5000; ms++) {
        g_now++;
        for (i = ms % 200u; i < n; i += 200u) {
            villain *x = &v[i];
            uint32_t what = ms / 200u % 4u;
            if (ms / 200u % 2u == 0) {
                timed(&c);
                if (x->tx)
                    router_tx_end(r, x->tx);
                took(&c, C_END);
                timed(&c);
                x->tx = router_tx_begin(r, x->at.number, couple ? 1u : i % 2u ? 0xffffffffu : 0xffffu, g_now);
                took(&c, C_BEGIN);
            }
            timed(&c);
            if (what == 1) {
                x->site[0].lat += 1000u;
                (void)router_set_sites(r, x->at.number, x->site, ROUTER_SITES);
                took(&c, C_SITES);
            } else if (what == 3) {
                x->at.lat += 0.001;
                router_moved(r, x->at.number);
                took(&c, C_MOVED);
            } else {
                (void)router_set_radios(r, x->at.number, x->a, ROUTER_RADIOS - 1u);
                (void)router_set_radios(r, x->at.number, x->a, ROUTER_RADIOS);
                took(&c, C_RADIOS);
            }
        }
        if (ms % 2u == 0) {
            size_t paths = (size_t)(1e6 / ns);
            double t = cpu_us();
            timed(&c);
            (void)router_tick(r, g_now, paths);
            took(&c, C_TICK);
            t = (cpu_us() - t) * 1000.0 / (double)paths;
            if (router_next(r, g_now) == 0)
                ns += (t - ns) / (t > ns ? 2.0 : 8.0);
            ns = ns < floor ? floor : ns;
        }
    }
    router_get_stats(r, &s1);
    printf("%-34s %4u | %6.2f %6.2f %6.2f %6.2f %6.2f | %6.2f | %5.1f %% | %6.0f | %4u %4u\n", name, n,
           c.most[C_BEGIN] / 1000.0, c.most[C_END] / 1000.0, c.most[C_RADIOS] / 1000.0, c.most[C_SITES] / 1000.0,
           c.most[C_MOVED] / 1000.0, c.most[C_TICK] / 1000.0, c.total / 50000.0,
           (double)(s1.paths - s0.paths) / 5000.0, s1.incomplete, s1.overdue);
    for (i = 0; i < n; i++)
        router_drop(r, v[i].at.number);
    free(v);
}

static void bench_worsts(radio_router *r, int hills)
{
    double f = hills ? 300.0 : 60.0; /* what paths cost when they are cheap */
    printf("Clients that do their worst, for 5 s: the longest call of each kind in ms, with slices of 1 ms every\n"
           "2 ms; the part of a core; paths a ms; first lists not whole, lists late by a second at the end.\n\n");
    printf("                              sessions |  begin    end radios  sites  moved |   tick |   core | "
           "paths  | first late\n");
    bench_worst(r, f, "32 radios on one channel, 64 sites", 2, 0, 1, 0, 1.2);
    bench_worst(r, f, "32 radios on one channel, 64 sites", 16, 0, 1, 0, 1.2);
    bench_worst(r, f, "32 channels, 64 sites", 2, 400000, 1, 0, 1.2);
    bench_worst(r, f, "32 channels, 64 sites", 16, 400000, 1, 0, 1.2);
    bench_worst(r, f, "32 channels, 64 sites", 200, 400000, 1, 0, 1.2);
    bench_worst(r, f, "coupling 16 channels to 122.800", 16, 400000, 0, 1, 0.0);
    bench_worst(r, f, "coupling 16 channels to 122.800", 200, 400000, 0, 1, 0.0);
    bench_worst(r, f, "the same with 64 sites", 200, 400000, 1, 1, 1.2);
    printf("\n");
}

int main(int argc, char **argv)
{
    terrain *t = NULL;
    uint8_t *bytes = NULL;
    radio_router *r;
    router_stats st;
    double us;
    uint32_t i;
    int scalar = 0, worst = 0;
    const char *file = NULL;
    while (argc > 1 && argv[1][0] == '-') {
        if (argv[1][1] == 's')
            scalar = 1;
        else if (argv[1][1] == 'x')
            worst = 1;
        else if (argv[1][1] == 't' && argc > 2)
            file = argv[2], argc--, argv++;
        argc--, argv++;
    }
    g_n = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 100000u;
    g_crowd = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 20000u;
    if (g_n < g_crowd + CHANNELS + 2000u || g_crowd < 2000u)
        die("too few stations");
    if (file) {
        FILE *f = fopen(file, "rb");
        char err[128] = "cannot read it";
        long n;
        if (f == NULL || fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0 ||
            (bytes = malloc((size_t)n)) == NULL || fread(bytes, 1, (size_t)n, f) != (size_t)n ||
            (t = terrain_open(bytes, (size_t)n, err, sizeof err)) == NULL)
            die(err);
        fclose(f);
    }
    g_ac = calloc(g_n, sizeof *g_ac);
    if (g_ac == NULL)
        die("no memory");
    for (i = 0; i < g_n; i++) {
        ac *a = &g_ac[i];
        place(a);
        a->khz = UNICOM;
        a->alt_cm = (int32_t)((30000.0 + 10000.0 * uniform()) * 30.48);
        if (i >= g_crowd + CHANNELS) { /* near the first on its channel, at any height */
            const ac *c = &g_ac[g_crowd + (i - g_crowd) % CHANNELS];
            a->khz = c->khz;
            a->lat = c->lat + uniform() * 4 - 2;
            a->lon = c->lon + uniform() * 6 - 3;
            a->alt_cm = (int32_t)(uniform() * uniform() * 1200000.0);
        } else if (i >= g_crowd) {
            uint32_t k = i - g_crowd;
            a->khz = k < 760u ? 118000u + 25u * k : 200000u + 25u * k;
            if (a->khz == UNICOM || a->khz == 121500u)
                a->khz = 137000u + 25u * k;
        }
    }
    us = now_us();
    r = build(t, scalar);
    us = now_us() - us;
    router_get_stats(r, &st);
    printf("%u stations, %u radios, %u channels, %u on 122.800; %s earth; scan: %s\n", st.stations, st.radios,
           st.channels, g_crowd, t ? "terrain on the" : "smooth",
#if defined(CPU_NEON)
           scalar ? "plain C" : "NEON");
#else
           scalar || !cpu_has_avx2() ? "plain C" : "AVX2");
#endif
    printf("built in %.0f ms (%.2f us a station), %.1f MB (%.0f bytes a station)\n", us / 1000.0, us / st.stations,
           (double)st.memory / 1e6, (double)st.memory / st.stations);
    if (worst) {
        bench_worsts(r, t != NULL);
        router_free(r);
        return 0;
    }
    us = now_us();
    for (i = 0; i < 90; i++) {
        g_now += TICK_MS;
        (void)router_tick(r, g_now, 1000);
    }
    printf("tick with nobody talking (positions of %u stations a second): %.0f us\n\n",
           st.stations * 1000u / ROUTER_SWEEP_MS, (now_us() - us) / 90.0);
    bench_scan(r, g_crowd);
    router_set_scalar(r, scalar);
    (void)router_tick(r, g_now, 1000);
    printf("Budget %u paths a tick of %u ms. begin: with the nearest %u at once; full: ticks until all lists are\n"
           "complete, all begun at the same moment; round: every list once more, whatever it takes, and per path;\n"
           "tick: mean and longest over 3 s, refreshes a second of a list; frame: the walk over one list.\n\n",
           BUDGET, TICK_MS, ROUTER_BEGIN_PATHS);
    printf("                      | %-26s | %-13s | %-17s | %-12s | retune |\n", "begin, us", "round", "tick", "frame");
    printf("channel  talks listen |   mean    99%%    max  full |      ms    ns |    ms   max    /s |"
           "     us    ns |     us |     MB\n");
    bench_talk(r, "122.800", 1, 300, BUDGET);
    bench_talk(r, "122.800", 1, 1000, BUDGET);
    bench_talk(r, "spread", 0, 300, BUDGET);
    bench_talk(r, "spread", 0, 1000, BUDGET);
    printf("\n");
    bench_worsts(r, t != NULL);
    router_free(r);
    if (t)
        terrain_close(t);
    free(bytes);
    free(g_ac);
    return 0;
}
