/* openfsd: one process, one event loop. FSD on :6809, web on :8000, SQLite. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/migrate.h"
#include "app/settings.h"
#include "core/log.h"
#include "db/db.h"
#include "fsd/server.h"
#include "http/http.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"
#include "web/web.h"

#ifndef OPENFSD_VERSION
#define OPENFSD_VERSION "dev"
#endif

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void usage(FILE *out)
{
    fputs("usage: openfsd [options]\n"
          "  --fsd ADDR        FSD listen address (default :6809; env OPENFSD_FSD_ADDR)\n"
          "  --http ADDR       web listen address, empty to disable (default :8000; env OPENFSD_HTTP_ADDR)\n"
          "  --trusted-proxy IP  reverse proxy whose X-Forwarded-For is believed for rate limits\n"
          "                    (env OPENFSD_TRUSTED_PROXY)\n"
          "  --db PATH         SQLite database (default openfsd.db; env OPENFSD_DB)\n"
          "  --workers N       worker threads for bcrypt/SQLite (default 4)\n"
          "  --fsd-max-clients N      FSD connections in total (default 1024; env OPENFSD_FSD_MAX_CLIENTS)\n"
          "  --fsd-max-per-ip N       FSD connections per address, IPv6 per /64 (default 16;\n"
          "                           env OPENFSD_FSD_MAX_PER_IP). Raise for shared NAT at events.\n"
          "  --fsd-logins-per-min N   FSD login attempts per address per minute, also the burst\n"
          "                           (default 10; env OPENFSD_FSD_LOGINS_PER_MIN)\n"
          "  Limits accept 0 to disable.\n"
          "  --fsd-flush-ms N         relayed positions and broadcasts wait up to N ms to share a\n"
          "                           write per client; 0 writes at once (default 10; env\n"
          "                           OPENFSD_FSD_FLUSH_MS)\n"
          "  --fsd-write-threads N    threads that share socket writes with the event loop\n"
          "                           (default: one per CPU beyond the first, at most 7;\n"
          "                           0 = the loop writes alone; env OPENFSD_FSD_WRITE_THREADS)\n"
          "  --log-level LVL   debug|info|warn|error (default info)\n"
          "  --version, --help\n"
          "\n"
          "       openfsd migrate [--dry-run] [--password fsd|web] --db NEW.db SOURCE\n"
          "  Convert an earlier openfsd release's data into a new database. SOURCE is its\n"
          "  SQLite database (v1.0, the Go dev line, an rqlite backup) or an export made\n"
          "  by tools/legacy-export.sh (PostgreSQL, MySQL), or - for an export on stdin.\n",
          out);
}

static int migrate_main(int argc, char **argv)
{
    migrate_opts o;
    buf report;
    int i, rc;
    memset(&o, 0, sizeof o);
    log_set_level(LOG_WARN); /* the report is the output; schema steps are noise here */
    o.target = getenv("OPENFSD_DB");
    o.password = MIGRATE_PW_FSD;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(arg, "--dry-run") == 0) {
            o.dry_run = 1;
        } else if (val && strcmp(arg, "--db") == 0) {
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
    buf_init(&report, 2u << 20);
    rc = migrate_run(&o, &report);
    if (rc == 0)
        fwrite(report.p, 1, report.len, stdout);
    buf_free(&report);
    return rc == 0 ? 0 : 1;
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

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v ? v : def;
}

/* First boot: create an administrator with a random password, shown once. */
static int bootstrap_admin(db *d)
{
    int n;
    db_user u;
    char pw[32];
    if (db_user_count(d, &n) != 0)
        return -1;
    if (n > 0)
        return 0;
    memset(&u, 0, sizeof u);
    if (auth_random_string(12, pw, sizeof pw) != 0 || auth_hash_password(slice_cstr(pw), u.password_hash) != 0)
        return -1;
    u.cid = 1;
    u.network_rating = 12;
    memcpy(u.first_name, "Admin", 6);
    if (db_user_create(d, &u) != 0)
        return -1;
    /* This line is the only copy of the password (only its hash is
     * stored), so it must survive --log-level error. */
    log_msg(log_get_level() > LOG_WARN ? LOG_ERROR : LOG_WARN,
            "created administrator: CID 1, password %s (change it under Account)", pw);
    memset(pw, 0, sizeof pw);
    return 0;
}

int main(int argc, char **argv)
{
    const char *fsd_addr = env_or("OPENFSD_FSD_ADDR", ":6809");
    const char *http_addr = env_or("OPENFSD_HTTP_ADDR", ":8000");
    const char *db_path = env_or("OPENFSD_DB", "openfsd.db");
    const char *trusted_proxy = env_or("OPENFSD_TRUSTED_PROXY", "");
    const char *fsd_max_clients = env_or("OPENFSD_FSD_MAX_CLIENTS", "");
    const char *fsd_max_per_ip = env_or("OPENFSD_FSD_MAX_PER_IP", "");
    const char *fsd_logins = env_or("OPENFSD_FSD_LOGINS_PER_MIN", "");
    const char *fsd_flush = env_or("OPENFSD_FSD_FLUSH_MS", "");
    const char *fsd_writers = env_or("OPENFSD_FSD_WRITE_THREADS", "");
    int lim;
    int n_workers = 4, i, rc = 1;
    loop *l = NULL;
    workers *w = NULL;
    db *d = NULL;
    settings *st = NULL;
    fsd_server *fsd = NULL;
    http_server *http = NULL;
    web *wb = NULL;
    auth a;
    motd_ctx mc;
    fsd_config fc;
    long long last_tick;

    if (argc > 1 && strcmp(argv[1], "migrate") == 0)
        return migrate_main(argc - 1, argv + 1);

    for (i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(arg, "--version") == 0) {
            puts("openfsd " OPENFSD_VERSION);
            return 0;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (val && strcmp(arg, "--fsd") == 0) {
            fsd_addr = val;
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
        } else if (val && strcmp(arg, "--fsd-logins-per-min") == 0) {
            fsd_logins = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-flush-ms") == 0) {
            fsd_flush = val;
            i++;
        } else if (val && strcmp(arg, "--fsd-write-threads") == 0) {
            fsd_writers = val;
            i++;
        } else if (val && strcmp(arg, "--db") == 0) {
            db_path = val;
            i++;
        } else if (val && strcmp(arg, "--workers") == 0) {
            if (slice_to_int(slice_cstr(val), 1, 64, &n_workers) != 0) {
                usage(stderr);
                return 2;
            }
            i++;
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

    log_info("openfsd %s starting", OPENFSD_VERSION);
    if (sock_global_init() != 0) {
        log_error("socket init failed");
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    d = db_open(db_path);
    if (d == NULL)
        goto out;
    st = settings_load(d);
    if (st == NULL || bootstrap_admin(d) != 0)
        goto out;
    a.d = d;
    a.s = st;
    mc.s = st;

    l = loop_new();
    w = l ? workers_start(l, (unsigned)n_workers) : NULL;
    if (w == NULL)
        goto out;
    log_info("net: event loop uses %s", loop_backend());

    fsd_config_defaults(&fc);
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
    if (fsd_writers[0]) {
        if (slice_to_int(slice_cstr(fsd_writers), 0, 63, &lim) != 0) {
            log_error("bad FSD write thread count: %s", fsd_writers);
            goto out;
        }
        fc.write_threads = lim;
    }
    fc.listen_addrs[0] = fsd_addr;
    fc.n_listen = 1;
    fc.server_version = "openfsd " OPENFSD_VERSION;
    fc.auth = auth_fsd_callback;
    fc.auth_ctx = &a;
    fc.motd = motd;
    fc.motd_ctx = &mc;
    fsd = fsd_server_start(&fc, l, w, NULL);
    if (fsd == NULL)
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
        deps.version = OPENFSD_VERSION;
        deps.trusted_proxy = trusted_proxy[0] ? trusted_proxy : NULL;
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

    last_tick = loop_now_ms();
    while (!stop_requested) {
        long long now;
        if (loop_run_once(l, fsd_server_wait_ms(fsd, 250)) < 0) {
            log_error("event loop failed");
            goto out;
        }
        fsd_server_flush(fsd);
        if (http)
            http_flush(http);
        now = loop_now_ms();
        if (now - last_tick >= 1000) {
            last_tick = now;
            fsd_server_tick(fsd);
            if (http) {
                http_tick(http);
                web_tick(wb);
            }
        }
    }
    log_info("shutting down");
    rc = 0;

out:
    /* Order matters: close HTTP clients, drain jobs (their completions may
     * still use FSD), then FSD, then storage. */
    http_stop(http);
    if (w)
        workers_stop(w);
    web_free(wb);
    if (fsd)
        fsd_server_stop(fsd);
    if (l)
        loop_free(l);
    settings_free(st);
    db_close(d);
    sock_global_cleanup();
    return rc;
}
