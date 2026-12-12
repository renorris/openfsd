/* End-to-end load test over loopback TCP: `make build/loadtest`.
 *
 *   build/loadtest server  BASE_PORT NPORTS SECONDS
 *   build/loadtest clients BASE_PORT NPORTS N SECONDS [EVENT%] [FIRST]
 *
 * The server mode is the real FSD server (every login accepted, no abuse
 * limits) and prints the CPU it used each second. The clients mode logs N
 * pilots in from one process and plays their traffic: a position every 5 s
 * each, and fast positions at 5 Hz from those near other traffic. Start
 * several client processes (with different FIRST numbers) to spread the
 * client-side work over cores; NPORTS listeners spread the connections over
 * more local port numbers than one destination allows.
 *
 * Every login is announced to everyone already online, so connecting N
 * clients moves N*N/2 lines: give large runs time to ramp up.
 *
 * Both ends of every connection share this machine's kernel buffers. On
 * macOS a 10,000-client run exhausted them (netstat -m: requests for memory
 * denied) and left the processes stuck in close() until a reboot; 5,000 was
 * fine. Run larger tests on Linux, or with the clients on another machine:
 * BENCH_BIND sets the server's listen address (default 127.0.0.1) and
 * BENCH_HOST the IPv4 address clients connect to (default 127.0.0.1).
 * Over loopback the receiver's TCP work runs inside the server's send, so
 * loopback overstates what a write costs on a real network.
 *
 * The server prints, per second: CPU used by the whole process and by the
 * loop thread alone (the rest is the output writers), loop passes, clients
 * whose socket was full, and the output queued for all of them and for the
 * longest queue. BENCH_FLUSH_MS and BENCH_WRITERS override the coalescing
 * interval and the number of output writer threads.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "core/log.h"
#include "fsd/internal.h"
#include "fsd/server.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"

#include "world.h"

/* ---- server ------------------------------------------------------------------ */

static void allow_all(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    (void)cid;
    (void)secret;
    (void)len;
    memset(out, 0, sizeof *out);
    out->ok = 1;
    out->max_rating = 12;
}

static double tv_ms(struct timeval tv) { return (double)tv.tv_sec * 1e3 + (double)tv.tv_usec / 1e3; }

static void cpu_ms(double *user, double *sys)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    *user = tv_ms(ru.ru_utime);
    *sys = tv_ms(ru.ru_stime);
}

/* CPU time of the calling thread (the loop thread), in ms. */
static double thread_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
        return 0;
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/* Output waiting in the server: clients whose socket is full, the bytes
 * queued for all of them, and the longest queue. */
static void backlog(fsd_server *srv, unsigned long *blocked, double *total_kb, double *max_kb)
{
    session *s;
    size_t total = 0, max = 0;
    *blocked = 0;
    for (s = srv->all; s; s = s->all_next) {
#ifdef BENCH_OLD
        size_t n = s->out.len;
#else
        size_t n = s->out.len - s->out_off;
#endif
        total += n;
        if (n > max)
            max = n;
        *blocked += s->write_armed != 0;
    }
    *total_kb = (double)total / 1024.0;
    *max_kb = (double)max / 1024.0;
}

static int run_server(int base_port, int nports, int seconds)
{
    static char addrs[8][32];
    fsd_config c;
    loop *l = loop_new();
    workers *w = l ? workers_start(l, 4) : NULL;
    fsd_server *srv;
    long long start, last, last_tick, now;
    double u0, s0, u1, s1, tail_user = 0, tail_sys = 0, q_kb, max_kb;
    unsigned long passes = 0, blocked;
    int i, sec = 0, tail = 0;
    long long report_ms = getenv("BENCH_REPORT_MS") ? atoi(getenv("BENCH_REPORT_MS")) : 1000;
    const char *bind_host = getenv("BENCH_BIND") ? getenv("BENCH_BIND") : "127.0.0.1";
    double t0, t1, tail_loop = 0;

    if (w == NULL)
        return 1;
    fsd_config_defaults(&c);
    c.n_listen = 0;
    for (i = 0; i < nports && i < 8; i++) {
        snprintf(addrs[i], sizeof addrs[i], "%s:%d", bind_host, base_port + i);
        c.listen_addrs[c.n_listen++] = addrs[i];
    }
    c.max_clients = 0;
    c.max_clients_per_ip = 0;
    c.login_burst = 0;
    c.auth_concurrency = 64;
    c.auth = allow_all;
#ifndef BENCH_OLD
    if (getenv("BENCH_FLUSH_MS") != NULL)
        c.flush_ms = atoi(getenv("BENCH_FLUSH_MS"));
#endif
#ifndef BENCH_OLD
    if (getenv("BENCH_WRITERS") != NULL)
        c.write_threads = atoi(getenv("BENCH_WRITERS"));
    if (getenv("BENCH_BATCH_MIN") != NULL)
        c.write_batch_min = (size_t)atoi(getenv("BENCH_BATCH_MIN"));
#endif
    srv = fsd_server_start(&c, l, w, NULL);
    if (srv == NULL)
        return 1;
#ifdef BENCH_OLD
    printf("server: poll loop, %d listeners from port %d\n", nports, base_port);
#else
    printf("server: %s loop, flush every %d ms, %d listeners from port %d\n", loop_backend(), c.flush_ms, nports,
           base_port);
#endif
    printf("%5s %8s %9s %9s %9s %9s %9s %8s %10s %8s\n", "sec", "clients", "user ms", "sys ms", "cpu ms", "loop ms",
           "passes", "blocked", "queued KB", "max KB");
    fflush(stdout);
    start = last = last_tick = loop_now_ms();
    cpu_ms(&u0, &s0);
    t0 = thread_ms();
    while (sec < seconds) {
#ifdef BENCH_OLD
        if (loop_run_once(l, 250) < 0)
            break;
#else
        if (loop_run_once(l, fsd_server_wait_ms(srv, 250)) < 0)
            break;
#endif
        fsd_server_flush(srv);
        passes++;
        now = loop_now_ms();
        if (now - last_tick >= 1000) {
            fsd_server_tick(srv);
            last_tick = now;
        }
        if (now - last >= report_ms) {
            double wall = (double)(now - last);
            cpu_ms(&u1, &s1);
            t1 = thread_ms();
            sec++;
            backlog(srv, &blocked, &q_kb, &max_kb);
            printf("%5d %8lu %9.1f %9.1f %9.1f %9.1f %9lu %8lu %10.0f %8.0f\n", sec, (unsigned long)fsd_count(srv),
                   (u1 - u0) * 1000.0 / wall, (s1 - s0) * 1000.0 / wall, (u1 - u0 + s1 - s0) * 1000.0 / wall,
                   (t1 - t0) * 1000.0 / wall, passes, blocked, q_kb, max_kb);
            fflush(stdout);
            if (seconds - sec < 10) {
                tail_user += (u1 - u0) * 1000.0 / wall;
                tail_sys += (s1 - s0) * 1000.0 / wall;
                tail_loop += (t1 - t0) * 1000.0 / wall;
                tail++;
            }
            u0 = u1;
            s0 = s1;
            t0 = t1;
            last = now;
            passes = 0;
        }
    }
    if (tail)
        printf("server: last %d s: %lu clients, %.1f ms user + %.1f ms system per second, loop thread %.1f ms\n",
               tail, (unsigned long)fsd_count(srv), tail_user / tail, tail_sys / tail, tail_loop / tail);
    (void)start;
    workers_stop(w);
    fsd_server_stop(srv);
    loop_free(l);
    return 0;
}

/* ---- clients ----------------------------------------------------------------- */

typedef struct {
    sock_t s;
    int open;
    int fast;
    double lat, lon;
    char cs[12];
} client;

typedef struct {
    unsigned long long rx_bytes;
    unsigned long long rx_calls;
    unsigned long long tx_refused; /* sends the socket did not take whole */
    unsigned long closed;
} rx_stats;

static rx_stats stats;

static void on_data(loop *l, sock_t s, unsigned ev, void *ud)
{
    static char sink[256 * 1024];
    client *c = ud;
    (void)ev;
    for (;;) {
        long r = sock_recv(s, sink, sizeof sink);
        if (r > 0) {
            stats.rx_bytes += (unsigned long long)r;
            stats.rx_calls++;
            if ((size_t)r < sizeof sink)
                return;
            continue;
        }
        if (r == -1)
            return;
        loop_remove(l, s);
        sock_close(s);
        c->open = 0;
        stats.closed++;
        return;
    }
}

/* Blocking connect to BENCH_HOST (IPv4), like sock_connect_loopback. */
static sock_t connect_to(const char *host, int port)
{
    struct sockaddr_in sa;
    int on = 1;
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == SOCK_INVALID)
        return SOCK_INVALID;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1 || connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(s);
        return SOCK_INVALID;
    }
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    return s;
}

static void send_line(client *c, const char *line, size_t n)
{
    /* A full socket drops the packet (a real client would queue it). */
    if (c->open && sock_send(c->s, line, n) != (long)n)
        stats.tx_refused++;
}

static int run_clients(int base_port, int nports, int n, int seconds, double event_share, int first)
{
    loop *l = loop_new();
    client *cl = calloc((size_t)n, sizeof *cl);
    int *fast_ix = calloc((size_t)n, sizeof *fast_ix);
    char line[256];
    long long start, now, last_report;
    unsigned long long slow_sent = 0, fast_sent = 0, last_rx = 0;
    int i, nfast = 0, connected = 0, slow_at = 0, fast_at = 0;
    unsigned long passes = 0;
    long long report_ms = getenv("BENCH_REPORT_MS") ? atoi(getenv("BENCH_REPORT_MS")) : 5000;
    const char *host = getenv("BENCH_HOST") ? getenv("BENCH_HOST") : "127.0.0.1";

    if (l == NULL || cl == NULL || fast_ix == NULL)
        return 1;
    hubs_init();
    rng_state += (uint64_t)first * 0x9e3779b97f4a7c15u; /* a different world per process */
    for (i = 0; i < n; i++) {
        client *c = &cl[i];
        double u = uniform();
        if (uniform() < event_share) {
            near_hub(&HUBS[0], 0.08, &c->lat, &c->lon);
            c->fast = 1;
        } else if (u < 0.55) {
            near_hub(pick_hub(), 0.35, &c->lat, &c->lon);
            c->fast = uniform() < 0.5;
        } else {
            en_route(&c->lat, &c->lon);
        }
        snprintf(c->cs, sizeof c->cs, "X%07d", first + i);
        if (c->fast)
            fast_ix[nfast++] = i;
    }

    printf("clients: connecting %d (%d of them sending fast positions)\n", n, nfast);
    fflush(stdout);
    for (i = 0; i < n; i++) {
        client *c = &cl[i];
        int tries, len;
        for (tries = 0; tries < 50; tries++) {
            struct timespec pause = {0, 20 * 1000000L};
            c->s = connect_to(host, base_port + i % nports);
            if (c->s != SOCK_INVALID)
                break;
            nanosleep(&pause, NULL); /* the loop returns at once while it has no sockets */
            loop_run_once(l, 0);
        }
        if (c->s == SOCK_INVALID) {
            printf("clients: connect failed after %d connections\n", i);
            return 1;
        }
        sock_set_nonblocking(c->s);
        c->open = 1;
        loop_add(l, c->s, LOOP_READ, on_data, c);
        len = snprintf(line, sizeof line, "$ID%s:SERVER:de1e:bench:1:0:%d:1\r\n#AP%s:SERVER:%d:pw:1:101:2:Bench Pilot\r\n",
                       c->cs, 1000000 + first + i, c->cs, 1000000 + first + i);
        send_line(c, line, (size_t)len);
        connected++;
        /* Keep reading while connecting: every login is announced to all. */
        if (i % 16 == 15)
            while (loop_run_once(l, 0) > 0)
                ;
    }
    /* Let the logins settle. */
    start = loop_now_ms();
    do {
        last_rx = stats.rx_bytes;
        now = loop_now_ms();
        while (loop_now_ms() - now < 1000)
            loop_run_once(l, 50);
    } while (stats.rx_bytes != last_rx && loop_now_ms() - start < 600000);
    printf("clients: %d connected, %lu closed by the server, ramp-up received %.1f MB\n", connected, stats.closed,
           (double)stats.rx_bytes / 1e6);
    fflush(stdout);

    /* First positions for everyone, then the steady state. */
    for (i = 0; i < n; i++) {
        int len = snprintf(line, sizeof line, "@N:%s:1200:1:%.5f:%.5f:35000:450:4290770974:120\r\n", cl[i].cs,
                           cl[i].lat, cl[i].lon);
        send_line(&cl[i], line, (size_t)len);
        if (i % 64 == 63)
            while (loop_run_once(l, 0) > 0)
                ;
    }
    start = last_report = loop_now_ms();
    stats.rx_bytes = 0;
    last_rx = 0;
    for (;;) {
        double elapsed;
        unsigned long long due;
        loop_run_once(l, 2);
        now = loop_now_ms();
        elapsed = (double)(now - start);
        if (elapsed >= (double)seconds * 1000.0)
            break;
        /* Each pilot reports every 5 s; spread them evenly over it. */
        due = (unsigned long long)(elapsed * (double)n / 5000.0);
        while (slow_sent < due) {
            client *c = &cl[slow_at];
            int len;
            c->lat = clamp_lat(c->lat + (uniform() - 0.5) * 0.02);
            c->lon = wrap_lon(c->lon + (uniform() - 0.5) * 0.02);
            len = snprintf(line, sizeof line, "@N:%s:1200:1:%.5f:%.5f:35000:450:4290770974:120\r\n", c->cs, c->lat,
                           c->lon);
            send_line(c, line, (size_t)len);
            slow_at = (slow_at + 1) % n;
            slow_sent++;
        }
        /* Fast positions: 5 Hz each. */
        due = (unsigned long long)(elapsed * (double)nfast / 200.0);
        while (fast_sent < due && nfast > 0) {
            client *c = &cl[fast_ix[fast_at]];
            int len = snprintf(line, sizeof line, "^%s:%.7f:%.7f:35000.00:34000.00:4290770974:250.0000:1.0000:-2.0000:0.0100:0.0020:0.0030:0.00\r\n",
                               c->cs, c->lat, c->lon);
            send_line(c, line, (size_t)len);
            fast_at = (fast_at + 1) % nfast;
            fast_sent++;
        }
        passes++;
        if (now - last_report >= report_ms) {
            printf("clients: t=%5.1f s  sent %llu positions + %llu fast (%llu refused)  received %.1f MB/s in %llu reads, "
                   "%lu passes  closed %lu\n",
                   elapsed / 1000.0, slow_sent, fast_sent, stats.tx_refused,
                   (double)(stats.rx_bytes - last_rx) / 1e6 / ((double)(now - last_report) / 1000.0), stats.rx_calls,
                   passes, stats.closed);
            stats.rx_calls = 0;
            passes = 0;
            fflush(stdout);
            last_rx = stats.rx_bytes;
            last_report = now;
        }
    }
    printf("clients: done: %.0f packets/s sent, %.1f MB/s received, %lu closed by the server\n",
           (double)(slow_sent + fast_sent) / (double)seconds, (double)stats.rx_bytes / 1e6 / (double)seconds,
           stats.closed);
    for (i = 0; i < n; i++)
        if (cl[i].open)
            sock_close(cl[i].s);
    return 0;
}

int main(int argc, char **argv)
{
    sock_global_init();
    log_set_level(LOG_WARN);
    if (argc >= 5 && strcmp(argv[1], "server") == 0)
        return run_server(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
    if (argc >= 6 && strcmp(argv[1], "clients") == 0)
        return run_clients(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]),
                           argc > 6 ? strtod(argv[6], NULL) / 100.0 : 0.0, argc > 7 ? atoi(argv[7]) : 0);
    printf("usage: loadtest server BASE_PORT NPORTS SECONDS\n"
           "       loadtest clients BASE_PORT NPORTS N SECONDS [EVENT%%] [FIRST]\n");
    return 2;
}
