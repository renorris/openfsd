/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd: one process, one event loop. v2 (UDP) on :6810, plaintext FSD on
 * 127.0.0.1:6809, web on :8000, SQLite (or PostgreSQL with make PG=1). */
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/cluster_cmd.h"
#include "app/keys.h"
#include "app/dnsname.h"
#include "app/metar.h"
#include "app/airports.h"
#include "app/winds.h"
#include "crypto/crypto.h"
#include "app/migrate.h"
#include "app/oldenv.h"
#include "app/plans.h"
#include "app/settings.h"
#include "app/usage.h"
#include "core/compat.h"
#include "core/log.h"
#include "db/backup.h"
#include "store/store.h"
#include "fsd/server.h"
#include "handoff/handoff.h"
#include "http/http.h"
#include "net/child.h"
#include "net/fs.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/svc.h"
#include "net/workers.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "ops/backup.h"
#include "ops/health.h"
#include "app/roles.h"
#include "text/server.h"
#include "v2srv/v2srv.h"
#include "web/web.h"

#ifndef OPENFSD_VERSION
#define OPENFSD_VERSION "dev"
#endif

/* The first SIGINT/SIGTERM (or service stop) starts a graceful shutdown;
 * a second one stops at once. */
static volatile sig_atomic_t stop_requested, force_stop;
static volatile sig_atomic_t for_good; /* it is not to come back: people are told so */
static loop *volatile main_loop; /* the server's, which may sleep for an hour */

/* From a signal handler, or a thread of Windows. */
static void request_stop(void)
{
    if (stop_requested)
        force_stop = 1;
    stop_requested = 1;
    loop_wake(main_loop);
}

static void on_signal(int sig)
{
    if (sig == SIGINT)
        for_good = 1; /* somebody at the terminal */
    request_stop();
}

#ifdef SIGUSR1
/* Before a SIGTERM: this stop is no restart (openfsdctl stop). */
static void on_for_good(int sig)
{
    (void)sig;
    for_good = 1;
}
#endif

/* What is said at the terminal, in this program's own language: one line of a text with placeholders. */
static void say(FILE *out, const char *fmt, ...) TEXT_PRINTF(2, 3);
static void say(FILE *out, const char *fmt, ...)
{
    char line[16384]; /* two paths and the words */
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fputs(line, out);
    putc('\n', out);
}

static void usage(FILE *out)
{
    buf b;
    buf_init(&b, 1u << 20);
    usage_put(&b);
    fwrite(b.p, 1, b.len, out);
    buf_free(&b);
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
    int killed; /* V2SRV_KILLED_ROWS: another member ended sessions, for the v2 server */
    loop *l;    /* woken for that; NULL before there is one, and after */
} config_watch;

static void on_cluster_config(void *ctx, const char *key)
{
    config_watch *cw = ctx;
    int killed = key != NULL && strncmp(key, V2SRV_KILLED_ROWS, sizeof V2SRV_KILLED_ROWS - 1u) == 0;
    mutex_lock(&cw->mu);
    if (killed || key == NULL) /* NULL: any row, from a snapshot */
        cw->killed = 1;
    if (!killed)
        cw->dirty = 1;
    else /* who it is about may be on their way back at this moment */
        loop_wake(cw->l);
    mutex_unlock(&cw->mu);
}

static void config_watch_loop(config_watch *cw, loop *l)
{
    mutex_lock(&cw->mu);
    cw->l = l;
    mutex_unlock(&cw->mu);
}

/* Reads one of its flags and clears it. */
static int config_watch_take(config_watch *cw, int *flag)
{
    int d;
    mutex_lock(&cw->mu);
    d = *flag;
    *flag = 0;
    mutex_unlock(&cw->mu);
    return d;
}

static int cluster_ready_cb(void *ctx, text_lang lang, char *why, size_t cap)
{
    (void)lang; /* the group's reasons are in English for now */
    return group_ready(ctx, why, cap);
}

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
    if (loop_wakeable(l) != 0) { /* a loop with nothing in it does not wait */
        loop_free(l);
        return 1;
    }
    svc_ready(T(server_cli_service_witness));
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
            log_info(TE(server_log_witness), (unsigned long long)leader, (unsigned long long)term);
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
    o.lang = text_lang_now;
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
                say(stdout, T(server_migrate_no_source), o.source);
            else
                say(stdout, T(server_migrate_target_exists), o.target, o.source);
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
        say(stderr, "%s", T(server_cli_backup_postgres));
        return 2;
    }
    log_set_level(LOG_WARN);
    if (check) {
        if (db_check_file(file, text_lang_now, err, sizeof err) != 0) {
            say(stderr, T(server_cli_backup_check_failed), file, err);
            return 1;
        }
        say(stdout, T(server_cli_backup_check_ok), file);
        return 0;
    }
    if (strcmp(file, db_path) == 0) {
        say(stderr, "%s", T(server_cli_backup_same_file));
        return 2;
    }
    if (db_backup_file(db_path, file, &bytes, text_lang_now, err, sizeof err) != 0) {
        say(stderr, T(server_cli_backup_failed), err);
        return 1;
    }
    fs_dirname(file, dir, sizeof dir);
    (void)fs_sync_dir(dir);
    say(stdout, T(server_cli_backup_done), db_path, file, bytes);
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
    char version[65]; /* of the newer release; "": none */
    char text[640];   /* for whoever was asked for last */
} notice_ctx;

static const char *admin_notice(void *ctx, text_lang lang)
{
    notice_ctx *nc = ctx;
    long long now = loop_now_ms();
    if (nc->path[0] == '\0')
        return NULL;
    if (now >= nc->next_ms) {
        char ver[sizeof nc->version];
        size_t len = 0, i;
        FILE *f = fopen(nc->path, "rb");
        nc->next_ms = now + 60000;
        nc->version[0] = '\0';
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
        memcpy(nc->version, ver, len + 1u);
    }
    if (nc->version[0] == '\0')
        return NULL;
    text_snprintf(nc->text, sizeof nc->text, TL(lang, server_notice_update), nc->version, OPENFSD_VERSION);
    return nc->text;
}

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v ? v : def;
}

/* The terrain file: the one named, or terrain.bin beside this program, or
 * in the data directory: beside the database, and with PostgreSQL the
 * directory we run in (as for the v2 key). With neither there it is the last
 * of them, where the server goes on looking. out stays empty for off. */
static void find_terrain(const char *opt, const char *db_path, char *out, size_t cap)
{
    static const char name[] = "/terrain.bin";
    int i;
    if (strcmp(opt, "off") == 0)
        return;
    if (opt[0] != '\0') {
        if (strlen(opt) < cap)
            memcpy(out, opt, strlen(opt) + 1u);
        else
            log_error(TE(server_log_terrain_path_too_long));
        return;
    }
    for (i = 0; i < 2; i++) {
        char dir[1000];
        FILE *f;
        if (i == 0) {
            if (fs_exe_dir(dir, sizeof dir) != 0)
                continue;
        } else if (store_spec_is_pg(db_path)) {
            memcpy(dir, ".", 2);
        } else {
            fs_dirname(db_path, dir, sizeof dir);
        }
        if (strlen(dir) + sizeof name > cap)
            continue;
        memcpy(out, dir, strlen(dir));
        memcpy(out + strlen(dir), name, sizeof name);
        f = fopen(out, "rb");
        if (f != NULL) {
            fclose(f);
            return;
        }
    }
}

/* The winds aloft for the sweatbox; what was fetched is kept in winds/ in the data directory, as find_terrain has it, or a node's. */
static winds *start_winds(loop *l, const char *url, const char *db_path, const char *cluster_dir)
{
    static const char name[] = "/winds";
    char dir[1000] = ".";
    winds_config c;
    size_t n;
    memset(&c, 0, sizeof c);
    c.url = url;
    if (cluster_dir != NULL)
        snprintf(dir, sizeof dir, "%s", cluster_dir);
    else if (!store_spec_is_pg(db_path))
        fs_dirname(db_path, dir, sizeof dir);
    n = strlen(dir);
    if (n + sizeof name <= sizeof dir) {
        memcpy(dir + n, name, sizeof name);
        c.dir = dir;
    }
    return winds_new(l, &c);
}

/* Where the server remembers that it has checked the terrain file (v2srv/terrain_note.h): in its data directory, which
 * is the cluster directory on a node of a group (cluster_dir, else NULL), else beside a SQLite database. out stays
 * empty when there is neither. */
static void find_terrain_note(const char *db_path, const char *cluster_dir, char *out, size_t cap)
{
    static const char name[] = "/terrain.checked";
    char dir[1000];
    if (cluster_dir == NULL && (store_spec_is_pg(db_path) || strcmp(db_path, ":memory:") == 0 || strlen(db_path) >= sizeof dir))
        return;
    if (cluster_dir == NULL)
        fs_dirname(db_path, dir, sizeof dir);
    else if (strlen(cluster_dir) < sizeof dir)
        memcpy(dir, cluster_dir, strlen(cluster_dir) + 1u);
    else
        return;
    if (strlen(dir) + sizeof name > cap)
        return;
    memcpy(out, dir, strlen(dir));
    memcpy(out + strlen(dir), name, sizeof name);
}

/* X-Plane's airports for the sweatbox: --airports, --airports-url and --airports-file. */
typedef struct {
    const char *mode, *url, *file;
} airports_opt;

/* 0, or -1 and it is said what is wrong. */
static int check_airports(const airports_opt *o)
{
    if (airports_mode(o->mode) < 0) {
        log_error(TE(server_log_bad_airports), o->mode);
        return -1;
    }
    if (o->url[0] && airports_url_problem(o->url) != NULL) {
        log_error(TE(server_log_bad_airports_url), airports_url_problem(o->url));
        return -1;
    }
    return 0;
}

/* What was fetched is in airports/, beside winds/. NULL: no memory. */
static airports *start_airports(loop *l, workers *w, store *d, const airports_opt *o, const char *db_path, const char *cluster_dir)
{
    char data[900] = ".", dir[1000];
    airports_config c;
    memset(&c, 0, sizeof c);
    c.mode = airports_mode(o->mode);
    c.url = o->url;
    c.file = o->file;
    if (cluster_dir != NULL)
        snprintf(data, sizeof data, "%s", cluster_dir);
    else if (!store_spec_is_pg(db_path))
        fs_dirname(db_path, data, sizeof data);
    snprintf(dir, sizeof dir, "%s/airports", data);
    c.dir = dir;
    return airports_new(l, w, d, &c);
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

/* An optional numeric setting: "" keeps the default. what: its option, for the log. */
static int opt_int(const char *what, const char *v, int min, int max, int *out)
{
    if (v[0] == '\0')
        return 0;
    if (slice_to_int(slice_cstr(v), min, max, out) != 0) {
        log_error(TE(server_log_bad_setting), what, v, min, max);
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
            log_info(TE(server_log_v2_key_elsewhere), old, out);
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
    char line[512];
    health_report rep;
    fsd_stats st;
    if (!svc_active())
        return;
    fsd_get_stats(fsd, &st);
    health_check(h, loop_now_ms(), text_lang_now, &rep);
    if (rep.ready)
        text_snprintf(line, sizeof line, T(server_cli_service_online_ready), (unsigned long)st.pilots,
                      (unsigned long)st.controllers);
    else
        text_snprintf(line, sizeof line, T(server_cli_service_online_not_ready), (unsigned long)st.pilots,
                      (unsigned long)st.controllers, rep.reasons[0]);
    svc_status(line);
}

/* ---- the name that follows the server (docs/v2-server.md) ---- */

typedef struct {
    const char *program, *ttl; /* --dns, --dns-ttl */
    char path[1024];           /* "": off */
    int ttl_s;
    uint16_t port;             /* of the v2 server, */
    int kind;                  /* and which addresses it listens on (dnsname_kind) */
} dns_opts;

/* 0, or -1 (logged): the server cannot start like this. */
static int check_dns(dns_opts *o, const char *name, const char *v2_listen, int relay)
{
    char dir[1024], host[256];
    long long ttl = DNSNAME_TTL_S;
    if (o->ttl[0] && (parse_duration(o->ttl, &ttl) != 0 || ttl < 1 || ttl > DNSNAME_TTL_MAX_S)) {
        log_error(TE(server_dns_log_bad_ttl), o->ttl);
        return -1;
    }
    o->ttl_s = (int)ttl;
    o->path[0] = '\0';
    if (o->program[0] == '\0' || strcmp(o->program, "off") == 0)
        return 0;
    if (dnsname_program(o->program, fs_exe_dir(dir, sizeof dir) == 0 ? dir : NULL, o->path, sizeof o->path) != 0)
        log_error(TE(server_dns_log_bad_program), o->program);
    else if (relay)
        log_error(TE(server_dns_log_not_for_relays));
    else if (!v2_listen[0] || strcmp(v2_listen, "off") == 0 ||
             v2srv_split_listen(v2_listen, host, sizeof host, &o->port) != 0)
        log_error(TE(server_dns_log_needs_v2));
    else if (!dnsname_is_name(name))
        log_error(TE(server_dns_log_needs_name), name);
    else {
        o->kind = dnsname_kind(host);
        child_setup();
        return 0;
    }
    return -1;
}

/* ---- a handoff (docs/handoff.md) ---- */

#define RC_AGAIN (-100) /* server_main: once more, from the start */
#define LEAVE_MS 3000   /* clients that were sent on are gone sooner */

typedef struct {
    const char *opt, *from, *as; /* --handoff, --take-over, --take-over-as */
    char as_text[300];
    int can;                     /* this kind of server can: alone, all in one, on a SQLite file */
    handoff_giver *giver;
    handoff_taker *taker;
    long long leave_at;
    int committed;
    int moved, again;            /* why the server ends: it is elsewhere now; it was not its turn after all */
    int file;                    /* the store is a SQLite file, whoever serves from it */
    store *db;                   /* on hold until this is the server */
    dns_opts *dns;               /* its program knows the addresses, for --take-over-as auto */
    dnsname *name;               /* the DNS, which is not this server's to change once it has handed over */
} handing;

/* handoff_taker_config.find_as. */
static int own_places(void *ud, int (*stop)(void *), void *stop_ud, char *out, size_t cap)
{
    const dns_opts *o = ud;
    dnsname_addrs a;
    char why[DNSNAME_WHY_MAX], text[DNSNAME_TEXT_MAX];
    if (dnsname_ask(o->path, o->kind, stop, stop_ud, &a, why) != 0) {
        if (!stop(stop_ud))
            log_warn(TE(server_handoff_log_no_own_address), why);
        return -1;
    }
    dnsname_places(&a, o->port, text);
    if (strlen(text) >= cap)
        return -1;
    memcpy(out, text, strlen(text) + 1u);
    log_info(TE(server_handoff_log_own_address), text);
    return 0;
}

/* Where clients reach this server, if --take-over-as does not say. */
static void own_address(handing *h, const char *host, const char *listen)
{
    char lh[256];
    uint16_t port;
    if (h->as[0] != '\0' || host[0] == '\0' || strlen(host) > 255 ||
        v2srv_split_listen(listen, lh, sizeof lh, &port) != 0)
        return;
    snprintf(h->as_text, sizeof h->as_text, strchr(host, ':') ? "[%s]:%u" : "%s:%u", host, (unsigned)port);
    if (handoff_address_ok(h->as_text))
        h->as = h->as_text;
}

/* Before the store is opened. 0: go on. 1: this server only redirects. -1: it cannot start. */
static int handing_begin(handing *h, const char *db_path, const char *v2_listen, const char *v2_host,
                         const char *key_opt)
{
    handoff_taker_config tc;
    char key_path[1024];
    int done = 0, created = 0, moved;
    if ((h->opt[0] && strcmp(h->opt, "on") != 0 && strcmp(h->opt, "off") != 0)) {
        log_error(TE(server_handoff_log_bad_option), h->opt);
        return -1;
    }
    if (!h->can && (h->from[0] != '\0' || strcmp(h->opt, "on") == 0)) {
        log_error(TE(server_handoff_log_needs));
        return -1;
    }
    if (h->from[0] == '\0') {
        /* Also for a server that cannot hand over: it must not serve from a
         * database that belongs to another one now. */
        moved = h->file ? handoff_check(db_path) : 0;
        if (moved == 1 && !h->can) {
            handoff_cannot_redirect(db_path);
            return -1;
        }
        h->moved = moved == 1;
        return moved;
    }
    own_address(h, v2_host, v2_listen);
    memset(&tc, 0, sizeof tc);
    if (strcmp(h->as, "auto") == 0) {
        if (h->dns->path[0] == '\0') {
            log_error(TE(server_handoff_log_auto_needs_dns));
            return -1;
        }
        tc.find_as = own_places;
        tc.find_ud = h->dns;
    }
    if (v2_key_path(key_path, sizeof key_path, key_opt, db_path, NULL) != 0 || !file_exists(key_path)) {
        log_error(TE(server_handoff_log_needs_key), key_path);
        return -1;
    }
    if (keys_load_or_create_static(key_path, &tc.key, &created) != 0)
        return -1;
    tc.db_path = db_path;
    tc.from = h->from;
    tc.as = h->as;
    h->taker = handoff_taker_new(&tc, &done);
    crypto_wipe_mem(&tc.key, sizeof tc.key);
    h->moved = done == HANDOFF_MOVED;
    if (h->taker == NULL)
        return h->moved ? 1 : done == HANDOFF_TAKEN ? 0 : -1;
    svc_ready(T(server_cli_service_taking_over));
    return handoff_taker_fetch(h->taker, &stop_requested);
}

/* Each turn of the loop. 1: this server is to end now. */
static int handing_turn(handing *h, v2srv *v2, fsd_server *fsd, health *hl, long long now)
{
    slice killed, online;
    long long ago;
    int r;
    if (h->giver != NULL && stop_requested && h->leave_at == 0)
        handoff_giver_stop(h->giver);
    handoff_giver_step(h->giver, now);
    if (handoff_giver_committed(h->giver) && !h->committed) {
        h->committed = 1;
        health_set_draining(hl, 1); /* before what the step had to say goes out */
        dnsname_give_up(h->name);   /* the name is the other one's from now on */
    }
    if (handoff_giver_moved(h->giver)) {
        if (h->leave_at == 0) {
            h->leave_at = now + LEAVE_MS;
            fsd_drain(fsd, TR(server_notice_moved));
        }
        h->moved = (v2srv_clients(v2) == 0 && fsd_connections(fsd) == 0 && handoff_giver_settled(h->giver)) ||
                   now >= h->leave_at;
        return h->moved;
    }
    r = handoff_taker_poll(h->taker, &killed);
    if (r == 1) {
        store_unhold(h->db);
        v2srv_open(v2, killed);
        online = handoff_taker_online(h->taker, &ago);
        (void)v2srv_sessions_take(v2, online, ago);
        fsd_set_login_shed(fsd, 0);
        handoff_taker_opened(h->taker);
    } else if (r == 2) {
        v2srv_open(v2, killed);
    }
    h->again = r < 0;
    return h->again;
}

/* ---- a restart that nobody notices (docs/v2-server.md, "Restarts") ---- */

#define AWAY_MS 1000              /* for every client to have heard of it, */
#define AWAY_LEAST_MS 200         /* at least with --shutdown-grace-ms 0 */
#define SESSIONS_MAX (64u << 20)  /* bytes of <database>.sessions */

static int sessions_path(char out[1100], const char *db)
{
    int n = snprintf(out, 1100, "%s.sessions", db);
    return n > 0 && n < 1100 ? 0 : -1;
}

/* Who is online, for the server that is started next. */
static void sessions_save(v2srv *v2, const char *db)
{
    char path[1100];
    buf b;
    buf_init(&b, SESSIONS_MAX);
    v2srv_sessions_put(v2, &b);
    if (b.err || sessions_path(path, db) != 0 || keys_private_write(path, b.p, b.len) != 0)
        log_warn(TE(server_log_sessions_not_kept));
    buf_free(&b);
}

/* And that server has them, once: the file goes. */
static void sessions_load(v2srv *v2, const char *db)
{
    char path[1100], *p = malloc(SESSIONS_MAX + 1u);
    size_t n = 0;
    if (p != NULL && sessions_path(path, db) == 0 && keys_private_read(path, p, SESSIONS_MAX + 1u, &n) == 0) {
        (void)keys_private_remove(path);
        (void)v2srv_sessions_take(v2, slice_make(p, n), -1);
    }
    free(p);
}

/* Is a handoff going on? Then this server is awake, whether anybody is on it
 * or not. */
static int handing_busy(const handing *h)
{
    return h->leave_at != 0 || handoff_giver_wait_ms(h->giver, INT_MAX) != INT_MAX ||
           handoff_taker_wait_ms(h->taker, INT_MAX) != INT_MAX;
}

/* What is left to do for a server that was handed over. */
static int redirect_main(const char *db_path, const char *v2_listen, const char *key_opt, unsigned edge_id, int hidden)
{
    noise_keypair key;
    char key_path[1024];
    int created = 0, rc;
    if (v2_key_path(key_path, sizeof key_path, key_opt, db_path, NULL) != 0 ||
        keys_load_or_create_static(key_path, &key, &created) != 0)
        return 1;
    svc_ready(T(server_cli_service_redirecting));
    rc = handoff_redirect_main(db_path, v2_listen, &key, edge_id, hidden, &stop_requested);
    crypto_wipe_mem(&key, sizeof key);
    return rc;
}

/* ---- how long the loop sleeps ---- */

/* While somebody is on the server it looks around at least four times a second,
 * and v2 has its ticks. With nobody there it is empty and sleeps, until a
 * socket has something or one of these has something to do. HTTP does not wake
 * the server: a monitor keeps a connection open for ever. A server with links
 * to others (an edge, a core, a relay, a member of a group) is never empty. */
#define AWAKE_MAX_MS 250
#define SLEEP_MAX_MS 3600000 /* also a bound for what compares times of 32 bits */

typedef struct {
    loop *l;
    workers *w;
    fsd_server *fsd;
    v2srv *v2;               /* these may be NULL */
    metar *mt;
    winds *wn;
    airports *ap;
    dnsname *dn;
    http_server *http;
    web *wb;
    backup_sched *bk;
    pwguard *guard;
    health *hl;
    int may_sleep;           /* this server has no links to keep */
    int empty;
    long long last_ms;       /* the last time of every_second, */
    long long due_ms;        /* and, while empty, the next one */
} parts;

/* The one list of who needs the loop next, and when at the latest. Whoever has
 * a deadline that no socket and no worker brings answers here: with the ms
 * until then, max_ms if it is later or there is none. What is due is done by
 * whatever runs after the wait: in every pass, or in every_second. */
static int wait_ms(parts *p, long long now)
{
    int t = p->empty ? SLEEP_MAX_MS : AWAKE_MAX_MS, wd;
    /* in every pass */
    t = fsd_server_wait_ms(p->fsd, t);
    t = v2srv_timeout_ms(p->v2, t);
    t = health_wait_ms(p->hl, now, t);
    t = workers_wait_ms(p->w, now, t);
    t = metar_threads_wait_ms(p->mt, now, t);
    t = winds_threads_wait_ms(p->wn, now, t);
    t = airports_threads_wait_ms(p->ap, now, t);
    t = dnsname_wait_ms(p->dn, now, t);
    /* in every_second, which an empty server only has when it must */
    if (p->empty) {
        int s = SLEEP_MAX_MS;
        if (p->http) {
            s = http_wait_ms(p->http, now, s);
            s = web_wait_ms(p->wb, now, s);
        }
        s = backup_wait_ms(p->bk, now, s);
        p->due_ms = now + s > p->last_ms + 1000 ? now + s : p->last_ms + 1000;
        if (p->due_ms - now < t)
            t = p->due_ms > now ? (int)(p->due_ms - now) : 0;
    }
    /* last, because it is told how long the sleep is */
    wd = p->empty ? svc_watchdog_rest(now, SLEEP_MAX_MS) : svc_watchdog(now);
    return wd >= 0 && wd < t ? wd : t;
}

/* After each wait of an empty server, before its first work. */
static void on_woke(void *ud, long long now_us)
{
    parts *p = ud;
    svc_watchdog_woke(now_us / 1000);
    v2srv_woke(p->v2, now_us);
}

/* Is anybody on the server? busy: it ends, or another one takes its place. */
static void look_around(parts *p, long long now, int busy)
{
    int empty = p->may_sleep && !busy && fsd_connections(p->fsd) == 0 && v2srv_resting(p->v2);
    if (empty == p->empty)
        return;
    p->empty = empty;
    loop_on_woke(p->l, empty ? on_woke : NULL, p);
    if (empty) {
        health_rest(p->hl);
        put_status(p->fsd, p->hl); /* the last one for a while */
        pwg_sweep(p->guard, now);
    } else {
        svc_watchdog_woke(now);
        health_wake(p->hl, now);
    }
}

/* In every pass: threads come where the work waits, and leave when it is done;
 * all of them at once when nobody is connected. */
static void threads_tick(parts *p, long long now)
{
    unsigned busy = loop_busy_pct(p->l);
    int nobody = p->empty;
    workers_tick(p->w, now);
    metar_threads_tick(p->mt, now);
    winds_threads_tick(p->wn, now);
    airports_threads_tick(p->ap, now);
    fsd_server_threads_tick(p->fsd, now, busy);
    v2srv_threads_tick(p->v2, now, busy);
    if (!nobody && fsd_connections(p->fsd) == 0) { /* not empty yet, or a server that never sleeps */
        tp_endpoint_stats es;
        memset(&es, 0, sizeof es);
        if (p->v2)
            tp_endpoint_get_stats(v2srv_endpoint(p->v2), &es);
        nobody = es.conns == 0;
    }
    if (nobody) {
        workers_rest(p->w);
        metar_threads_rest(p->mt);
        winds_threads_rest(p->wn);
        airports_threads_rest(p->ap);
        dnsname_threads_rest(p->dn);
        fsd_server_threads_rest(p->fsd);
        v2srv_threads_rest(p->v2);
    }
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
            TE(server_log_created_administrator), pw);
    memset(pw, 0, sizeof pw);
    return 0;
}


/* --demo-pilots N and --demo-center LAT,LON (either may be empty). 0, or
 * -1 (logged). */
static int parse_demo(const char *n, const char *at, int *pilots, double *lat, double *lon)
{
    const char *comma;
    if (n[0] && slice_to_int(slice_cstr(n), 0, (int)V2SRV_DEMO_MAX, pilots) != 0) {
        log_error(TE(server_log_bad_demo_pilots), n, V2SRV_DEMO_MAX);
        return -1;
    }
    if (!at[0])
        return 0;
    comma = strchr(at, ',');
    if (comma == NULL || slice_to_double(slice_make(at, (size_t)(comma - at)), lat) != 0 ||
        slice_to_double(slice_cstr(comma + 1), lon) != 0 || !(*lat >= -80.0 && *lat <= 80.0) ||
        !(*lon >= -180.0 && *lon <= 180.0)) {
        log_error(TE(server_log_bad_demo_center), at);
        return -1;
    }
    return 0;
}

/* --sweatbox and what goes with it (each may be empty). 0, or -1 (logged). */
typedef struct {
    const char *mode, *rating, *sessions, *aircraft, *total, *lib_mb;
} sweatbox_opts;

static int parse_sweatbox(const sweatbox_opts *o, int have_v2, int all_in_one, v2srv_config *c)
{
    int rating = 0, sessions = (int)c->sweatbox_sessions, aircraft = (int)c->sweatbox_aircraft;
    int total = (int)c->sweatbox_total, mb = (int)c->sweatbox_lib_mb, mode;
    if (strcmp(o->mode, "auto") == 0) {
        mode = V2SRV_SBX_AUTO;
    } else if (strcmp(o->mode, "on") == 0) {
        mode = V2SRV_SBX_ON;
    } else if (strcmp(o->mode, "off") == 0) {
        mode = V2SRV_SBX_OFF;
    } else {
        log_error(TE(server_log_bad_sweatbox), o->mode);
        return -1;
    }
    if (opt_int(TE(server_log_what_sweatbox_min_rating), o->rating, 1, 12, &rating) != 0 ||
        opt_int("--sweatbox-sessions", o->sessions, 1, (int)V2SRV_SBX_MAX_SESSIONS, &sessions) != 0 ||
        opt_int("--sweatbox-aircraft", o->aircraft, 1, (int)V2SRV_SBX_MAX_AIRCRAFT, &aircraft) != 0 ||
        opt_int("--sweatbox-total", o->total, 1, (int)V2SRV_SBX_MAX_TOTAL, &total) != 0 ||
        opt_int("--sweatbox-library-mb", o->lib_mb, 1, (int)V2SRV_SBX_MAX_LIB_MB, &mb) != 0)
        return -1;
    if (!have_v2 || !all_in_one) {
        if (mode == V2SRV_SBX_ON) {
            log_error(all_in_one ? TE(server_log_sweatbox_needs_v2)
                                 : TE(server_log_sweatbox_needs_all_in_one));
            return -1;
        }
        mode = V2SRV_SBX_NONE;
    }
    c->sweatbox = mode;
    c->sweatbox_min_rating = rating;
    c->sweatbox_sessions = (unsigned)sessions;
    c->sweatbox_aircraft = (unsigned)aircraft;
    c->sweatbox_total = (unsigned)total;
    c->sweatbox_lib_mb = (unsigned)mb;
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
    if (oldenv_read(e, process_env, NULL)) {
        if (*fsd_addr == NULL && e->fsd_listen != NULL) {
            *fsd_addr = e->fsd_listen;
            log_info(TE(server_older_log_listen_used), e->fsd_listen);
        }
        if (*http_addr == NULL && e->http_addr != NULL) {
            *http_addr = e->http_addr;
            log_info(TE(server_older_log_http_used), e->http_addr);
        }
        if ((*fsd_idle)[0] == '\0' && e->idle_s != NULL) {
            int s;
            if (slice_to_int(slice_cstr(e->idle_s), 1, 86400, &s) != 0) {
                log_warn(TE(server_older_log_timeout_ignored), e->idle_s);
            } else {
                *fsd_idle = s < 30 ? "30s" : e->idle_s;
                if (s < 30)
                    log_info(TE(server_older_log_timeout_raised), e->idle_s);
                else
                    log_info(TE(server_older_log_timeout_used), e->idle_s);
            }
        }
        if (*db_path == NULL && e->db[0]) {
            *db_path = e->db;
            log_info(TE(server_older_log_database_used), e->db);
        }
        if (e->unused[0])
            log_info(TE(server_older_log_not_needed), e->unused);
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
            log_error(TE(server_older_log_still_running), addrs[i]);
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
            log_warn(TE(server_older_log_converted), db_path, kept);
    } else if (!file_exists(db_path) && e->other_db) {
        log_error(TE(server_older_log_other_database));
        rc = -1;
    } else if (!file_exists(db_path) && e->db[0] && strcmp(e->db, db_path) != 0 && file_exists(e->db)) {
        migrate_opts o;
        memset(&o, 0, sizeof o);
        o.source = e->db;
        o.target = db_path;
        o.target_unnamed = 1; /* the next line says it */
        rc = old_ports_free(fsd_addr, http_addr) && migrate_run(&o, &rep) == 0 ? 1 : -1;
        if (rc == 1)
            log_warn(TE(server_older_log_brought_over), e->db, db_path);
    }
    if (rc == 1) {
        char *p = rep.p, *nl;
        buf_putc(&rep, '\0');
        for (p = rep.err ? NULL : rep.p; p != NULL && *p; p = nl) {
            nl = strchr(p, '\n');
            if (nl)
                *nl++ = '\0';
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
    const char *v2_listen = env_or("OPENFSD_V2_LISTEN", ":6810");
    const char *v2_key_opt = env_or("OPENFSD_V2_KEY", "");
    const char *v2_host = env_or("OPENFSD_V2_PUBLIC_HOST", "");
    char v2_host6[64];
    const char *notice_opt = env_or("OPENFSD_UPDATE_NOTICE", "");
    const char *edge_opt = env_or("OPENFSD_EDGE_ID", "");
    const char *v2_logins = env_or("OPENFSD_V2_LOGINS_PER_MIN", "");
    const char *v2_hs = env_or("OPENFSD_V2_HANDSHAKES_PER_S", "");
    const char *v2_max = env_or("OPENFSD_V2_MAX_SESSIONS", "");
    const char *v2_per_ip = env_or("OPENFSD_V2_MAX_PER_IP", "");
    const char *link_port_opt = env_or("OPENFSD_V2_LINK_PORT", "on");
    const char *hidden_opt = env_or("OPENFSD_V2_HIDDEN", "");
    const char *p2p_opt = env_or("OPENFSD_P2P", "off");
    const char *p2p_range = env_or("OPENFSD_P2P_RANGE_NM", "");
    const char *p2p_peers = env_or("OPENFSD_P2P_PEERS", "");
    const char *voice_opt = env_or("OPENFSD_VOICE", "on");
    const char *terrain_opt = env_or("OPENFSD_TERRAIN", "");
    const char *sunspots = env_or("OPENFSD_VOICE_SUNSPOTS", "");
    char terrain_path[1024] = "", terrain_note[1024] = "";
    const char *fp_relink = env_or("OPENFSD_FLIGHT_PLAN_RELINK", "");
    const char *metar_url = env_or("OPENFSD_METAR_URL", "");
    const char *winds_url = env_or("OPENFSD_WINDS_URL", "");
    airports_opt apts_opt = {env_or("OPENFSD_AIRPORTS", ""), env_or("OPENFSD_AIRPORTS_URL", ""), env_or("OPENFSD_AIRPORTS_FILE", "")};
    const char *demo_n = env_or("OPENFSD_DEMO_PILOTS", "");
    const char *demo_at = env_or("OPENFSD_DEMO_CENTER", "");
    sweatbox_opts sbx_opt = {
        env_or("OPENFSD_SWEATBOX", "auto"), env_or("OPENFSD_SWEATBOX_MIN_RATING", ""),
        env_or("OPENFSD_SWEATBOX_SESSIONS", ""), env_or("OPENFSD_SWEATBOX_AIRCRAFT", ""),
        env_or("OPENFSD_SWEATBOX_TOTAL", ""), env_or("OPENFSD_SWEATBOX_LIBRARY_MB", "")
    };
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
    const char *quiet_opt = env_or("OPENFSD_RESTART_QUIET", "");
    const char *ov_lag = env_or("OPENFSD_OVERLOAD_LOOP_LAG_MS", "");
    const char *ov_store = env_or("OPENFSD_OVERLOAD_STORE_MS", "");
    const char *ov_queue = env_or("OPENFSD_OVERLOAD_QUEUE", "");
    const char *ov_backlog = env_or("OPENFSD_OVERLOAD_BACKLOG_MB", "");
    const char *ov_shed = env_or("OPENFSD_OVERLOAD_SHED", "");
    const char *auth_queue_opt = env_or("OPENFSD_AUTH_QUEUE", "");
    int auth_queue = (int)FSD_AUTH_QUEUE_DEFAULT;
    jobgate *auth_gate = NULL;
    pwguard *guard = NULL;
    overload_ctx ovc;
    int lim, grace_ms = 5000, quiet_s = 120, away = 0, sessions = 0, keep = 12, queue = -1, backlog_mb = -1;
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
    winds *wn = NULL;
    airports *ap = NULL;
    health *hl = NULL;
    backup_sched *bk = NULL;
    auth a;
    motd_ctx mc;
    notice_ctx nc;
    app_plans plans;
    fsd_config fc;
    health_config hc_cfg;
    long long last_status;
    parts pt;
    cluster_flags cf;
    roles_opts ro;
    int hidden = 1;
    roles *rl = NULL;
    group *grp = NULL;
    int cluster_role = 0;
    config_watch cw;
    handing ho;
    dns_opts dns;

    memset(&dns, 0, sizeof dns);
    dns.program = env_or("OPENFSD_DNS", "");
    dns.ttl = env_or("OPENFSD_DNS_TTL", "");
    memset(&ho, 0, sizeof ho);
    ho.dns = &dns;
    ho.opt = env_or("OPENFSD_HANDOFF", "");
    ho.from = env_or("OPENFSD_TAKE_OVER", "");
    ho.as = env_or("OPENFSD_TAKE_OVER_AS", "");
    a.mem = NULL;
    a.pace = NULL;
    cluster_flags_env(&cf);
    roles_opts_env(&ro);
    mutex_init(&cw.mu);
    cw.dirty = cw.killed = 0;
    cw.l = NULL;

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
        } else if (val && strcmp(arg, "--v2-link-port") == 0) {
            link_port_opt = val;
            i++;
        } else if (val && strcmp(arg, "--v2-hidden") == 0) {
            hidden_opt = val;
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
        } else if (val && strcmp(arg, "--handoff") == 0) {
            ho.opt = val;
            i++;
        } else if (val && strcmp(arg, "--take-over") == 0) {
            ho.from = val;
            i++;
        } else if (val && strcmp(arg, "--take-over-as") == 0) {
            ho.as = val;
            i++;
        } else if (val && strcmp(arg, "--dns") == 0) {
            dns.program = val;
            i++;
        } else if (val && strcmp(arg, "--dns-ttl") == 0) {
            dns.ttl = val;
            i++;
        } else if (val && strcmp(arg, "--p2p") == 0) {
            p2p_opt = val;
            i++;
        } else if (val && strcmp(arg, "--voice") == 0) {
            voice_opt = val;
            i++;
        } else if (val && strcmp(arg, "--terrain") == 0) {
            terrain_opt = val;
            i++;
        } else if (val && strcmp(arg, "--voice-sunspots") == 0) {
            sunspots = val;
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
        } else if (val && strcmp(arg, "--winds-url") == 0) {
            winds_url = val;
            i++;
        } else if (strcmp(arg, "--airports-licence") == 0) {
            /* what --airports accept-gpl-2.0 accepts; openfsdctl shows it */
            slice text = airports_licence();
            (void)fwrite(text.p, 1, text.n, stdout);
            return 0;
        } else if (val && strcmp(arg, "--airports") == 0) {
            apts_opt.mode = val;
            i++;
        } else if (val && strcmp(arg, "--airports-url") == 0) {
            apts_opt.url = val;
            i++;
        } else if (val && strcmp(arg, "--airports-file") == 0) {
            apts_opt.file = val;
            i++;
        } else if (val && strcmp(arg, "--demo-pilots") == 0) {
            demo_n = val;
            i++;
        } else if (val && strcmp(arg, "--demo-center") == 0) {
            demo_at = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox") == 0) {
            sbx_opt.mode = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox-min-rating") == 0) {
            sbx_opt.rating = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox-sessions") == 0) {
            sbx_opt.sessions = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox-aircraft") == 0) {
            sbx_opt.aircraft = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox-total") == 0) {
            sbx_opt.total = val;
            i++;
        } else if (val && strcmp(arg, "--sweatbox-library-mb") == 0) {
            sbx_opt.lib_mb = val;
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
        } else if (val && strcmp(arg, "--restart-quiet") == 0) {
            quiet_opt = val;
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
        say(stdout, TE(server_log_no_log_file), log_file);
        return 1;
    }
    log_info(TE(server_log_starting), OPENFSD_VERSION);
    use_oldenv(&old_env, &fsd_addr, &http_addr, &db_path, &fsd_idle);

    /* Operations settings, checked before anything starts. */
    health_config_defaults(&hc_cfg);
    if (opt_int(TE(server_log_what_shutdown_grace), grace_opt, 0, 600000, &grace_ms) != 0 ||
        opt_int(TE(server_log_what_restart_quiet), quiet_opt, 0, 600, &quiet_s) != 0 ||
        opt_int(TE(server_log_what_loop_lag), ov_lag, 0, 600000, &hc_cfg.loop_lag_ms) != 0 ||
        opt_int(TE(server_log_what_store_deadline), ov_store, 0, 600000, &hc_cfg.store_ms) != 0 ||
        opt_int(TE(server_log_what_worker_queue), ov_queue, 0, 1000000, &queue) != 0 ||
        opt_int(TE(server_log_what_backlog), ov_backlog, 0, 1000000, &backlog_mb) != 0 ||
        opt_int(TE(server_log_what_backup_keep), backup_keep, 1, 100000, &keep) != 0 ||
        opt_int(TE(server_log_what_auth_queue), auth_queue_opt, 0, 100000, &auth_queue) != 0 ||
        opt_int(TE(server_log_what_edge_id), edge_opt, 1, 65535, &edge_id) != 0)
        return 2;
    if (roles_check(&ro) != 0)
        return 2;
    if (v2_host[0] == '[' && strlen(v2_host) - 1u <= sizeof v2_host6 && v2_host[strlen(v2_host) - 1u] == ']') {
        memcpy(v2_host6, v2_host + 1, strlen(v2_host) - 2u); /* an IPv6 address as it stands in a link */
        v2_host6[strlen(v2_host) - 2u] = '\0';
        v2_host = v2_host6;
    }
    /* In a network the servers of the release before may still connect without a knock. */
    hidden = hidden_opt[0] ? strcmp(hidden_opt, "on") == 0 : ro.role == ROLE_ALL && ro.edge_keys[0] == '\0' &&
                                                                 !cluster_enabled(&cf);
    if (hidden_opt[0] && !hidden && strcmp(hidden_opt, "off") != 0) {
        log_error(TE(server_log_bad_v2_hidden), hidden_opt);
        goto out;
    }
    ro.hidden = hidden;
    if (ro.role != ROLE_ALL && (!v2_listen[0] || strcmp(v2_listen, "off") == 0)) {
        log_error(TE(server_log_role_needs_v2), ro.role_text);
        return 2;
    }
    if (check_dns(&dns, v2_host, v2_listen, ro.role == ROLE_RELAY) != 0)
        return 2;
    if (parse_demo(demo_n, demo_at, &demo_pilots, &demo_lat, &demo_lon) != 0)
        return 2;
    if (demo_pilots > 0 && (ro.role != ROLE_ALL || !v2_listen[0] || strcmp(v2_listen, "off") == 0)) {
        log_error(TE(server_log_demo_needs_all_in_one));
        return 2;
    }
    {
        v2srv_config probe;
        v2srv_config_defaults(&probe);
        if (parse_sweatbox(&sbx_opt, v2_listen[0] && strcmp(v2_listen, "off") != 0, ro.role == ROLE_ALL, &probe) != 0)
            return 2;
    }
    if (winds_url[0] && strcmp(winds_url, "off") != 0 && winds_url_problem(winds_url) != NULL) {
        log_error(TE(server_log_bad_winds_url), winds_url_problem(winds_url), WINDS_URL_DEFAULT);
        return 2;
    }
    if (check_airports(&apts_opt) != 0)
        return 2;
    if (metar_url[0] && strcmp(metar_url, "off") != 0 && metar_url_problem(metar_url) != NULL) {
        log_error(TE(server_log_bad_metar_url), metar_url_problem(metar_url), METAR_URL_DEFAULT);
        return 2;
    }
    if (queue >= 0)
        hc_cfg.worker_queue = (unsigned)queue;
    if (backlog_mb >= 0)
        hc_cfg.backlog_bytes = (size_t)backlog_mb * 1024u * 1024u;
    if (ov_shed[0]) {
        if (strcmp(ov_shed, "on") != 0 && strcmp(ov_shed, "off") != 0) {
            log_error(TE(server_log_bad_overload_shed), ov_shed);
            return 2;
        }
        hc_cfg.shed = ov_shed[1] == 'n';
    }
    if (fp_relink[0] && (parse_duration(fp_relink, &relink_s) != 0 || relink_s < 60)) {
        log_error(TE(server_log_bad_flight_plan_relink), fp_relink);
        return 2;
    }
    if (fsd_idle[0] && (parse_duration(fsd_idle, &idle_s) != 0 || idle_s < 30 || idle_s > 86400)) {
        log_error(TE(server_log_bad_fsd_idle_timeout), fsd_idle);
        return 2;
    }
    if (backup_interval[0] && parse_duration(backup_interval, &interval_s) != 0) {
        log_error(TE(server_log_bad_backup_interval), backup_interval);
        return 2;
    }
    if (interval_s > 0 && interval_s < 60) {
        log_error(TE(server_log_backup_interval_too_short));
        return 2;
    }
    if (interval_s < 0)
        interval_s = 6 * 3600;
    if (backup_dir[0] == '\0' && backup_interval[0] && interval_s > 0) {
        log_error(TE(server_log_backup_interval_needs_dir));
        return 2;
    }

    if (sock_global_init() != 0) {
        log_error(TE(server_log_socket_init_failed));
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#ifdef SIGUSR1
    signal(SIGUSR1, on_for_good);
#endif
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
        svc_ready(T(server_cli_service_relaying));
        rc = roles_relay_main(&ro, v2_listen, &rk, v2_host, (unsigned)edge_id, &stop_requested);
        crypto_wipe_mem(&rk, sizeof rk);
        goto out;
    }

    ho.can = ro.role == ROLE_ALL && ro.edge_keys[0] == '\0' && !cluster_enabled(&cf) && !store_spec_is_pg(db_path) &&
             strcmp(db_path, ":memory:") != 0 && v2_listen[0] && strcmp(v2_listen, "off") != 0;
    ho.file = !cluster_enabled(&cf) && !store_spec_is_pg(db_path) && strcmp(db_path, ":memory:") != 0;
    if ((i = handing_begin(&ho, db_path, v2_listen, v2_host, v2_key_opt)) != 0) {
        rc = i > 0 ? 0 : stop_requested ? 0 : 1;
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
            if (i == GROUP_EUNAVAILABLE)
                log_info(TE(server_log_no_leader_yet));
            else
                log_info(TE(server_log_group_not_reachable));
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
    if (d == NULL || (ho.taker != NULL && store_freeze_prepare(d) != 0))
        goto out;
    ho.db = d;
    log_info(TE(server_log_store), store_backend(d));
    st = settings_load(d);
    if (st == NULL || bootstrap_admin(d) != 0)
        goto out;
    a.d = d;
    a.s = st;
    a.mem = pwmem_new(0);     /* without it bcrypt runs for every check */
    a.pace = pwpace_new(NULL); /* without it one runs for nothing at each refusal */
    mc.s = st;
    if (fsd_addr == NULL) {
        char from[128];
        fsd_addr = "127.0.0.1:6809";
        if (grp == NULL && ro.role == ROLE_ALL &&
            store_config_get(d, MIGRATE_KEY_FROM, from, sizeof from) == 0) {
            fsd_addr = ":6809";
            log_info(TE(server_log_fsd_port_stays_open), from);
        }
    }

    l = loop_new();
    w = l ? workers_start(l, (unsigned)n_workers) : NULL; /* at most so many */
    if (w == NULL || loop_wakeable(l) != 0)
        goto out;
    main_loop = l;
    config_watch_loop(&cw, l);
    log_info(TE(server_log_event_loop), loop_backend());

    fsd_config_defaults(&fc);
    /* One gate for every password check: FSD logins, v2 logins, and the
     * logins edges forward to this node as their core. */
    auth_gate = jobgate_new(w, fc.auth_concurrency, (unsigned)auth_queue);
    /* And one place that says who may try a password at all. */
    guard = pwg_new_random();
    if (auth_gate == NULL || guard == NULL)
        goto out;
    pwg_set_token_form(guard, auth_looks_like_jwt);
    fc.auth_gate = auth_gate;
    fc.guard = guard;
    if (fsd_max_clients[0]) {
        if (slice_to_int(slice_cstr(fsd_max_clients), 0, 1000000, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_max_clients), fsd_max_clients);
            goto out;
        }
        fc.max_clients = (size_t)lim;
    }
    if (fsd_max_per_ip[0]) {
        if (slice_to_int(slice_cstr(fsd_max_per_ip), 0, 1000000, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_max_per_ip), fsd_max_per_ip);
            goto out;
        }
        fc.max_clients_per_ip = (size_t)lim;
    }
    if (fsd_logins[0]) {
        if (slice_to_int(slice_cstr(fsd_logins), 0, 100000, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_logins), fsd_logins);
            goto out;
        }
        fc.login_burst = (unsigned)lim;
        fc.login_per_minute = (unsigned)lim;
    }
    if (fsd_flush[0]) {
        if (slice_to_int(slice_cstr(fsd_flush), 0, 1000, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_flush), fsd_flush);
            goto out;
        }
        fc.flush_ms = lim;
    }
    if (fsd_leading[0]) {
        if (slice_to_int(slice_cstr(fsd_leading), 0, 1, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_flush_leading), fsd_leading);
            goto out;
        }
        fc.flush_leading = lim;
    }
    if (fsd_tiers[0] && fsd_tiers_parse(fsd_tiers, fc.tiers, &fc.n_tiers) != 0) {
        log_error(TE(server_log_bad_fsd_tiers), fsd_tiers);
        goto out;
    }
    if (fsd_writers[0]) {
        if (slice_to_int(slice_cstr(fsd_writers), 0, 63, &lim) != 0) {
            log_error(TE(server_log_bad_fsd_write_threads), fsd_writers);
            goto out;
        }
        fc.write_threads = lim;
    }
    if (ro.role == ROLE_EDGE || ro.role == ROLE_CORE) {
        /* Plaintext FSD logs in against the local store: not on an edge
         * (accounts are the core's) or a core (no clients). */
        if (fsd_addr[0] && strcmp(fsd_addr, "off") != 0 && strcmp(fsd_addr, "127.0.0.1:6809") != 0)
            log_warn(TE(server_log_fsd_off_with_role), ro.role_text);
        fsd_addr = "off";
    }
    fc.n_listen = 0;
    if (fsd_addr[0] && strcmp(fsd_addr, "off") != 0) {
        int n = split_addrs(fsd_addr, fsd_list, sizeof fsd_list, fc.listen_addrs,
                            sizeof fc.listen_addrs / sizeof fc.listen_addrs[0]);
        if (n < 1) {
            log_error(TE(server_log_bad_fsd_legacy), fsd_addr);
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
        log_warn(TE(server_log_plaintext_fsd), fsd_addr);

    if (v2_listen[0] && strcmp(v2_listen, "off") != 0) {
        v2srv_config vc;
        char key_path[1024];
        int created = 0;
        v2srv_config_defaults(&vc);
        if (v2_key_path(key_path, sizeof key_path, v2_key_opt, db_path,
                        grp ? (cf.dir && cf.dir[0] ? cf.dir : "cluster") : NULL) != 0) {
            log_error(TE(server_log_v2_key_path_too_long));
            goto out;
        }
        if (keys_load_or_create_static(key_path, &vc.key, &created) != 0)
            goto out;
        if (created)
            log_info(TE(server_log_v2_created_key), key_path);
        vc.listen = v2_listen;
        vc.join_host = v2_host[0] ? v2_host : NULL;
        vc.join_no_port = strcmp(link_port_opt, "off") == 0;
        if (!vc.join_no_port && strcmp(link_port_opt, "on") != 0) {
            log_error(TE(server_log_bad_link_port), link_port_opt);
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        vc.hidden = hidden;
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
        if (dns.path[0] && quiet_s * 1000 > vc.held_ms) /* some have to hear of a new address first */
            vc.held_ms = quiet_s * 1000;
        vc.fp_relink_s = (uint32_t)relink_s;
        vc.auth_gate = auth_gate;
        vc.guard = guard;
        vc.auth_queue = (unsigned)auth_queue;
        vc.rest = ro.role == ROLE_ALL && grp == NULL;
        if (v2_logins[0]) {
            if (slice_to_int(slice_cstr(v2_logins), 0, 100000, &lim) != 0) {
                log_error(TE(server_log_bad_v2_logins), v2_logins);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.login_burst = (unsigned)lim;
        }
        if (v2_max[0]) {
            if (slice_to_int(slice_cstr(v2_max), 0, 10000000, &lim) != 0) {
                log_error(TE(server_log_bad_v2_max_sessions), v2_max);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.max_sessions = (size_t)lim;
        }
        if (v2_per_ip[0]) {
            if (slice_to_int(slice_cstr(v2_per_ip), 0, 1000000, &lim) != 0) {
                log_error(TE(server_log_bad_v2_max_per_ip), v2_per_ip);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.max_per_ip = (size_t)lim;
            vc.max_per_account = 0; /* the number they gave is the limit */
        }
        if (v2_hs[0]) {
            if (slice_to_int(slice_cstr(v2_hs), 0, 1000000, &lim) != 0) {
                log_error(TE(server_log_bad_v2_handshakes), v2_hs);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.handshakes_per_s = (double)lim;
        }
        if (strcmp(p2p_opt, "on") == 0 || strcmp(p2p_opt, "off") == 0) {
            vc.p2p = strcmp(p2p_opt, "on") == 0;
        } else {
            log_error(TE(server_log_bad_p2p), p2p_opt);
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        if (strcmp(voice_opt, "on") == 0 || strcmp(voice_opt, "off") == 0) {
            vc.voice = strcmp(voice_opt, "on") == 0;
        } else {
            log_error(TE(server_log_bad_voice), voice_opt);
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        if (sunspots[0]) {
            if (slice_to_int(slice_cstr(sunspots), 0, 200, &lim) != 0) {
                log_error(TE(server_log_bad_voice_sunspots), sunspots);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.voice_sunspots = (double)lim;
        }
        if (vc.voice) {
            find_terrain(terrain_opt, db_path, terrain_path, sizeof terrain_path);
            vc.terrain = terrain_path[0] ? terrain_path : NULL;
            find_terrain_note(db_path, grp ? (cf.dir && cf.dir[0] ? cf.dir : "cluster") : NULL, terrain_note, sizeof terrain_note);
            vc.terrain_note = terrain_note[0] ? terrain_note : NULL;
        }
        if (p2p_range[0]) {
            double nm;
            if (slice_to_double(slice_cstr(p2p_range), &nm) != 0 || !(nm >= 0.5 && nm <= 50.0)) {
                log_error(TE(server_log_bad_p2p_range), p2p_range);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.p2p_range_nm = nm;
        }
        if (p2p_peers[0]) {
            if (slice_to_int(slice_cstr(p2p_peers), 1, 16, &lim) != 0) {
                log_error(TE(server_log_bad_p2p_peers), p2p_peers);
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.p2p_peer_cap = (unsigned)lim;
        }
        vc.demo_pilots = (unsigned)demo_pilots;
        vc.demo_lat = demo_lat;
        vc.demo_lon = demo_lon;
        if (parse_sweatbox(&sbx_opt, 1, ro.role == ROLE_ALL, &vc) != 0) { /* checked at the start already */
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        if ((vc.sweatbox == V2SRV_SBX_AUTO || vc.sweatbox == V2SRV_SBX_ON) && strcmp(winds_url, "off") != 0) {
            wn = start_winds(l, winds_url, db_path, grp ? (cf.dir && cf.dir[0] ? cf.dir : "cluster") : NULL);
            if (wn == NULL) {
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.winds = winds_get;
            vc.winds_ctx = wn;
        }
        if (vc.sweatbox == V2SRV_SBX_AUTO || vc.sweatbox == V2SRV_SBX_ON) {
            ap = start_airports(l, w, d, &apts_opt, db_path, grp ? (cf.dir && cf.dir[0] ? cf.dir : "cluster") : NULL);
            if (ap == NULL) {
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            vc.apts_state = airports_state;
            vc.apts_index = airports_index;
            vc.apts_index_done = airports_index_done;
            vc.apts_text = airports_text;
            vc.apts_ctx = ap;
        }
        if (!grp && ro.role == ROLE_ALL) {
            handoff_giver_config gc;
            memset(&gc, 0, sizeof gc);
            gc.on = strcmp(ho.opt, "on") == 0;
            gc.can = ho.can;
            gc.quiet_s = (unsigned)quiet_s;
            gc.db = d;
            gc.db_path = db_path;
            memcpy(gc.pub, vc.key.pub, sizeof gc.pub);
            gc.edge_id = vc.edge_id;
            ho.giver = handoff_giver_new(&gc);
            if (ho.giver == NULL) {
                crypto_wipe_mem(&vc.key, sizeof vc.key);
                goto out;
            }
            handoff_giver_hooks(ho.giver, &vc.handoff);
            vc.hold = ho.taker != NULL;
        }
        rl = roles_new(&ro, &vc, d, w, grp, auth_fsd_callback, &a);
        if (rl == NULL) {
            crypto_wipe_mem(&vc.key, sizeof vc.key);
            goto out;
        }
        v2 = v2srv_start(&vc, l, w, fsd);
        crypto_wipe_mem(&vc.key, sizeof vc.key);
        if (v2 == NULL || roles_attach(rl, v2) != 0)
            goto out;
        if (ho.giver != NULL)
            handoff_giver_attach(ho.giver, v2);
        if (dns.path[0]) {
            dnsname_config dc;
            memset(&dc, 0, sizeof dc);
            dc.program = dns.path;
            dc.name = v2_host;
            dc.kind = dns.kind;
            dc.port = v2srv_port(v2);
            dc.ttl_s = dns.ttl_s;
            ho.name = dnsname_new(l, &dc);
            if (ho.name == NULL)
                goto out;
            log_info(TE(server_dns_log_starts), dns.path, v2_host);
        }
        if (ho.file && ho.taker == NULL) {
            buf killed;
            buf_init(&killed, 1u << 16);
            handoff_killed(db_path, &killed);
            v2srv_open(v2, buf_slice(&killed));
            buf_free(&killed);
        }
        /* A server on its own, with its database in a file. */
        sessions = roles_alone(rl) && grp == NULL && !store_spec_is_pg(db_path);
        if (sessions && ho.taker == NULL)
            sessions_load(v2, db_path);
        if (ho.taker != NULL)
            fsd_set_login_shed(fsd, 1);
        /* The join link is what users paste into their client: always shown. */
        log_msg(log_get_level() > LOG_WARN ? LOG_ERROR : LOG_WARN, TE(server_log_join_link), v2srv_join_link(v2));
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
    if (ho.taker != NULL) {
        hc_cfg.roles_ready = handoff_taker_ready_cb;
        hc_cfg.roles_ctx = ho.taker;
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
            log_error(TE(server_log_bad_backup_dir), backup_dir);
            goto out;
        }
        log_info(TE(server_log_backups_of_node), interval_s, backup_dir, keep);
    } else if (backup_dir[0] && interval_s > 0 && strcmp(store_backend(d), "sqlite") != 0) {
        log_warn(TE(server_log_backups_need_sqlite));
    } else if (backup_dir[0] && interval_s > 0) {
        backup_config bc;
        bc.dir = backup_dir;
        bc.interval_s = interval_s;
        bc.keep = keep;
        bk = backup_new(&bc, d, w);
        if (bk == NULL) {
            log_error(TE(server_log_bad_backup_dir), backup_dir);
            goto out;
        }
        log_info(TE(server_log_backups), interval_s, backup_dir, keep);
    }

    /* What this server writes to begin with is written. Until it is the server,
     * the website must not confirm anything: it would be lost with this copy. */
    if (ho.taker != NULL && store_hold(d) != 0)
        goto out;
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
        deps.guard = guard;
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
        if (wn) {
            deps.winds_metrics = winds_metrics_cb;
            deps.winds_ctx = wn;
        }
        deps.airports = ap;
        deps.v2 = v2;
        deps.fsd_plaintext_public = fsd_public;
        deps.fp_relink_s = ro.role == ROLE_EDGE ? 0 : relink_s;
        wb = web_new(&deps);
        if (wb == NULL)
            goto out;
        http_config_defaults(&hc);
        hc.listen_addr = http_addr;
        hc.handler = web_handle;
        hc.body_max = web_body_max;
        hc.ctx = wb;
        /* Exempt the reverse proxy from the per-address connection cap. */
        hc.trusted_proxy = trusted_proxy[0] ? trusted_proxy : NULL;
        http = http_start(&hc, l, NULL);
        if (http == NULL)
            goto out;
        web_set_http(wb, http);
    }

    memset(&pt, 0, sizeof pt);
    pt.l = l;
    pt.w = w;
    pt.fsd = fsd;
    pt.v2 = v2;
    pt.mt = mt;
    pt.wn = wn;
    pt.ap = ap;
    pt.dn = ho.name;
    pt.http = http;
    pt.wb = wb;
    pt.bk = bk;
    pt.guard = guard;
    pt.hl = hl;
    pt.may_sleep = ro.role == ROLE_ALL && grp == NULL;
    svc_ready(T(server_cli_service_listening));
    if (ho.taker != NULL)
        handoff_taker_ready(ho.taker);
    pt.last_ms = last_status = loop_now_ms();
    while (!force_stop) {
        long long now;
        int wait;
        (void)loop_look(l);
        now = loop_time_ms(l);
        if (stop_requested && !draining) {
            /* Graceful: not ready at once, no new connections, tell the
             * clients, let their queues drain, then close everything. */
            draining = 1;
            drain_start = now;
            drain_deadline = now + grace_ms;
            log_info(TE(server_log_draining), grace_ms);
            svc_stopping(T(server_cli_service_draining));
            health_set_draining(hl, 1);
            backup_cancel(bk);
            fsd_drain(fsd, TR(server_notice_shutting_down));
            roles_drain(rl); /* clients move to other edges, where there are any */
            away = v2 != NULL && quiet_s > 0 && !for_good && roles_to_move(rl) == 0;
            if (away) /* they show nothing, and wait for the next one */
                v2srv_away(v2, V2_AWAY_RESTART, (unsigned)quiet_s, (unsigned)quiet_s + 180u);
            if (away && grace_ms < AWAY_LEAST_MS) /* also when nobody is to be waited for: it has to go out */
                drain_deadline = now + AWAY_LEAST_MS;
            v2srv_drain(v2, TR(server_notice_shutting_down));
        }
        if (draining &&
            ((fsd_connections(fsd) == 0 && !backup_busy(bk) && roles_to_move(rl) == 0 &&
              (!away || now >= drain_start + AWAY_MS || v2srv_away_done(v2))) || now >= drain_deadline))
            break;
        look_around(&pt, now, draining || handing_busy(&ho));
        wait = wait_ms(&pt, now);
        if (draining && wait > 20)
            wait = 20;
        if (loop_run_once(l, handoff_giver_wait_ms(ho.giver, handoff_taker_wait_ms(ho.taker, wait))) < 0) {
            log_error(TE(server_log_event_loop_failed));
            goto out;
        }
        now = loop_time_ms(l);
        /* in every pass */
        health_poll(hl, now);
        if (!pt.empty)
            (void)svc_watchdog(now);
        v2srv_watchers(v2, wb ? web_watchers(wb) : 0);
        if (grp != NULL && config_watch_take(&cw, &cw.killed))
            v2srv_config_changed(v2, V2SRV_KILLED_ROWS);
        v2srv_service(v2);
        if (v2 && handing_turn(&ho, v2, fsd, hl, now))
            break;
        dnsname_tick(ho.name, now, !draining && !handing_busy(&ho), v2srv_fell_silent(v2));
        fsd_server_flush(fsd);
        if (http)
            http_flush(http);
        threads_tick(&pt, now);
        /* every second */
        if (now - pt.last_ms >= 1000 && (!pt.empty || now >= pt.due_ms)) {
            health_load load;
            workers_stats ws;
            fsd_stats fs;
            unsigned was = loop_part(l, LOOP_T_FSD);
            pt.last_ms = now;
            fsd_server_tick(fsd);
            (void)loop_part(l, LOOP_T_WEB);
            if (http) {
                http_tick(http);
                web_tick(wb);
            }
            (void)loop_part(l, was);
            workers_get_stats(w, &ws);
            fsd_get_stats(fsd, &fs);
            load.worker_queue = ws.queued;
            load.backlog_bytes = fs.backlog_bytes;
            load.connections = fs.connections;
            load.max_connections = fs.max_clients;
            health_tick(hl, now, &load);
            if (!draining)
                backup_tick(bk, now);
            if (config_watch_take(&cw, &cw.dirty)) {
                settings_reload(st);
                v2srv_config_changed(v2, "sweatbox.");
                airports_reload(ap); /* an administrator on another server accepted the licence, or took it back */
            }
            if (!pt.empty && now - last_status >= 10000) {
                last_status = now;
                put_status(fsd, hl);
            }
        }
    }
    if (draining)
        log_info(TE(server_log_drained), loop_now_ms() - drain_start, (unsigned long)fsd_connections(fsd));
    if (away && sessions && !handoff_giver_committed(ho.giver)) /* or they are another server's now */
        sessions_save(v2, db_path);
    log_info(TE(server_log_shutting_down));
    rc = 0;

out:
    if (ho.giver != NULL)
        handoff_giver_stop(ho.giver); /* the workers may wait for a store that stands still */
    /* Order matters: close HTTP clients, drain jobs (their completions may
     * still use FSD, health and backups), then FSD, then storage. */
    http_stop(http);
    backup_cancel(bk);
    jobgate_stop(auth_gate); /* password checks not started yet are dropped, not run */
    web_stop(wb);
    pwpace_stop(a.pace);
    metar_stop(mt); /* before the servers: whoever waits for weather is answered */
    winds_stop(wn);
    airports_stop(ap);
    dnsname_stop(ho.name);
    if (w)
        workers_stop(w);
    roles_stop(rl); /* its links ride on the v2 server's endpoint */
    handoff_giver_close(ho.giver); /* and so do this one's */
    v2srv_stop(v2); /* after the workers: their completions may still use it */
    handoff_giver_free(ho.giver);
    roles_free(rl);
    health_free(hl);
    backup_free(bk);
    web_free(wb);
    if (fsd)
        fsd_server_stop(fsd);
    metar_free(mt);
    winds_free(wn);
    dnsname_free(ho.name);
    airports_free(ap); /* after the v2 server, which may hold a list of it */
    jobgate_free(auth_gate);
    pwg_free(guard);
    main_loop = NULL;
    config_watch_loop(&cw, NULL);
    if (l)
        loop_free(l);
    settings_free(st);
    pwmem_free(a.mem);
    pwpace_free(a.pace);
    if (grp)
        group_stop(grp); /* owns its store */
    else
        store_close(d);
    handoff_taker_free(ho.taker);
    mutex_destroy(&cw.mu);
    if (ho.moved && rc == 0 && !stop_requested)
        rc = redirect_main(db_path, v2_listen, v2_key_opt, (unsigned)edge_id, hidden);
    if (ho.again && rc == 0 && !stop_requested)
        rc = RC_AGAIN;
    sock_global_cleanup();
    if (rc == RC_AGAIN)
        return rc;
    if (rc == 0)
        log_info(TE(server_log_stopped));
    svc_shutdown(rc);
    return rc;
}

/* A server that took over a copy which came to nothing starts anew. */
static int server_loop(int argc, char **argv)
{
    int rc;
    while ((rc = server_main(argc, argv)) == RC_AGAIN)
        thread_sleep_ms(500);
    return rc;
}

int main(int argc, char **argv)
{
    int i;
    text_lang_set(text_lang_env()); /* for who types a command; the server speaks to each user in their own */
    if (argc > 1 && strcmp(argv[1], "migrate") == 0)
        return migrate_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "backup") == 0)
        return backup_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "cluster") == 0)
        return cluster_main(argc - 1, argv + 1);
    if (argc > 1 && strcmp(argv[1], "link") == 0) { /* removed: say what to use instead */
        say(stderr, "%s", T(server_cli_link_removed));
        return 2;
    }
    if (argc > 1 && strcmp(argv[1], "serve") == 0) {
        /* `openfsd serve ...` is the server, as with no command */
        argv[1] = argv[0];
        argc--;
        argv++;
    }
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--service") == 0) {
            int rc = svc_run_service(server_loop, request_stop, argc, argv);
            if (rc == -1 && !svc_active()) {
                say(stderr, "%s", T(server_cli_not_a_service));
                return 2;
            }
            return rc;
        }
    }
    return server_loop(argc, argv);
}
