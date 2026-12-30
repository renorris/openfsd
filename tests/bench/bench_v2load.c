/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 load test: many simulated v2 clients from one process, and a server to
 * point them at.
 *
 *   bench_v2load serve [--listen ADDR] [--threads N] [--hs-rate R] [--hs-threads N]
 *                      [--rx-sockets N] [--keepalive S] [--stats S] [--verbose]
 *                      [--terrain FILE] [--voice-budget N]
 *       The v2 server (src/v2srv) on a real UDP socket, with an auth callback
 *       that takes any CID with the secret "bench", no per-address limits
 *       and no FSD side: what is measured is the v2 path (handshakes,
 *       logins, interest, snapshot builds, packet protection). Prints the
 *       join link, then a line every S seconds (default 5).
 *
 *   bench_v2load load LINK [options]
 *       Simulated clients against LINK (openfsd://host:port#key), on the
 *       client core (src/client) with shared endpoints:
 *         --clients N      clients (1000)
 *         --sockets K      UDP sockets, i.e. source ports (N / 2000, at least 1)
 *         --threads T      threads, each with its own loop, sockets and clients
 *                          (CPUs - 1, at least 1)
 *         --scenario S     global | event | parked | idle (global)
 *         --atc F          fraction of clients that are controllers (0.01)
 *         --ramp R         logins started per second (2000)
 *         --duration S     seconds after the last login starts (60)
 *         --hz F           simulator frames per second per client (5)
 *         --keepalive S    transport keepalive (the transport's default, 1 s)
 *         --cid C --secret S   credentials (any CID with "bench" for serve)
 *         --stats S        print interval (5)
 *         --talkers T      voice: T of the pilots talk without a pause but the one every
 *                          20 s; 0: everybody has a radio and nobody talks
 *         --listeners L    each on a channel of its own with L others at the same airport;
 *                          0: everybody within 150 nm of Dublin, on 122.800 (the default)
 *                          Printed: frames said and heard, how long they took from talker
 *                          to listener (this process has both, so its own delays count)
 *                          and how many are missing
 *     Scenarios: global spreads pilots over airports (the hubs of tests/bench/
 *     world.h plus one random airport per 100 clients) and the routes
 *     between them; event puts 1,300 of them at one airport (parked, taxiing,
 *     arriving and departing within 30 nm) and the rest global; parked puts
 *     70% on the ground at hubs, not moving; idle parks everyone alone
 *     (random places, nobody in view: the traffic is liveness only).
 *
 * Keep runs on a workstation small (a few hundred clients); large runs go on
 * two machines. Not part of the test suite.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>

#include "client/client.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/loop.h"
#include "net/udp.h"
#include "net/workers.h"
#include "transport/driver.h"
#include "v2/voice.h"
#include "v2srv/v2srv.h"

#include "world.h"

#define PI 3.14159265358979323846
#define SEC 1000000ull

static double now_s(void) { return (double)loop_now_us() / 1e6; }

static double cpu_s(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1e6 + (double)ru.ru_stime.tv_sec +
           (double)ru.ru_stime.tv_usec / 1e6;
}

/* Resident set in MiB (Linux; 0 elsewhere). */
static double rss_mib(void)
{
    FILE *f = fopen("/proc/self/statm", "r");
    unsigned long size = 0, res = 0;
    if (f == NULL)
        return 0;
    if (fscanf(f, "%lu %lu", &size, &res) != 2)
        res = 0;
    fclose(f);
    return (double)res * 4096.0 / 1048576.0;
}

static int arg_num(int argc, char **argv, int *i, double *out)
{
    if (*i + 1 >= argc || slice_to_double(slice_cstr(argv[*i + 1]), out) != 0)
        return -1;
    (*i)++;
    return 0;
}

/* ---- serve ------------------------------------------------------------------------------- */

static void bench_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (cid > 0 && len == 5 && memcmp(secret, "bench", 5) == 0) {
        out->ok = 1;
        out->max_rating = 5;
        memcpy(out->first_name, "Bench", 6);
    }
}

static volatile int stop_flag;

static int serve(int argc, char **argv)
{
    const char *listen = "0.0.0.0:6810";
    const char *terrain = NULL;
    double threads = -1, stats = 5, hs = -1, hs_threads = -1, rx_sockets = -1, keepalive = 0, budget = 0;
    v2srv_stats was;
    v2srv_config c;
    loop *l;
    workers *w;
    v2srv *v;
    double next, cpu0, t0;
    int i;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc)
            listen = argv[++i];
        else if (strcmp(argv[i], "--threads") == 0 && arg_num(argc, argv, &i, &threads) == 0)
            ;
        else if (strcmp(argv[i], "--stats") == 0 && arg_num(argc, argv, &i, &stats) == 0)
            ;
        else if (strcmp(argv[i], "--hs-rate") == 0 && arg_num(argc, argv, &i, &hs) == 0)
            ;
        else if (strcmp(argv[i], "--rx-sockets") == 0 && arg_num(argc, argv, &i, &rx_sockets) == 0)
            ;
        else if (strcmp(argv[i], "--keepalive") == 0 && arg_num(argc, argv, &i, &keepalive) == 0)
            ;
        else if (strcmp(argv[i], "--hs-threads") == 0 && arg_num(argc, argv, &i, &hs_threads) == 0)
            ;
        else if (strcmp(argv[i], "--voice-budget") == 0 && arg_num(argc, argv, &i, &budget) == 0)
            ;
        else if (strcmp(argv[i], "--terrain") == 0 && i + 1 < argc)
            terrain = argv[++i];
        else if (strcmp(argv[i], "--verbose") == 0)
            log_set_level(LOG_INFO);
        else {
            fprintf(stderr, "bench_v2load serve: bad argument %s\n", argv[i]);
            return 2;
        }
    }
    v2srv_config_defaults(&c);
    if (noise_keypair_generate(&c.key) != 0)
        return 1;
    c.listen = listen;
    c.auth = bench_auth;
    c.login_burst = 0;
    c.max_sessions = 0; /* load tests: no session cap (login_burst 0 lifts the per-address one) */
    c.auth_concurrency = 64;
    c.build_threads = (int)threads;
    c.handshakes_per_s = hs;
    c.hs_threads = (int)hs_threads;
    c.rx_sockets = (int)rx_sockets;
    c.keepalive_ms = (unsigned)(keepalive * 1000.0);
    c.server_version = "bench_v2load";
    c.terrain = terrain;
    c.voice_budget = (unsigned)budget;
    memset(&was, 0, sizeof was);
    l = loop_new();
    w = workers_start(l, 4);
    if (l == NULL || w == NULL)
        return 1;
    v = v2srv_start(&c, l, w, NULL);
    if (v == NULL)
        return 1;
    printf("join link: %s\n", v2srv_join_link(v));
    fflush(stdout);
    next = now_s() + stats;
    cpu0 = cpu_s();
    t0 = now_s();
    while (!stop_flag) {
        loop_run_once(l, workers_wait_ms(w, loop_now_ms(), v2srv_timeout_ms(v, 100)));
        v2srv_service(v);
        workers_tick(w, loop_now_ms()); /* threads come and go, as in the server */
        v2srv_threads_tick(v, loop_now_ms(), loop_busy_pct(l));
        if (now_s() >= next) {
            v2srv_stats s;
            double cpu = cpu_s(), t = now_s();
            v2srv_get_stats(v, &s);
            v2srv_stats_scraped(v);
            printf("t=%.0f sessions=%lu conns=%lu rx=%.0f pps tx=%.0f pps rx=%.2f MB/s tx=%.2f MB/s "
                   "tick=%.2f ms (max %.2f) build=%.2f ms pass=%.2f ms (step max %.2f) pairs=%lu states_in=%llu "
                   "records_out=%llu binds_deferred=%llu hs_pending=%lu hs_shed=%llu rx_busy=%llu kdrops=%llu "
                   "rxq=%luK cpu=%.0f%% "
                   "rss=%.0f MiB threads=%u+%u rxs=%u\n",
                   t - t0, (unsigned long)s.sessions, (unsigned long)s.connections, s.rx_pps, s.tx_pps,
                   s.rx_bytes_per_s / 1e6, s.tx_bytes_per_s / 1e6, s.tick_ms, s.tick_ms_max, s.build_ms, s.pass_ms, s.pass_step_ms,
                   (unsigned long)s.visible_pairs, s.states_in, s.state_records_out, s.binds_deferred,
                   (unsigned long)s.hs_pending, s.hs_shed, s.rx_busy, s.rx_kernel_drops,
                   (unsigned long)(s.rx_queued / 1024u), 100.0 * (cpu - cpu0) / (t - (next - stats)),
                   rss_mib(), s.build_threads, s.hs_threads, s.rx_sockets);
            if (s.voice_transmissions > 0) {
                double dt = t - (next - stats);
                unsigned k;
                printf("  voice: talking=%lu listeners=%lu in=%.0f/s out=%.0f/s wait max=%.2f ms round avg=%.3f ms max=%.2f ms "
                       "share=%.1f%% per_batch=%.1f radio share=%.1f%% paths=%.0f/s slice=%lu paths max=%.2f ms overdue=%lu budget=%u gather=%u us names=%lu dropped",
                       (unsigned long)s.voice_transmitting, (unsigned long)s.voice_listeners,
                       (double)(s.voice_frames_in - was.voice_frames_in) / dt,
                       (double)(s.voice_frames_out - was.voice_frames_out) / dt, s.voice_wait_ms_max,
                       1000.0 * (s.voice_round_s - was.voice_round_s) /
                           (double)(s.voice_rounds > was.voice_rounds ? s.voice_rounds - was.voice_rounds : 1),
                       s.voice_round_ms_max, 100.0 * (s.voice_round_s - was.voice_round_s) / dt,
                       (double)(s.voice_frames_out - was.voice_frames_out) /
                           (double)(s.voice_batches > was.voice_batches ? s.voice_batches - was.voice_batches : 1),
                       100.0 * (s.voice_radio_s - was.voice_radio_s) / dt, (double)(s.voice_paths - was.voice_paths) / dt,
                       (unsigned long)s.voice_slice_paths, s.voice_slice_ms_max, (unsigned long)s.voice_overdue, s.voice_budget_now,
                       s.voice_gather_us,
                       (unsigned long)s.voice_talk_waiting);
                for (k = 0; k < V2SRV_VDROP_N; k++)
                    if (s.voice_dropped[k] > was.voice_dropped[k])
                        printf(" %s=%.0f/s", v2srv_voice_drop_name(k),
                               (double)(s.voice_dropped[k] - was.voice_dropped[k]) / dt);
                printf("\n");
            }
            was = s;
            fflush(stdout);
            cpu0 = cpu;
            next += stats;
        }
    }
    v2srv_stop(v);
    workers_stop(w);
    loop_free(l);
    return 0;
}

/* ---- load -------------------------------------------------------------------------------- */

enum { SC_GLOBAL, SC_EVENT, SC_PARKED, SC_IDLE };

typedef struct lthread lthread;

#define VSEQS 64u
typedef struct {
    uint16_t tx, seq;
} vlast;

typedef struct {
    v2c *c;
    udp_sock *sock; /* its driver's, by a handle of our own */
    int talker, down;
    uint32_t khz;
    uint16_t seq;
    uint64_t voice_from, voice_at, key_at;
    vlast *last; /* the newest frame of the transmissions it hears, by tx */
    lthread *t;
    int atc, ground, started, online_once;
    double lat0, lon0, alt_m, gs_ms, hdg0, turn_dps, vs_ms;
    uint64_t start_at, t0, next_frame, next_poll, next_maneuver;
} bclient;

typedef struct {
    unsigned long long online, logins, failed, offline, killed;
    unsigned long long states_sent, records_rx, binds, demands;
    unsigned long long rx_dgrams, tx_dgrams;
    double lag_ms_max;
    unsigned long long said, heard, missing, copies;
} lstats;

/* Delay from talker to listener: in 0.1 ms steps to 100 ms, and over. */
#define DELAYS 1001u

struct lthread {
    int id;
    thread_t th;
    loop *l;
    size_t nsock;
    tp_endpoint **ep;
    tp_driver **drv;
    udp_sock *sock;
    bclient *cl;
    size_t n;
    unsigned long long online, failed, offline, killed;
    int first_fail_code;
    unsigned long long said, heard, missing, copies;
    unsigned long long delay[DELAYS];
    double delay_max;
    mutex_t mu;
    lstats pub; /* published under mu once a second */
};

static struct {
    tp_peer server;
    int cid;
    const char *secret;
    double hz;
    uint64_t end_us;
    int idle; /* scenario idle: nobody moves */
    int voice;
    size_t talkers, listeners;
} G;

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) / 360.0 * 4294967296.0); }
static uint32_t deg_lon(double d)
{
    double x = d / 360.0 * 4294967296.0;
    if (x < 0)
        x += 4294967296.0;
    return (uint32_t)x;
}

/* The aircraft's truth at `now`: a straight line, or a circle when turning. */
static void truth_at(const bclient *b, uint64_t now, v2_motion *m)
{
    double t = (double)(now - b->t0) / 1e6, hdg = b->hdg0, n_m, e_m, coslat;
    memset(m, 0, sizeof *m);
    m->kind = V2_MODEL_FULL;
    if (b->turn_dps != 0.0) {
        /* heading h = h0 + w t: the integral of gs (cos h, sin h) */
        double w = b->turn_dps * PI / 180.0, r = b->gs_ms / w, h0 = b->hdg0 * PI / 180.0;
        double h = h0 + w * t;
        n_m = r * (sin(h) - sin(h0));
        e_m = r * (cos(h0) - cos(h));
        hdg = fmod(h * 180.0 / PI, 360.0);
        if (hdg < 0)
            hdg += 360.0;
        m->yaw_rate = V2_RATE_PER_DEG(b->turn_dps);
        m->bank = (int16_t)(b->turn_dps > 0 ? (int32_t)V2_ANG16_PER_DEG(20) : -(int32_t)V2_ANG16_PER_DEG(20));
    } else {
        n_m = b->gs_ms * cos(hdg * PI / 180.0) * t;
        e_m = b->gs_ms * sin(hdg * PI / 180.0) * t;
    }
    coslat = cos(b->lat0 * PI / 180.0);
    m->lat = deg_lat(clamp_lat(b->lat0 + n_m / 111120.0));
    m->lon = deg_lon(wrap_lon(b->lon0 + e_m / 111120.0 / (coslat > 0.05 ? coslat : 0.05)));
    m->hdg = (uint16_t)V2_ANG16_PER_DEG(hdg);
    m->vn = (int32_t)(b->gs_ms * cos(hdg * PI / 180.0) * 100.0);
    m->ve = (int32_t)(b->gs_ms * sin(hdg * PI / 180.0) * 100.0);
    if (b->ground) {
        m->flags = V2_MF_ON_GROUND;
        m->alt = 2000;
        if (b->gs_ms == 0.0)
            m->kind = V2_MODEL_STATIC, m->vn = m->ve = 0, m->yaw_rate = 0, m->bank = 0;
    } else {
        double alt = b->alt_m + b->vs_ms * t;
        m->alt = (int32_t)((alt < 300 ? 300 : alt > 12500 ? 12500 : alt) * 100.0);
        m->vu = alt < 300 || alt > 12500 ? 0 : (int32_t)(b->vs_ms * 100.0);
    }
    m->disc.lights = (uint8_t)(b->ground ? V2_LIGHT_NAV : (V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_STROBE));
    m->disc.engines = b->ground && b->gs_ms == 0.0 ? 0 : 3;
    m->disc.config = (uint8_t)(b->ground || b->alt_m < 1000 ? V2_CFG_GEAR_DOWN : 0u);
    m->disc.xpdr_code = 02000;
    m->disc.xpdr_mode = (uint8_t)(b->ground ? V2_XPDR_STANDBY : V2_XPDR_MODE_C);
    v2_motion_canon(m);
}

/* Pilots change what they do now and then (mean every 60 s): start or stop
 * a turn, a climb or a descent; taxiing aircraft stop and go. The new
 * motion starts where the old one is now. */
static void maneuver(bclient *b, uint64_t now)
{
    v2_motion m;
    if (b->atc || (b->ground && b->gs_ms == 0.0 && (G.idle || uniform() < 0.9)))
        return;
    truth_at(b, now, &m);
    b->lat0 = (double)m.lat / 4294967296.0 * 360.0 - 90.0;
    b->lon0 = (double)m.lon / 4294967296.0 * 360.0;
    if (b->lon0 > 180.0)
        b->lon0 -= 360.0;
    b->hdg0 = (double)m.hdg / 65536.0 * 360.0;
    b->t0 = now;
    if (b->ground) {
        b->gs_ms = uniform() < 0.3 ? 0.0 : 8.0;
        b->turn_dps = b->gs_ms > 0 && uniform() < 0.4 ? (uniform() < 0.5 ? -8 : 8) : 0;
        return;
    }
    b->alt_m = (double)m.alt / 100.0;
    b->turn_dps = uniform() < 0.3 ? (uniform() < 0.5 ? -3 : 3) : 0;
    b->vs_ms = uniform() < 0.6 ? 0 : uniform() < 0.5 ? -6 : 6;
}

/* Airports for the global spread: the real hubs of world.h first, then
 * random ones between 55 S and 70 N, one per 100 clients, so traffic is
 * spread like the real world's (a busy terminal area holds a few hundred
 * aircraft, not thousands); an event concentrates it on purpose. */
static hub *airports;
static size_t n_airports;

static int airports_init(size_t clients)
{
    size_t i;
    n_airports = clients / 100u > N_HUBS ? clients / 100u : N_HUBS;
    airports = calloc(n_airports, sizeof *airports);
    if (airports == NULL)
        return -1;
    for (i = 0; i < n_airports; i++) {
        if (i < N_HUBS) {
            airports[i] = HUBS[i];
        } else {
            airports[i].lat = -55.0 + uniform() * 125.0;
            airports[i].lon = -180.0 + uniform() * 360.0;
        }
    }
    return 0;
}

static const hub *pick_airport(void) { return &airports[(size_t)(uniform() * (double)n_airports) % n_airports]; }

static void route_point(double *lat, double *lon)
{
    const hub *a = pick_airport(), *b = pick_airport();
    double t = uniform(), dlon = b->lon - a->lon;
    if (dlon > 180.0)
        dlon -= 360.0;
    if (dlon < -180.0)
        dlon += 360.0;
    *lat = clamp_lat(a->lat + (b->lat - a->lat) * t + gauss() * 0.3);
    *lon = wrap_lon(a->lon + dlon * t + gauss() * 0.3);
}

static void place(bclient *b, size_t gi, int sc)
{
    double u = uniform();
    b->turn_dps = 0;
    b->vs_ms = 0;
    b->hdg0 = uniform() * 360.0;
    if (sc == SC_EVENT && gi < 1300) {
        static const hub EIDW = {53.42, -6.27}; /* Dublin Airport */
        if (u < 0.6) { /* parked at the stands */
            near_hub(&EIDW, 0.01, &b->lat0, &b->lon0);
            b->ground = 1;
            b->gs_ms = 0;
        } else if (u < 0.8) { /* taxiing, turning now and then */
            near_hub(&EIDW, 0.015, &b->lat0, &b->lon0);
            b->ground = 1;
            b->gs_ms = 8;
            b->turn_dps = uniform() < 0.3 ? (uniform() < 0.5 ? -6 : 6) : 0;
        } else { /* arriving or departing */
            near_hub(&EIDW, 0.2, &b->lat0, &b->lon0);
            b->ground = 0;
            b->alt_m = 300 + uniform() * 3000;
            b->gs_ms = 75 + uniform() * 60;
            b->vs_ms = uniform() < 0.5 ? -4 : 8;
            b->turn_dps = uniform() < 0.3 ? 3 : 0;
        }
        return;
    }
    if (sc == SC_IDLE) { /* parked alone: nobody in view, nothing to send but liveness */
        b->lat0 = -60.0 + uniform() * 130.0;
        b->lon0 = -180.0 + uniform() * 360.0;
        b->ground = 1;
        b->gs_ms = 0;
        return;
    }
    if (sc == SC_PARKED && u < 0.7) {
        near_hub(pick_airport(), 0.02, &b->lat0, &b->lon0);
        b->ground = 1;
        b->gs_ms = 0;
        return;
    }
    if (uniform() < 0.55) {
        near_hub(pick_airport(), 0.25, &b->lat0, &b->lon0);
        b->ground = uniform() < 0.3;
        b->alt_m = b->ground ? 0 : 500 + uniform() * 3000;
        b->gs_ms = b->ground ? (uniform() < 0.5 ? 0 : 8) : 90 + uniform() * 60;
        b->vs_ms = b->ground ? 0 : (uniform() < 0.5 ? -5 : 8);
    } else {
        route_point(&b->lat0, &b->lon0);
        b->ground = 0;
        b->alt_m = 9000 + uniform() * 3000;
        b->gs_ms = 220 + uniform() * 30;
    }
    if (!b->ground && uniform() < 0.15)
        b->turn_dps = uniform() < 0.5 ? -3 : 3;
}

/* ---- voice ---- */

#define VOICE_BYTES 38u /* 20 ms at 16 kbit/s */

static void voice_out(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    const bclient *b = ud;
    udp_msg m;
    uint8_t copy[V2_MAX_PACKET];
    if (n > sizeof copy)
        return;
    memcpy(copy, p, n);
    memset(&m, 0, sizeof m);
    tp_addr_to_udp(&m.addr, to);
    m.buf = copy;
    m.len = n;
    (void)udp_send_many(b->sock, &m, 1);
}

/* Everybody around one airport, or each talker with its listeners around
 * one of their own. */
static void voice_place(bclient *b, size_t gi)
{
    static const hub EIDW = {53.42, -6.27}; /* Dublin Airport */
    size_t g = G.listeners ? gi / (G.listeners + 1u) : 0;
    near_hub(G.listeners ? &airports[g % n_airports] : &EIDW, G.listeners ? 0.4 : 0.8, &b->lat0, &b->lon0);
    b->ground = 0;
    b->alt_m = 1000 + uniform() * 10000;
    b->gs_ms = 100 + uniform() * 130;
    b->talker = G.listeners ? g < G.talkers && gi % (G.listeners + 1u) == 0 : gi < G.talkers;
    b->khz = G.listeners ? 118000u + 25u * (uint32_t)(g % 700u) : 122800u;
}

/* The frame has the time it was said in it: this process also hears it. */
static void voice_say(bclient *b, uint64_t now)
{
    uint8_t f[VOICE_BYTES];
    v2_voice_audio a;
    v2c_voice_info vi;
    long long t = loop_now_us();
    size_t i;
    if (now >= b->key_at) {
        b->down = !b->down;
        b->key_at = now + (b->down ? 20u * SEC : SEC / 2u);
        if (b->down)
            b->voice_at = now;
    }
    memset(&a, 0, sizeof a);
    a.seq = b->seq;
    v2c_voice_get(b->c, &vi);
    if (!b->down) {
        if (b->voice_at != 0)
            (void)v2c_voice_send(b->c, 1, vi.gen, &a, now); /* one END is enough here */
        b->voice_at = 0;
        b->seq++;
        return;
    }
    memset(f, 0x55, sizeof f);
    f[0] = 0x78;
    for (i = 0; i < 8; i++)
        f[1 + i] = (uint8_t)((unsigned long long)t >> (8u * i));
    a.n = 1;
    a.frame[0] = slice_make((const char *)f, sizeof f);
    b->t->said += (unsigned long long)v2c_voice_send(b->c, 1, vi.gen, &a, now);
    b->seq++;
    b->voice_at += 20000;
    if (now > b->voice_at + 100000) /* this thread was late: a microphone would not catch up */
        b->voice_at = now + 20000;
}

static void on_voice(void *ud, v2c *c, const v2_voice_down *d, uint64_t now)
{
    bclient *b = ud;
    lthread *t = b->t;
    vlast *l = &b->last[d->tx % VSEQS];
    const uint8_t *p;
    unsigned long long said = 0;
    long long us;
    uint16_t seq;
    unsigned i;
    (void)c;
    (void)now;
    if (d->audio.n == 0)
        return;
    seq = (uint16_t)(d->audio.seq + d->audio.n - 1u);
    t->copies += d->audio.n == 2;
    if (l->tx == d->tx) {
        int16_t gap = (int16_t)(uint16_t)(seq - l->seq);
        if (gap <= 0)
            return;
        if (gap > (int16_t)d->audio.n)
            t->missing += (unsigned long long)(gap - (int16_t)d->audio.n);
    }
    l->tx = d->tx;
    l->seq = seq;
    t->heard++;
    p = (const uint8_t *)d->audio.frame[d->audio.n - 1u].p;
    for (i = 0; i < 8; i++)
        said |= (unsigned long long)p[1 + i] << (8u * i);
    us = loop_now_us() - (long long)said;
    i = us < 0 ? 0 : us / 100 < (long long)DELAYS - 1 ? (unsigned)(us / 100) : DELAYS - 1u;
    t->delay[i]++;
    if ((double)us / 1000.0 > t->delay_max)
        t->delay_max = (double)us / 1000.0;
}

static void on_client_event(void *ud, v2c *c, const v2c_event *ev)
{
    bclient *b = ud;
    lthread *t = b->t;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online++;
        if (b->atc) {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_ATC_CONFIG);
            m.u.atc_config.facility = 6;
            m.u.atc_config.range_nm = 150;
            m.u.atc_config.nfreq = 1;
            m.u.atc_config.freq_khz[0] = 132600;
            (void)v2c_send(c, &m);
        }
        break;
    case V2C_EV_LOGIN_FAILED:
        t->failed++;
        if (t->first_fail_code == 0)
            t->first_fail_code = ev->code ? ev->code : -1;
        break;
    case V2C_EV_OFFLINE: t->offline++; break;
    case V2C_EV_KILLED: t->killed++; break;
    default: break;
    }
}

static void lthread_run(void *arg)
{
    lthread *t = arg;
    uint64_t period = (uint64_t)(1e6 / (G.hz > 0 ? G.hz : 5));
    uint64_t last_scan = 0, next_pub = 0, last_iter = 0;
    double lag_max = 0;
    size_t i;
    while (!stop_flag) {
        uint64_t now;
        int to = 5;
        for (i = 0; i < t->nsock; i++) {
            int d = tp_driver_timeout_ms(t->drv[i]);
            if (d < to)
                to = d;
        }
        loop_run_once(t->l, to);
        for (i = 0; i < t->nsock; i++)
            tp_driver_service(t->drv[i]);
        now = tp_driver_now();
        if (last_iter && now - last_iter > 20000 && (double)(now - last_iter) / 1000.0 > lag_max)
            lag_max = (double)(now - last_iter) / 1000.0;
        last_iter = now;
        if (now >= G.end_us)
            break;
        if (now - last_scan >= 5000) {
            last_scan = now;
            for (i = 0; i < t->n; i++) {
                bclient *b = &t->cl[i];
                if (!b->started) {
                    if (now < b->start_at)
                        continue;
                    b->started = 1;
                    b->t0 = now;
                    b->next_frame = now;
                    b->voice_from = now + 3u * SEC;
                    b->next_maneuver = now + (uint64_t)(uniform() * 120.0 * 1e6);
                    (void)v2c_start(b->c, now);
                }
                if (now >= b->next_maneuver) {
                    maneuver(b, now);
                    b->next_maneuver = now + (uint64_t)((20.0 + uniform() * 80.0) * 1e6);
                }
                if (now >= b->next_frame && v2c_online(b->c)) {
                    v2_motion m;
                    truth_at(b, now, &m);
                    (void)v2c_set_own(b->c, &m, now);
                    b->next_frame += period;
                    if (b->next_frame < now)
                        b->next_frame = now + period;
                } else if (now >= b->next_frame) {
                    b->next_frame = now + period;
                }
                if (b->talker && v2c_voice_on(b->c) && now >= b->voice_from &&
                    (now >= b->key_at || (b->down && now >= b->voice_at)))
                    voice_say(b, now);
                if (now >= b->next_poll) {
                    uint64_t nx = v2c_poll(b->c, now);
                    b->next_poll = nx < now + 100000 ? nx : now + 100000;
                }
            }
            for (i = 0; i < t->nsock; i++)
                tp_driver_flush(t->drv[i]);
        }
        if (now >= next_pub) {
            lstats s;
            memset(&s, 0, sizeof s);
            s.logins = t->online; /* ONLINE events, resumes included */
            s.failed = t->failed;
            s.offline = t->offline;
            s.killed = t->killed;
            for (i = 0; i < t->n; i++) {
                v2c_stats cs;
                v2c_get_stats(t->cl[i].c, &cs);
                s.online += (unsigned long long)v2c_online(t->cl[i].c);
                s.states_sent += cs.states_sent;
                s.records_rx += cs.records_rx;
                s.binds += cs.binds;
                s.demands += cs.demands_rx;
            }
            for (i = 0; i < t->nsock; i++) {
                tp_driver_stats ds;
                tp_driver_get_stats(t->drv[i], &ds);
                s.rx_dgrams += ds.rx_datagrams;
                s.tx_dgrams += ds.tx_datagrams;
            }
            s.lag_ms_max = lag_max;
            s.said = t->said;
            s.heard = t->heard;
            s.missing = t->missing;
            s.copies = t->copies;
            lag_max = 0;
            mutex_lock(&t->mu);
            t->pub = s;
            mutex_unlock(&t->mu);
            next_pub = now + SEC;
        }
    }
    for (i = 0; i < t->n; i++)
        if (t->cl[i].started)
            v2c_stop(t->cl[i].c, tp_driver_now());
    for (i = 0; i < t->nsock; i++)
        tp_driver_flush(t->drv[i]);
}

static int load(int argc, char **argv)
{
    double clients = 1000, sockets = 0, threads = 0, atc = 0.01, ramp = 2000, duration = 60, hz = 5, stats = 5,
           cid = 100000, keepalive = 0, talkers = -1, listeners = 0;
    const char *link = NULL, *scen = "global", *secret = "bench";
    int sc, i;
    v2c_config base;
    lthread *th;
    size_t nt, nsock, k, gi = 0;
    uint64_t start;
    double t0, next, cpu0;
    lstats prev;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--clients") == 0 && arg_num(argc, argv, &i, &clients) == 0)
            ;
        else if (strcmp(argv[i], "--sockets") == 0 && arg_num(argc, argv, &i, &sockets) == 0)
            ;
        else if (strcmp(argv[i], "--threads") == 0 && arg_num(argc, argv, &i, &threads) == 0)
            ;
        else if (strcmp(argv[i], "--atc") == 0 && arg_num(argc, argv, &i, &atc) == 0)
            ;
        else if (strcmp(argv[i], "--ramp") == 0 && arg_num(argc, argv, &i, &ramp) == 0)
            ;
        else if (strcmp(argv[i], "--duration") == 0 && arg_num(argc, argv, &i, &duration) == 0)
            ;
        else if (strcmp(argv[i], "--hz") == 0 && arg_num(argc, argv, &i, &hz) == 0)
            ;
        else if (strcmp(argv[i], "--keepalive") == 0 && arg_num(argc, argv, &i, &keepalive) == 0)
            ;
        else if (strcmp(argv[i], "--stats") == 0 && arg_num(argc, argv, &i, &stats) == 0)
            ;
        else if (strcmp(argv[i], "--talkers") == 0 && arg_num(argc, argv, &i, &talkers) == 0)
            ;
        else if (strcmp(argv[i], "--listeners") == 0 && arg_num(argc, argv, &i, &listeners) == 0)
            ;
        else if (strcmp(argv[i], "--cid") == 0 && arg_num(argc, argv, &i, &cid) == 0)
            ;
        else if (strcmp(argv[i], "--secret") == 0 && i + 1 < argc)
            secret = argv[++i];
        else if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc)
            scen = argv[++i];
        else if (link == NULL && argv[i][0] != '-')
            link = argv[i];
        else {
            fprintf(stderr, "bench_v2load load: bad argument %s\n", argv[i]);
            return 2;
        }
    }
    sc = strcmp(scen, "event") == 0    ? SC_EVENT
         : strcmp(scen, "parked") == 0 ? SC_PARKED
         : strcmp(scen, "idle") == 0   ? SC_IDLE
                                       : SC_GLOBAL;
    if (link == NULL || clients < 1 || ramp <= 0) {
        fprintf(stderr, "usage: bench_v2load load openfsd://host:port#key [options]\n");
        return 2;
    }
    v2c_config_defaults(&base);
    if (v2c_config_link(&base, link) != 0) {
        fprintf(stderr, "bench_v2load: bad or unresolvable link %s\n", link);
        return 2;
    }
    G.server = base.servers[0];
    G.cid = (int)cid;
    G.secret = secret;
    G.hz = hz;
    G.idle = sc == SC_IDLE;
    G.voice = talkers >= 0;
    G.talkers = talkers > 0 ? (size_t)talkers : 0;
    G.listeners = listeners > 0 ? (size_t)listeners : 0;
    if (G.voice)
        atc = 0;
    nt = threads >= 1 ? (size_t)threads : (thread_cpu_count() > 1 ? thread_cpu_count() - 1u : 1u);
    nsock = sockets >= 1 ? (size_t)sockets : (size_t)clients / 2000u + 1u;
    if (nsock < nt)
        nsock = nt;
    if (nt > (size_t)clients)
        nt = (size_t)clients;
    hubs_init();
    (void)en_route; /* world.h's own spread is for the FSD benchmarks */
    if (airports_init((size_t)clients) != 0)
        return 1;
    th = calloc(nt, sizeof *th);
    if (th == NULL)
        return 1;
    start = tp_driver_now() + SEC;
    G.end_us = start + (uint64_t)(clients / ramp * 1e6) + (uint64_t)(duration * 1e6);
    for (k = 0; k < nt; k++) {
        lthread *t = &th[k];
        size_t s, j, mine_s = nsock / nt + (k < nsock % nt), mine_c = (size_t)clients / nt + (k < (size_t)clients % nt);
        t->id = (int)k;
        mutex_init(&t->mu);
        t->l = loop_new();
        t->nsock = mine_s;
        t->ep = calloc(mine_s, sizeof *t->ep);
        t->drv = calloc(mine_s, sizeof *t->drv);
        t->sock = calloc(mine_s, sizeof *t->sock);
        t->cl = calloc(mine_c, sizeof *t->cl);
        t->n = mine_c;
        if (t->l == NULL || t->ep == NULL || t->drv == NULL || t->sock == NULL || t->cl == NULL)
            return 1;
        for (s = 0; s < mine_s; s++) {
            tp_config tc;
            udp_sock us;
            tp_config_default(&tc);
            if (noise_keypair_generate(&tc.static_key) != 0)
                return 1;
            tc.max_conns = mine_c / mine_s + 16u;
            tc.max_half_open = tc.max_conns;
            tc.on_event = v2c_dispatch;
            tc.on_voice = v2c_voice_dispatch;
            if (keepalive > 0)
                tc.keepalive_us = (uint64_t)(keepalive * 1e6);
            t->ep[s] = tp_endpoint_new(&tc, tp_driver_now());
            if (t->ep[s] == NULL || udp_open(&us, G.server.addr.family == 6 ? "::" : "0.0.0.0", 0, 0) != 0)
                return 1;
            t->sock[s] = us;
            t->drv[s] = tp_driver_new(t->l, us, t->ep[s]);
            if (t->drv[s] == NULL)
                return 1;
        }
        for (j = 0; j < mine_c; j++, gi++) {
            bclient *b = &t->cl[j];
            v2c_config cc = base;
            char label[16];
            b->t = t;
            /* every thread's clients interleave in the global order */
            b->atc = atc > 0 && uniform() < atc;
            b->sock = &t->sock[j % mine_s];
            if (G.voice)
                voice_place(b, k + j * nt);
            else
                place(b, k + j * nt, sc);
            b->start_at = start + (uint64_t)((double)(k + j * nt) / ramp * 1e6);
            b->next_poll = b->start_at;
            {
                size_t n = 0;
                unsigned long long v = (unsigned long long)(k + j * nt);
                char d[24];
                size_t m = 0;
                label[n++] = b->atc ? 'C' : 'B';
                do {
                    d[m++] = (char)('0' + v % 10u);
                    v /= 10u;
                } while (v);
                while (m)
                    label[n++] = d[--m];
                label[n] = '\0';
            }
            cc.role = b->atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
            cc.rating = b->atc ? 5 : 1;
            cc.cid = (uint32_t)G.cid;
            cc.secret = G.secret;
            cc.label = label;
            cc.real_name = "Bench";
            cc.client_name = "bench_v2load";
            cc.endpoint = t->ep[j % mine_s];
            cc.max_aircraft = 4096;
            cc.on_event = on_client_event;
            cc.ud = b;
            if (G.voice) {
                cc.on_voice = on_voice;
                cc.voice_out = voice_out;
                b->last = calloc(VSEQS, sizeof *b->last);
                if (b->last == NULL)
                    return 1;
            }
            b->c = v2c_new(&cc, tp_driver_now());
            if (b->c == NULL)
                return 1;
            if (G.voice) {
                v2c_radio r;
                memset(&r, 0, sizeof r);
                r.freq_khz = b->khz;
                r.flags = V2_RADIO_RX | V2_RADIO_TX;
                if (v2c_voice_radios(b->c, &r, 1, tp_driver_now()) != 0)
                    return 1;
            }
            if (b->atc) {
                b->ground = 1;
                b->gs_ms = 0;
                b->turn_dps = 0;
            }
        }
    }
    printf("load: %lu clients (%s), %lu threads, %lu sockets, ramp %.0f/s, %.0f Hz frames\n", (unsigned long)clients,
           scen, (unsigned long)nt, (unsigned long)nsock, ramp, hz);
    fflush(stdout);
    for (k = 0; k < nt; k++)
        if (thread_start(&th[k].th, lthread_run, &th[k]) != 0)
            return 1;
    t0 = now_s();
    next = t0 + stats;
    cpu0 = cpu_s();
    memset(&prev, 0, sizeof prev);
    while ((uint64_t)loop_now_us() < G.end_us + SEC) {
        lstats a;
        double cpu, t;
        int fail_code = 0;
        thread_sleep_ms(200);
        if (now_s() < next)
            continue;
        memset(&a, 0, sizeof a);
        for (k = 0; k < nt; k++) {
            mutex_lock(&th[k].mu);
            a.online += th[k].pub.online;
            a.logins += th[k].pub.logins;
            a.failed += th[k].pub.failed;
            a.offline += th[k].pub.offline;
            a.killed += th[k].pub.killed;
            a.states_sent += th[k].pub.states_sent;
            a.records_rx += th[k].pub.records_rx;
            a.binds += th[k].pub.binds;
            a.demands += th[k].pub.demands;
            a.rx_dgrams += th[k].pub.rx_dgrams;
            a.tx_dgrams += th[k].pub.tx_dgrams;
            a.said += th[k].pub.said;
            a.heard += th[k].pub.heard;
            a.missing += th[k].pub.missing;
            a.copies += th[k].pub.copies;
            if (th[k].pub.lag_ms_max > a.lag_ms_max)
                a.lag_ms_max = th[k].pub.lag_ms_max;
            mutex_unlock(&th[k].mu);
            if (fail_code == 0)
                fail_code = th[k].first_fail_code; /* racy read of an int set once: diagnostics only */
        }
        cpu = cpu_s();
        t = now_s();
        printf("t=%.0f online=%llu logins=%llu failed=%llu (first code %d) offline=%llu killed=%llu states_out=%.0f/s "
               "records_in=%.0f/s rx=%.0f pps tx=%.0f pps binds=%llu demands=%llu lag_max=%.0f ms cpu=%.0f%% "
               "rss=%.0f MiB\n",
               t - t0, a.online, a.logins, a.failed, fail_code, a.offline, a.killed,
               (double)(a.states_sent - prev.states_sent) / stats, (double)(a.records_rx - prev.records_rx) / stats,
               (double)(a.rx_dgrams - prev.rx_dgrams) / stats, (double)(a.tx_dgrams - prev.tx_dgrams) / stats,
               a.binds, a.demands, a.lag_ms_max, 100.0 * (cpu - cpu0) / stats, rss_mib());
        if (G.voice)
            printf("  voice: said=%.0f/s heard=%.0f/s missing=%.0f/s copies=%.0f/s\n",
                   (double)(a.said - prev.said) / stats, (double)(a.heard - prev.heard) / stats,
                   (double)(a.missing - prev.missing) / stats, (double)(a.copies - prev.copies) / stats);
        fflush(stdout);
        prev = a;
        cpu0 = cpu;
        next += stats;
    }
    stop_flag = 1;
    for (k = 0; k < nt; k++)
        thread_join(th[k].th);
    if (G.voice) {
        static const double at[] = {0.5, 0.9, 0.99, 0.999, 1.0};
        unsigned long long n = 0, sum = 0;
        double most = 0;
        size_t q = 0, d;
        for (k = 0; k < nt; k++) {
            n += th[k].heard;
            most = th[k].delay_max > most ? th[k].delay_max : most;
        }
        printf("voice delay, talker to listener, of %llu frames:", n);
        for (d = 0; d < DELAYS && n > 0; d++) {
            for (k = 0; k < nt; k++)
                sum += th[k].delay[d];
            while (q < 4 && (double)sum >= at[q] * (double)n)
                printf(" p%g=%.1f", at[q++] * 100.0, (double)(d + 1u) / 10.0);
        }
        printf(" max=%.1f ms\n", most);
    }
    return 0;
}

int main(int argc, char **argv)
{
    log_set_level(LOG_WARN);
    if (argc >= 2 && strcmp(argv[1], "serve") == 0)
        return serve(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "load") == 0)
        return load(argc, argv);
    fprintf(stderr, "usage: bench_v2load serve [--listen ADDR] [--threads N] [--hs-rate R] [--hs-threads N] [--rx-sockets N]\n"
                    "                          [--keepalive S] [--stats S] [--verbose] [--terrain FILE] [--voice-budget N]\n"
                    "       bench_v2load load LINK [--clients N] [--sockets K] [--threads T]\n"
                    "                    [--scenario global|event|parked|idle] [--atc F] [--ramp R] [--duration S]\n"
                    "                    [--hz F] [--keepalive S] [--cid C] [--secret S] [--stats S]\n"
                    "                    [--talkers T [--listeners L]]\n");
    return 2;
}
