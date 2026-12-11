/* JSON, database, settings and auth. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/auth.h"
#include "app/settings.h"
#include "core/json.h"
#include "db/db.h"
#include "harness.h"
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

static void cfg_count(void *ctx, const char *k, const char *v)
{
    (void)k;
    (void)v;
    (*(int *)ctx)++;
}

static void test_db_and_auth(void)
{
    db *d = db_open(":memory:");
    db_user u, got, list[4];
    settings *st;
    settings_data sd;
    auth a;
    unsigned char h[32], csrf[32], csrf2[32];
    int cid, n, total, count = 0;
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
    test_db_and_auth();
}
