/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Scheduled backups of the SQLite store into a directory, with retention.
 * The scheduler runs on the loop thread; every copy, listing and deletion
 * runs on a worker, so the loop never waits on the disk.
 *
 * Backups are named openfsd-YYYYMMDDTHHMMSSZ.db (UTC), so names sort by
 * time. Each is written as NAME.tmp, checked, then renamed: a file with the
 * final name is always a complete database. The newest `keep` are kept.
 * The schedule survives restarts: a backup is taken when the newest one in
 * the directory is older than the interval (checked every minute while
 * somebody is on the server, else when the newest one has that age).
 */
#ifndef OPENFSD_OPS_BACKUP_H
#define OPENFSD_OPS_BACKUP_H

#include "store/store.h"
#include "net/workers.h"

#define BACKUP_PREFIX "openfsd-"
#define BACKUP_SUFFIX ".db"

typedef struct {
    const char *dir;        /* where backups go (created if missing) */
    long long interval_s;   /* at least 60 */
    int keep;               /* newest backups kept, at least 1 */
} backup_config;

typedef struct backup_sched backup_sched;

backup_sched *backup_new(const backup_config *cfg, store *d, workers *w);
/* Once a second (loop thread). Starts a check or a backup when due. */
void backup_tick(backup_sched *b, long long now_ms);
/* How long the loop may sleep before backup_tick has a backup to take, at
 * most max_ms: with nobody on the server it does not look every minute. */
int backup_wait_ms(const backup_sched *b, long long now_ms, int max_ms);
/* A backup (or its check) is running on a worker. */
int backup_busy(const backup_sched *b);
/* Ask a running backup to stop between steps, and start no more. */
void backup_cancel(backup_sched *b);
/* After workers_stop. NULL is fine. */
void backup_free(backup_sched *b);

typedef struct {
    unsigned long long ok, failed;
    long long last_ok_unix;     /* 0 = none since start */
    double last_seconds;        /* duration of the last successful backup */
    long long last_bytes;
    int running;
} backup_stats;

void backup_get_stats(const backup_sched *b, backup_stats *out);

/* 1 if name is a finished backup's file name. */
int backup_name_ok(const char *name);

#endif
