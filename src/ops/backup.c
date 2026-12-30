/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "ops/backup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/thread.h"
#include "db/backup.h"
#include "net/fs.h"
#include "text/server.h"

#define CHECK_EVERY_MS 60000LL    /* how often to look whether one is due */
#define RETRY_AFTER_MS 300000LL   /* after a failure */
#define MAX_LISTED 4096
#define NAME_LEN 27               /* openfsd-YYYYMMDDTHHMMSSZ.db */
#define PATH_MAX_LEN 4096

typedef struct backup_job backup_job;
struct backup_job {
    job base; /* must stay first */
    backup_sched *sched;      /* loop thread only (done) */
    /* in: copied at submit, read on the worker */
    store *d;
    char dir[PATH_MAX_LEN];
    char due_before[NAME_LEN + 1]; /* back up unless a backup at least this new exists */
    long long now_unix;
    int keep;
    /* shared */
    mutex_t mu;
    int cancel;
    /* out: written on the worker, read in done */
    int skipped;              /* a recent enough backup exists */
    int rc;                   /* 0, DB_BACKUP_CANCELLED or -1 */
    char name[NAME_LEN + 1];
    char err[256];
    long long bytes;
    double seconds;
    int removed;
};

struct backup_sched {
    backup_config cfg;
    char dir[PATH_MAX_LEN];
    store *d;
    workers *w;
    backup_job *running;
    long long next_ms;        /* the next look */
    long long due_ms;         /* the next one that will find a backup due */
    int cancelled;
    backup_stats st;
};

int backup_name_ok(const char *n)
{
    size_t i;
    if (strlen(n) != NAME_LEN || strncmp(n, BACKUP_PREFIX, 8) != 0 || strcmp(n + 24, BACKUP_SUFFIX) != 0)
        return 0;
    for (i = 8; i < 24; i++) {
        char c = n[i];
        if (i == 16 ? c != 'T' : i == 23 ? c != 'Z' : (c < '0' || c > '9'))
            return 0;
    }
    return 1;
}

static void stamp_name(long long unix_s, char out[NAME_LEN + 1])
{
    char st[17];
    fs_utc_stamp(unix_s, st);
    memcpy(out, BACKUP_PREFIX, 8);
    memcpy(out + 8, st, 16);
    memcpy(out + 24, BACKUP_SUFFIX, 4);
}

/* The time in such a name. */
static long long stamp_unix(const char *name)
{
    static const int len[6] = {4, 2, 2, 2, 2, 2};
    const char *p = name + 8;
    long long y, era, days;
    int f[6], i, k;
    for (i = 0; i < 6; i++) {
        if (i == 3)
            p++; /* T */
        for (f[i] = 0, k = 0; k < len[i]; k++)
            f[i] = f[i] * 10 + (*p++ - '0');
    }
    y = f[0] - (f[1] <= 2);
    era = y / 400;
    y -= era * 400;
    days = era * 146097 + y * 365 + y / 4 - y / 100 + (153 * (f[1] + (f[1] > 2 ? -3 : 9)) + 2) / 5 + f[2] - 1 - 719468;
    return days * 86400 + f[3] * 3600 + f[4] * 60 + f[5];
}

static int join(char *out, size_t cap, const char *dir, const char *name)
{
    buf b;
    int ok;
    buf_init(&b, cap - 1);
    buf_puts(&b, dir);
    buf_putc(&b, '/');
    buf_puts(&b, name);
    ok = !b.err;
    if (ok) {
        memcpy(out, b.p, b.len);
        out[b.len] = '\0';
    }
    buf_free(&b);
    return ok ? 0 : -1;
}

/* ---- worker ---- */

typedef struct {
    char (*names)[NAME_LEN + 1];
    size_t n;
    char (*stale)[NAME_LEN + 5]; /* NAME.tmp left by an interrupted run */
    size_t n_stale;
} listing;

static void on_entry(void *ctx, const char *name)
{
    listing *l = ctx;
    size_t len = strlen(name);
    if (backup_name_ok(name)) {
        if (l->n < MAX_LISTED)
            memcpy(l->names[l->n++], name, NAME_LEN + 1);
    } else if (len == NAME_LEN + 4 && strcmp(name + NAME_LEN, ".tmp") == 0 && l->n_stale < 64) {
        char base[NAME_LEN + 1];
        memcpy(base, name, NAME_LEN);
        base[NAME_LEN] = '\0';
        if (backup_name_ok(base))
            memcpy(l->stale[l->n_stale++], name, NAME_LEN + 5);
    }
}

static int cmp_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static int list_backups(const char *dir, listing *l)
{
    l->n = l->n_stale = 0;
    if (fs_list_dir(dir, on_entry, l) != 0)
        return -1;
    qsort(l->names, l->n, sizeof l->names[0], cmp_name);
    return 0;
}

static int cancelled(void *ctx)
{
    backup_job *j = ctx;
    int c;
    mutex_lock(&j->mu);
    c = j->cancel;
    mutex_unlock(&j->mu);
    return c;
}

static void job_run(job *base)
{
    backup_job *j = (backup_job *)base;
    listing l;
    char path[PATH_MAX_LEN];
    size_t i;
    long long t0;
    memset(&l, 0, sizeof l);
    l.names = calloc(MAX_LISTED, sizeof *l.names);
    l.stale = calloc(64, sizeof *l.stale);
    if (l.names == NULL || l.stale == NULL) {
        j->rc = -1;
        snprintf(j->err, sizeof j->err, "%s", TE(server_backup_log_why_no_memory));
        goto out;
    }
    if (fs_mkdir(j->dir) != 0 || list_backups(j->dir, &l) != 0) {
        j->rc = -1;
        snprintf(j->err, sizeof j->err, "%s", TE(server_backup_log_why_directory));
        goto out;
    }
    for (i = 0; i < l.n_stale; i++)
        if (join(path, sizeof path, j->dir, l.stale[i]) == 0)
            remove(path);
    if (l.n > 0 && strcmp(l.names[l.n - 1], j->due_before) >= 0) {
        j->skipped = 1;
        memcpy(j->name, l.names[l.n - 1], NAME_LEN + 1);
        goto out;
    }
    stamp_name(j->now_unix, j->name);
    if (join(path, sizeof path, j->dir, j->name) != 0) {
        j->rc = -1;
        snprintf(j->err, sizeof j->err, "%s", TE(server_backup_log_why_path_too_long));
        goto out;
    }
    t0 = loop_now_us();
    j->rc = db_backup(j->d, path, cancelled, j, &j->bytes, j->err, sizeof j->err);
    j->seconds = (double)(loop_now_us() - t0) / 1e6;
    if (j->rc != 0)
        goto out;
    (void)fs_sync_dir(j->dir); /* make the rename itself durable */
    /* Retention: the newest `keep`, counting the one just written. */
    if (list_backups(j->dir, &l) == 0 && l.n > (size_t)j->keep) {
        for (i = 0; i < l.n - (size_t)j->keep; i++) {
            if (join(path, sizeof path, j->dir, l.names[i]) == 0 && remove(path) == 0)
                j->removed++;
        }
        if (j->removed)
            (void)fs_sync_dir(j->dir);
    }
out:
    free(l.names);
    free(l.stale);
}

/* ---- loop thread ---- */

/* When the newest backup, taken at unix_s, will be older than the interval. */
static long long due_after(const backup_sched *b, long long now, long long unix_s)
{
    long long left = unix_s + b->cfg.interval_s + 1 - (long long)time(NULL);
    return now + (left > 1 ? left : 1) * 1000;
}

static void job_done(job *base)
{
    backup_job *j = (backup_job *)base;
    backup_sched *b = j->sched;
    long long now = loop_now_ms();
    b->running = NULL;
    b->st.running = 0;
    if (j->skipped) {
        b->next_ms = now + CHECK_EVERY_MS;
        b->due_ms = due_after(b, now, stamp_unix(j->name));
    } else if (j->rc == 0) {
        b->st.ok++;
        b->st.last_ok_unix = j->now_unix;
        b->st.last_seconds = j->seconds;
        b->st.last_bytes = j->bytes;
        b->next_ms = now + CHECK_EVERY_MS;
        b->due_ms = due_after(b, now, j->now_unix);
        if (j->removed)
            log_info(TE(server_backup_log_wrote_and_removed), b->dir, j->name, j->bytes, j->seconds);
        else
            log_info(TE(server_backup_log_wrote), b->dir, j->name, j->bytes, j->seconds);
    } else if (j->rc == DB_BACKUP_CANCELLED) {
        log_info(TE(server_backup_log_cancelled));
    } else {
        b->st.failed++;
        b->next_ms = b->due_ms = now + RETRY_AFTER_MS;
        log_error(TE(server_backup_log_failed), j->name[0] ? j->name : b->dir, j->err, (int)(RETRY_AFTER_MS / 60000));
    }
    mutex_destroy(&j->mu);
    free(j);
}

backup_sched *backup_new(const backup_config *cfg, store *d, workers *w)
{
    backup_sched *b;
    size_t n = cfg->dir ? strlen(cfg->dir) : 0;
    if (n == 0 || n >= PATH_MAX_LEN - NAME_LEN - 8)
        return NULL;
    b = calloc(1, sizeof *b);
    if (b == NULL)
        return NULL;
    b->cfg = *cfg;
    memcpy(b->dir, cfg->dir, n + 1);
    while (n > 1 && (b->dir[n - 1] == '/' || b->dir[n - 1] == '\\'))
        b->dir[--n] = '\0';
    b->cfg.dir = b->dir;
    if (b->cfg.interval_s < 60)
        b->cfg.interval_s = 60;
    if (b->cfg.keep < 1)
        b->cfg.keep = 1;
    b->d = d;
    b->w = w;
    /* The first check waits a little, so startup is not slowed. */
    b->next_ms = b->due_ms = loop_now_ms() + 10000;
    return b;
}

int backup_wait_ms(const backup_sched *b, long long now, int max_ms)
{
    long long left;
    if (b == NULL || b->running || b->cancelled)
        return max_ms;
    left = (b->due_ms > b->next_ms ? b->due_ms : b->next_ms) - now; /* backup_tick does nothing before next_ms */
    return left <= 0 ? 0 : left < max_ms ? (int)left : max_ms;
}

void backup_tick(backup_sched *b, long long now)
{
    backup_job *j;
    long long t;
    if (b == NULL || b->running || b->cancelled || now < b->next_ms)
        return;
    j = calloc(1, sizeof *j);
    if (j == NULL)
        return;
    j->base.run = job_run;
    j->base.done = job_done;
    j->sched = b;
    j->d = b->d;
    memcpy(j->dir, b->dir, strlen(b->dir) + 1);
    t = (long long)time(NULL);
    j->now_unix = t;
    stamp_name(t - b->cfg.interval_s, j->due_before);
    j->keep = b->cfg.keep;
    mutex_init(&j->mu);
    b->running = j;
    b->st.running = 1;
    workers_submit(b->w, &j->base);
}

int backup_busy(const backup_sched *b) { return b && b->running; }

void backup_cancel(backup_sched *b)
{
    if (b == NULL)
        return;
    b->cancelled = 1;
    if (b->running) {
        mutex_lock(&b->running->mu);
        b->running->cancel = 1;
        mutex_unlock(&b->running->mu);
    }
}

void backup_free(backup_sched *b) { free(b); }

void backup_get_stats(const backup_sched *b, backup_stats *out)
{
    if (b == NULL) {
        memset(out, 0, sizeof *out);
        return;
    }
    *out = b->st;
}
