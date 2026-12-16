/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd migrate: data from every earlier release, using what those releases
 * actually wrote (tests/fixtures/legacy/). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/migrate.h"
#include "app/settings.h"
#include "core/buf.h"
#include "crypto/crypto.h"
#include "store/store.h"
#include "harness.h"
#include "suites.h"
#include "sqlite3.h"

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
    char p[256];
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
    buf_reset(rep);
    return migrate_run(&o, rep);
}

static int report_has(buf *rep, const char *s)
{
    buf_putc(rep, '\0');
    rep->len--;
    return !rep->err && strstr(rep->p, s) != NULL;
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
    T_ASSERT(report_has(rep, "accounts: 4 to import"));
    T_ASSERT(report_has(rep, "dry run: nothing written"));
    T_ASSERT(!exists(dst));

    T_CASE("migrate: v1.0-beta.9 SQLite keeps CIDs, hashes, names and settings");
    T_EQ_INT(run(src, dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_has(rep, "source: openfsd v1.0 (SQLite)"));
    T_ASSERT(report_has(rep, "accounts: 4 imported"));
    T_ASSERT(report_has(rep, "administrator: CID 1\n"));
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
    T_ASSERT(report_has(rep, "users: 4 rows"));
    T_ASSERT(!exists("build/unit-migrated-again.db"));
    T_EQ_INT(run(dst, "build/unit-migrated-again.db", 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_has(rep, "source: this release's database (sqlite)"));
    T_ASSERT(report_has(rep, "verified: every table matches the source row for row"));
    {
        store *a = store_open(dst), *b = store_open("build/unit-migrated-again.db");
        T_ASSERT(a != NULL && b != NULL);
        if (a && b) {
            T_EQ_INT(migrate_verify(a, b, NULL), 0);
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
    T_ASSERT(report_has(rep, "Go dev line"));
    T_ASSERT(report_has(rep, "REQUIRE_PILOT_PPL: no equivalent in this release; dropped"));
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
    char v[2048];
    T_CASE("migrate: PostgreSQL export; bad hashes and ratings are imported and reported");
    rm_db(dst);
    T_EQ_INT(run(FIX "v1.0-postgres.jsonl", dst, 0, MIGRATE_PW_FSD, rep), 0);
    T_ASSERT(report_has(rep, "source: export from openfsd v1.0 (PostgreSQL)"));
    T_ASSERT(report_has(rep, "CID 1000003: password is not a bcrypt hash"));
    T_ASSERT(report_has(rep, "CID 1000004: network rating 99 is out of range; imported as OBS"));
    T_ASSERT(report_has(rep, "SOMETHING_ELSE: no equivalent"));
    T_ASSERT(report_has(rep, "1 without a usable password"));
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
    T_ASSERT(report_has(rep, "keep their FSD password"));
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
    T_ASSERT(report_has(rep, "CID 0: CID out of range; skipped"));
    T_ASSERT(report_has(rep, "CID 3000000000: CID out of range; skipped"));
    T_ASSERT(report_has(rep, "CID 7: duplicate CID; kept the first"));
    T_ASSERT(report_has(rep, "accounts: 1 imported, 3 skipped"));
    T_ASSERT(report_has(rep, "JWT_SECRET_KEY: unusable length"));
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
    T_ASSERT(report_has(rep, "CID 9: name or email shortened or cleaned to fit"));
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
    T_ASSERT(report_has(rep, "accounts: 4 imported"));
    rm_db(dst);

    T_CASE("migrate: unmerged WAL changes are refused, not silently skipped");
    T_ASSERT(chmod(dir, 0755) == 0);
    f = fopen(wal, "wb");
    T_ASSERT(f != NULL && fputs("pending", f) >= 0);
    if (f)
        fclose(f);
    T_ASSERT(chmod(dir, 0555) == 0);
    /* root ignores directory permissions and reads it normally */
    if (geteuid() != 0) {
        T_EQ_INT(run(db_path, dst, 0, MIGRATE_PW_FSD, rep), -1);
        T_ASSERT(!exists(dst));
    }
    chmod(dir, 0755);
    rm_db(db_path);
    remove(dir);
}
#endif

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
#ifndef _WIN32
    test_read_only_wal(&rep);
#endif
    buf_free(&rep);
}
