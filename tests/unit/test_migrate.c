/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd migrate: data from every earlier release, using what those releases
 * actually wrote (tests/fixtures/legacy/). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/migrate.h"
#include "app/oldenv.h"
#include "db/legacy.h"
#include "app/settings.h"
#include "core/buf.h"
#include "core/text.h"
#include "crypto/crypto.h"
#include "store/store.h"
#include "harness.h"
#include "suites.h"
#include "sqlite3.h"
#include "text/server.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#define FIX "tests/fixtures/legacy/"

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *p = NULL;
    long n;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (p = malloc((size_t)n + 1)) != NULL) {
        if (fread(p, 1, (size_t)n, f) != (size_t)n) {
            free(p);
            p = NULL;
        } else {
            p[n] = '\0';
            if (len)
                *len = (size_t)n;
        }
    }
    fclose(f);
    return p;
}

static void rm_db(const char *path)
{
    char p[264];
    remove(path);
    snprintf(p, sizeof p, "%s-wal", path);
    remove(p);
    snprintf(p, sizeof p, "%s-shm", path);
    remove(p);
}

static int exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

/* Rebuild a legacy SQLite database from its .dump fixture. */
static int from_dump(const char *dump, const char *path)
{
    sqlite3 *h = NULL;
    char *sql = slurp(dump, NULL);
    int rc = -1;
    rm_db(path);
    if (sql && sqlite3_open(path, &h) == SQLITE_OK && sqlite3_exec(h, sql, NULL, NULL, NULL) == SQLITE_OK)
        rc = 0;
    sqlite3_close(h);
    free(sql);
    return rc;
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (f == NULL)
        return -1;
    ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static int run(const char *src, const char *target, int dry, migrate_pw pw, buf *rep)
{
    migrate_opts o;
    memset(&o, 0, sizeof o);
    o.source = src;
    o.target = target;
    o.dry_run = dry;
    o.password = pw;
    o.lang = text_lang_now;
    buf_reset(rep);
    return migrate_run(&o, rep);
}

static int report_has(buf *rep, const char *s)
{
    buf_putc(rep, '\0');
    rep->len--;
    return !rep->err && strstr(rep->p, s) != NULL;
}

/* A whole line of the report, but for the blanks before a note. */
static int report_says(buf *rep, const char *fmt, ...) TEXT_PRINTF(2, 3);
static int report_says(buf *rep, const char *fmt, ...)
{
    char want[1024];
    const char *p;
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    buf_putc(rep, '\0');
    rep->len--;
    for (p = rep->err ? NULL : strstr(rep->p, want); p != NULL; p = strstr(p + 1, want)) {
        const char *b = p;
        while (b > rep->p && b[-1] == ' ')
            b--;
        if ((b == rep->p || b[-1] == '\n') && p[strlen(want)] == '\n')
            return 1;
    }
    return 0;
}

static int logs_in(store *d, int cid, const char *pw)
{
    store_user u;
    return store_user_get(d, cid, &u) == 0 && bcrypt_verify(slice_cstr(pw), slice_cstr(u.password_hash)) == 1;
}

static void test_refuse_in_place(void)
{
    static const char path[] = "build/unit-legacy-v1.db";
    size_t n1 = 0, n2 = 0;
    char *before, *after;
    T_CASE("migrate: the server refuses a v1.0 database and leaves it byte-identical");
    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", path) == 0);
    before = slurp(path, &n1);
    T_ASSERT(store_open(path) == NULL);
    after = slurp(path, &n2);
    T_ASSERT(before && after && n1 == n2 && memcmp(before, after, n1) == 0);
    T_ASSERT(!exists("build/unit-legacy-v1.db-wal"));
    free(before);
    free(after);
    rm_db(path);
}

static void test_v1_sqlite(buf *rep)
{
    static const char src[] = "build/unit-legacy-v1.db", dst[] = "build/unit-migrated-v1.db";
    store *d;
    store_user u;
    char v[2048];
    settings *st;
    settings_data sd;
    int n = 0;

    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", src) == 0);
    rm_db(dst);

    T_CASE("migrate: dry run reports and writes nothing");
    T_EQ_INT(run(src, dst, 1, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_accounts_dry), 4ul));
    T_ASSERT(report_says(rep, "%s", T(server_migrate_dry_run)));
    T_ASSERT(!exists(dst));

    T_CASE("migrate: v1.0-beta.9 SQLite keeps CIDs, hashes, names and settings");
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_source), T(server_migrate_v1_0)));
    T_ASSERT(report_says(rep, T(server_migrate_accounts), 4ul));
    T_ASSERT(report_says(rep, T(server_migrate_administrator), 1));
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    T_ASSERT(store_user_count(d, &n) == 0 && n == 4);
    T_ASSERT(logs_in(d, 1, "3936c2ea7ccc06c1")); /* stored as a BLOB by v1.0 */
    T_ASSERT(logs_in(d, 2, "pilot-pass-1"));
    T_ASSERT(logs_in(d, 3, "ctrl-pass-2"));
    T_ASSERT(logs_in(d, 4, "sup-pass-3"));
    T_ASSERT(!logs_in(d, 2, "ctrl-pass-2"));
    T_ASSERT(store_user_get(d, 3, &u) == 0);
    T_EQ_STR(u.first_name, "Ben");
    T_EQ_STR(u.last_name, "\xd0\x9a\xd0\xbe\xd0\xbd\xd1\x82\xd1\x80\xd0\xbe\xd0\xbb\xd1\x91\xd1\x80");
    T_EQ_INT(u.network_rating, 5);
    T_EQ_INT(u.token_epoch, 0); /* tokens from the old server stay valid */
    T_ASSERT(u.created_at > 0 && u.updated_at == u.created_at);
    T_ASSERT(store_config_get(d, SETTINGS_KEY_WELCOME, v, sizeof v) == 0);
    T_EQ_STR(v, "Welcome to the legacy server\nLine two");
    T_ASSERT(store_config_get(d, SETTINGS_KEY_IDENT, v, sizeof v) == 0);
    T_EQ_STR(v, "LEGACY1");
    st = settings_load(d); /* the carried secret is long enough to be kept */
    T_ASSERT(st != NULL);
    if (st) {
        settings_get(st, &sd);
        T_EQ_STR(sd.jwt_secret, "37ad18bfcd54a02a44078cee44d3b02f");
        settings_free(st);
    }
    store_close(d);

    T_CASE("migrate: an existing target is refused and left alone");
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), -1);
    d = store_open(dst);
    T_ASSERT(d != NULL && store_user_count(d, &n) == 0 && n == 4);
    store_close(d);

    T_CASE("migrate: a database of this release is copied whole and verified");
    rm_db("build/unit-migrated-again.db");
    T_EQ_INT(run(dst, "build/unit-migrated-again.db", 1, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, TN(server_migrate_table_rows, 4), "users", 4ll));
    T_ASSERT(!exists("build/unit-migrated-again.db"));
    T_EQ_INT(run(dst, "build/unit-migrated-again.db", 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_source_this_release), "sqlite"));
    T_ASSERT(report_says(rep, "%s", T(server_migrate_verified)));
    {
        store *a = store_open(dst), *b = store_open("build/unit-migrated-again.db");
        T_ASSERT(a != NULL && b != NULL);
        if (a && b) {
            T_EQ_INT(migrate_verify(a, b, TEXT_ENGLISH, NULL), 0);
            T_ASSERT(logs_in(b, 3, "ctrl-pass-2"));
        }
        store_close(a);
        store_close(b);
    }
    T_CASE("migrate: an existing target is refused for a copy too");
    T_EQ_INT(run(dst, "build/unit-migrated-again.db", 0, MIGRATE_PW_FSD, rep), -1);
    rm_db("build/unit-migrated-again.db");

    T_CASE("migrate: a SQLite file without openfsd data is refused");
    {
        sqlite3 *h = NULL;
        rm_db("build/unit-not-openfsd.db");
        T_ASSERT(sqlite3_open("build/unit-not-openfsd.db", &h) == SQLITE_OK &&
                 sqlite3_exec(h, "CREATE TABLE t (x)", NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_close(h);
        T_EQ_INT(run("build/unit-not-openfsd.db", "build/unit-migrated-again.db", 0, MIGRATE_PW_FSD, rep), -1);
        T_ASSERT(!exists("build/unit-migrated-again.db"));
        rm_db("build/unit-not-openfsd.db");
    }

    rm_db(src);
    rm_db(dst);
}

static void test_dev_rqlite(buf *rep)
{
    static const char src[] = "build/unit-legacy-rq.db", dst[] = "build/unit-migrated-rq.db";
    store *d;
    store_user u;
    T_CASE("migrate: Go dev line from an rqlite backup keeps pilot ratings");
    T_ASSERT(from_dump(FIX "dev-rqlite.sql", src) == 0);
    rm_db(dst);
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_source), T(server_migrate_go_dev_line)));
    T_ASSERT(report_says(rep, T(server_migrate_setting_dropped), "REQUIRE_PILOT_PPL"));
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(logs_in(d, 2, "rq-pass"));
        T_ASSERT(store_user_get(d, 2, &u) == 0 && u.pilot_rating == 7 && u.network_rating == 1);
        store_close(d);
    }
    rm_db(src);
    rm_db(dst);
}

static void test_postgres_export(buf *rep)
{
    static const char dst[] = "build/unit-migrated-pg.db";
    store *d;
    store_user u;
    char v[2048], from[256];
    T_CASE("migrate: PostgreSQL export; bad hashes and ratings are imported and reported");
    rm_db(dst);
    T_EQ_INT(run(FIX "v1.0-postgres.jsonl", dst, 0, MIGRATE_PW_FSD, rep), 0);
    text_snprintf(from, sizeof from, T(server_migrate_export_from), "openfsd v1.0 (PostgreSQL)");
    T_ASSERT(report_says(rep, T(server_migrate_source), from));
    T_ASSERT(report_says(rep, T(server_migrate_password_no_hash), 1000003ll));
    T_ASSERT(report_says(rep, T(server_migrate_rating_out_of_range), 1000004ll, 99ll));
    T_ASSERT(report_says(rep, T(server_migrate_setting_dropped), "SOMETHING_ELSE"));
    T_ASSERT(report_says(rep, T(server_migrate_no_password), 1ul));
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    T_ASSERT(logs_in(d, 1, "pg-admin"));
    T_ASSERT(logs_in(d, 1000002, "pg-pilot"));
    T_ASSERT(store_user_get(d, 1000002, &u) == 0);
    T_EQ_STR(u.last_name, "O'Brien \"Line\"");
    T_ASSERT(store_user_get(d, 1000003, &u) == 0 && u.password_hash[0] == '\0');
    T_ASSERT(store_user_get(d, 1000004, &u) == 0 && u.network_rating == 1);
    T_ASSERT(store_user_get(d, 1, &u) == 0 && u.last_name[0] == '\0'); /* NULL in PostgreSQL */
    T_ASSERT(store_config_get(d, SETTINGS_KEY_WELCOME, v, sizeof v) == 0);
    T_EQ_STR(v, "Postgres says \"hi\"\nand \\ bye");
    store_close(d);
    rm_db(dst);
}

static void test_mysql_export(buf *rep)
{
    static const char fsd[] = "build/unit-migrated-v01.db", web[] = "build/unit-migrated-v01w.db";
    store *d;
    store_user u;
    T_CASE("migrate: v0.1 MySQL export uses the FSD password by default");
    rm_db(fsd);
    T_EQ_INT(run(FIX "v0.1-mysql.jsonl", fsd, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, "%s", T(server_migrate_kept_fsd_password)));
    d = store_open(fsd);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(logs_in(d, 100000, "1e83462ae0b266f4a0a38c15d588d1ea"));
        T_ASSERT(!logs_in(d, 100000, "553e615c047894588c92036579932f39"));
        T_ASSERT(logs_in(d, 100001, "v01-fsd")); /* cost 4, as v0.1 hashed */
        T_ASSERT(store_user_get(d, 100001, &u) == 0);
        T_EQ_STR(u.email, "fay@example.org");
        T_EQ_STR(u.first_name, "Fay \xe2\x9c\x88\xef\xb8\x8f");
        T_EQ_INT(u.pilot_rating, 1);
        T_ASSERT(u.created_at == 1714564800LL); /* 2024-05-01 12:00:00 UTC, kept */
        store_close(d);
    }

    T_CASE("migrate: --password web takes v0.1's web password instead");
    rm_db(web);
    T_EQ_INT(run(FIX "v0.1-mysql.jsonl", web, 0, MIGRATE_PW_WEB, rep), 0);
    d = store_open(web);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(logs_in(d, 100000, "553e615c047894588c92036579932f39"));
        T_ASSERT(logs_in(d, 100001, "v01-web"));
        T_ASSERT(!logs_in(d, 100001, "v01-fsd"));
        store_close(d);
    }
    rm_db(fsd);
    rm_db(web);
}

static void test_bad_input(buf *rep)
{
    static const char exp[] = "build/unit-export.jsonl", dst[] = "build/unit-migrated-bad.db",
                      src[] = "build/unit-legacy-messy.db";
    static const char hash[] = "$2a$04$x2LrSdFI7NBKrDXLiTCsA.mvhb6xsparqCZRlj5Ya5vE9AOQOdDcK"; /* "a" */
    char sql[2048];
    sqlite3 *h = NULL;
    store *d;
    store_user u;
    size_t i;

    T_CASE("migrate: a malformed export line writes nothing");
    rm_db(dst);
    T_ASSERT(write_file(exp, "{\"openfsd_export\":1,\"source\":\"test\"}\n"
                             "{\"type\":\"user\",\"cid\":5,\"password\":\"x\",\"network_rating\":1}\n"
                             "{\"type\":\"user\",\"cid\":6,\n") == 0);
    T_EQ_INT(run(exp, dst, 0, MIGRATE_PW_FSD, rep), -1);
    T_ASSERT(!exists(dst));

    T_CASE("migrate: an export needs its header");
    T_ASSERT(write_file(exp, "{\"type\":\"user\",\"cid\":5,\"password\":\"x\",\"network_rating\":1}\n") == 0);
    T_EQ_INT(run(exp, dst, 0, MIGRATE_PW_FSD, rep), -1);
    T_ASSERT(!exists(dst));

    T_CASE("migrate: out-of-range and duplicate CIDs are skipped, keeping the first");
    snprintf(sql, sizeof sql,
             "{\"openfsd_export\":1,\"source\":\"test\"}\r\n\n"
             "{\"type\":\"user\",\"cid\":0,\"password\":\"%s\",\"network_rating\":1}\n"
             "{\"type\":\"user\",\"cid\":3000000000,\"password\":\"%s\",\"network_rating\":1}\n"
             "{\"type\":\"user\",\"cid\":7,\"password\":\"%s\",\"first_name\":\"First\",\"network_rating\":2}\n"
             "{\"type\":\"user\",\"cid\":7,\"password\":\"%s\",\"first_name\":\"Second\",\"network_rating\":3}\n"
             "{\"type\":\"config\",\"key\":\"JWT_SECRET_KEY\",\"value\":\"short\"}\n"
             "{\"type\":\"future\",\"anything\":true}\n",
             hash, hash, hash, hash);
    T_ASSERT(write_file(exp, sql) == 0);
    T_EQ_INT(run(exp, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_cid_out_of_range), 0ll));
    T_ASSERT(report_says(rep, T(server_migrate_cid_out_of_range), 3000000000ll));
    T_ASSERT(report_says(rep, T(server_migrate_cid_twice), 7ll));
    T_ASSERT(report_says(rep, T(server_migrate_accounts_skipped), 1ul, 3ul));
    T_ASSERT(report_says(rep, T(server_migrate_setting_secret), "JWT_SECRET_KEY"));
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(store_user_get(d, 7, &u) == 0);
        T_EQ_STR(u.first_name, "First");
        T_ASSERT(store_config_get(d, SETTINGS_KEY_JWT_SECRET, sql, sizeof sql) == STORE_NOT_FOUND);
        store_close(d);
    }
    rm_db(dst);

    T_CASE("migrate: names are cleaned to valid UTF-8 and cut to fit");
    rm_db(src);
    T_ASSERT(sqlite3_open(src, &h) == SQLITE_OK);
    T_ASSERT(sqlite3_exec(h,
                          "CREATE TABLE users (cid integer PRIMARY KEY, password text, first_name text, "
                          "last_name text, network_rating integer);",
                          NULL, NULL, NULL) == SQLITE_OK);
    /* first_name: BEL, an invalid byte, an overlong '/', then 200 'x';
     * last_name: 'e' with an accent split across the cut point */
    {
        buf q;
        buf_init(&q, 8192);
        buf_puts(&q, "INSERT INTO users VALUES (9, '");
        buf_puts(&q, hash);
        buf_puts(&q, "', CAST(X'41074243FF44C0AF45' AS TEXT) || '");
        for (i = 0; i < 200; i++)
            buf_putc(&q, 'x');
        buf_puts(&q, "', '");
        for (i = 0; i < STORE_NAME_MAX - 2; i++)
            buf_putc(&q, 'y');
        buf_puts(&q, "' || CAST(X'C3A9' AS TEXT), 4);");
        buf_putc(&q, '\0');
        T_ASSERT(!q.err && sqlite3_exec(h, q.p, NULL, NULL, NULL) == SQLITE_OK);
        buf_free(&q);
    }
    sqlite3_close(h);
    rm_db(dst);
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_name_changed), 9ll));
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(store_user_get(d, 9, &u) == 0);
        T_ASSERT(strncmp(u.first_name, "A BC?D??Exxx", 12) == 0);
        T_ASSERT(strlen(u.first_name) == STORE_NAME_MAX - 1);
        T_ASSERT(strlen(u.last_name) == STORE_NAME_MAX - 2); /* the 2-byte 'é' did not fit whole */
        T_ASSERT(logs_in(d, 9, "a"));
        store_close(d);
    }
    rm_db(src);
    rm_db(dst);
    remove(exp);
}

#ifndef _WIN32
/* The old volume mounted read-only: v1.0 left a WAL-mode database, which
 * SQLite can't open read-only without a writable directory for its index. */
static void test_read_only_wal(buf *rep)
{
    static const char dir[] = "build/unit-ro", db_path[] = "build/unit-ro/openfsd.db",
                      wal[] = "build/unit-ro/openfsd.db-wal", dst[] = "build/unit-migrated-ro.db";
    sqlite3 *h = NULL;
    FILE *f;
    T_CASE("migrate: a WAL database in a read-only directory is read as immutable");
    chmod(dir, 0755);
    rm_db(db_path);
    mkdir(dir, 0755);
    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", db_path) == 0);
    T_ASSERT(sqlite3_open(db_path, &h) == SQLITE_OK &&
             sqlite3_exec(h, "PRAGMA journal_mode = WAL", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(h); /* the last close checkpoints and removes -wal and -shm */
    T_ASSERT(!exists(wal));
    T_ASSERT(chmod(dir, 0555) == 0);
    rm_db(dst);
    T_EQ_INT(run(db_path, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_accounts), 4ul));
    rm_db(dst);

    T_CASE("migrate: unmerged WAL changes in a read-only directory are read from a copy");
    T_ASSERT(chmod(dir, 0755) == 0);
    f = fopen(wal, "wb");
    T_ASSERT(f != NULL && fputs("pending", f) >= 0);
    if (f)
        fclose(f);
    T_ASSERT(chmod(dir, 0555) == 0);
    /* "pending" is no WAL SQLite would replay: what counts is that a copy is
     * opened, and gone afterwards. test_unmerged_wal has a real one. */
    T_EQ_INT(run(db_path, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_accounts), 4ul));
    T_ASSERT(!exists("build/unit-migrated-ro.db.source") && !exists("build/unit-migrated-ro.db.source-wal"));
    /* a dry run writes nothing, so it has no copy to read (root reads it anyway) */
    if (geteuid() != 0)
        T_EQ_INT(run(db_path, NULL, 1, MIGRATE_PW_FSD, rep), -1);
    chmod(dir, 0755);
    rm_db(db_path);
    remove(dir);
}
#endif

/* What an old server killed at any moment leaves: a WAL-mode database whose
 * last changes (here a fifth account, and the 4th one's rating) are only in
 * the -wal file. */
static int make_killed(const char *path)
{
    char wal[256], copy[256], copy_wal[264];
    sqlite3 *h = NULL;
    char *a = NULL, *b = NULL;
    size_t na = 0, nb = 0;
    FILE *f;
    int ok;
    snprintf(copy, sizeof copy, "%s.live", path);
    snprintf(wal, sizeof wal, "%s-wal", path);
    snprintf(copy_wal, sizeof copy_wal, "%s-wal", copy);
    rm_db(path);
    if (from_dump(FIX "v1.0-sqlite.sql", copy) != 0 || sqlite3_open(copy, &h) != SQLITE_OK ||
        sqlite3_exec(h, "PRAGMA journal_mode = WAL; PRAGMA wal_autocheckpoint = 0;"
                        "INSERT INTO users(cid, password, first_name, last_name, network_rating) "
                        "SELECT 5, password, 'Late', 'Comer', 1 FROM users WHERE cid = 2",
                     NULL, NULL, NULL) != SQLITE_OK)
        return -1;
    a = slurp(copy, &na);
    b = slurp(copy_wal, &nb);
    sqlite3_close(h);
    rm_db(copy);
    f = fopen(path, "wb");
    ok = f && a && fwrite(a, 1, na, f) == na;
    ok = f && fclose(f) == 0 && ok;
    f = fopen(wal, "wb");
    ok = f && b && nb > 0 && fwrite(b, 1, nb, f) == nb && ok;
    ok = f && fclose(f) == 0 && ok;
    free(a);
    free(b);
    return ok ? 0 : -1;
}

static int same_file(const char *path, const char *want, size_t n)
{
    size_t got = 0;
    char *p = slurp(path, &got);
    int same = p && want && got == n && memcmp(p, want, n) == 0;
    free(p);
    return same;
}

#ifndef _WIN32
static void test_unmerged_wal(buf *rep)
{
    static const char dir[] = "build/unit-ro2", db_path[] = "build/unit-ro2/openfsd.db", dst[] = "build/unit-ro2.db";
    store *d;
    T_CASE("migrate: accounts only in the -wal of a read-only volume are not lost");
    mkdir(dir, 0755);
    chmod(dir, 0755);
    T_EQ_INT(make_killed(db_path), 0);
    T_ASSERT(chmod(dir, 0555) == 0);
    rm_db(dst);
    T_EQ_INT(run(db_path, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_says(rep, T(server_migrate_accounts), 5ul));
    d = store_open(dst);
    T_ASSERT(d != NULL && logs_in(d, 5, "pilot-pass-1"));
    store_close(d);
    chmod(dir, 0755);
    rm_db(db_path);
    rm_db(dst);
    remove(dir);
}
#endif

static void test_set_and_json(buf *rep)
{
    static const char src[] = "build/unit-set-src.db", dst[] = "build/unit-set.db";
    static const char *const sets[] = {"FSD_SERVER_IDENT=EUROPE", "API_SERVER_BASE_URL=https://fsd.example.org",
                                       "FSD_SERVER_HOSTNAME=fsd.example.org", "WELCOME_MESSAGE=Welcome: hello\nDublin"};
    static const char *const bad[] = {"JWT_SECRET_KEY=0123456789012345678901234567890123456789", "NOPE=1",
                                      "FSD_SERVER_LOCATION=two\nlines", "WELCOME_MESSAGE=a\tb",
                                      "FSD_SERVER_IDENT=a:b", "API_SERVER_BASE_URL=fsd.example.org",
                                      "FSD_SERVER_IDENT"};
    migrate_opts o;
    char v[256], secret[256];
    store *d;
    size_t i;
    sqlite3 *h = NULL;
    sqlite3_stmt *st = NULL;
    T_CASE("migrate: --set replaces the old server's settings, never its token secret");
    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", src) == 0);
    rm_db(dst);
    memset(&o, 0, sizeof o);
    o.source = src;
    o.target = dst;
    o.set = sets;
    o.n_set = sizeof sets / sizeof sets[0];
    buf_reset(rep);
    T_EQ_INT(migrate_run(&o, rep), 0);
    secret[0] = '\0';
    if (sqlite3_open(src, &h) == SQLITE_OK &&
        sqlite3_prepare_v2(h, "SELECT value FROM config WHERE key = 'JWT_SECRET_KEY'", -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        snprintf(secret, sizeof secret, "%s", (const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    sqlite3_close(h);
    d = store_open(dst);
    T_ASSERT(d != NULL);
    if (d) {
        T_ASSERT(store_config_get(d, "FSD_SERVER_IDENT", v, sizeof v) == 0 && strcmp(v, "EUROPE") == 0);
        T_ASSERT(store_config_get(d, "API_SERVER_BASE_URL", v, sizeof v) == 0 &&
                 strcmp(v, "https://fsd.example.org") == 0);
        T_ASSERT(store_config_get(d, "WELCOME_MESSAGE", v, sizeof v) == 0 && strcmp(v, "Welcome: hello\nDublin") == 0);
        T_ASSERT(store_config_get(d, "JWT_SECRET_KEY", v, sizeof v) == 0 && secret[0] && strcmp(v, secret) == 0);
        T_ASSERT(store_config_get(d, MIGRATE_KEY_FROM, v, sizeof v) == 0 &&
                 strcmp(v, TL(TEXT_ENGLISH, server_migrate_v1_0)) == 0);
    }
    store_close(d);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        rm_db(dst);
        o.set = &bad[i];
        o.n_set = 1;
        buf_reset(rep);
        T_EQ_INT(migrate_run(&o, rep), -1);
        T_ASSERT(!exists(dst));
    }

    T_CASE("migrate: --json tells a program what is there, without the token secret");
    memset(&o, 0, sizeof o);
    o.source = src;
    o.dry_run = 1;
    o.json = 1;
    o.lang = text_lang_now;
    buf_reset(rep);
    T_EQ_INT(migrate_run(&o, rep), 0);
    snprintf(v, sizeof v, "{\"source\":\"%s\",\"older\":true,\"accounts\":4,\"skipped\":0,"
             "\"administrators\":[1],\"settings\":{", T(server_migrate_v1_0));
    T_ASSERT(report_has(rep, v));
    T_ASSERT(report_has(rep, "\"FSD_SERVER_IDENT\":"));
    T_ASSERT(!report_has(rep, "JWT") && !report_has(rep, secret));

    T_CASE("migrate: a target left half-written by a run cut short is not taken for a database");
    rm_db(dst);
    T_EQ_INT(write_file("build/unit-set.db.importing", "half"), 0);
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(exists(dst) && !exists("build/unit-set.db.importing"));
    rm_db(dst);
    rm_db(src);
}

static void test_in_place(buf *rep)
{
    static const char path[] = "build/unit-place.db", old[] = "build/unit-place-old-server.db",
                      old2[] = "build/unit-place-old-server-2.db", conv[] = "build/unit-place.db.converted",
                      wal[] = "build/unit-place.db-wal", old_wal[] = "build/unit-place-old-server.db-wal";
    char kept[256], *db_before, *wal_before;
    size_t n_db = 0, n_wal = 0;
    sqlite3 *h = NULL;
    store *d;
    int stage;

    T_CASE("in place: an old server's database is converted, its files kept byte for byte");
    rm_db(old);
    rm_db(old2);
    rm_db(conv);
    T_EQ_INT(make_killed(path), 0);
    db_before = slurp(path, &n_db);
    wal_before = slurp(wal, &n_wal);
    T_ASSERT(migrate_in_place_needed(path));
    buf_reset(rep);
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), 1);
    T_ASSERT(report_says(rep, TL(TEXT_ENGLISH, server_migrate_accounts), 5ul));
    T_ASSERT(strcmp(kept, old) == 0);
    T_ASSERT(same_file(old, db_before, n_db) && same_file(old_wal, wal_before, n_wal));
    T_ASSERT(!exists(wal) && !exists(conv));
    d = store_open(path);
    T_ASSERT(d != NULL && logs_in(d, 2, "pilot-pass-1") && logs_in(d, 5, "pilot-pass-1"));
    store_close(d);

    T_CASE("in place: a database of this release is left alone, also right after a crash");
    T_ASSERT(!migrate_in_place_needed(path));
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), 0);
    T_ASSERT(!migrate_in_place_needed("build/unit-no-such.db") && !migrate_in_place_needed(":memory:"));

    T_CASE("in place: a second old database does not replace the first one kept");
    rm_db(path);
    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", path) == 0);
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), 1);
    T_ASSERT(strcmp(kept, old2) == 0 && same_file(old, db_before, n_db));

    /* Cut short: 0 before the first rename, 1 the old database has its new
     * name, 2 its -wal too. */
    for (stage = 0; stage < 3; stage++) {
        free(db_before);
        free(wal_before);
        T_CASE("in place: a conversion cut short is completed by the next start");
        rm_db(path);
        rm_db(old);
        rm_db(old2);
        rm_db(conv);
        T_EQ_INT(make_killed(path), 0);
        db_before = slurp(path, &n_db);
        wal_before = slurp(wal, &n_wal);
        if (stage == 0)
            T_EQ_INT(write_file(conv, "stale"), 0); /* must be made again, not trusted */
        else
            T_EQ_INT(run(path, conv, 0, MIGRATE_PW_FSD, rep), 0);
        if (stage >= 1)
            T_EQ_INT(rename(path, old), 0);
        if (stage >= 2)
            T_EQ_INT(rename(wal, old_wal), 0);
        T_ASSERT(migrate_in_place_needed(path));
        buf_reset(rep);
        T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), 1);
        T_ASSERT(strcmp(kept, old) == 0);
        T_ASSERT(same_file(old, db_before, n_db) && same_file(old_wal, wal_before, n_wal));
        T_ASSERT(!exists(conv) && !exists(wal));
        d = store_open(path);
        T_ASSERT(d != NULL && logs_in(d, 5, "pilot-pass-1"));
        store_close(d);
    }

    T_CASE("in place: refused while the old server has the database open, nothing changed");
    rm_db(path);
    rm_db(old);
    T_EQ_INT(make_killed(path), 0);
    free(db_before);
    free(wal_before);
    db_before = slurp(path, &n_db);
    wal_before = slurp(wal, &n_wal);
    T_ASSERT(sqlite3_open(path, &h) == SQLITE_OK &&
             sqlite3_exec(h, "SELECT count(*) FROM users", NULL, NULL, NULL) == SQLITE_OK);
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), -1);
    T_ASSERT(same_file(path, db_before, n_db) && same_file(wal, wal_before, n_wal) && !exists(old));
    sqlite3_db_config(h, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, NULL);
    sqlite3_close(h);
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), 1);
    free(db_before);
    free(wal_before);
    rm_db(path);
    rm_db(old);
    rm_db(old2);
    rm_db(conv);
}

/* What a start does with an old database it cannot convert: nothing. */
static void test_in_place_refused(buf *rep)
{
    static const char path[] = "build/unit-bad.db", old[] = "build/unit-bad-old-server.db",
                      conv[] = "build/unit-bad.db.converted", lock_path[] = "build/unit-bad.db.converting";
    char kept[256], *before, *half;
    size_t n = 0;
    FILE *f;
    int busy = 0;
    legacy_lock *a, *b;

    T_CASE("in place: a damaged database is left as it is, and nothing starts empty");
    rm_db(old);
    rm_db(conv);
    rm_db(path);
    T_ASSERT(from_dump(FIX "v1.0-sqlite.sql", path) == 0);
    before = slurp(path, &n);
    T_ASSERT(before != NULL && n > 8192);
    if (before == NULL)
        return;
    half = malloc(n);
    T_ASSERT(half != NULL);
    if (half == NULL) {
        free(before);
        return;
    }
    memcpy(half, before, n);
    memset(half + 4096, 0x5a, n - 4096); /* every page but the first, which holds the schema */
    f = fopen(path, "wb");
    T_ASSERT(f != NULL && fwrite(half, 1, n, f) == n && fclose(f) == 0);
    T_ASSERT(migrate_in_place_needed(path));
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), -1);
    T_ASSERT(same_file(path, half, n) && !exists(old) && !exists(conv) && !exists(lock_path));
    T_CASE("in place: a database cut off in the middle is left as it is");
    f = fopen(path, "wb");
    T_ASSERT(f != NULL && fwrite(before, 1, n / 2, f) == n / 2 && fclose(f) == 0);
    T_EQ_INT(migrate_in_place(path, kept, sizeof kept, rep), -1);
    T_ASSERT(same_file(path, before, n / 2) && !exists(old) && !exists(conv));
    free(half);
    free(before);
    rm_db(path);

    T_CASE("lock file: one holder; removed with it, and free again");
    a = legacy_lock_take(lock_path, 0, &busy);
    T_ASSERT(a != NULL && exists(lock_path));
    b = legacy_lock_take(lock_path, 50, &busy);
    T_ASSERT(b == NULL && busy == 1);
    legacy_lock_drop(a);
    T_ASSERT(!exists(lock_path));
    a = legacy_lock_take(lock_path, 0, &busy);
    T_ASSERT(a != NULL && busy == 0);
    legacy_lock_drop(a);
    a = legacy_lock_take("build/no-such-directory/x", 0, &busy);
    T_ASSERT(a == NULL && busy == 0);
    legacy_lock_drop(NULL);
}

/* ---- the older servers' environment ---- */

typedef struct {
    const char *name, *value;
} env_var;

static const char *fake_env(void *ctx, const char *name)
{
    const env_var *v = ctx;
    for (; v->name; v++)
        if (strcmp(v->name, name) == 0)
            return v->value;
    return NULL;
}

static void test_oldenv(void)
{
    static env_var compose[] = {{"DATABASE_SOURCE_NAME", "/db/openfsd.db?_pragma=busy_timeout(5000)&_pragma=x"},
                                {"DATABASE_AUTO_MIGRATE", "true"},
                                {"FSD_LISTEN_ADDRS", ":6809,:6810"},
                                {"CONNECTION_TIMEOUT_SECONDS", "120"},
                                {NULL, NULL}};
    static env_var web[] = {{"FSD_HTTP_SERVICE_ADDRESS", "http://localhost:13618"}, {"LISTEN_ADDR", ":80"},
                            {"DATABASE_SOURCE_NAME", "file:../openfsd.db"}, {NULL, NULL}};
    static env_var pg[] = {{"DATABASE_DRIVER", "postgres"}, {"DATABASE_SOURCE_NAME", "postgres://u:p@db/openfsd"},
                           {NULL, NULL}};
    static env_var other[] = {{"LISTEN_ADDR", ":9999"}, {"LOG_DEBUG", "true"}, {"DATABASE_SOURCE_NAME", ""},
                              {NULL, NULL}};
    static env_var mem[] = {{"DATABASE_SOURCE_NAME", ":memory:"}, {NULL, NULL}};
    oldenv e;
    T_CASE("old environment: the variables with an equivalent are found");
    T_EQ_INT(oldenv_read(&e, fake_env, compose), 1);
    T_ASSERT(strcmp(e.db, "/db/openfsd.db") == 0 && strcmp(e.fsd_listen, ":6809,:6810") == 0 &&
             strcmp(e.idle_s, "120") == 0 && e.http_addr == NULL && !e.other_db);
    T_ASSERT(strcmp(e.unused, "DATABASE_AUTO_MIGRATE") == 0);
    T_EQ_INT(oldenv_read(&e, fake_env, web), 1);
    T_ASSERT(strcmp(e.db, "../openfsd.db") == 0 && strcmp(e.http_addr, ":80") == 0);
    T_CASE("old environment: PostgreSQL is noticed, and its URL (a password) not kept as a path");
    T_EQ_INT(oldenv_read(&e, fake_env, pg), 1);
    T_ASSERT(e.other_db && e.db[0] == '\0');
    T_CASE("old environment: a stray LISTEN_ADDR of something else is not ours");
    T_EQ_INT(oldenv_read(&e, fake_env, other), 0);
    T_ASSERT(e.http_addr == NULL);
    T_EQ_INT(oldenv_read(&e, fake_env, mem), 1);
    T_ASSERT(e.db[0] == '\0');
}

void suite_migrate(void)
{
    buf rep;
    buf_init(&rep, 1u << 20);
    test_refuse_in_place();
    test_v1_sqlite(&rep);
    test_dev_rqlite(&rep);
    test_postgres_export(&rep);
    test_mysql_export(&rep);
    test_bad_input(&rep);
    test_set_and_json(&rep);
    test_in_place(&rep);
    test_in_place_refused(&rep);
    test_oldenv();
#ifndef _WIN32
    test_read_only_wal(&rep);
    test_unmerged_wal(&rep);
#endif
    buf_free(&rep);
}
