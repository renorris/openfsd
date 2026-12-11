/* JSON, database, settings and auth. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "app/auth.h"
#include "app/settings.h"
#include "core/json.h"
#include "crypto/crypto.h"
#include "db/db.h"
#include "harness.h"
#include "sqlite3.h"
#include "suites.h"

#define GO_SECRET "test-secret-0123456789abcdef0123456789"

static void test_json(void)
{
    json_tok t[64];
    char s[64];
    int64_t v;
    int n, i, b;
    buf out;
    const char *doc = "{\"a\": 1, \"b\": [true, false, null, \"x\\u00e9\\n\"], \"c\": {\"d\": -42}, \"e\": \"q\\\"\"}";

    T_CASE("json parse");
    n = json_parse(slice_cstr(doc), t, 64);
    T_ASSERT(n > 0);
    i = json_get(t, 0, "a");
    T_ASSERT(i > 0 && json_int(&t[i], 0, 10, &v) == 0 && v == 1);
    i = json_get(t, 0, "b");
    T_EQ_INT(t[i].size, 4);
    T_ASSERT(json_bool(&t[json_at(t, i, 0)], &b) == 0 && b == 1);
    T_ASSERT(t[json_at(t, i, 2)].kind == JSON_NULL);
    T_ASSERT(json_string(&t[json_at(t, i, 3)], s, sizeof s) == 0 && strcmp(s, "x\xc3\xa9\n") == 0);
    i = json_get(t, json_get(t, 0, "c"), "d");
    T_ASSERT(json_int(&t[i], -100, 100, &v) == 0 && v == -42);
    i = json_get(t, 0, "e");
    T_ASSERT(json_string(&t[i], s, sizeof s) == 0 && strcmp(s, "q\"") == 0);
    T_ASSERT(json_get(t, 0, "missing") < 0);

    T_CASE("json rejects malformed input");
    T_ASSERT(json_parse(slice_cstr("{\"a\":1,}"), t, 64) < 0);
    T_ASSERT(json_parse(slice_cstr("{\"a\" 1}"), t, 64) < 0);
    T_ASSERT(json_parse(slice_cstr("[1, 2"), t, 64) < 0);
    T_ASSERT(json_parse(slice_cstr("\"bad \\x escape\""), t, 64) < 0);
    T_ASSERT(json_parse(slice_cstr("{} trailing"), t, 64) < 0);
    T_ASSERT(json_parse(slice_cstr("[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]"), t, 64) <
             0);
    T_ASSERT(json_parse(slice_cstr("[1,2,3,4,5]"), t, 3) < 0);

    T_CASE("json write escapes and fixes Latin-1");
    buf_init(&out, 256);
    json_put_string(&out, "a\"b\\c\n\x01 caf\xe9 \xc3\xa9");
    T_ASSERT(out.len > 0);
    buf_putc(&out, '\0');
    T_ASSERT(strcmp(out.p, "\"a\\\"b\\\\c\\n\\u0001 caf\xc3\xa9 \xc3\xa9\"") == 0);
    buf_free(&out);
}

static int read_fixture(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f == NULL)
        return -1;
    n = fread(out, 1, cap - 1, f);
    fclose(f);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r'))
        n--;
    out[n] = '\0';
    return 0;
}

/* Sign arbitrary header/payload JSON with GO_SECRET, so the parser sees
 * exactly these bytes behind a valid signature. pad appends '='. */
static const char *signed_jwt(const char *hdr, const char *pay, int pad)
{
    static char tok[2048];
    unsigned char mac[32];
    size_t o = 0;
    o += base64_encode((const unsigned char *)hdr, strlen(hdr), tok + o, 1);
    tok[o++] = '.';
    o += base64_encode((const unsigned char *)pay, strlen(pay), tok + o, 1);
    hmac_sha256(GO_SECRET, strlen(GO_SECRET), tok, o, mac);
    tok[o++] = '.';
    o += base64_encode(mac, 32, tok + o, 1);
    if (pad)
        tok[o++] = '=';
    tok[o] = '\0';
    return tok;
}

static void test_jwt_strict(void)
{
#define H "{\"alg\":\"HS256\",\"typ\":\"JWT\"}"
#define P0 "{\"iss\":\"openfsd\",\"exp\":2000,\"token_type\":\"access\",\"cid\":5,\"network_rating\":1"
    static const struct {
        const char *why, *hdr, *pay;
    } BAD[] = {
        /* Go's encoding/json keeps the last duplicate; we used to keep the first. */
        {"duplicate cid", H, P0 ",\"cid\":6}"},
        {"duplicate token_type", H, P0 ",\"token_type\":\"refresh\"}"},
        {"escaped key Go would decode", H, P0 ",\"t\\u006fken_type\":\"refresh\"}"},
        {"duplicate alg", "{\"alg\":\"HS256\",\"alg\":\"none\"}", P0 "}"},
        {"crit header", "{\"alg\":\"HS256\",\"crit\":[\"b64\"],\"b64\":false}", P0 "}"},
        {"header not an object", "[\"HS256\"]", P0 "}"},
        /* Malformed optional claims used to be ignored. */
        {"nbf as string", H, P0 ",\"nbf\":\"1500\"}"},
        {"nbf with exponent", H, P0 ",\"nbf\":1.5e3}"},
        {"nbf fraction in the future", H, P0 ",\"nbf\":1000.5}"},
        {"iat as string", H, P0 ",\"iat\":\"x\"}"},
        {"jti as number", H, P0 ",\"jti\":7}"},
        {"epoch as string", H, P0 ",\"epoch\":\"7\"}"},
        {"epoch negative", H, P0 ",\"epoch\":-1}"},
        {"first_name as number", H, P0 ",\"first_name\":5}"},
        /* Go's int fields refuse fractions; we used to truncate. */
        {"cid with fraction", H, "{\"iss\":\"openfsd\",\"exp\":2000,\"token_type\":\"access\",\"cid\":5.9,\"network_rating\":1}"},
        {"cid as string", H, "{\"iss\":\"openfsd\",\"exp\":2000,\"token_type\":\"access\",\"cid\":\"5\",\"network_rating\":1}"},
        {"exp missing", H, "{\"iss\":\"openfsd\",\"token_type\":\"access\",\"cid\":5,\"network_rating\":1}"},
        {"exp beyond int64", H, "{\"iss\":\"openfsd\",\"exp\":99999999999999999999,\"token_type\":\"access\",\"cid\":5,\"network_rating\":1}"},
        {"exp as string", H, "{\"iss\":\"openfsd\",\"exp\":\"2000\",\"token_type\":\"access\",\"cid\":5,\"network_rating\":1}"},
        {"empty token_type", H, "{\"iss\":\"openfsd\",\"exp\":2000,\"token_type\":\"\",\"cid\":5,\"network_rating\":1}"},
        {"payload array", H, "[1]"},
    };
    auth_claims got;
    size_t i;
    T_CASE("jwt: ambiguous or mistyped claims are rejected even when signed");
    for (i = 0; i < sizeof BAD / sizeof BAD[0]; i++)
        if (auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(BAD[i].hdr, BAD[i].pay, 0)), 1000, &got) == 0)
            t_fail(__FILE__, __LINE__, "accepted: %s", BAD[i].why);

    T_CASE("jwt: padded signature segment rejected (golang-jwt is unpadded)");
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(H, P0 "}", 0)), 1000, &got) == 0);
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(H, P0 "}", 1)), 1000, &got) != 0);

    T_CASE("jwt: valid optional claims still accepted");
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(H, P0 ",\"nbf\":999.5,\"iat\":999,\"jti\":\"x\",\"epoch\":3}", 0)),
                             1000, &got) == 0);
    T_EQ_INT(got.epoch, 3);
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(H, "{\"iss\":\"openfsd\",\"exp\":1000.25,\"token_type\":\"fsd\",\"cid\":5,\"network_rating\":1}", 0)),
                             1000, &got) == 0); /* 1000.25 > 1000 */
    T_EQ_INT(got.exp, 1001);
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(signed_jwt(H, P0 ",\"kid\":\"k1\",\"aud\":[\"x\"]}", 0)), 1000, &got) == 0);
    T_EQ_INT(got.epoch, 0); /* absent, as in Go tokens */
#undef H
#undef P0
}

static void test_jwt(void)
{
    char tok[2048];
    auth_claims c, got;
    buf b;
    long long now = (long long)time(NULL);

    T_CASE("jwt: token signed by main's Go server verifies");
    T_ASSERT(read_fixture("tests/fixtures/jwt/main-go-fsd.jwt", tok, sizeof tok) == 0);
    T_ASSERT(auth_jwt_verify(GO_SECRET, slice_cstr(tok), now, &got) == 0);
    T_ASSERT(strcmp(got.token_type, "fsd") == 0);
    T_EQ_INT(got.cid, 1000);
    T_EQ_INT(got.network_rating, 5);
    T_ASSERT(strcmp(got.first_name, "Ada") == 0 && strcmp(got.last_name, "Lovelace") == 0);
    T_ASSERT(auth_jwt_verify("wrong-secret-wrong-secret-wrong-secret", slice_cstr(tok), now, &got) != 0);

    T_CASE("jwt: sign/verify round trip, expiry, tampering");
    memset(&c, 0, sizeof c);
    memcpy(c.token_type, "access", 7);
    c.cid = 42;
    c.network_rating = 11;
    memcpy(c.first_name, "J\"o", 4);
    buf_init(&b, 4096);
    T_ASSERT(auth_jwt_sign(GO_SECRET, &c, now, 60, &b) == 0);
    T_ASSERT(auth_jwt_verify(GO_SECRET, buf_slice(&b), now, &got) == 0);
    T_EQ_INT(got.cid, 42);
    T_EQ_INT(got.network_rating, 11);
    T_ASSERT(strcmp(got.first_name, "J\"o") == 0);
    T_ASSERT(auth_jwt_verify(GO_SECRET, buf_slice(&b), now + 61, &got) != 0); /* expired */
    T_ASSERT(auth_jwt_verify(GO_SECRET, buf_slice(&b), now - 120, &got) != 0); /* not yet valid */
    {
        char *dot = memchr(b.p, '.', b.len);
        dot[3] = dot[3] == 'A' ? 'B' : 'A'; /* flip a payload byte */
        T_ASSERT(auth_jwt_verify(GO_SECRET, buf_slice(&b), now, &got) != 0);
    }
    buf_free(&b);

    T_CASE("jwt: alg none rejected");
    /* {"alg":"none","typ":"JWT"} . {"iss":"openfsd","exp":4162227678,"token_type":"fsd","cid":1,"network_rating":12} . */
    T_ASSERT(auth_jwt_verify(GO_SECRET,
                             slice_cstr("eyJhbGciOiJub25lIiwidHlwIjoiSldUIn0.eyJpc3MiOiJvcGVuZnNkIiwiZXhwIjo0MTYyMjI3Njc4"
                                        "LCJ0b2tlbl90eXBlIjoiZnNkIiwiY2lkIjoxLCJuZXR3b3JrX3JhdGluZyI6MTJ9."),
                             now, &got) != 0);
    T_ASSERT(!auth_looks_like_jwt(slice_cstr("hunter22")));
}

static void test_settings_weak_secret(void)
{
    static const char *const weak[] = {"", "x", "0123456789abcdef0123456789abcde"}; /* 0, 1, 31 chars */
    static const char go_secret[] = "0123456789abcdef0123456789abcdef";             /* main: 32 hex */
    settings_data sd;
    char stored[129];
    size_t i;
    T_CASE("settings: an empty or short stored JWT secret is replaced at load");
    for (i = 0; i < sizeof weak / sizeof weak[0]; i++) {
        db *d = db_open(":memory:");
        settings *st;
        T_ASSERT(d != NULL);
        if (d == NULL)
            return;
        T_EQ_INT(db_config_set(d, SETTINGS_KEY_JWT_SECRET, weak[i]), 0);
        st = settings_load(d);
        T_ASSERT(st != NULL);
        if (st) {
            settings_get(st, &sd);
            T_EQ_INT(strlen(sd.jwt_secret), 64);
            T_EQ_INT(db_config_get(d, SETTINGS_KEY_JWT_SECRET, stored, sizeof stored), 0);
            T_ASSERT(strcmp(stored, sd.jwt_secret) == 0); /* persisted */
            settings_free(st);
        }
        db_close(d);
    }
    T_CASE("settings: main's 32-character secret is kept (its tokens keep verifying)");
    {
        db *d = db_open(":memory:");
        settings *st;
        T_ASSERT(d != NULL);
        if (d == NULL)
            return;
        T_EQ_INT(db_config_set(d, SETTINGS_KEY_JWT_SECRET, go_secret), 0);
        st = settings_load(d);
        T_ASSERT(st != NULL);
        if (st) {
            settings_get(st, &sd);
            T_ASSERT(strcmp(sd.jwt_secret, go_secret) == 0);
            settings_free(st);
        }
        db_close(d);
    }
}

static void test_password_policy(void)
{
    char pw[80], h[DB_HASH_MAX];
    memset(pw, 'p', sizeof pw);
    T_CASE("password policy: 8..72 bytes, so bcrypt never silently truncates a new password");
    T_ASSERT(auth_password_problem(slice_make(pw, 7)) != NULL);
    T_ASSERT(auth_password_problem(slice_make(pw, 8)) == NULL);
    T_ASSERT(auth_password_problem(slice_make(pw, 72)) == NULL);
    T_ASSERT(auth_password_problem(slice_make(pw, 73)) != NULL);
    T_EQ_INT(auth_hash_password(slice_make(pw, 73), h), -1);
    T_EQ_INT(auth_hash_password(slice_make(pw, 7), h), -1);
    T_EQ_INT(auth_hash_password(slice_make(pw, 72), h), 0);
    /* The truncation the cap prevents: byte 73+ never mattered. */
    T_ASSERT(bcrypt_verify(slice_make(pw, 80), slice_cstr(h)));
}

static void cfg_count(void *ctx, const char *k, const char *v)
{
    (void)k;
    (void)v;
    (*(int *)ctx)++;
}

/* The DB holds password hashes and the JWT secret: owner-only on POSIX,
 * for the main file and the -wal/-shm files SQLite creates beside it. */
static void test_db_file_mode(void)
{
#ifndef _WIN32
    static const char *const files[] = {"build/unit-dbmode.db", "build/unit-dbmode.db-wal", "build/unit-dbmode.db-shm"};
    mode_t old = umask(022); /* the common default; would leave 0644 */
    db *d;
    size_t i;
    T_CASE("db files are created 0600 under umask 022");
    for (i = 0; i < 3; i++)
        remove(files[i]);
    d = db_open(files[0]);
    T_ASSERT(d != NULL);
    for (i = 0; d && i < 3; i++) {
        struct stat sb;
        if (stat(files[i], &sb) != 0) {
            t_fail(__FILE__, __LINE__, "%s missing", files[i]);
            continue;
        }
        if ((sb.st_mode & 0077) != 0)
            t_fail(__FILE__, __LINE__, "%s has mode %o", files[i], (unsigned)(sb.st_mode & 0777));
    }
    db_close(d);
    for (i = 0; i < 3; i++)
        remove(files[i]);
    umask(old);
#endif
}

/* Deleted password hashes and token hashes must not linger in free pages. */
static void test_db_secure_delete(void)
{
    static const char path[] = "build/unit-securedel.db";
    static const char marker[] = "$2b$10$DELETEDACCOUNTMARKERxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    db *d;
    db_user u;
    FILE *f;
    char *data;
    long n;
    size_t i, mlen = sizeof marker - 1, found = 0;
    T_CASE("db: a deleted user's password hash is zeroed in the file");
    remove(path);
    d = db_open(path);
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    memset(&u, 0, sizeof u);
    memcpy(u.password_hash, marker, sizeof marker);
    u.network_rating = 1;
    T_EQ_INT(db_user_create(d, &u), 0);
    T_EQ_INT(db_user_delete(d, u.cid), 0);
    db_close(d); /* checkpoints the WAL into the main file */
    f = fopen(path, "rb");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n);
    T_ASSERT(data != NULL && fread(data, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    for (i = 0; data && i + mlen <= (size_t)n; i++)
        found += memcmp(data + i, marker, mlen) == 0;
    T_EQ_INT(found, 0);
    free(data);
    remove(path);
}

static void test_db_newer_schema(void)
{
    static const char path[] = "build/unit-newer.db";
    sqlite3 *h = NULL;
    db *d;
    T_CASE("db: a schema newer than the binary is refused, not reused");
    remove(path);
    T_ASSERT(sqlite3_open(path, &h) == SQLITE_OK &&
             sqlite3_exec(h, "PRAGMA user_version = 99", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(h);
    d = db_open(path);
    T_ASSERT(d == NULL);
    db_close(d);
    remove(path);
}

static void test_db_and_auth(void)
{
    db *d = db_open(":memory:");
    db_user u, got, list[4];
    settings *st;
    settings_data sd;
    auth a;
    unsigned char h[32], csrf[32], csrf2[32];
    int cid, n, total, i, count = 0;
    long long exp, id;
    char tok[64];
    db_token toks[4];
    fsd_auth_result r;
    buf jb;
    auth_claims c;

    T_CASE("db open + migrate");
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;

    T_CASE("settings defaults persisted");
    st = settings_load(d);
    T_ASSERT(st != NULL);
    settings_get(st, &sd);
    T_EQ_INT(strlen(sd.jwt_secret), 64);
    T_ASSERT(strcmp(sd.server_ident, "OPENFSD") == 0);
    T_ASSERT(db_config_each(d, cfg_count, &count) == 0);
    T_EQ_INT(count, 6);
    T_EQ_INT(settings_set(st, SETTINGS_KEY_WELCOME, "hello\nworld"), 0);
    T_EQ_INT(settings_set(st, "NOPE", "x"), -2);
    T_EQ_INT(settings_set(st, SETTINGS_KEY_JWT_SECRET, "short"), -2);
    {
        /* Not even a strong one: only rotation sets the secret. */
        char before[129];
        settings_jwt_secret(st, before);
        T_EQ_INT(settings_set(st, SETTINGS_KEY_JWT_SECRET, "attacker-chosen-secret-0123456789abcdef"), -2);
        settings_get(st, &sd);
        T_ASSERT(strcmp(sd.jwt_secret, before) == 0);
        T_EQ_INT(settings_rotate_secret(st), 0);
        settings_get(st, &sd);
        T_ASSERT(strcmp(sd.jwt_secret, before) != 0 && strlen(sd.jwt_secret) == 64);
    }
    settings_get(st, &sd);
    T_ASSERT(strcmp(sd.welcome_message, "hello\nworld") == 0);

    T_CASE("users CRUD and search");
    memset(&u, 0, sizeof u);
    T_ASSERT(auth_hash_password(slice_cstr("correct horse"), u.password_hash) == 0);
    memcpy(u.first_name, "Ada", 4);
    memcpy(u.last_name, "Lovelace", 9);
    u.network_rating = 5;
    T_EQ_INT(db_user_create(d, &u), 0);
    T_ASSERT(u.cid > 0);
    cid = u.cid;
    memset(&u, 0, sizeof u);
    u.cid = 1000;
    memcpy(u.password_hash, "x", 2);
    u.network_rating = 1;
    T_EQ_INT(db_user_create(d, &u), 0);
    T_EQ_INT(db_user_create(d, &u), DB_CONFLICT);
    T_EQ_INT(db_user_get(d, cid, &got), 0);
    T_ASSERT(strcmp(got.last_name, "Lovelace") == 0);
    T_EQ_INT(db_user_get(d, 99999, &got), DB_NOT_FOUND);
    got.network_rating = 7;
    T_EQ_INT(db_user_update(d, &got), 0);
    T_EQ_INT(db_user_get(d, cid, &got), 0);
    T_EQ_INT(got.network_rating, 7);
    T_EQ_INT(db_user_list(d, "love", 0, list, 4, &n, &total), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(total, 1);
    T_EQ_INT(db_user_list(d, "", 0, list, 1, &n, &total), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(total, 2);
    T_EQ_INT(db_user_list(d, "100", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 1);
    T_EQ_INT(list[0].cid, 1000);
    T_CASE("user search treats % and _ literally");
    T_EQ_INT(db_user_list(d, "%", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(db_user_list(d, "1_0", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(db_user_list(d, "_", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(db_user_list(d, "1000", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 1);
    T_EQ_INT(db_user_list(d, "10000", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);

    T_CASE("web sessions");
    memset(h, 7, sizeof h);
    memset(csrf, 9, sizeof csrf);
    T_EQ_INT(db_session_create(d, h, cid, csrf, 100), 0);
    T_EQ_INT(db_session_get(d, h, &n, csrf2, &exp), 0);
    T_EQ_INT(n, cid);
    T_EQ_INT(exp, 100);
    T_ASSERT(memcmp(csrf, csrf2, 32) == 0);
    T_EQ_INT(db_session_purge(d, 101), 0);
    T_EQ_INT(db_session_get(d, h, &n, csrf2, &exp), DB_NOT_FOUND);

    a.d = d;
    a.s = st;

    T_CASE("api tokens: create, check, list, revoke");
    T_EQ_INT(auth_api_token_create(&a, cid, "ci", 0, tok, &id), 0);
    T_ASSERT(strncmp(tok, "ofsd_", 5) == 0 && strlen(tok) == 48);
    T_EQ_INT(auth_api_token_check(&a, slice_cstr(tok), &got), 0);
    T_EQ_INT(got.cid, cid);
    T_ASSERT(auth_api_token_check(&a, slice_cstr("ofsd_nope"), &got) != 0);
    T_CASE("api tokens: prefix, length and expiry");
    {
        char tok2[64], big[200];
        long long id2;
        T_ASSERT(auth_api_token_check(&a, slice_cstr("ofsd_"), &got) != 0);
        T_ASSERT(auth_api_token_check(&a, slice_cstr(tok + 5), &got) != 0); /* without prefix */
        T_ASSERT(auth_api_token_check(&a, slice_make(tok, strlen(tok) - 1), &got) != 0);
        memset(big, 'A', sizeof big);
        memcpy(big, tok, strlen(tok));
        T_ASSERT(auth_api_token_check(&a, slice_make(big, sizeof big), &got) != 0);
        T_EQ_INT(auth_api_token_create(&a, cid, "old", (long long)time(NULL) - 1, tok2, &id2), 0);
        T_ASSERT(auth_api_token_check(&a, slice_cstr(tok2), &got) != 0); /* expired */
        T_ASSERT(strcmp(tok, tok2) != 0);
        /* The hourly purge removes the expired token and keeps the other. */
        T_EQ_INT(db_token_purge(d, (long long)time(NULL)), 0);
    }
    T_EQ_INT(db_token_list(d, cid, toks, 4, &n), 0);
    T_EQ_INT(n, 1);
    T_ASSERT(toks[0].last_used_at > 0);
    T_EQ_INT(db_token_delete(d, id, cid + 1), DB_NOT_FOUND);
    T_EQ_INT(db_token_delete(d, id, cid), 0);
    T_ASSERT(auth_api_token_check(&a, slice_cstr(tok), &got) != 0);

    T_CASE("fsd auth: password");
    auth_fsd_callback(&a, cid, "correct horse", 13, &r);
    T_EQ_INT(r.ok, 1);
    T_EQ_INT(r.max_rating, 7);
    T_ASSERT(strcmp(r.first_name, "Ada") == 0);
    auth_fsd_callback(&a, cid, "wrong horse", 11, &r);
    T_EQ_INT(r.ok, 0);
    auth_fsd_callback(&a, 424242, "correct horse", 13, &r);
    T_EQ_INT(r.ok, 0);

    T_CASE("fsd auth: token capped by current account rating");
    memset(&c, 0, sizeof c);
    memcpy(c.token_type, "fsd", 4);
    c.cid = cid;
    c.network_rating = 12;
    T_EQ_INT(db_user_get(d, cid, &got), 0);
    c.epoch = got.token_epoch; /* as web's sign() does */
    buf_init(&jb, 4096);
    settings_get(st, &sd);
    T_ASSERT(auth_jwt_sign(sd.jwt_secret, &c, (long long)time(NULL), 300, &jb) == 0);
    auth_fsd_callback(&a, cid, jb.p, jb.len, &r);
    T_EQ_INT(r.ok, 1);
    T_EQ_INT(r.max_rating, 7);
    auth_fsd_callback(&a, cid + 1, jb.p, jb.len, &r); /* cid mismatch */
    T_EQ_INT(r.ok, 0);
    T_EQ_INT(settings_rotate_secret(st), 0); /* rotation invalidates */
    auth_fsd_callback(&a, cid, jb.p, jb.len, &r);
    T_EQ_INT(r.ok, 0);
    buf_free(&jb);

    T_CASE("a recreated CID does not inherit the deleted account's tokens");
    {
        db_user v;
        int e1;
        memset(&v, 0, sizeof v);
        v.cid = 777;
        v.network_rating = 12;
        T_ASSERT(auth_hash_password(slice_cstr("first owner"), v.password_hash) == 0);
        T_EQ_INT(db_user_create(d, &v), 0);
        T_EQ_INT(db_user_get(d, 777, &got), 0);
        e1 = got.token_epoch;
        T_ASSERT(e1 > 0);           /* new accounts never share the Go-token epoch 0 */
        T_EQ_INT(v.token_epoch, e1); /* written back */
        memset(&c, 0, sizeof c);
        memcpy(c.token_type, "fsd", 4);
        c.cid = 777;
        c.network_rating = 12;
        c.epoch = e1;
        buf_init(&jb, 4096);
        settings_get(st, &sd);
        T_ASSERT(auth_jwt_sign(sd.jwt_secret, &c, (long long)time(NULL), 300, &jb) == 0);
        auth_fsd_callback(&a, 777, jb.p, jb.len, &r);
        T_EQ_INT(r.ok, 1);
        T_EQ_INT(db_user_delete(d, 777), 0);
        memset(&v, 0, sizeof v);
        v.cid = 777;
        v.network_rating = 1;
        T_ASSERT(auth_hash_password(slice_cstr("second owner"), v.password_hash) == 0);
        T_EQ_INT(db_user_create(d, &v), 0);
        auth_fsd_callback(&a, 777, jb.p, jb.len, &r);
        T_EQ_INT(r.ok, 0);
        buf_free(&jb);
        T_EQ_INT(db_user_delete(d, 777), 0);
    }

    T_CASE("CIDs past INT_MAX are refused, not truncated");
    {
        db_user v;
        memset(&v, 0, sizeof v);
        v.cid = 2147483647;
        v.network_rating = 1;
        memcpy(v.password_hash, "x", 2);
        T_EQ_INT(db_user_create(d, &v), 0); /* the largest CID that fits */
        memset(&v, 0, sizeof v);           /* auto-assign: would be 2^31 */
        v.network_rating = 1;
        memcpy(v.password_hash, "x", 2);
        T_ASSERT(db_user_create(d, &v) != 0);
        T_ASSERT(v.cid >= 0);
        T_EQ_INT(db_user_list(d, "", 0, list, 4, &n, &total), 0);
        for (i = 0; i < n; i++)
            T_ASSERT(list[i].cid > 0);
        T_EQ_INT(db_user_delete(d, 2147483647), 0);
    }

    T_CASE("deleting a user cascades");
    T_EQ_INT(db_session_create(d, h, cid, csrf, 1LL << 40), 0);
    T_EQ_INT(db_user_delete(d, cid), 0);
    T_EQ_INT(db_session_get(d, h, &n, csrf2, &exp), DB_NOT_FOUND);
    T_EQ_INT(db_user_delete(d, cid), DB_NOT_FOUND);

    settings_free(st);
    db_close(d);
}

void suite_app(void)
{
    test_json();
    test_jwt();
    test_jwt_strict();
    test_settings_weak_secret();
    test_password_policy();
    test_db_file_mode();
    test_db_secure_delete();
    test_db_newer_schema();
    test_db_and_auth();
}
