/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Cluster drill driver (tests/cluster/drill.sh): writes through the
 * replicated store, measures how long writes stall across failures, and
 * verifies afterwards that no acknowledged write is missing on any member
 * and that every member's copy is the same.
 *
 *   cluster-driver write  COMMON --duration S [--rate N] [--acked FILE] [--attempt-ms MS]
 *   cluster-driver verify COMMON --acked FILE [--nodes 1,2,3]
 *   cluster-driver probe  COMMON --node N
 *   cluster-driver digest COMMON --node N
 *   cluster-driver gen       --db SPEC --users N
 *   cluster-driver digest-db --db SPEC
 *   cluster-driver pg-schema --db URL --schema NAME [--drop 1]   (PG=1 builds)
 *
 *   COMMON: --cluster-id ID --peers LIST --cluster-key KEYFILE
 *
 * write: one write at a time (an audit row "drill.write", detail d<seq>,
 * proposed with this driver's origin and seq so a retry at another node
 * applies once), to one member at a time; an attempt that fails or takes
 * longer than --attempt-ms moves on to the next member. Each acknowledged
 * seq goes to --acked with its time. Prints the count, the longest gap
 * between two acknowledgements (the outage a client saw) and every gap over
 * 500 ms.
 *
 * verify: on each member's own copy (no barrier), every acknowledged seq is
 * there exactly once, and the table digests of all members agree.
 *
 * probe: on member N, a local read, a linearizable read and a write, each
 * reported as ok or refused: what read-only mode looks like.
 *
 * digest: member N's table digests from its own copy, one "table rows:sha256"
 * line per table of store_tables[] (the applied index is left out).
 *
 * gen: fill a new database (SQLite file or, in a PG=1 build, PostgreSQL URL)
 * as a single server would hold it: N accounts (CIDs from 1000000, password
 * "drill-password"), settings, web sessions, API tokens, flight plans,
 * sectors, bookings, bans, blocks and the audit log (the seed drill).
 *
 * digest-db: the same lines as digest, for a database.
 *
 * pg-schema: create an empty schema (or with --drop 1 drop it and all in it),
 * so a drill can migrate or seed into and from a database of its own.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/keys.h"
#include "cluster/admin.h"
#include "cluster/group.h"
#include "cluster/rsm.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/loop.h"
#include "net/sock.h"
#include "store/backend.h"

#define MAX_ACKED 2000000u

static volatile sig_atomic_t stop;
static void on_sig(int s)
{
    (void)s;
    stop = 1;
}

typedef struct {
    const char *cluster_id, *peers_spec, *key_path, *acked_path, *nodes, *db, *schema;
    int users, drop;
    noise_keypair key;
    cnet_peer peers[GROUP_MAX_PEERS];
    size_t n;
    cadmin *conn[GROUP_MAX_PEERS];
    unsigned duration_s, rate, attempt_ms;
    uint64_t node;
} drv;

static int usage(void)
{
    fputs("usage: cluster-driver write|verify|probe --cluster-id ID --peers LIST --cluster-key FILE\n"
          "       write: --duration S [--rate N] [--acked FILE] [--attempt-ms MS]\n"
          "       verify: --acked FILE [--nodes 1,2,3]\n"
          "       probe|digest: --node N\n"
          "usage: cluster-driver gen --db SPEC --users N | digest-db --db SPEC\n",
          stderr);
    return 2;
}

static cadmin *conn(drv *d, size_t i)
{
    if (d->conn[i] == NULL)
        d->conn[i] = cadmin_open(d->cluster_id, &d->key, &d->peers[i], 700);
    return d->conn[i];
}

static void drop(drv *d, size_t i)
{
    cadmin_close(d->conn[i]);
    d->conn[i] = NULL;
}

static size_t index_of(drv *d, uint64_t id)
{
    size_t i;
    for (i = 0; i < d->n; i++)
        if (d->peers[i].id == id)
            return i;
    return d->n;
}

static int run_write(drv *d)
{
    uint64_t origin, seq = 0, acked = 0, attempts_failed = 0, refused = 0;
    long long start = loop_now_ms(), last_ack = start, max_gap = 0, max_gap_at = 0;
    long long end = start + (long long)d->duration_s * 1000;
    size_t cur = 0;
    FILE *f = d->acked_path ? fopen(d->acked_path, "w") : NULL;
    buf res;
    if (d->acked_path && f == NULL) {
        fprintf(stderr, "cannot write %s\n", d->acked_path);
        return 1;
    }
    if (crypto_random(&origin, sizeof origin) != 0)
        return 1;
    origin = (origin | ((uint64_t)1 << 62)) & ~((uint64_t)1 << 63);
    buf_init(&res, 4096);
    printf("origin %llu, %u s, rate %u/s\n", (unsigned long long)origin, d->duration_s, d->rate);
    while (!stop && loop_now_ms() < end) {
        buf args;
        long long t0 = loop_now_ms(), status = 0;
        int ok = 0;
        seq++;
        buf_init(&args, 64);
        rsm_put_u64(&args, origin);
        rsm_put_u64(&args, seq);
        /* Same seq until acknowledged: the group applies it once. */
        while (!stop && loop_now_ms() < end + 30000) {
            cadmin *a = conn(d, cur);
            status = 0;
            if (a && cadmin_call(a, CNET_ADM_DRILL_WRITE, args.p, args.len, &status, &res, d->attempt_ms) == 0 &&
                status == 0) {
                ok = 1;
                break;
            }
            if (a && status == GROUP_EUNAVAILABLE)
                refused++;
            attempts_failed++;
            drop(d, cur);
            cur = (cur + 1) % d->n;
        }
        buf_free(&args);
        if (!ok)
            break;
        {
            long long now = loop_now_ms(), gap = now - last_ack;
            acked++;
            if (f)
                fprintf(f, "%llu %lld\n", (unsigned long long)seq, now - start);
            if (gap > 500)
                printf("gap %lld ms ending at t=%.1f s (node %llu)\n", gap, (double)(now - start) / 1000.0,
                       (unsigned long long)d->peers[cur].id);
            if (gap > max_gap) {
                max_gap = gap;
                max_gap_at = now - start;
            }
            last_ack = now;
            if (d->rate) {
                long long due = t0 + 1000 / (long long)d->rate;
                if (loop_now_ms() < due)
                    thread_sleep_ms((unsigned)(due - loop_now_ms()));
            }
        }
    }
    if (f)
        fclose(f);
    printf("acked %llu writes in %.1f s; failed attempts %llu (read-only refusals %llu); longest gap %lld ms at "
           "t=%.1f s\n",
           (unsigned long long)acked, (double)(loop_now_ms() - start) / 1000.0, (unsigned long long)attempts_failed,
           (unsigned long long)refused, max_gap, (double)max_gap_at / 1000.0);
    buf_free(&res);
    return 0;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int run_verify(drv *d)
{
    uint64_t *acked = calloc(MAX_ACKED, sizeof *acked), *seen = NULL;
    size_t na = 0, i, k;
    FILE *f = d->acked_path ? fopen(d->acked_path, "r") : NULL;
    char line[128];
    char digest0[8192];
    int bad = 0, have_digest = 0;
    buf res;
    if (acked == NULL || f == NULL) {
        fprintf(stderr, "cannot read --acked\n");
        return 2;
    }
    while (na < MAX_ACKED && fgets(line, sizeof line, f)) {
        const char *sp = strchr(line, ' ');
        if (sp && slice_to_u64(slice_make(line, (size_t)(sp - line)), 10, &acked[na]) == 0)
            na++;
    }
    fclose(f);
    qsort(acked, na, sizeof *acked, cmp_u64);
    seen = calloc(MAX_ACKED, sizeof *seen);
    buf_init(&res, CNET_MAX_MSG);
    for (i = 0; i < d->n && seen; i++) {
        cadmin *a;
        long long after = 0, status = 0;
        size_t ns = 0, missing = 0, dups = 0, extra = 0;
        if (d->nodes) {
            char idt[32];
            int n = snprintf(idt, sizeof idt, ",%llu,", (unsigned long long)d->peers[i].id);
            char list[512];
            int m = snprintf(list, sizeof list, ",%s,", d->nodes);
            if (n <= 0 || m <= 0 || strstr(list, idt) == NULL)
                continue;
        }
        if (d->peers[i].role == CNET_ROLE_WITNESS)
            continue;
        a = conn(d, i);
        if (a == NULL) {
            printf("node %llu: no answer\n", (unsigned long long)d->peers[i].id);
            bad = 1;
            continue;
        }
        for (;;) {
            buf args;
            rsm_rd r;
            uint32_t cnt, j;
            long long last;
            buf_init(&args, 64);
            rsm_put_u8(&args, 1);
            rsm_put_i64(&args, after);
            buf_reset(&res);
            if (cadmin_call(a, CNET_ADM_DRILL_SCAN, args.p, args.len, &status, &res, 60000) != 0 || status != 0) {
                buf_free(&args);
                printf("node %llu: scan failed\n", (unsigned long long)d->peers[i].id);
                bad = 1;
                break;
            }
            buf_free(&args);
            rsm_rd_init(&r, res.p, res.len);
            cnt = rsm_get_u32(&r);
            last = rsm_get_i64(&r);
            for (j = 0; j < cnt && !r.err; j++) {
                (void)rsm_get_i64(&r);
                if (ns < MAX_ACKED)
                    seen[ns++] = rsm_get_u64(&r);
            }
            if (r.err || last == after)
                break;
            after = last;
        }
        qsort(seen, ns, sizeof *seen, cmp_u64);
        for (k = 1; k < ns; k++)
            if (seen[k] == seen[k - 1])
                dups++;
        {
            size_t x = 0, y = 0;
            while (x < na) {
                while (y < ns && seen[y] < acked[x])
                    y++;
                if (y >= ns || seen[y] != acked[x])
                    missing++;
                x++;
            }
        }
        extra = ns > na ? ns - na - dups : 0;
        printf("node %llu: %zu rows, %zu acknowledged, missing %zu, duplicates %zu, unacknowledged extra %zu\n",
               (unsigned long long)d->peers[i].id, ns, na, missing, dups, extra);
        if (missing || dups)
            bad = 1;
        {
            buf args;
            buf_init(&args, 8);
            rsm_put_u8(&args, 1);
            buf_reset(&res);
            if (cadmin_call(a, CNET_ADM_DIGEST, args.p, args.len, &status, &res, 60000) == 0 && status == 0 &&
                res.len < sizeof digest0) {
                /* Compare everything after the applied index. */
                const char *p = strchr(res.p, ',');
                const char *rest = p ? p : "";
                if (!have_digest) {
                    memcpy(digest0, rest, strlen(rest) + 1);
                    have_digest = 1;
                } else if (strcmp(digest0, rest) != 0) {
                    printf("node %llu: copy differs: %.*s\n", (unsigned long long)d->peers[i].id, (int)res.len,
                           res.p);
                    bad = 1;
                }
                printf("node %llu digest %.*s\n", (unsigned long long)d->peers[i].id,
                       (int)(res.len > 120 ? 120 : res.len), res.p);
            } else {
                printf("node %llu: digest failed\n", (unsigned long long)d->peers[i].id);
                bad = 1;
            }
            buf_free(&args);
        }
    }
    printf(bad ? "VERIFY FAILED\n" : "VERIFY OK: every acknowledged write on every member, copies identical\n");
    buf_free(&res);
    free(acked);
    free(seen);
    return bad;
}

static int run_probe(drv *d)
{
    size_t i = index_of(d, d->node);
    cadmin *a;
    long long status = 0;
    buf res, args;
    uint64_t origin;
    if (i == d->n)
        return usage();
    a = conn(d, i);
    if (a == NULL) {
        printf("probe node %llu: no answer\n", (unsigned long long)d->node);
        return 1;
    }
    buf_init(&res, CNET_MAX_MSG);
    buf_init(&args, 64);
    rsm_put_u8(&args, 1);
    rsm_put_i64(&args, 0);
    printf("local read: %s\n",
           cadmin_call(a, CNET_ADM_DIGEST, args.p, 1, &status, &res, 15000) == 0 && status == 0 ? "ok" : "refused");
    buf_reset(&args);
    rsm_put_u8(&args, 0);
    buf_reset(&res);
    printf("linearizable read: %s\n",
           cadmin_call(a, CNET_ADM_DIGEST, args.p, 1, &status, &res, 15000) == 0 && status == 0 ? "ok" : "refused");
    buf_reset(&args);
    (void)crypto_random(&origin, sizeof origin);
    rsm_put_u64(&args, (origin | ((uint64_t)1 << 62)) & ~((uint64_t)1 << 63));
    rsm_put_u64(&args, 1);
    buf_reset(&res);
    printf("write: %s\n",
           cadmin_call(a, CNET_ADM_DRILL_WRITE, args.p, args.len, &status, &res, 15000) == 0 && status == 0
               ? "ok"
               : "refused");
    buf_free(&args);
    buf_free(&res);
    return 0;
}

/* ---- single-server databases (the seed drill) ---- */

static int run_digest_db(drv *d)
{
    store_options o;
    store *s;
    size_t i, k;
    memset(&o, 0, sizeof o);
    o.spec = d->db;
    o.readonly = 1;
    o.pool = 2;
    s = store_open_ex(&o);
    if (s == NULL)
        return 1;
    for (i = 0; i < store_n_tables; i++) {
        unsigned char h[32];
        long long rows = 0;
        char line[128];
        int n;
        if (store_digest(s, &store_tables[i], h, &rows) != 0) {
            store_close(s);
            return 1;
        }
        n = snprintf(line, sizeof line, "%lld:", rows);
        for (k = 0; k < 32 && n > 0 && (size_t)n + 3 < sizeof line; k++)
            n += snprintf(line + n, sizeof line - (size_t)n, "%02x", h[k]);
        printf("%s %s\n", store_tables[i].name, line);
    }
    store_close(s);
    return 0;
}

/* member N's digest JSON {"applied":N,"t":"rows:hex",...} as lines */
static int run_digest(drv *d)
{
    size_t i = index_of(d, d->node);
    cadmin *a;
    long long status = 0;
    buf res, args;
    const char *p, *end;
    if (i == d->n)
        return usage();
    a = conn(d, i);
    if (a == NULL) {
        fprintf(stderr, "node %llu: no answer\n", (unsigned long long)d->node);
        return 1;
    }
    buf_init(&res, CNET_MAX_MSG);
    buf_init(&args, 8);
    rsm_put_u8(&args, 1);
    if (cadmin_call(a, CNET_ADM_DIGEST, args.p, args.len, &status, &res, 60000) != 0 || status != 0) {
        fprintf(stderr, "node %llu: digest failed\n", (unsigned long long)d->node);
        buf_free(&res);
        buf_free(&args);
        return 1;
    }
    /* ,"name":"rows:hex" pairs after the applied index */
    end = res.p + res.len;
    p = memchr(res.p, ',', res.len);
    while (p && end - p > 3) {
        const char *k0 = p + 2, *k1 = memchr(k0, '"', (size_t)(end - k0)), *v0, *v1;
        if (k1 == NULL || k1 + 3 >= end)
            break;
        v0 = k1 + 3;
        v1 = memchr(v0, '"', (size_t)(end - v0));
        if (v1 == NULL)
            break;
        printf("%.*s %.*s\n", (int)(k1 - k0), k0, (int)(v1 - v0), v0);
        p = v1 + 1;
        if (p >= end || *p != ',')
            break;
    }
    buf_free(&res);
    buf_free(&args);
    return 0;
}

static int run_gen(drv *d)
{
    store *s = store_open(d->db);
    char hash[BCRYPT_HASH_LEN + 1];
    unsigned char h[32], c[32];
    long long now = (long long)time(NULL), id;
    int i, cnt = 0, bad = 0;
    if (s == NULL)
        return 1;
    if (store_user_count(s, &cnt) != 0 || cnt != 0) {
        fprintf(stderr, "gen: %s is not empty\n", d->db);
        store_close(s);
        return 1;
    }
    if (bcrypt_hash(slice_cstr("drill-password"), 4, hash) != 0) {
        store_close(s);
        return 1;
    }
    if (store_begin(s) != 0) {
        store_close(s);
        return 1;
    }
    for (i = 0; i < d->users && !bad; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = 1000000 + i;
        memcpy(u.password_hash, hash, strlen(hash) + 1);
        snprintf(u.first_name, sizeof u.first_name, "Pilot%d", i);
        snprintf(u.last_name, sizeof u.last_name, "Drill");
        snprintf(u.email, sizeof u.email, "p%d@example.org", i);
        u.network_rating = i == 0 ? 12 : 1 + i % 11;
        u.pilot_rating = i % 5;
        u.created_at = now - 86400 + i;
        u.updated_at = now;
        bad |= store_user_import(s, &u) != 0;
    }
    bad |= store_config_set(s, "WELCOME_MESSAGE", "Welcome to the drill network") != 0;
    bad |= store_config_set(s, "FSD_SERVER_IDENT", "drill") != 0;
    bad |= store_config_set(s, "FSD_SERVER_LOCATION", "Seedville") != 0;
    bad |= store_config_set(s, "JWT_SECRET", "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f9") != 0;
    for (i = 0; i < 5 && i < d->users; i++) {
        memset(h, 0x20 + i, sizeof h);
        memset(c, 0x40 + i, sizeof c);
        bad |= store_session_create(s, h, 1000000 + i, c, now + 86400) != 0;
        bad |= store_token_create(s, 1000000 + i, "drill", h, now + 86400, &id) != 0;
    }
    for (i = 0; i < d->users / 10 && !bad; i++) {
        store_flightplan fp;
        memset(&fp, 0, sizeof fp);
        fp.cid = 1000000 + i;
        fp.session_id = 0x10000000000LL + i;
        snprintf(fp.callsign, sizeof fp.callsign, "DRL%d", i);
        snprintf(fp.plan, sizeof fp.plan, "I:B738:420:EIDW:1200:EGLL:FL350:DCT N0450F350 TOBAK DCT:%d", i);
        bad |= store_fp_put(s, &fp, now - i) != 0;
    }
    for (i = 0; i < 3 && !bad; i++) {
        store_ban b;
        memset(&b, 0, sizeof b);
        memcpy(b.kind, i == 0 ? "ip" : "cid", i == 0 ? 3 : 4);
        if (i == 0)
            memcpy(b.target, "192.0.2.0/24", 13);
        else
            snprintf(b.target, sizeof b.target, "%d", 1000000 + d->users - i);
        snprintf(b.reason, sizeof b.reason, "drill ban %d", i);
        b.by_cid = 1000000;
        b.created_at = now;
        bad |= store_ban_add(s, &b) != 0;
    }
    for (i = 0; i < d->users / 100 && !bad; i++) {
        store_booking b;
        memset(&b, 0, sizeof b);
        b.cid = 1000000 + i;
        snprintf(b.callsign, sizeof b.callsign, "EIDW_%d_TWR", i);
        b.starts_at = now + 3600 * i;
        b.ends_at = b.starts_at + 3600;
        b.created_at = now;
        bad |= store_booking_create(s, &b) != 0;
    }
    for (i = 0; i < d->users / 10 && !bad; i++) {
        store_audit a;
        memset(&a, 0, sizeof a);
        a.at = now + i;
        a.actor_cid = 1000000;
        memcpy(a.action, "user.update", 12);
        snprintf(a.target, sizeof a.target, "%d", 1000000 + i);
        bad |= store_audit_append(s, &a) != 0;
    }
    for (i = 1; i < 6 && i < d->users && !bad; i++)
        bad |= store_block_set(s, 1000000, 1000000 + i, 1, now) != 0;
    if (!bad)
        bad |= store_language_set(s, 1000000, "de") != 0;
    if (!bad) {
        store_sector sc, out;
        memset(&sc, 0, sizeof sc);
        memcpy(sc.name, "EDGG_CTR", 9);
        sc.owner_cid = 1000000;
        sc.owner_session = 0x10000000001LL;
        memcpy(sc.callsign, "EDGG_CTR", 9);
        sc.lease_until = now + 120;
        bad |= store_sector_claim(s, &sc, now, &out) != 0;
    }
    if (bad || store_commit(s) != 0) {
        fprintf(stderr, "gen: a write failed\n");
        store_rollback(s);
        store_close(s);
        return 1;
    }
    store_close(s);
    printf("gen: %d accounts and the rest written\n", d->users);
    return 0;
}

int main(int argc, char **argv)
{
    drv *d = calloc(1, sizeof *d);
    const char *cmd = argc > 1 ? argv[1] : "";
    char err[300];
    int i, rc;
    if (d == NULL)
        return 1;
    d->attempt_ms = 2000;
    for (i = 2; i + 1 < argc + 1; i += 2) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (i >= argc)
            break;
        int x;
        if (v == NULL)
            return usage();
        if (strcmp(a, "--cluster-id") == 0)
            d->cluster_id = v;
        else if (strcmp(a, "--peers") == 0)
            d->peers_spec = v;
        else if (strcmp(a, "--cluster-key") == 0)
            d->key_path = v;
        else if (strcmp(a, "--acked") == 0)
            d->acked_path = v;
        else if (strcmp(a, "--nodes") == 0)
            d->nodes = v;
        else if (strcmp(a, "--db") == 0)
            d->db = v;
        else if (strcmp(a, "--schema") == 0)
            d->schema = v;
        else if (strcmp(a, "--drop") == 0 && slice_to_int(slice_cstr(v), 0, 1, &x) == 0)
            d->drop = x;
        else if (strcmp(a, "--users") == 0 && slice_to_int(slice_cstr(v), 0, 10000000, &x) == 0)
            d->users = x;
        else if (strcmp(a, "--node") == 0 && slice_to_u64(slice_cstr(v), 10, &d->node) == 0)
            ;
        else if (strcmp(a, "--duration") == 0 && slice_to_int(slice_cstr(v), 1, 86400, &x) == 0)
            d->duration_s = (unsigned)x;
        else if (strcmp(a, "--rate") == 0 && slice_to_int(slice_cstr(v), 0, 100000, &x) == 0)
            d->rate = (unsigned)x;
        else if (strcmp(a, "--attempt-ms") == 0 && slice_to_int(slice_cstr(v), 50, 60000, &x) == 0)
            d->attempt_ms = (unsigned)x;
        else
            return usage();
    }
#ifdef OPENFSD_PG
    if (d->db && d->schema && strcmp(cmd, "pg-schema") == 0) {
        store_options o;
        store *s;
        log_set_level(LOG_WARN);
        if (d->drop) {
            rc = pg_store_drop_schema(d->db, d->schema) == 0 ? 0 : 1;
        } else {
            memset(&o, 0, sizeof o);
            o.spec = d->db;
            o.pg_schema = d->schema;
            o.pool = 1;
            s = store_open_ex(&o); /* creates the schema and the tables (empty) */
            rc = s ? 0 : 1;
            store_close(s);
        }
        free(d);
        return rc;
    }
#endif
    if (d->db && (strcmp(cmd, "gen") == 0 || strcmp(cmd, "digest-db") == 0)) {
        log_set_level(LOG_WARN);
        rc = cmd[0] == 'g' ? run_gen(d) : run_digest_db(d);
        free(d);
        return rc;
    }
    if (d->cluster_id == NULL || d->peers_spec == NULL || d->key_path == NULL)
        return usage();
    if (cnet_parse_peers(d->peers_spec, d->peers, GROUP_MAX_PEERS, &d->n, err, sizeof err) != 0) {
        fprintf(stderr, "--peers: %s\n", err);
        return 2;
    }
    if (keys_load_or_create_static(d->key_path, &d->key, NULL) != 0)
        return 2;
    sock_global_init();
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (strcmp(cmd, "write") == 0 && d->duration_s)
        rc = run_write(d);
    else if (strcmp(cmd, "verify") == 0 && d->acked_path)
        rc = run_verify(d);
    else if (strcmp(cmd, "probe") == 0 && d->node)
        rc = run_probe(d);
    else if (strcmp(cmd, "digest") == 0 && d->node)
        rc = run_digest(d);
    else
        rc = usage();
    for (i = 0; i < (int)d->n; i++)
        cadmin_close(d->conn[i]);
    free(d);
    return rc;
}
