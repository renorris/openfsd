/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd: one process, one event loop. v2 (UDP) on :6810, plaintext FSD on
 * 127.0.0.1:6809, web on :8000, SQLite (or PostgreSQL with make PG=1). */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/cluster_cmd.h"
#include "app/keys.h"
#include "app/metar.h"
#include "crypto/crypto.h"
#include "app/migrate.h"
#include "app/oldenv.h"
#include "app/plans.h"
#include "app/settings.h"
#include "core/compat.h"
#include "core/log.h"
#include "db/backup.h"
#include "store/store.h"
#include "fsd/server.h"
#include "http/http.h"
#include "link/link.h"
#include "adapter/state.h"
#include "net/fs.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/svc.h"
#include "net/workers.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "ops/backup.h"
#include "ops/health.h"
#include "app/roles.h"
#include "v2srv/v2srv.h"
#include "web/web.h"

#ifndef OPENFSD_VERSION
#define OPENFSD_VERSION "dev"
#endif

/* The first SIGINT/SIGTERM (or service stop) starts a graceful shutdown;
 * a second one stops at once. */
static volatile sig_atomic_t stop_requested, force_stop;

static void request_stop(void)
{
    if (stop_requested)
        force_stop = 1;
    stop_requested = 1;
}

static void on_signal(int sig)
{
    (void)sig;
    request_stop();
}

static void usage(FILE *out)
{
    fputs("usage: openfsd [options]\n"
          "  --v2-listen ADDR  v2 (encrypted UDP) listen address, off to disable\n"
          "                    (default 0.0.0.0:6810; env OPENFSD_V2_LISTEN)\n"
          "  --v2-key PATH     the server's static key, created on first run (default: beside\n"
          "                    the database, openfsd-v2.key; on a cluster node in --cluster-dir;\n"
          "                    env OPENFSD_V2_KEY)\n"
          "  --v2-public-host HOST  host named in the join link (default: the listen address,\n"
          "                    or this machine's address; env OPENFSD_V2_PUBLIC_HOST)\n"
          "  --update-notice PATH  a file naming a newer openfsd release (one line, written by\n"
          "                    openfsdctl); administrators get a notice of it when they log in\n"
          "                    (default: beside the database, update-available; off to disable;\n"
          "                    env OPENFSD_UPDATE_NOTICE)\n"
          "  --edge-id N       this server's edge number, the top 16 bits of session ids\n"
          "                    (1..65535, default 1, in a cluster the node id; env OPENFSD_EDGE_ID)\n"
          "  --v2-logins-per-min N  v2 logins per address per minute, also the burst (default 10;\n"
          "                    0 also lifts the per-address handshake and session limits: load\n"
          "                    tests only; env OPENFSD_V2_LOGINS_PER_MIN)\n"
          "  --v2-max-sessions N    v2 sessions online in all (default 20000, 0 = none; env\n"
          "                    OPENFSD_V2_MAX_SESSIONS): more logins get SERVER_FULL\n"
          "  --v2-max-per-ip N      v2 sessions online per address, IPv6 per /64 (default 16, as\n"
          "                    FSD; 0 = none; env OPENFSD_V2_MAX_PER_IP). Raise for shared NAT\n"
          "                    at events\n"
          "  --v2-handshakes-per-s N  new v2 connections per second in all (default 500 per\n"
          "                    handshake thread, 500 on one CPU; 0 = no limit; env\n"
          "                    OPENFSD_V2_HANDSHAKES_PER_S): the rest retry, so a reconnect\n"
          "                    storm cannot starve the sessions already up\n"
          "  --p2p on|off      server-vetted peer to peer between pilots who both opt in (default off;\n"
          "                    env OPENFSD_P2P); see docs/p2p.md\n"
          "  --p2p-range-nm N  pilots closer than this may peer (default 5, 0.5..50; env OPENFSD_P2P_RANGE_NM)\n"
          "  --p2p-peers N     direct peers per pilot at most (default 8, 1..16; env OPENFSD_P2P_PEERS)\n"
          "  --flight-plan-relink D  a stored flight plan is attached again when its account connects\n"
          "                    with its callsign within D of its last use: 90m, 24h, 2d (default 24h,\n"
          "                    at least 1m; env OPENFSD_FLIGHT_PLAN_RELINK)\n"
          "  --metar-url URL   where weather reports (METARs) come from, with {station} for the\n"
          "                    airport's code; off: none (default: the US National Weather\n"
          "                    Service; env OPENFSD_METAR_URL). Needs curl; see docs/operations.md\n"
          "  --demo-pilots N   demo traffic: N simulated aircraft (1..1000) the server flies itself,\n"
          "                    seen by every client and the web view (default 0 = none; env\n"
          "                    OPENFSD_DEMO_PILOTS). All-in-one only\n"
          "  --demo-center LAT,LON  where they fly (default 53.42,-6.27, Dublin\n"
          "                    Airport; latitude within 80; env OPENFSD_DEMO_CENTER)\n"
          ,
          out);
    fputs("  --fsd-legacy ADDR[,ADDR...]  plaintext FSD, which is OFFICIALLY UNSUPPORTED (see\n"
          "                    docs/v2-server.md): its listen address, off to disable (default\n"
          "                    127.0.0.1:6809, this machine only; :6809 when the database was\n"
          "                    brought over from an older openfsd, whose users connect that way;\n"
          "                    env OPENFSD_FSD_LEGACY). On another address passwords and traffic\n"
          "                    cross the network unencrypted, and the server warns.\n"
          "  --fsd ADDR        the same as --fsd-legacy (env OPENFSD_FSD_ADDR)\n"
          "  --http ADDR       web listen address, empty to disable (default :8000; env OPENFSD_HTTP_ADDR)\n"
          "  --trusted-proxy IP  reverse proxy whose X-Forwarded-For is believed for rate limits\n"
          "                    (env OPENFSD_TRUSTED_PROXY)\n"
          "  --db PATH|URL     database: a SQLite file (default openfsd.db), or with a PG=1 build\n"
          "                    a postgres:// URL (env OPENFSD_DB). A file written by an older openfsd\n"
          "                    is converted at the first start and kept as NAME-old-server.db\n"
          "  --store URL       the same as --db (env OPENFSD_STORE, which wins over OPENFSD_DB)\n"
          "  --workers N       worker threads for bcrypt and the database (default 4)\n"
          "  --fsd-max-clients N      FSD connections in total (default 1024; env OPENFSD_FSD_MAX_CLIENTS)\n"
          "  --fsd-max-per-ip N       FSD connections per address, IPv6 per /64 (default 16;\n"
          "                           env OPENFSD_FSD_MAX_PER_IP). Raise for shared NAT at events.\n"
          "  --fsd-logins-per-min N   FSD login attempts per address per minute, also the burst\n"
          "                           (default 10; env OPENFSD_FSD_LOGINS_PER_MIN)\n"
          "  Limits accept 0 to disable.\n"
          "  --fsd-idle-timeout D     an FSD client that sends nothing for D is disconnected: 90s, 5m\n"
          "                           (default 5m, at least 30s; env OPENFSD_FSD_IDLE_TIMEOUT)\n"
          "  --fsd-flush-ms N         relayed positions and broadcasts wait up to N ms to share a\n"
          "                           write per client; 0 writes at once (default 25; env\n"
          "                           OPENFSD_FSD_FLUSH_MS)\n"
          "  --fsd-flush-leading 0|1  1: a client written nothing for N ms gets its next line at\n"
          "                           once; only lines that follow wait (default 1; env\n"
          "                           OPENFSD_FSD_FLUSH_LEADING)\n"
          "  --fsd-tiers SPEC         fast positions (^) to pilots by distance: off, default\n"
          "                           (" FSD_TIERS_DEFAULT "), or NM:MS,...,*:MS\n"
          "                           (env OPENFSD_FSD_TIERS)\n"
          "  --fsd-write-threads N    threads that share socket writes with the event loop\n"
          "                           (default: one per CPU beyond the first, at most 7;\n"
          "                           0 = the loop writes alone; env OPENFSD_FSD_WRITE_THREADS)\n"
          "  --log-level LVL   debug|info|warn|error (default info)\n"
          "  --log-file PATH   append the log to PATH instead of stderr (env OPENFSD_LOG_FILE)\n"
          "\n",
          out);
    fputs(roles_usage, out);
    fputs("Operations (see docs/operations.md):\n"
          "  --metrics-token T  /metrics needs \"Authorization: Bearer T\"; without it /metrics is\n"
          "                     served to loopback only (env OPENFSD_METRICS_TOKEN, preferred)\n"
          "  --backup-dir DIR   scheduled online backups into DIR (env OPENFSD_BACKUP_DIR)\n"
          "  --backup-interval D  how often: 90s, 30m, 6h, 1d (default 6h with --backup-dir;\n"
          "                     0 or off disables; env OPENFSD_BACKUP_INTERVAL)\n"
          "  --backup-keep N    newest backups kept (default 12; env OPENFSD_BACKUP_KEEP)\n"
          "  --shutdown-grace-ms N  on SIGTERM, wait up to N ms for clients to be told and\n"
          "                     flushed (default 5000; env OPENFSD_SHUTDOWN_GRACE_MS)\n"
          "  --overload-loop-lag-ms N  not ready above this event-loop lag (default 500)\n"
          "  --overload-store-ms N     store probe deadline (default 2000)\n"
          "  --overload-queue N        worker jobs waiting (default 256)\n"
          "  --overload-backlog-mb N   FSD output queued in total (default 256)\n"
          "  --overload-shed on|off    refuse new logins (FSD and v2) while overloaded (default on)\n"
          "                     The thresholds accept 0 to disable; env OPENFSD_OVERLOAD_LOOP_LAG_MS,\n"
          "                     _STORE_MS, _QUEUE, _BACKLOG_MB, _SHED.\n"
          "  --auth-queue N     password checks waiting for a worker at most, FSD and v2 logins\n"
          "                     together (default 256; 8 run at once); more logins are refused\n"
          "                     \"busy\" and v2 clients retry later (env OPENFSD_AUTH_QUEUE)\n"
          "  --service          Windows only: run under the Service Control Manager (see\n"
          "                     docs/operations.md)\n"
          "  --version, --help\n"
          "  --compat           print the highest and lowest compatibility level this release\n"
          "                     runs at (docs/upgrades.md)\n"
          "\n"
          "       openfsd migrate [--dry-run] [--once] [--json] [--password fsd|web]\n"
          "                       [--set KEY=VALUE]... --db TARGET SOURCE\n"
          "  Copy data into a new, empty database. TARGET is a SQLite file that must not\n"
          "  exist, or a postgres:// URL whose database holds no openfsd data yet. SOURCE\n"
          "  is this release's database (SQLite file or postgres:// URL: copied row for\n"
          "  row and verified), an earlier release's SQLite database (v1.0, the Go dev\n"
          "  line, an rqlite backup), an export made by tools/legacy-export.sh\n"
          "  (PostgreSQL, MySQL), or - for an export on stdin. The source is only read.\n"
          "  --set changes a server setting on the way (FSD_SERVER_IDENT=EUROPE), --json\n"
          "  reports for programs, and --once succeeds without doing anything when TARGET\n"
          "  exists already or SOURCE does not (docker-compose.yml runs that).\n"
          "\n"
          "       openfsd backup [--db PATH] FILE\n"
          "  Copy the SQLite database (safe while the server runs) to FILE, checked, as one\n"
          "  file. PostgreSQL is backed up with its own tools (pg_dump).\n"
          "       openfsd backup --check FILE\n"
          "  Run SQLite's integrity check on a database or backup file.\n\n"
          "       openfsd link [JOIN_LINK | --server HOST:PORT --key KEY] [options]\n"
          "  Connect an FSD client (vPilot, xPilot, VRC, vatSys...) to a v2 network: listen\n"
          "  for it on the loopback address and speak v2 for it (docs/link.md).\n"
          "  JOIN_LINK                openfsd://host:port#key\n"
          "  --listen ADDR            where the FSD client connects (127.0.0.1:6809);\n"
          "                           loopback addresses only\n"
          "  --p2p off|group|nearby   direct peer-to-peer traffic (asked once, then stored)\n"
          "  --p2p-group CODE         the code your group shares, for --p2p group (stored)\n"
          "  --state DIR              device key and settings (~/.openfsd-link,\n"
          "                           %APPDATA%\\openfsd-link on Windows)\n"
          "  --device-name NAME       how this computer is listed on the server\n"
          "  --hold SECONDS           keep the session this long for an FSD client that\n"
          "                           disconnects without logging off (60; 0: log off)\n"
          "  --resume-file PATH|off   where the session's resume token is kept, so a\n"
          "                           restarted link resumes it (<state>/resume.state)\n"
          "  --log-level LEVEL        debug, info, warn, error\n\n",
          out);
    fputs(cluster_usage(), out);
}

static int cluster_main(int argc, char **argv)
{
    buf out;
    int rc;
    if (sock_global_init() != 0)
        return 1;
    buf_init(&out, (size_t)32 << 20);
    rc = cluster_cmd_main(argc, argv, &out);
    if (out.len)
        fwrite(out.p, 1, out.len, rc == 2 ? stderr : stdout);
    buf_free(&out);
    sock_global_cleanup();
    return rc;
}

/* A replicated config row changed (group thread): the main loop reloads
 * the settings cache. */
typedef struct {
    mutex_t mu;
    int dirty;
} config_watch;

static void on_cluster_config(void *ctx, const char *key)
{
    config_watch *cw = ctx;
    (void)key;
    mutex_lock(&cw->mu);
    cw->dirty = 1;
    mutex_unlock(&cw->mu);
}

static int config_watch_take(config_watch *cw)
{
    int d;
    mutex_lock(&cw->mu);
    d = cw->dirty;
    cw->dirty = 0;
    mutex_unlock(&cw->mu);
    return d;
}

static int cluster_ready_cb(void *ctx, char *why, size_t cap) { return group_ready(ctx, why, cap); }

/* v2 resume tokens signed with the group's replicated keys verify on every node. */
static size_t cluster_token_keys(void *ctx, uint8_t (*out)[32], size_t cap)
{
    rsm_key k[RSM_MAX_KEYS];
    size_t n = group_token_keys(ctx, k, RSM_MAX_KEYS), i;
    if (n > cap)
        n = cap;
    for (i = 0; i < n; i++)
        memcpy(out[i], k[i].key, 32);
    crypto_wipe_mem(k, sizeof k);
    return n;
}
static void cluster_json_cb(void *ctx, buf *out) { group_ready_json(ctx, out); }
static void cluster_metrics_cb(void *ctx, buf *out) { group_metrics(ctx, out); }

/* A witness: only the group, until a signal. */
static int witness_main(group *g)
{
    loop *l = loop_new();
    long long last = 0;
    if (l == NULL)
        return 1;
    svc_ready("cluster witness");
    while (!stop_requested) {
        long long now;
        if (loop_run_once(l, 250) < 0)
            break;
        now = loop_now_ms();
        /* systemd's watchdog (the unit sets WatchdogSec) */
        (void)svc_watchdog(now);
        if (now - last >= 60000) {
            uint64_t term, leader = group_leader(g, &term);
            last = now;
            log_info("cluster: witness; leader %llu, term %llu", (unsigned long long)leader,
                     (unsigned long long)term);
        }
    }
    loop_free(l);
    return 0;
}

static int file_exists(const char *path);

static int migrate_main(int argc, char **argv)
{
    migrate_opts o;
    buf report;
    const char *sets[16];
    int i, rc, once = 0;
    memset(&o, 0, sizeof o);
    o.set = sets;
    log_set_level(LOG_WARN); /* the report is the output; schema steps are noise here */
    o.target = getenv("OPENFSD_STORE") ? getenv("OPENFSD_STORE") : getenv("OPENFSD_DB");
    o.password = MIGRATE_PW_FSD;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(arg, "--dry-run") == 0) {
            o.dry_run = 1;
        } else if (strcmp(arg, "--once") == 0) {
            once = 1;
        } else if (strcmp(arg, "--json") == 0) {
            o.json = 1;
        } else if (val && strcmp(arg, "--set") == 0 && o.n_set < sizeof sets / sizeof sets[0]) {
            sets[o.n_set++] = val;
            i++;
        } else if (val && (strcmp(arg, "--db") == 0 || strcmp(arg, "--store") == 0)) {
            o.target = val;
            i++;
        } else if (val && strcmp(arg, "--password") == 0 && (strcmp(val, "fsd") == 0 || strcmp(val, "web") == 0)) {
            o.password = val[0] == 'f' ? MIGRATE_PW_FSD : MIGRATE_PW_WEB;
            i++;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (o.source == NULL && (arg[0] != '-' || arg[1] == '\0')) {
            o.source = arg;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (o.source == NULL || (!o.dry_run && (o.target == NULL || o.target[0] == '\0'))) {
        usage(stderr);
        return 2;
    }
    if (once && !store_spec_is_pg(o.source) && !store_spec_is_pg(o.target)) {
        int have = file_exists(o.target), old = file_exists(o.source);
        if (have || !old) {
            if (!old)
                printf("no older openfsd's database at %s: nothing to bring over\n", o.source);
            else
                printf("%s exists: nothing to bring over (delete it to import %s again)\n", o.target, o.source);
            return 0;
        }
    }
    buf_init(&report, 2u << 20);
    rc = migrate_run(&o, &report);
    if (rc == 0)
        fwrite(report.p, 1, report.len, stdout);
    buf_free(&report);
    return rc == 0 ? 0 : 1;
}

static int backup_main(int argc, char **argv)
{
    const char *db_path = getenv("OPENFSD_STORE") ? getenv("OPENFSD_STORE") : getenv("OPENFSD_DB"), *file = NULL;
    char err[512], dir[4096];
    long long bytes = 0;
    int i, check = 0;
    if (db_path == NULL || db_path[0] == '\0')
        db_path = "openfsd.db";
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(arg, "--check") == 0) {
            check = 1;
        } else if (val && (strcmp(arg, "--db") == 0 || strcmp(arg, "--store") == 0)) {
            db_path = val;
            i++;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (file == NULL && arg[0] != '-') {
            file = arg;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (file == NULL) {
        usage(stderr);
        return 2;
    }
    if (!check && store_spec_is_pg(db_path)) {
        fprintf(stderr, "openfsd backup: backups are for SQLite databases; back up PostgreSQL with pg_dump\n");
        return 2;
    }
    log_set_level(LOG_WARN);
    if (check) {
        if (db_check_file(file, err, sizeof err) != 0) {
            fprintf(stderr, "openfsd backup: %s: %s\n", file, err);
            return 1;
        }
        printf("%s: ok\n", file);
        return 0;
    }
    if (strcmp(file, db_path) == 0) {
        fprintf(stderr, "openfsd backup: the backup file must not be the database itself\n");
        return 2;
    }
    if (db_backup_file(db_path, file, &bytes, err, sizeof err) != 0) {
        fprintf(stderr, "openfsd backup: %s\n", err);
        return 1;
    }
    fs_dirname(file, dir, sizeof dir);
    (void)fs_sync_dir(dir);
    printf("backed up %s to %s (%lld bytes)\n", db_path, file, bytes);
    return 0;
}

typedef struct {
    settings *s;
    settings_data cur; /* MOTD storage: refreshed on each login (loop thread) */
} motd_ctx;

static const char *motd(void *ctx)
{
    motd_ctx *m = ctx;
    settings_get(m->s, &m->cur);
    return m->cur.welcome_message;
}

/* The server's name in its settings, which the website shows too. */
static const char *network_name(void *ctx)
{
    motd_ctx *m = ctx;
    settings_get(m->s, &m->cur);
    return m->cur.server_ident;
}

/* The update notice for administrators. openfsdctl checks for releases and
 * writes the newest one this server may move to into a file (one line, the
 * version), removing it when there is none; the server only reads it, at
 * most once a minute, on the loop thread at a login. */
typedef struct {
    char path[1024];
    long long next_ms;
    char text[320];
} notice_ctx;

static void notice_cat(char *out, size_t cap, size_t *n, const char *s)
{
    size_t k = strlen(s);
    if (*n + k >= cap)
        k = *n + 1u < cap ? cap - 1u - *n : 0;
    memcpy(out + *n, s, k);
    *n += k;
    out[*n] = '\0';
}

static const char *admin_notice(void *ctx)
{
    notice_ctx *nc = ctx;
    long long now = loop_now_ms();
    if (nc->path[0] == '\0')
        return NULL;
    if (now >= nc->next_ms) {
        char ver[65];
        size_t len = 0, i, n = 0;
        FILE *f = fopen(nc->path, "rb");
        nc->next_ms = now + 60000;
        nc->text[0] = '\0';
        if (f == NULL)
            return NULL;
        len = fread(ver, 1, sizeof ver - 1u, f);
        fclose(f);
        while (len > 0 && (ver[len - 1u] == '\n' || ver[len - 1u] == '\r' || ver[len - 1u] == ' '))
            len--;
        ver[len] = '\0';
        for (i = 0; i < len; i++) {
            char c = ver[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' ||
                  c == '-' || c == '+' || c == '_'))
                return NULL; /* not a version: say nothing */
        }
        if (len == 0 || strcmp(ver, OPENFSD_VERSION) == 0)
            return NULL;
        notice_cat(nc->text, sizeof nc->text, &n, "Administrators: openfsd ");
        notice_cat(nc->text, sizeof nc->text, &n, ver);
        notice_cat(nc->text, sizeof nc->text, &n, " is available (this server runs ");
        notice_cat(nc->text, sizeof nc->text, &n, OPENFSD_VERSION);
        notice_cat(nc->text, sizeof nc->text, &n, "). Update with: sudo openfsdctl");
    }
    return nc->text[0] ? nc->text : NULL;
}

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v ? v : def;
}

/* "90", "90s", "30m", "6h", "1d" -> seconds; "off" -> 0. */
static int parse_duration(const char *v, long long *out)
{
    size_t n = strlen(v);
    uint64_t x;
    long long mul = 1;
    if (strcmp(v, "off") == 0) {
        *out = 0;
        return 0;
    }
    if (n > 0) {
        switch (v[n - 1]) {
        case 's': mul = 1; n--; break;
        case 'm': mul = 60; n--; break;
        case 'h': mul = 3600; n--; break;
        case 'd': mul = 86400; n--; break;
        default: break;
        }
    }
    if (n == 0 || slice_to_u64(slice_make(v, n), 10, &x) != 0 || x > 366u * 86400u)
        return -1;
    *out = (long long)x * mul;
    return 0;
}

/* An optional numeric setting: "" keeps the default. */
static int opt_int(const char *what, const char *v, int min, int max, int *out)
{
    if (v[0] == '\0')
        return 0;
    if (slice_to_int(slice_cstr(v), min, max, out) != 0) {
        log_error("bad %s: %s", what, v);
        return -1;
    }
    return 0;
}

static int probe_store(void *ctx) { return store_ping(ctx); }

/* 1 if a listen address binds loopback only ("127.0.0.1:6809", "[::1]:6809",
 * "localhost:6809"); "" or ":6809" bind every interface. */
static int addr_is_loopback(const char *addr)
{
    const char *colon = strrchr(addr, ':');
    size_t n = colon ? (size_t)(colon - addr) : strlen(addr);
    if (n >= 2 && addr[0] == '[' && addr[n - 1u] == ']') {
        addr++;
        n -= 2;
    }
    if (n == 9 && strncmp(addr, "localhost", 9) == 0)
        return 1;
    if (n == 3 && strncmp(addr, "::1", 3) == 0)
        return 1;
    return n >= 4 && strncmp(addr, "127.", 4) == 0;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return 0;
    fclose(f);
    return 1;
}

/* The v2 key file: --v2-key, else in the cluster directory on a node of a
 * group (cluster_dir; NULL: none), else beside a SQLite database, else here. */
static int v2_key_path(char *out, size_t cap, const char *opt, const char *db_path, const char *cluster_dir)
{
    static const char name[] = "openfsd-v2.key";
    const char *slash, *bs;
    size_t dir = 0;
    if (opt[0]) {
        if (strlen(opt) >= cap)
            return -1;
        memcpy(out, opt, strlen(opt) + 1);
        return 0;
    }
    if (cluster_dir != NULL) {
        /* --db is not used on a node, so "beside the database" was the
         * working directory. A key already there (a node started before
         * the default moved) stays this node's key: never a new one. */
        char old[1024];
        size_t n = strlen(cluster_dir);
        if (v2_key_path(old, sizeof old, "", db_path, NULL) != 0 || n + 1u + sizeof name > cap)
            return -1;
        memcpy(out, cluster_dir, n);
        out[n] = '/';
        memcpy(out + n + 1u, name, sizeof name);
        if (!file_exists(out) && file_exists(old)) {
            log_info("v2: using the key %s; the default on a cluster node is now %s (move it there, or "
                     "pass --v2-key)", old, out);
            memcpy(out, old, strlen(old) + 1u);
        }
        return 0;
    }
    if (!store_spec_is_pg(db_path) && strcmp(db_path, ":memory:") != 0) {
        /* Either separator: Windows paths use both. */
        slash = strrchr(db_path, '/');
        bs = strrchr(db_path, '\\');
        if (bs && (!slash || bs > slash))
            slash = bs;
        if (slash)
            dir = (size_t)(slash - db_path) + 1u; /* with the separator */
    }
    if (dir + sizeof name > cap)
        return -1;
    memcpy(out, db_path, dir);
    memcpy(out + dir, name, sizeof name);
    return 0;
}

/* Overload: new logins of every kind are refused (FSD here, v2 and the
 * logins edges forward through the shared password-check gate). */
typedef struct {
    fsd_server *fsd;
    jobgate *gate;
} overload_ctx;

static void on_overload(void *ctx, int on)
{
    overload_ctx *o = ctx;
    fsd_set_login_shed(o->fsd, on);
    jobgate_set_shed(o->gate, on);
}

static void put_status(fsd_server *fsd, health *h)
{
    buf line;
    health_report rep;
    fsd_stats st;
    if (!svc_active())
        return;
    fsd_get_stats(fsd, &st);
    health_check(h, loop_now_ms(), &rep);
    buf_init(&line, 512);
    buf_put_u64(&line, st.pilots);
    buf_puts(&line, " pilots, ");
    buf_put_u64(&line, st.controllers);
    buf_puts(&line, " ATC online; ");
    buf_puts(&line, rep.ready ? "ready" : "not ready: ");
    if (!rep.ready && rep.n_reasons)
        buf_puts(&line, rep.reasons[0]);
    buf_putc(&line, '\0');
    if (!line.err)
        svc_status(line.p);
    buf_free(&line);
}

/* First boot: create an administrator with a random password, shown once. */
static int bootstrap_admin(store *d)
{
    int n, rc;
    store_user u;
    char pw[32];
    if (store_user_count(d, &n) != 0)
        return -1;
    if (n > 0)
        return 0;
    memset(&u, 0, sizeof u);
    if (auth_random_string(12, pw, sizeof pw) != 0 || auth_hash_password(slice_cstr(pw), u.password_hash) != 0)
        return -1;
    u.cid = 1;
    u.network_rating = 12;
    memcpy(u.first_name, "Admin", 6);
    rc = store_user_create(d, &u);
    if (rc == STORE_CONFLICT)
        return 0; /* another founder of the cluster created it first */
    if (rc != 0)
        return -1;
    /* This line is the only copy of the password (only its hash is
     * stored), so it must survive --log-level error. */
    log_msg(log_get_level() > LOG_WARN ? LOG_ERROR : LOG_WARN,
            "created administrator: CID 1, password %s (change it under Account)", pw);
    memset(pw, 0, sizeof pw);
    return 0;
}


#define DRAIN_TEXT "Server shutting down. Please reconnect in a minute."

/* --demo-pilots N and --demo-center LAT,LON (either may be empty). 0, or
 * -1 (logged). */
static int parse_demo(const char *n, const char *at, int *pilots, double *lat, double *lon)
{
    const char *comma;
    if (n[0] && slice_to_int(slice_cstr(n), 0, (int)V2SRV_DEMO_MAX, pilots) != 0) {
        log_error("bad --demo-pilots: %s (0..%u)", n, V2SRV_DEMO_MAX);
        return -1;
    }
    if (!at[0])
        return 0;
    comma = strchr(at, ',');
    if (comma == NULL || slice_to_double(slice_make(at, (size_t)(comma - at)), lat) != 0 ||
        slice_to_double(slice_cstr(comma + 1), lon) != 0 || !(*lat >= -80.0 && *lat <= 80.0) ||
        !(*lon >= -180.0 && *lon <= 180.0)) {
        log_error("bad --demo-center: %s (LAT,LON in degrees, latitude within 80)", at);
        return -1;
    }
    return 0;
}

/* "A" or "A,B,...": pointers into tmp, spaces around each dropped. The
 * number of addresses (0 if none), or -1 if they do not fit. */
static int split_addrs(const char *list, char *tmp, size_t tmp_cap, const char **out, size_t cap)
{
    size_t n = strlen(list), count = 0;
    char *p = tmp;
    if (n + 1u > tmp_cap)
        return -1;
    memcpy(tmp, list, n + 1u);
    while (p != NULL) {
        char *comma = strchr(p, ','), *end;
        if (comma)
            *comma = '\0';
        while (*p == ' ')
            p++;
        for (end = p + strlen(p); end > p && end[-1] == ' ';)
            *--end = '\0';
        if (*p) {
            if (count == cap)
                return -1;
            out[count++] = p;
        }
        p = comma ? comma + 1 : NULL;
    }
    return (int)count;
}

static const char *process_env(void *ctx, const char *name)
{
    (void)ctx;
    return getenv(name);
}

/* Settings given only under the names the older servers used (oldenv.h),
 * and the defaults of the ones not given at all. */
static void use_oldenv(oldenv *e, const char **fsd_addr, const char **http_addr, const char **db_path,
                       const char **fsd_idle)
{
    static const char hint[] = "a setting of the older openfsd";
    if (oldenv_read(e, process_env, NULL)) {
        if (*fsd_addr == NULL && e->fsd_listen != NULL) {
            *fsd_addr = e->fsd_listen;
            log_info("FSD_LISTEN_ADDRS=%s is %s: used as OPENFSD_FSD_LEGACY", e->fsd_listen, hint);
        }
        if (*http_addr == NULL && e->http_addr != NULL) {
            *http_addr = e->http_addr;
            log_info("LISTEN_ADDR=%s is %s: used as OPENFSD_HTTP_ADDR", e->http_addr, hint);
        }
        if ((*fsd_idle)[0] == '\0' && e->idle_s != NULL) {
            int s;
            if (slice_to_int(slice_cstr(e->idle_s), 1, 86400, &s) != 0) {
                log_warn("CONNECTION_TIMEOUT_SECONDS=%s is not a number of seconds: ignored", e->idle_s);
            } else {
                *fsd_idle = s < 30 ? "30s" : e->idle_s;
                log_info("CONNECTION_TIMEOUT_SECONDS=%s is %s: used as OPENFSD_FSD_IDLE_TIMEOUT%s", e->idle_s, hint,
                         s < 30 ? " (at least 30 s)" : "");
            }
        }
        if (*db_path == NULL && e->db[0]) {
            *db_path = e->db;
            log_info("DATABASE_SOURCE_NAME is %s: its file %s is used as OPENFSD_DB", hint, e->db);
        }
        if (e->unused[0])
            log_info("not needed any more: %s", e->unused);
    }
    if (*http_addr == NULL)
        *http_addr = ":8000";
    if (*db_path == NULL)
        *db_path = "openfsd.db";
}

/* Before an old database is taken over: the addresses this server will
 * listen on are free. The old server holds them while it runs, and then it
 * may still be writing. */
static int old_ports_free(const char *fsd_addr, const char *http_addr)
{
    const char *addrs[9];
    char list[1024];
    int n = 0, i;
    if (fsd_addr == NULL)
        fsd_addr = ":6809";
    if (strcmp(fsd_addr, "off") != 0)
        n = split_addrs(fsd_addr, list, sizeof list, addrs, 8);
    if (n < 0)
        n = 0;
    if (http_addr[0])
        addrs[n++] = http_addr;
    for (i = 0; i < n; i++) {
        sock_t s = sock_listen(addrs[i], 1, NULL);
        if (s == SOCK_INVALID) {
            log_error("cannot listen on %s: is the old openfsd server still running? Stop it (close its window), "
                      "then start this one again; the old database was not touched", addrs[i]);
            return 0;
        }
        sock_close(s);
    }
    return 1;
}

/* The accounts of an older server, wherever its settings say they are:
 *   - in our own database file: converted where it is, the old file kept;
 *   - in the file DATABASE_SOURCE_NAME names, while ours does not exist
 *     yet: imported, the old file only read;
 *   - in PostgreSQL: refused rather than started empty.
 * 0 to go on, -1 (logged) to stop. */
static int adopt_old_database(const oldenv *e, const char *db_path, const char *fsd_addr, const char *http_addr)
{
    buf rep;
    char kept[4096];
    int rc = 0;
    if (store_spec_is_pg(db_path))
        return 0;
    buf_init(&rep, 2u << 20);
    if (migrate_in_place_needed(db_path)) {
        rc = old_ports_free(fsd_addr, http_addr) ? migrate_in_place(db_path, kept, sizeof kept, &rep) : -1;
        if (rc == 1)
            log_warn("%s was written by an older openfsd and has been converted: every account keeps its number, "
                     "password and rating. The old file is unchanged, now named %s", db_path, kept);
    } else if (!file_exists(db_path) && e->other_db) {
        log_error("DATABASE_DRIVER says the older server kept its accounts in PostgreSQL, which this server does not "
                  "read by itself. Bring them over first (docs/install.md, \"Moving from an older openfsd\"), or unset "
                  "DATABASE_DRIVER to start with an empty database");
        rc = -1;
    } else if (!file_exists(db_path) && e->db[0] && strcmp(e->db, db_path) != 0 && file_exists(e->db)) {
        migrate_opts o;
        memset(&o, 0, sizeof o);
        o.source = e->db;
        o.target = db_path;
        rc = old_ports_free(fsd_addr, http_addr) && migrate_run(&o, &rep) == 0 ? 1 : -1;
        if (rc == 1)
            log_warn("brought the accounts and settings of the older openfsd over from %s into %s; the old file was "
                     "only read", e->db, db_path);
    }
    if (rc == 1) {
        char *p = rep.p, *nl;
        buf_putc(&rep, '\0');
        for (p = rep.err ? NULL : rep.p; p != NULL && *p; p = nl) {
            nl = strchr(p, '\n');
            if (nl)
                *nl++ = '\0';
            if (strncmp(p, "wrote ", 6) != 0) /* a name the file no longer has */
                log_info("  %s", p);
        }
    }
    buf_free(&rep);
    return rc < 0 ? -1 : 0;
}

static int server_main(int argc, char **argv)
{
    const char *fsd_addr = env_or("OPENFSD_FSD_LEGACY", env_or("OPENFSD_FSD_ADDR", NULL)); /* NULL: not given */
    const char *fsd_idle = env_or("OPENFSD_FSD_IDLE_TIMEOUT", "");
    const char *v2_listen = env_or("OPENFSD_V2_LISTEN", "0.0.0.0:6810");
    const char *v2_key_opt = env_or("OPENFSD_V2_KEY", "");
    const char *v2_host = env_or("OPENFSD_V2_PUBLIC_HOST", "");
    const char *notice_opt = env_or("OPENFSD_UPDATE_NOTICE", "");
    const char *edge_opt = env_or("OPENFSD_EDGE_ID", "");
    const char *v2_logins = env_or("OPENFSD_V2_LOGINS_PER_MIN", "");
    const char *v2_hs = env_or("OPENFSD_V2_HANDSHAKES_PER_S", "");
    const char *v2_max = env_or("OPENFSD_V2_MAX_SESSIONS", "");
    const char *v2_per_ip = env_or("OPENFSD_V2_MAX_PER_IP", "");
    const char *p2p_opt = env_or("OPENFSD_P2P", "off");
    const char *p2p_range = env_or("OPENFSD_P2P_RANGE_NM", "");
    const char *p2p_peers = env_or("OPENFSD_P2P_PEERS", "");
    const char *fp_relink = env_or("OPENFSD_FLIGHT_PLAN_RELINK", "");
    const char *metar_url = env_or("OPENFSD_METAR_URL", "");
    const char *demo_n = env_or("OPENFSD_DEMO_PILOTS", "");
    const char *demo_at = env_or("OPENFSD_DEMO_CENTER", "");
    int edge_id = 1, fsd_public = 0;
    v2srv *v2 = NULL;
    const char *http_addr = env_or("OPENFSD_HTTP_ADDR", NULL); /* NULL: not given */
    const char *db_path = env_or("OPENFSD_STORE", env_or("OPENFSD_DB", NULL));
    const char *trusted_proxy = env_or("OPENFSD_TRUSTED_PROXY", "");
    const char *fsd_max_clients = env_or("OPENFSD_FSD_MAX_CLIENTS", "");
    const char *fsd_max_per_ip = env_or("OPENFSD_FSD_MAX_PER_IP", "");
    const char *fsd_logins = env_or("OPENFSD_FSD_LOGINS_PER_MIN", "");
    const char *fsd_flush = env_or("OPENFSD_FSD_FLUSH_MS", "");
    const char *fsd_leading = env_or("OPENFSD_FSD_FLUSH_LEADING", "");
    const char *fsd_tiers = env_or("OPENFSD_FSD_TIERS", "");
    const char *fsd_writers = env_or("OPENFSD_FSD_WRITE_THREADS", "");
    const char *log_file = env_or("OPENFSD_LOG_FILE", "");
    const char *metrics_token = env_or("OPENFSD_METRICS_TOKEN", "");
    const char *backup_dir = env_or("OPENFSD_BACKUP_DIR", "");
    const char *backup_interval = env_or("OPENFSD_BACKUP_INTERVAL", "");
    const char *backup_keep = env_or("OPENFSD_BACKUP_KEEP", "");
    const char *grace_opt = env_or("OPENFSD_SHUTDOWN_GRACE_MS", "");
    const char *ov_lag = env_or("OPENFSD_OVERLOAD_LOOP_LAG_MS", "");
    const char *ov_store = env_or("OPENFSD_OVERLOAD_STORE_MS", "");
    const char *ov_queue = env_or("OPENFSD_OVERLOAD_QUEUE", "");
    const char *ov_backlog = env_or("OPENFSD_OVERLOAD_BACKLOG_MB", "");
    const char *ov_shed = env_or("OPENFSD_OVERLOAD_SHED", "");
    const char *auth_queue_opt = env_or("OPENFSD_AUTH_QUEUE", "");
    int auth_queue = (int)FSD_AUTH_QUEUE_DEFAULT;
    jobgate *auth_gate = NULL;
    overload_ctx ovc;
    int lim, grace_ms = 5000, keep = 12, queue = -1, backlog_mb = -1;
    long long interval_s = -1, relink_s = APP_PLAN_RELINK_DEFAULT_S, idle_s = 0;
    oldenv old_env;
    char fsd_list[1024];
    int demo_pilots = 0;
    double demo_lat = 53.42, demo_lon = -6.27; /* EIDW, Dublin Airport */
    int n_workers = 4, i, rc = 1, draining = 0, used;
    long long drain_deadline = 0, drain_start = 0;
    loop *l = NULL;
    workers *w = NULL;
    store *d = NULL;
    settings *st = NULL;
    fsd_server *fsd = NULL;
    http_server *http = NULL;
    web *wb = NULL;
    metar *mt = NULL;
    health *hl = NULL;
    backup_sched *bk = NULL;
    auth a;
    motd_ctx mc;
    notice_ctx nc;
    app_plans plans;
    fsd_config fc;
    health_config hc_cfg;
    long long last_tick, last_status;
    cluster_flags cf;
    roles_opts ro;
    roles *rl = NULL;
    group *grp = NULL;
    int cluster_role = 0;
    config_watch cw;

    cluster_flags_env(&cf);
    roles_opts_env(&ro);
    mutex_init(&cw.mu);
    cw.dirty = 0;

    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(arg, "--version") == 0) {
            puts("openfsd " OPENFSD_VERSION);
            return 0;
        } else if (strcmp(arg, "--compat") == 0) {
            /* the highest and lowest compatibility level (core/compat.h); openfsdctl reads it */
            printf("%d %d\n", OPENFSD_COMPAT, OPENFSD_COMPAT_MIN);
            return 0;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(arg, "--service") == 0) {
            continue; /* handled in main */
        } else if (val && (strcmp(arg, "--fsd") == 0 || strcmp(arg, "--fsd-legacy") == 0)) {
            fsd_addr = val;
            i++;
        } else if (val && strcmp(arg, "--v2-listen") == 0) {
            v2_listen = val;
            i++;
        } else if (val && strcmp(arg, "--v2-key") == 0) {
            v2_key_opt = val;
            i++;
        } else if (val && strcmp(arg, "--v2-public-host") == 0) {
            v2_host = val;
            i++;
        } else if (val && strcmp(arg, "--update-notice") == 0) {
            notice_opt = val;
            i++;
        } else if (val && strcmp(arg, "--edge-id") == 0) {
            edge_opt = val;
            i++;
        } else if (val && strcmp(arg, "--http") == 0) {
            http_addr = val;
            i++;
        } else if (val && strcmp(arg, "--trusted-proxy") == 0) {
            trusted_proxy = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-max-clients") == 0) {
            fsd_max_clients = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-max-per-ip") == 0) {
            fsd_max_per_ip = val;
            i++;
        } else if (val && strcmp(arg, "--v2-handshakes-per-s") == 0) {
            v2_hs = val;
            i++;
        } else if (val && strcmp(arg, "--v2-logins-per-min") == 0) {
            v2_logins = val;
            i++;
        } else if (val && strcmp(arg, "--v2-max-sessions") == 0) {
            v2_max = val;
            i++;
        } else if (val && strcmp(arg, "--v2-max-per-ip") == 0) {
            v2_per_ip = val;
            i++;
        } else if (val && strcmp(arg, "--p2p") == 0) {
            p2p_opt = val;
            i++;
        } else if (val && strcmp(arg, "--p2p-range-nm") == 0) {
            p2p_range = val;
            i++;
        } else if (val && strcmp(arg, "--p2p-peers") == 0) {
            p2p_peers = val;
            i++;
        } else if (val && strcmp(arg, "--flight-plan-relink") == 0) {
            fp_relink = val;
            i++;
        } else if (val && strcmp(arg, "--metar-url") == 0) {
            metar_url = val;
            i++;
        } else if (val && strcmp(arg, "--demo-pilots") == 0) {
            demo_n = val;
            i++;
        } else if (val && strcmp(arg, "--demo-center") == 0) {
            demo_at = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-logins-per-min") == 0) {
            fsd_logins = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-idle-timeout") == 0) {
            fsd_idle = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-flush-ms") == 0) {
            fsd_flush = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-tiers") == 0) {
            fsd_tiers = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-flush-leading") == 0) {
            fsd_leading = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-write-threads") == 0) {
            fsd_writers = val;
            i++;
        } else if (val && (strcmp(arg, "--db") == 0 || strcmp(arg, "--store") == 0)) {
            db_path = val;
            i++;
        } else if (val && strcmp(arg, "--log-file") == 0) {
            log_file = val;
            i++;
        } else if (val && strcmp(arg, "--metrics-token") == 0) {
            metrics_token = val;
            i++;
        } else if (val && strcmp(arg, "--backup-dir") == 0) {
            backup_dir = val;
            i++;
        } else if (val && strcmp(arg, "--backup-interval") == 0) {
            backup_interval = val;
            i++;
        } else if (val && strcmp(arg, "--backup-keep") == 0) {
            backup_keep = val;
            i++;
        } else if (val && strcmp(arg, "--shutdown-grace-ms") == 0) {
            grace_opt = val;
            i++;
        } else if (val && strcmp(arg, "--overload-loop-lag-ms") == 0) {
            ov_lag = val;
            i++;
        } else if (val && strcmp(arg, "--overload-store-ms") == 0) {
            ov_store = val;
            i++;
        } else if (val && strcmp(arg, "--overload-queue") == 0) {
            ov_queue = val;
            i++;
        } else if (val && strcmp(arg, "--overload-backlog-mb") == 0) {
            ov_backlog = val;
            i++;
        } else if (val && strcmp(arg, "--overload-shed") == 0) {
            ov_shed = val;
            i++;
        } else if (val && strcmp(arg, "--auth-queue") == 0) {
            auth_queue_opt = val;
            i++;
        } else if (val && strcmp(arg, "--workers") == 0) {
            if (slice_to_int(slice_cstr(val), 1, 64, &n_workers) != 0) {
                usage(stderr);
                return 2;
            }
            i++;
        } else if ((used = cluster_flag(&cf, arg, val)) != 0) {
            i += used - 1;
        } else if ((used = roles_flag(&ro, arg, val)) != 0) {
            if (used < 0)
                return 2;
            i += used - 1;
        } else if (val && strcmp(arg, "--log-level") == 0) {
            log_level lvl;
            if (log_parse_level(val, &lvl) != 0) {
                usage(stderr);
                return 2;
            }
            log_set_level(lvl);
            i++;
        } else {
            usage(stderr);
            return 2;
        }
    }

    if (log_file[0] && freopen(log_file, "a", stderr) == NULL) {
        fprintf(stdout, "openfsd: cannot open log file %s\n", log_file);
        return 1;
    }
    log_info("openfsd %s starting", OPENFSD_VERSION);
    use_oldenv(&old_env, &fsd_addr, &http_addr, &db_path, &fsd_idle);

    /* Operations settings, checked before anything starts. */
    health_config_defaults(&hc_cfg);
    if (opt_int("shutdown grace", grace_opt, 0, 600000, &grace_ms) != 0 ||
        opt_int("overload loop lag", ov_lag, 0, 600000, &hc_cfg.loop_lag_ms) != 0 ||
        opt_int("overload store deadline", ov_store, 0, 600000, &hc_cfg.store_ms) != 0 ||
        opt_int("overload worker queue", ov_queue, 0, 1000000, &queue) != 0 ||
        opt_int("overload backlog", ov_backlog, 0, 1000000, &backlog_mb) != 0 ||
        opt_int("backup keep", backup_keep, 1, 100000, &keep) != 0 ||
        opt_int("auth queue", auth_queue_opt, 0, 100000, &auth_queue) != 0 ||
        opt_int("edge id", edge_opt, 1, 65535, &edge_id) != 0)
        return 2;
    if (roles_check(&ro) != 0)
        return 2;
    if (ro.role != ROLE_ALL && (!v2_listen[0] || strcmp(v2_listen, "off") == 0)) {
        log_error("--role %s needs the v2 server (--v2-listen)", ro.role_text);
        return 2;
    }
    if (parse_demo(demo_n, demo_at, &demo_pilots, &demo_lat, &demo_lon) != 0)
        return 2;
    if (demo_pilots > 0 && (ro.role != ROLE_ALL || !v2_listen[0] || strcmp(v2_listen, "off") == 0)) {
        log_error("--demo-pilots needs an all-in-one server with the v2 server on (--v2-listen)");
        return 2;
    }
    if (metar_url[0] && strcmp(metar_url, "off") != 0 && metar_url_problem(metar_url) != NULL) {
        log_error("bad --metar-url: %s (e.g. " METAR_URL_DEFAULT ", or off)", metar_url_problem(metar_url));
        return 2;
    }
    if (queue >= 0)
        hc_cfg.worker_queue = (unsigned)queue;
    if (backlog_mb >= 0)
        hc_cfg.backlog_bytes = (size_t)backlog_mb * 1024u * 1024u;
    if (ov_shed[0]) {
        if (strcmp(ov_shed, "on") != 0 && strcmp(ov_shed, "off") != 0) {
            log_error("bad --overload-shed: %s (on or off)", ov_shed);
            return 2;
        }
        hc_cfg.shed = ov_shed[1] == 'n';
    }
    if (fp_relink[0] && (parse_duration(fp_relink, &relink_s) != 0 || relink_s < 60)) {
        log_error("bad --flight-plan-relink: %s (at least 1m; e.g. 90m, 24h, 2d)", fp_relink);
        return 2;
    }
    if (fsd_idle[0] && (parse_duration(fsd_idle, &idle_s) != 0 || idle_s < 30 || idle_s > 86400)) {
        log_error("bad --fsd-idle-timeout: %s (30s to 1d)", fsd_idle);
        return 2;
    }
    if (backup_interval[0] && parse_duration(backup_interval, &interval_s) != 0) {
        log_error("bad backup interval: %s (e.g. 30m, 6h, 1d, off)", backup_interval);
        return 2;
    }
    if (interval_s > 0 && interval_s < 60) {
        log_error("backup interval must be at least 60 s");
        return 2;
    }
    if (interval_s < 0)
        interval_s = 6 * 3600;
    if (backup_dir[0] == '\0' && backup_interval[0] && interval_s > 0) {
        log_error("--backup-interval needs --backup-dir");
        return 2;
    }

    if (sock_global_init() != 0) {
        log_error("socket init failed");
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    svc_init();

    memset(&nc, 0, sizeof nc);
    if (strcmp(notice_opt, "off") == 0) {
        /* no notice */
    } else if (notice_opt[0] != '\0') {
        if (strlen(notice_opt) < sizeof nc.path)
            memcpy(nc.path, notice_opt, strlen(notice_opt) + 1u);
    } else if (!store_spec_is_pg(db_path)) {
        char dir[1024];
        static const char name[] = "/update-available";
        fs_dirname(db_path, dir, sizeof dir);
        if (strlen(dir) + sizeof name <= sizeof nc.path) {
            memcpy(nc.path, dir, strlen(dir));
            memcpy(nc.path + strlen(dir), name, sizeof name);
        }
    }

    if (ro.role == ROLE_RELAY) {
        /* Stateless: no store, no web, its own endpoint. */
        noise_keypair rk;
        char key_path[1024];
        int created = 0;
        if (v2_key_path(key_path, sizeof key_path, v2_key_opt, db_path, NULL) != 0 ||
            keys_load_or_create_static(key_path, &rk, &created) != 0)
            goto out;
        svc_ready("relaying");
        rc = roles_relay_main(&ro, v2_listen, &rk, v2_host, (unsigned)edge_id, &stop_requested);
        crypto_wipe_mem(&rk, sizeof rk);
        goto out;
    }

    if (cluster_enabled(&cf)) {
        grp = cluster_start(&cf, on_cluster_config, &cw, &cluster_role);
        if (grp == NULL)
            goto out;
        if (cluster_role == CNET_ROLE_WITNESS) {
            rc = witness_main(grp);
            goto out;
        }
        d = group_store(grp);
        /* Everything below reads the store: wait until this copy holds
         * every write committed before now. */
        while (!stop_requested && (i = group_barrier(grp)) != 0) {
            log_info("cluster: waiting for a leader with a majority (%s)",
                     i == GROUP_EUNAVAILABLE ? "none yet" : "not reachable");
            thread_sleep_ms(1000);
        }
        if (stop_requested)
            goto out;
    } else {
        store_options so;
        if (adopt_old_database(&old_env, db_path, fsd_addr, http_addr) != 0)
            goto out;
        memset(&so, 0, sizeof so);
        so.spec = db_path;
        so.pool = n_workers + 2; /* every worker, plus startup */
        d = store_open_ex(&so);
    }
    if (d == NULL)
        goto out;
    log_info("store: %s", store_backend(d));
    st = settings_load(d);
    if (st == NULL || bootstrap_admin(d) != 0)
        goto out;
    a.d = d;
    a.s = st;
    mc.s = st;
    if (fsd_addr == NULL) {
        char from[128];
        fsd_addr = "127.0.0.1:6809";
        if (grp == NULL && ro.role == ROLE_ALL &&
            store_config_get(d, MIGRATE_KEY_FROM, from, sizeof from) == 0) {
            fsd_addr = ":6809";
            log_info("this network came from an older server (%s): the classic FSD port stays open for the clients "
                     "its users have. Connecting there is officially unsupported: move them to the openfsd client, "
                     "then close it with --fsd-legacy 127.0.0.1:6809 (OPENFSD_FSD_LEGACY)", from);
        }
    }

    l = loop_new();
    w = l ? workers_start(l, (unsigned)n_workers) : NULL;
    if (w == NULL)
        goto out;
    log_info("net: event loop uses %s", loop_backend());

    fsd_config_defaults(&fc);
    /* One gate for every password check: FSD logins, v2 logins, and the
     * logins edges forward to this node as their core. */
    auth_gate = jobgate_new(w, fc.auth_concurrency, (unsigned)auth_queue);
    if (auth_gate == NULL)
        goto out;
    fc.auth_gate = auth_gate;
    if (fsd_max_clients[0]) {
        if (slice_to_int(slice_cstr(fsd_max_clients), 0, 1000000, &lim) != 0) {
            log_error("bad FSD max clients: %s", fsd_max_clients);
            goto out;
        }
        fc.max_clients = (size_t)lim;
    }
    if (fsd_max_per_ip[0]) {
        if (slice_to_int(slice_cstr(fsd_max_per_ip), 0, 1000000, &lim) != 0) {
            log_error("bad FSD max per IP: %s", fsd_max_per_ip);
            goto out;
        }
        fc.max_clients_per_ip = (size_t)lim;
    }
    if (fsd_logins[0]) {
        if (slice_to_int(slice_cstr(fsd_logins), 0, 100000, &lim) != 0) {
            log_error("bad FSD logins per minute: %s", fsd_logins);
            goto out;
        }
        fc.login_burst = (unsigned)lim;
        fc.login_per_minute = (unsigned)lim;
    }
    if (fsd_flush[0]) {
        if (slice_to_int(slice_cstr(fsd_flush), 0, 1000, &lim) != 0) {
            log_error("bad FSD flush interval: %s", fsd_flush);
            goto out;
        }
        fc.flush_ms = lim;
    }
    if (fsd_leading[0]) {
        if (slice_to_int(slice_cstr(fsd_leading), 0, 1, &lim) != 0) {
            log_error("bad FSD flush leading setting (0 or 1): %s", fsd_leading);
            goto out;
        }
        fc.flush_leading = lim;
    }
    if (fsd_tiers[0] && fsd_tiers_parse(fsd_tiers, fc.tiers, &fc.n_tiers) != 0) {
        log_error("bad FSD tiers (off, default, or NM:MS,...,*:MS): %s", fsd_tiers);
        goto out;
    }
    if (fsd_writers[0]) {
        if (slice_to_int(slice_cstr(fsd_writers), 0, 63, &lim) != 0) {
            log_error("bad FSD write thread count: %s", fsd_writers);
            goto out;
        }
        fc.write_threads = lim;
    }
    if (ro.role == ROLE_EDGE || ro.role == ROLE_CORE) {
        /* Plaintext FSD logs in against the local store: not on an edge
         * (accounts are the core's) or a core (no clients). */
        if (fsd_addr[0] && strcmp(fsd_addr, "off") != 0 && strcmp(fsd_addr, "127.0.0.1:6809") != 0)
            log_warn("--fsd is off with --role %s", ro.role_text);
        fsd_addr = "off";
    }
    fc.n_listen = 0;
    if (fsd_addr[0] && strcmp(fsd_addr, "off") != 0) {
        int n = split_addrs(fsd_addr, fsd_list, sizeof fsd_list, fc.listen_addrs,
                            sizeof fc.listen_addrs / sizeof fc.listen_addrs[0]);
        if (n < 1) {
            log_error("bad --fsd-legacy: %s (an address such as :6809, or up to 8 with commas between them)", fsd_addr);
            goto out;
        }
        for (fc.n_listen = 0; fc.n_listen < (size_t)n; fc.n_listen++)
            if (!addr_is_loopback(fc.listen_addrs[fc.n_listen]))
                fsd_public = 1;
    }
    if (idle_s > 0)
        fc.idle_timeout_ms = (int)(idle_s * 1000);
    fc.edge_id = (unsigned)edge_id;
    fc.server_version = "openfsd " OPENFSD_VERSION;
    fc.auth = auth_fsd_callback;
    fc.auth_ctx = &a;
    fc.motd = motd;
    fc.motd_ctx = &mc;
    fc.admin_notice = admin_notice;
    fc.admin_notice_ctx = &nc;
    if (ro.role != ROLE_EDGE) {
        /* Plaintext pilots' plans, kept as v2 sessions' are (an edge has
         * none: plaintext FSD is off there, and plans are the core's). */
        plans.d = d;
        plans.relink_s = relink_s;
        app_fsd_plans(&plans, &fc.plans);
    }
    if (ro.role != ROLE_CORE) { /* a core has no clients to ask for weather */
        metar_config mtc;
        memset(&mtc, 0, sizeof mtc);
        mtc.url = metar_url;
        mt = metar_new(l, &mtc);
        if (mt == NULL)
            goto out;
        fc.metar = metar_lookup;
        fc.metar_ctx = mt;
    }
    fsd = fsd_server_start(&fc, l, w, NULL);
    if (fsd == NULL)
        goto out;
    if (fsd_public)
        log_warn("plaintext FSD is enabled on %s: it is officially unsupported, and passwords and traffic are "
                 "readable on the network (the openfsd client is encrypted; see docs/v2-server.md)",
                 fsd_addr);

    if (v2_listen[0] && strcmp(v2_listen, "off") != 0) {
        v2srv_config vc;
        char key_path[1024];
        int created = 0;
        v2srv_config_defaults(&vc);
        if (v2_key_path(key_path, sizeof key_path, v2_key_opt, db_path,
                        grp ? (cf.dir && cf.dir[0] ? cf.dir : "cluster") : NULL) != 0) {
            log_error("v2: the key path is too long");
            goto out;
        }
        if (keys_load_or_create_static(key_path, &vc.key, &created) != 0)
            goto out;
        if (created)
            log_info("v2: created the server key %s (back it up: clients pin it)", key_path);
        vc.listen = v2_listen;
        vc.join_host = v2_host[0] ? v2_host : NULL;
        vc.edge_id = (unsigned)edge_id;
        if (grp) {
            /* Sessions are unique across the group (each node is an edge,
             * numbered by its node id unless --edge-id says otherwise) and
             * resume on any node: tokens are signed with the group's keys,
             * sectors are claimed through its replicated store (vc.db). */
            group_status gs;
            group_status_get(grp, &gs);
            if (!edge_opt[0] && gs.id >= 1 && gs.id <= 65535)
                vc.edge_id = (unsigned)gs.id;
            vc.token_keys = cluster_token_keys;
            vc.token_keys_ud = grp;
        }
        vc.server_version = "openfsd " OPENFSD_VERSION;
        vc.network = network_name;
        vc.network_ctx = &mc;
        vc.auth = auth_fsd_callback;
        vc.auth_ctx = &a;
        vc.motd = motd;
        vc.motd_ctx = &mc;
        vc.admin_notice = admin_notice;
        vc.admin_notice_ctx = &nc;
        vc.metar = fc.metar;
        vc.metar_ctx = fc.metar_ctx;
        vc.db = d;
        vc.fp_relink_s = (uint32_t)relink_s;
        vc.auth_gate = auth_gate;
        vc.auth_queue = (unsigned)auth_queue;
        if (v2_logins[0]) {
            if (slice_to_int(slice_cstr(v2_logins), 0, 100000, &lim) != 0) {
                log_error("bad v2 logins per minute: %s", v2_logins);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.login_burst = (unsigned)lim;
        }
        if (v2_max[0]) {
            if (slice_to_int(slice_cstr(v2_max), 0, 10000000, &lim) != 0) {
                log_error("bad v2 max sessions: %s", v2_max);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.max_sessions = (size_t)lim;
        }
        if (v2_per_ip[0]) {
            if (slice_to_int(slice_cstr(v2_per_ip), 0, 1000000, &lim) != 0) {
                log_error("bad v2 max per IP: %s", v2_per_ip);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.max_per_ip = (size_t)lim;
        }
        if (v2_hs[0]) {
            if (slice_to_int(slice_cstr(v2_hs), 0, 1000000, &lim) != 0) {
                log_error("bad v2 handshakes per second: %s", v2_hs);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.handshakes_per_s = (double)lim;
        }
        if (strcmp(p2p_opt, "on") == 0 || strcmp(p2p_opt, "off") == 0) {
            vc.p2p = strcmp(p2p_opt, "on") == 0;
        } else {
            log_error("bad --p2p: %s (on or off)", p2p_opt);
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        if (p2p_range[0]) {
            double nm;
            if (slice_to_double(slice_cstr(p2p_range), &nm) != 0 || !(nm >= 0.5 && nm <= 50.0)) {
                log_error("bad --p2p-range-nm: %s (0.5..50)", p2p_range);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.p2p_range_nm = nm;
        }
        if (p2p_peers[0]) {
            if (slice_to_int(slice_cstr(p2p_peers), 1, 16, &lim) != 0) {
                log_error("bad --p2p-peers: %s (1..16)", p2p_peers);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.p2p_peer_cap = (unsigned)lim;
        }
        vc.demo_pilots = (unsigned)demo_pilots;
        vc.demo_lat = demo_lat;
        vc.demo_lon = demo_lon;
        rl = roles_new(&ro, &vc, d, w, grp, auth_fsd_callback, &a);
        if (rl == NULL) {
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        v2 = v2srv_start(&vc, l, w, fsd);
        crypto_wipe_mem(&vc.key, sizeof vc.key);
        if (v2 == NULL || roles_attach(rl, v2) != 0)
            goto out;
        /* The join link is what users paste into their client: always shown. */
        log_msg(log_get_level() > LOG_WARN ? LOG_ERROR : LOG_WARN, "v2 join link: %s", v2srv_join_link(v2));
    }

    hc_cfg.store_ping = probe_store;
    hc_cfg.store_ctx = d;
    ovc.fsd = fsd;
    ovc.gate = auth_gate;
    hc_cfg.on_overload = on_overload;
    hc_cfg.overload_ctx = &ovc;
    if (grp) {
        hc_cfg.cluster_ready = cluster_ready_cb;
        hc_cfg.cluster_ctx = grp;
    }
    if (rl && ro.role != ROLE_ALL) {
        hc_cfg.roles_ready = roles_ready_cb;
        hc_cfg.roles_ctx = rl;
    }
    hl = health_new(&hc_cfg, w);
    if (hl == NULL)
        goto out;

    if (backup_dir[0] && interval_s > 0 && grp) {
        backup_config bc;
        bc.dir = backup_dir;
        bc.interval_s = interval_s;
        bc.keep = keep;
        bk = backup_new(&bc, group_local_store(grp), w); /* this node's copy */
        if (bk == NULL) {
            log_error("bad backup directory: %s", backup_dir);
            goto out;
        }
        log_info("backup: every %lld s of this node's copy into %s, keeping %d", interval_s, backup_dir, keep);
    } else if (backup_dir[0] && interval_s > 0 && strcmp(store_backend(d), "sqlite") != 0) {
        log_warn("backup: scheduled backups are for SQLite stores; back up PostgreSQL with its own tools (pg_dump)");
    } else if (backup_dir[0] && interval_s > 0) {
        backup_config bc;
        bc.dir = backup_dir;
        bc.interval_s = interval_s;
        bc.keep = keep;
        bk = backup_new(&bc, d, w);
        if (bk == NULL) {
            log_error("bad backup directory: %s", backup_dir);
            goto out;
        }
        log_info("backup: every %lld s into %s, keeping %d", interval_s, backup_dir, keep);
    }

    if (http_addr[0]) {
        web_deps deps;
        http_config hc;
        memset(&deps, 0, sizeof deps);
        deps.l = l;
        deps.w = w;
        deps.fsd = fsd;
        deps.d = d;
        deps.s = st;
        deps.a = &a;
        deps.version = OPENFSD_VERSION;
        deps.trusted_proxy = trusted_proxy[0] ? trusted_proxy : NULL;
        deps.health = hl;
        deps.backup = bk;
        deps.metrics_token = metrics_token[0] ? metrics_token : NULL;
        if (grp) {
            deps.cluster_json = cluster_json_cb;
            deps.cluster_metrics = cluster_metrics_cb;
            deps.cluster_ctx = grp;
        }
        if (rl && ro.role != ROLE_ALL) {
            deps.roles_json = roles_json_cb;
            deps.roles_ctx = rl;
        }
        if (rl) {
            deps.roles_metrics = roles_metrics_cb;
            deps.roles_ctx = rl;
        }
        if (mt) {
            deps.metar_metrics = metar_metrics_cb;
            deps.metar_ctx = mt;
        }
        deps.v2 = v2;
        deps.fsd_plaintext_public = fsd_public;
        deps.fp_relink_s = ro.role == ROLE_EDGE ? 0 : relink_s;
        wb = web_new(&deps);
        if (wb == NULL)
            goto out;
        http_config_defaults(&hc);
        hc.listen_addr = http_addr;
        hc.handler = web_handle;
        hc.ctx = wb;
        /* Exempt the reverse proxy from the per-address connection cap. */
        hc.trusted_proxy = trusted_proxy[0] ? trusted_proxy : NULL;
        http = http_start(&hc, l, NULL);
        if (http == NULL)
            goto out;
        web_set_http(wb, http);
    }

    svc_ready("listening");
    last_tick = last_status = loop_now_ms();
    while (!force_stop) {
        long long now = loop_now_ms();
        int wait, wd;
        if (stop_requested && !draining) {
            /* Graceful: not ready at once, no new connections, tell the
             * clients, let their queues drain, then close everything. */
            draining = 1;
            drain_start = now;
            drain_deadline = now + grace_ms;
            log_info("shutting down: draining for up to %d ms", grace_ms);
            svc_stopping("draining");
            health_set_draining(hl, 1);
            backup_cancel(bk);
            fsd_drain(fsd, DRAIN_TEXT);
            roles_drain(rl); /* clients move to other edges, where there are any */
            v2srv_drain(v2, DRAIN_TEXT);
        }
        if (draining && ((fsd_connections(fsd) == 0 && !backup_busy(bk)) || now >= drain_deadline))
            break;
        wait = health_wait_ms(hl, now, fsd_server_wait_ms(fsd, 250));
        if (v2)
            wait = v2srv_timeout_ms(v2, wait);
        wd = svc_watchdog(now);
        if (wd >= 0 && wd < wait)
            wait = wd;
        if (draining && wait > 20)
            wait = 20;
        if (loop_run_once(l, wait) < 0) {
            log_error("event loop failed");
            goto out;
        }
        now = loop_now_ms();
        health_poll(hl, now);
        (void)svc_watchdog(now);
        if (v2)
            v2srv_service(v2);
        fsd_server_flush(fsd);
        if (http)
            http_flush(http);
        if (now - last_tick >= 1000) {
            health_load load;
            workers_stats ws;
            fsd_stats fs;
            last_tick = now;
            fsd_server_tick(fsd);
            if (http) {
                http_tick(http);
                web_tick(wb);
            }
            workers_get_stats(w, &ws);
            fsd_get_stats(fsd, &fs);
            load.worker_queue = ws.queued;
            load.backlog_bytes = fs.backlog_bytes;
            load.connections = fs.connections;
            load.max_connections = fs.max_clients;
            health_tick(hl, now, &load);
            if (!draining)
                backup_tick(bk, now);
            if (config_watch_take(&cw))
                settings_reload(st);
            if (now - last_status >= 10000) {
                last_status = now;
                put_status(fsd, hl);
            }
        }
    }
    if (draining)
        log_info("drained in %lld ms (%lu connections left)", loop_now_ms() - drain_start,
                 (unsigned long)fsd_connections(fsd));
    log_info("shutting down");
    rc = 0;

out:
    /* Order matters: close HTTP clients, drain jobs (their completions may
     * still use FSD, health and backups), then FSD, then storage. */
    http_stop(http);
    backup_cancel(bk);
    jobgate_stop(auth_gate); /* password checks not started yet are dropped, not run */
    metar_stop(mt); /* before the servers: whoever waits for weather is answered */
    if (w)
        workers_stop(w);
    roles_stop(rl); /* its links ride on the v2 server's endpoint */
    v2srv_stop(v2); /* after the workers: their completions may still use it */
    roles_free(rl);
    health_free(hl);
    backup_free(bk);
    web_free(wb);
    if (fsd)
        fsd_server_stop(fsd);
    metar_free(mt);
    jobgate_free(auth_gate);
    if (l)
        loop_free(l);
    settings_free(st);
    if (grp)
        group_stop(grp); /* owns its store */
    else
        store_close(d);
    mutex_destroy(&cw.mu);
    sock_global_cleanup();
    if (rc == 0)
        log_info("stopped");
    svc_shutdown(rc);
    return rc;
}

static int default_state_dir(char *out, size_t cap)
{
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    const char *leaf = "\\openfsd-link";
#else
    const char *base = getenv("HOME");
    const char *leaf = "/.openfsd-link";
#endif
    size_t bn, ln = strlen(leaf);
    if (base == NULL || base[0] == '\0')
        return -1;
    bn = strlen(base);
    if (bn + ln + 1u > cap)
        return -1;
    memcpy(out, base, bn);
    memcpy(out + bn, leaf, ln + 1u);
    return 0;
}

/* The group code for "my group" (docs/p2p.md): 1 to 32 printable
 * characters, no spaces or colons. 0 valid. */
static int p2p_group_ok(const char *g)
{
    size_t i, n = strlen(g);
    if (n == 0 || n > 32)
        return -1;
    for (i = 0; i < n; i++)
        if ((unsigned char)g[i] < 0x21 || (unsigned char)g[i] > 0x7e || g[i] == ':')
            return -1;
    return 0;
}

/* Ask for the group code on a terminal. 0 and out, or -1. */
static int ask_p2p_group(char *out, size_t cap)
{
    char line[64];
    fputs("Group code (the same for everyone in your group, up to 32 characters, no spaces): ", stdout);
    fflush(stdout);
    if (fgets(line, sizeof line, stdin) == NULL)
        return -1;
    line[strcspn(line, "\r\n")] = '\0';
    if (p2p_group_ok(line) != 0 || strlen(line) >= cap) {
        fputs("not a valid code; peer to peer stays off until you give one with --p2p-group\n", stdout);
        return -1;
    }
    memcpy(out, line, strlen(line) + 1u);
    return 0;
}

/* Ask once whether to use P2P; never assume yes. -1: no answer. */
static int ask_p2p(void)
{
    char line[64];
    int p;
    fputs("\nopenfsd link can exchange positions directly with other pilots (peer-to-peer)\n"
          "instead of only through the server. Direct traffic shows your IP address to\n"
          "those peers.\n"
          "  off     never (everything goes through the server)\n"
          "  group   only with people you fly with in a group\n"
          "  nearby  with aircraft near you\n"
          "Your choice is stored; change it with --p2p. [off/group/nearby, default off]: ",
          stdout);
    fflush(stdout);
    if (fgets(line, sizeof line, stdin) == NULL)
        return -1;
    line[strcspn(line, "\r\n")] = '\0';
    if (line[0] == '\0')
        return 0;
    p = astate_p2p_parse(line);
    if (p < 0)
        fputs("not understood; using off\n", stdout);
    return p < 0 ? 0 : p;
}

static int link_main(int argc, char **argv)
{
    olink_config cfg;
    olink *k;
    astate st;
    char err[256], state_dir[1024], resume_path[1100];
    const char *listen_addr = "127.0.0.1:6809", *state = NULL, *p2p_group = NULL, *resume_file = NULL;
    int i, p2p = OLINK_P2P_UNSET, rc = 0;
    log_level lvl = LOG_INFO;
    st.p2p = ASTATE_P2P_UNSET;
    olink_config_init(&cfg);
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (val && strcmp(arg, "--server") == 0) {
            cfg.server = val;
            i++;
        } else if (val && strcmp(arg, "--key") == 0) {
            cfg.server_key = val;
            i++;
        } else if (val && strcmp(arg, "--listen") == 0) {
            listen_addr = val;
            i++;
        } else if (val && strcmp(arg, "--p2p") == 0) {
            p2p = astate_p2p_parse(val);
            if (p2p < 0) {
                fputs("openfsd link: --p2p takes off, group or nearby\n", stderr);
                return 2;
            }
            i++;
        } else if (val && strcmp(arg, "--p2p-group") == 0) {
            if (p2p_group_ok(val) != 0) {
                fputs("openfsd link: --p2p-group takes 1 to 32 printable characters, no spaces or colons\n", stderr);
                return 2;
            }
            p2p_group = val;
            i++;
        } else if (val && strcmp(arg, "--state") == 0) {
            state = val;
            i++;
        } else if (val && strcmp(arg, "--device-name") == 0) {
            cfg.device_name = val;
            i++;
        } else if (val && strcmp(arg, "--hold") == 0) {
            size_t vn = strlen(val);
            if (vn > 0 && val[vn - 1u] == 's')
                vn--;
            if (slice_to_int(slice_make(val, vn), 0, 86400, &cfg.hold_s) != 0) {
                fputs("openfsd link: --hold takes seconds, 0 to 86400\n", stderr);
                return 2;
            }
            i++;
        } else if (val && strcmp(arg, "--resume-file") == 0) {
            resume_file = val;
            i++;
        } else if (val && strcmp(arg, "--log-level") == 0) {
            if (log_parse_level(val, &lvl) != 0) {
                usage(stderr);
                return 2;
            }
            i++;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (cfg.join_link == NULL && strncmp(arg, "openfsd://", 10) == 0) {
            cfg.join_link = arg;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if ((cfg.join_link == NULL) == (cfg.server == NULL || cfg.server_key == NULL)) {
        fputs("openfsd link: give a join link (openfsd://host:port#key), or --server and --key\n", stderr);
        return 2;
    }
    if (state == NULL) {
        if (default_state_dir(state_dir, sizeof state_dir) != 0) {
            fputs("openfsd link: no home directory; give --state DIR\n", stderr);
            return 2;
        }
        state = state_dir;
    }
    cfg.state_dir = state;
    if (resume_file == NULL) {
        size_t sn = strlen(state);
#ifdef _WIN32
        static const char leaf[] = "\\resume.state";
#else
        static const char leaf[] = "/resume.state";
#endif
        if (sn + sizeof leaf > sizeof resume_path) {
            fputs("openfsd link: the state directory's path is too long\n", stderr);
            return 2;
        }
        memcpy(resume_path, state, sn);
        memcpy(resume_path + sn, leaf, sizeof leaf);
        cfg.resume_file = resume_path;
    } else if (strcmp(resume_file, "off") != 0) {
        cfg.resume_file = resume_file;
    }
    cfg.log_level = (int)lvl;
    log_set_level(lvl);
    if (p2p == OLINK_P2P_UNSET && astate_load(&st, state) == 0 && st.p2p == ASTATE_P2P_UNSET &&
        stdin_is_terminal()) {
        p2p = ask_p2p(); /* stored by olink_new */
    } else if (p2p == OLINK_P2P_UNSET && st.p2p == ASTATE_P2P_UNSET) {
        log_info("link: peer-to-peer not chosen (off); run interactively once, or pass --p2p");
    }
    /* "My group" needs a code: given, stored, or asked for now. */
    if (astate_load(&st, state) == 0) {
        int mode = p2p != OLINK_P2P_UNSET ? p2p : st.p2p;
        int changed = 0;
        if (p2p_group != NULL && strcmp(p2p_group, st.p2p_group) != 0) {
            memcpy(st.p2p_group, p2p_group, strlen(p2p_group) + 1u);
            changed = 1;
        } else if (mode == OLINK_P2P_GROUP && st.p2p_group[0] == '\0') {
            if (stdin_is_terminal() && ask_p2p_group(st.p2p_group, sizeof st.p2p_group) == 0)
                changed = 1;
            else
                log_warn("link: peer to peer \"my group\" needs a group code: pass --p2p-group CODE");
        }
        if (changed && astate_save(&st) != 0)
            return 1;
    }
    cfg.p2p = p2p;
    k = olink_new(&cfg, err, sizeof err);
    if (k == NULL) {
        fprintf(stderr, "openfsd link: %s\n", err);
        return 1;
    }
    if (olink_listen(k, listen_addr) < 0) {
        olink_free(k);
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    while (!stop_requested) {
        if (olink_run(k, 250) != 0) {
            rc = 1;
            break;
        }
    }
    olink_free(k);
    return rc;
}

int main(int argc, char **argv)
{
    int i;
    if (argc > 1 && strcmp(argv[1], "migrate") == 0)
        return migrate_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "backup") == 0)
        return backup_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "cluster") == 0)
        return cluster_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "link") == 0)
        return link_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "serve") == 0) {
        /* `openfsd serve ...` is the server, as with no command */
        argv[1] = argv[0];
        argc--;
        argv++;
    }
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--service") == 0) {
            int rc = svc_run_service(server_main, request_stop, argc, argv);
            if (rc == -1 && !svc_active()) {
                fputs("openfsd: --service: not started by the Windows Service Control Manager\n", stderr);
                return 2;
            }
            return rc;
        }
    }
    return server_main(argc, argv);
}
