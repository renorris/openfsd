/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Write loop and verifier for storage failover drills (tests/store/failover.sh).
 *
 *   store-writer write  SPEC SCHEMA SECONDS THREADS ACKFILE
 *   store-writer verify SPEC SCHEMA ACKFILE
 *   store-writer init   SPEC SCHEMA      create the schema and tables, no rows
 *   store-writer fill   SPEC SCHEMA      a few rows in every table
 *   store-writer drop   SPEC SCHEMA      drop the schema (PG=1 builds)
 *
 * write: THREADS threads create accounts and append audit entries through
 * the store for SECONDS seconds. Every write the store acknowledged (returned
 * 0) is appended to ACKFILE as "u CID" or "a ID TARGET" and flushed at once.
 * A write that failed is counted, not recorded: it may or may not have
 * applied, and losing it breaks no promise.
 * verify: every acknowledged write must be readable. Exits 0 if none is
 * missing. SPEC is a SQLite path or a PostgreSQL URL; SCHEMA (PostgreSQL)
 * is created if missing, or "-" for the default.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "store/backend.h"
#include "store/store.h"

#define MAX_THREADS 64

typedef struct {
    store *s;
    FILE *ack;
    mutex_t *mu;
    int id;
    time_t until;
    long ok, failed;
} writer;

static void ack_line(writer *w, const char *line)
{
    mutex_lock(w->mu);
    fputs(line, w->ack);
    fflush(w->ack);
    mutex_unlock(w->mu);
    w->ok++;
}

static void write_loop(void *p)
{
    writer *w = p;
    long seq = 0;
    char line[160];
    while (time(NULL) < w->until) {
        store_user u;
        store_audit a;
        memset(&u, 0, sizeof u);
        u.network_rating = 1;
        memcpy(u.password_hash, "x", 2);
        snprintf(u.first_name, sizeof u.first_name, "w%d", w->id);
        snprintf(u.last_name, sizeof u.last_name, "%ld", seq);
        if (store_user_create(w->s, &u) == 0) {
            snprintf(line, sizeof line, "u %d\n", u.cid);
            ack_line(w, line);
        } else {
            w->failed++;
        }
        memset(&a, 0, sizeof a);
        a.at = (long long)time(NULL);
        a.actor_cid = u.cid;
        memcpy(a.action, "drill.write", 12);
        snprintf(a.target, sizeof a.target, "w%d-%ld", w->id, seq);
        if (store_audit_append(w->s, &a) == 0) {
            snprintf(line, sizeof line, "a %lld %s\n", a.id, a.target);
            ack_line(w, line);
        } else {
            w->failed++;
        }
        seq++;
    }
}

static store *open_spec(const char *spec, const char *schema)
{
    store_options o;
    memset(&o, 0, sizeof o);
    o.spec = spec;
    o.pool = MAX_THREADS;
    o.pg_schema = strcmp(schema, "-") == 0 ? NULL : schema;
    return store_open_ex(&o);
}

static int cmd_write(const char *spec, const char *schema, int secs, int threads, const char *ackpath)
{
    store *s = open_spec(spec, schema);
    writer w[MAX_THREADS];
    thread_t th[MAX_THREADS];
    mutex_t mu;
    FILE *ack;
    long ok = 0, failed = 0;
    int i, started = 0;
    if (s == NULL)
        return 1;
    ack = fopen(ackpath, "w");
    if (ack == NULL) {
        store_close(s);
        return 1;
    }
    mutex_init(&mu);
    for (i = 0; i < threads; i++) {
        memset(&w[i], 0, sizeof w[i]);
        w[i].s = s;
        w[i].ack = ack;
        w[i].mu = &mu;
        w[i].id = i;
        w[i].until = time(NULL) + secs;
        if (thread_start(&th[i], write_loop, &w[i]) != 0)
            break;
        started++;
    }
    for (i = 0; i < started; i++) {
        thread_join(th[i]);
        ok += w[i].ok;
        failed += w[i].failed;
    }
    fclose(ack);
    mutex_destroy(&mu);
    store_close(s);
    printf("write: %ld acknowledged, %ld failed (outcome unknown, not counted)\n", ok, failed);
    return ok > 0 && started == threads ? 0 : 1;
}

/* Every audit entry, newest first (ids descending). */
static int load_audit(store *s, store_audit **out, int *n_out)
{
    store_audit *all = NULL;
    int n_all = 0, cap = 0;
    for (;;) {
        int n = 0;
        long long before = n_all ? all[n_all - 1].id : 0;
        if (n_all + 1000 > cap) {
            store_audit *na = realloc(all, (size_t)(cap + 100000) * sizeof *all);
            if (na == NULL) {
                free(all);
                return -1;
            }
            all = na;
            cap += 100000;
        }
        if (store_audit_list(s, before, all + n_all, 1000, &n) != 0) {
            free(all);
            return -1;
        }
        n_all += n;
        if (n < 1000)
            break;
    }
    *out = all;
    *n_out = n_all;
    return 0;
}

static int audit_has(const store_audit *all, int n, long long id, const char *target)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (all[mid].id == id)
            return strcmp(all[mid].target, target) == 0;
        if (all[mid].id > id)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

static int cmd_verify(const char *spec, const char *schema, const char *ackpath)
{
    store *s = open_spec(spec, schema);
    FILE *ack = fopen(ackpath, "r");
    char line[256];
    long users = 0, audits = 0, missing = 0;
    store_audit *all = NULL;
    int n_all = 0;
    if (s == NULL || ack == NULL || load_audit(s, &all, &n_all) != 0) {
        if (ack)
            fclose(ack);
        store_close(s);
        return 1;
    }
    while (fgets(line, sizeof line, ack)) {
        char *arg = strchr(line, ' '), *tgt;
        int64_t v;
        if (arg == NULL)
            continue;
        *arg++ = '\0';
        arg[strcspn(arg, "\n")] = '\0';
        if (strcmp(line, "u") == 0) {
            store_user u;
            users++;
            if (slice_to_i64(slice_cstr(arg), &v) != 0 || store_user_get(s, (int)v, &u) != 0) {
                printf("MISSING account %s\n", arg);
                missing++;
            }
        } else if (strcmp(line, "a") == 0 && (tgt = strchr(arg, ' ')) != NULL) {
            *tgt++ = '\0';
            audits++;
            if (slice_to_i64(slice_cstr(arg), &v) != 0 || !audit_has(all, n_all, (long long)v, tgt)) {
                printf("MISSING audit entry %s %s\n", arg, tgt);
                missing++;
            }
        }
    }
    fclose(ack);
    free(all);
    store_close(s);
    printf("verify: %ld acknowledged accounts, %ld acknowledged audit entries, %ld missing\n", users, audits,
           missing);
    return missing == 0 && users + audits > 0 ? 0 : 1;
}

/* At least one row in every table, with awkward values (UTF-8, newlines,
 * quotes, NULLs, blobs with zero bytes, negative 64-bit IDs). */
static int cmd_fill(const char *spec, const char *schema)
{
    store *s = open_spec(spec, schema);
    store_user u;
    store_flightplan fp;
    store_booking b;
    store_ban ban;
    store_audit a;
    store_sector sc, out;
    unsigned char h[32], c[32];
    long long id;
    int bad = 0;
    if (s == NULL)
        return 1;
    memset(&u, 0, sizeof u);
    u.network_rating = 5;
    memcpy(u.password_hash, "$2b$10$abcdefghijklmnopqrstuuABCDEFGHIJKLMNOPQRSTUVWXYZ01234", 61);
    memcpy(u.first_name, "Zo\xc3\xab 'O\"Brien'", 15);
    memcpy(u.email, "zoe@example.org", 16);
    bad |= store_user_create(s, &u);
    bad |= store_config_set(s, "WELCOME_MESSAGE", "line one\nline two \xe2\x9c\x88");
    bad |= store_config_set(s, "Z_LAST", "z");
    bad |= store_config_set(s, "a_first", "a");
    memset(h, 0xa5, sizeof h);
    memset(c, 0x00, sizeof c);
    bad |= store_session_create(s, h, u.cid, c, 1LL << 40);
    h[0] = 0x00;
    bad |= store_token_create(s, u.cid, "ci", h, 0, &id);
    h[0] = 0xff;
    bad |= store_token_create(s, u.cid, "deploy", h, 1LL << 40, &id);
    memset(&fp, 0, sizeof fp);
    fp.cid = u.cid;
    fp.session_id = -5;
    memcpy(fp.callsign, "DLH4", 5);
    memcpy(fp.plan, "I:A320:EDDF:EGLL", 17);
    bad |= store_fp_put(s, &fp, 10);
    memset(&b, 0, sizeof b);
    b.cid = u.cid;
    memcpy(b.callsign, "EDDF_TWR", 9);
    b.starts_at = 10;
    b.ends_at = 20;
    bad |= store_booking_create(s, &b);
    memset(&ban, 0, sizeof ban);
    memcpy(ban.kind, "ip", 3);
    memcpy(ban.target, "2001:db8::/64", 14);
    bad |= store_ban_add(s, &ban);
    memset(&a, 0, sizeof a);
    memcpy(a.action, "fill", 5);
    bad |= store_audit_append(s, &a);
    memset(&sc, 0, sizeof sc);
    memcpy(sc.name, "EDGG_X", 7);
    sc.owner_cid = u.cid;
    sc.owner_session = 9;
    sc.lease_until = 100;
    bad |= store_sector_claim(s, &sc, 1, &out);
    store_close(s);
    if (bad)
        fprintf(stderr, "fill: a write failed\n");
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    int secs, threads;
    log_set_level(LOG_WARN);
    if (argc == 7 && strcmp(argv[1], "write") == 0 && slice_to_int(slice_cstr(argv[4]), 1, 86400, &secs) == 0 &&
        slice_to_int(slice_cstr(argv[5]), 1, MAX_THREADS, &threads) == 0)
        return cmd_write(argv[2], argv[3], secs, threads, argv[6]);
    if (argc == 5 && strcmp(argv[1], "verify") == 0)
        return cmd_verify(argv[2], argv[3], argv[4]);
    if (argc == 4 && strcmp(argv[1], "fill") == 0)
        return cmd_fill(argv[2], argv[3]);
    if (argc == 4 && strcmp(argv[1], "init") == 0) {
        store *s = open_spec(argv[2], argv[3]);
        store_close(s);
        return s ? 0 : 1;
    }
#ifdef OPENFSD_PG
    if (argc == 4 && strcmp(argv[1], "drop") == 0)
        return pg_store_drop_schema(argv[2], argv[3]) == 0 ? 0 : 1;
#endif
    fprintf(stderr, "usage: store-writer write SPEC SCHEMA SECONDS THREADS ACKFILE\n"
                    "       store-writer verify SPEC SCHEMA ACKFILE\n"
                    "       store-writer init|fill SPEC SCHEMA\n"
                    "       store-writer drop SPEC SCHEMA   (PG=1 builds)\n");
    return 2;
}
