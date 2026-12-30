/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The storage interface, run on every configured backend (see
 * store_env.h): SQLite always, PostgreSQL with PG=1 and OPENFSD_TEST_PG. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/auth.h"
#include "app/settings.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "store/backend.h"
#include "store/store.h"
#include "store_env.h"
#include "suites.h"

static store_user mkuser(int cid, int rating)
{
    store_user u;
    memset(&u, 0, sizeof u);
    u.cid = cid;
    u.network_rating = rating;
    memcpy(u.password_hash, "x", 2);
    return u;
}

static void cfg_count(void *ctx, const char *k, const char *v)
{
    (void)k;
    (void)v;
    (*(int *)ctx)++;
}

/* All runs of a login, as the servers do them. */
static void fsd_login(auth *a, int cid, const char *secret, size_t n, fsd_auth_result *r)
{
    int runs = 0;
    memset(r, 0, sizeof *r);
    do
        auth_fsd_callback(a, cid, secret, n, r);
    while (r->then != 0 && ++runs < 3);
    T_EQ_INT(r->then, 0);
}

/* The store as it is, with one call of the test's own (store.h: the store does
 * not answer; something else happens at the same moment). */
static store_ops my_ops;
static const store_ops *real_ops;
static int nget, nget_ok; /* user_get: so many of them answer, then none does; -1: all */
static int lower_at;      /* before this one the rating is taken away */

static int my_user_get(store *s, int cid, store_user *out)
{
    nget++;
    if (nget_ok >= 0 && nget > nget_ok)
        return -1;
    if (lower_at == nget) {
        store_user u;
        T_EQ_INT(real_ops->user_get(s, cid, &u), 0);
        u.network_rating = 0;
        u.token_epoch++;
        T_EQ_INT(real_ops->user_update(s, &u), 0);
    }
    return real_ops->user_get(s, cid, out);
}

static void ops_mine(store *d)
{
    real_ops = d->ops;
    my_ops = *d->ops;
    my_ops.user_get = my_user_get;
    d->ops = &my_ops;
    nget = lower_at = 0;
    nget_ok = -1;
}

/* One token login: 1 it is right, 0 wrong, -1 nobody knows. */
static int token_login(auth *a, const char *secret, const auth_claims *c, int cid, fsd_auth_result *r)
{
    buf jb;
    buf_init(&jb, 4096);
    T_ASSERT(auth_jwt_sign(secret, c, (long long)time(NULL), 300, &jb) == 0);
    fsd_login(a, cid, jb.p, jb.len, r);
    buf_free(&jb);
    return r->ok ? 1 : r->unavailable ? -1 : 0;
}

/* What an account has to be when somebody logs in with it. */
static void account_checks(store *d, auth *a, settings *st)
{
    settings_data sd;
    store_user u, other;
    fsd_auth_result r;
    auth_claims c, x;
    fsd_auth_state t;
    int i;

    memset(&u, 0, sizeof u);
    u.cid = 1200;
    u.network_rating = 5;
    T_EQ_INT(auth_hash_password(slice_cstr("correct horse"), u.password_hash), 0);
    T_EQ_INT(store_user_create(d, &u), 0);
    other = u; /* with the same epoch, as all have that were imported */
    other.cid = 1201;
    T_EQ_INT(store_user_create(d, &other), 0);
    settings_get(st, &sd);
    memset(&c, 0, sizeof c);
    memcpy(c.token_type, "fsd", 4);
    c.cid = 1200;
    c.network_rating = 5;
    c.epoch = u.token_epoch;

    T_CASE("fsd auth: a token is right only for its account, for connecting, and until the account is changed");
    T_EQ_INT(token_login(a, sd.jwt_secret, &c, 1200, &r), 1);
    T_EQ_INT(r.epoch, u.token_epoch);
    T_EQ_INT(token_login(a, sd.jwt_secret, &c, 1201, &r), 0);
    x = c;
    memcpy(x.token_type, "access", 7);
    T_EQ_INT(token_login(a, sd.jwt_secret, &x, 1200, &r), 0);
    x = c;
    x.epoch = u.token_epoch - 1;
    T_EQ_INT(token_login(a, sd.jwt_secret, &x, 1200, &r), 0);
    x = c;
    x.network_rating = 2; /* the lower one counts, whichever it is */
    T_EQ_INT(token_login(a, sd.jwt_secret, &x, 1200, &r), 1);
    T_EQ_INT(r.max_rating, 2);
    u.network_rating = 1;
    T_EQ_INT(store_user_update(d, &u), 0);
    T_EQ_INT(token_login(a, sd.jwt_secret, &c, 1200, &r), 1);
    T_EQ_INT(r.max_rating, 1);
    u.network_rating = 5;
    T_EQ_INT(store_user_update(d, &u), 0);

    T_CASE("fsd auth: the epoch is the one that was read with the password");
    fsd_login(a, 1200, "correct horse", 13, &r);
    T_EQ_INT(r.ok, 1);
    T_EQ_INT(r.epoch, u.token_epoch);

    T_CASE("fsd auth: a store that does not answer is not a wrong password, nor a wrong token");
    ops_mine(d);
    for (i = 0; i < 2; i++) { /* at the first look, and after the check */
        nget = 0;
        nget_ok = i;
        fsd_login(a, 1200, "correct horse", 13, &r);
        T_EQ_INT(r.ok, 0);
        T_EQ_INT(r.unavailable, 1);
    }
    nget = 0;
    nget_ok = 1;
    fsd_login(a, 1200, "wrong horse", 11, &r); /* the check said so before the store was gone */
    T_EQ_INT(r.ok, 0);
    T_EQ_INT(r.unavailable, 0);
    nget_ok = 0;
    T_EQ_INT(token_login(a, sd.jwt_secret, &c, 1200, &r), -1);
    nget = 0;
    nget_ok = -1;
    fsd_login(a, 424242, "correct horse", 13, &r); /* it answers: there is no such account */
    T_EQ_INT(r.ok, 0);
    T_EQ_INT(r.unavailable, 0);
    T_EQ_INT(token_login(a, sd.jwt_secret, &x, 1000, &r), 0);

    T_CASE("account checks: a rating that is taken away while the password is checked counts");
    nget = 0;
    lower_at = 2;
    memset(&t, 0, sizeof t);
    T_EQ_INT(auth_password(a, &t, 1200, slice_cstr("correct horse"), 1, &u), AUTH_NEXT_CHECK);
    T_EQ_INT(auth_password(a, &t, 1200, slice_cstr("correct horse"), 1, &u), AUTH_NEXT_PLAIN);
    T_EQ_INT(auth_password(a, &t, 1200, slice_cstr("correct horse"), 1, &u), AUTH_WRONG);
    T_EQ_INT(nget, 2);
    lower_at = 0;

    T_CASE("api tokens: none for somebody whose account was changed meanwhile");
    {
        char tok[64];
        long long id;
        int n;
        store_token toks[2];
        T_EQ_INT(store_user_get(d, 1200, &u), 0);
        nget = 0;
        T_EQ_INT(auth_api_token_create_for(a, &u, "ci", 0, tok, &id), 0);
        T_EQ_INT(auth_api_token_check(a, slice_cstr(tok), &u), 0);
        T_EQ_INT(store_token_delete(d, id, 1200), 0);
        nget = 0;
        lower_at = 1;
        T_EQ_INT(auth_api_token_create_for(a, &u, "ci", 0, tok, &id), -1);
        T_EQ_INT(store_token_list(d, 1200, toks, 2, &n), 0);
        T_EQ_INT(n, 0);
    }
    d->ops = real_ops;
    T_EQ_INT(store_user_delete(d, 1200), 0);
    T_EQ_INT(store_user_delete(d, 1201), 0);
}

static void test_accounts_and_auth(store *d)
{
    store_user u, got, list[4];
    settings *st;
    settings_data sd;
    auth a;
    unsigned char h[32], csrf[32], csrf2[32];
    int cid, n, total, i, count = 0;
    long long exp, id;
    char tok[64];
    store_token toks[4];
    fsd_auth_result r;
    buf jb;
    auth_claims c;

    T_CASE("settings defaults persisted");
    st = settings_load(d);
    T_ASSERT(st != NULL);
    settings_get(st, &sd);
    T_EQ_INT(strlen(sd.jwt_secret), 64);
    T_ASSERT(strcmp(sd.server_ident, "OPENFSD") == 0);
    T_ASSERT(store_config_each(d, cfg_count, &count) == 0);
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
    T_EQ_INT(store_user_create(d, &u), 0);
    T_ASSERT(u.cid > 0);
    cid = u.cid;
    memset(&u, 0, sizeof u);
    u.cid = 1000;
    memcpy(u.password_hash, "x", 2);
    u.network_rating = 1;
    T_EQ_INT(store_user_create(d, &u), 0);
    T_EQ_INT(store_user_create(d, &u), STORE_CONFLICT);
    T_EQ_INT(store_user_get(d, cid, &got), 0);
    T_ASSERT(strcmp(got.last_name, "Lovelace") == 0);
    T_EQ_INT(store_user_get(d, 99999, &got), STORE_NOT_FOUND);
    got.network_rating = 7;
    T_EQ_INT(store_user_update(d, &got), 0);
    T_EQ_INT(store_user_get(d, cid, &got), 0);
    T_EQ_INT(got.network_rating, 7);
    T_EQ_INT(store_user_list(d, "love", 0, list, 4, &n, &total), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(total, 1);
    T_EQ_INT(store_user_list(d, "", 0, list, 1, &n, &total), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(total, 2);
    T_EQ_INT(store_user_list(d, "100", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 1);
    T_EQ_INT(list[0].cid, 1000);
    T_CASE("user search treats % and _ literally");
    T_EQ_INT(store_user_list(d, "%", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(store_user_list(d, "1_0", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(store_user_list(d, "_", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);
    T_EQ_INT(store_user_list(d, "1000", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 1);
    T_EQ_INT(store_user_list(d, "10000", 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 0);

    T_CASE("web sessions");
    memset(h, 7, sizeof h);
    memset(csrf, 9, sizeof csrf);
    T_EQ_INT(store_session_create(d, h, cid, csrf, 100), 0);
    T_EQ_INT(store_session_get(d, h, &n, csrf2, &exp), 0);
    T_EQ_INT(n, cid);
    T_EQ_INT(exp, 100);
    T_ASSERT(memcmp(csrf, csrf2, 32) == 0);
    T_EQ_INT(store_session_purge(d, 101), 0);
    T_EQ_INT(store_session_get(d, h, &n, csrf2, &exp), STORE_NOT_FOUND);

    T_CASE("web sessions: only so many of one account, and the oldest go");
    {
        unsigned char sid[32];
        int k, left = 0;
        memset(sid, 0, sizeof sid);
        for (k = 0; k < 50; k++) {
            sid[0] = (unsigned char)(k * 7); /* not in the order of their times */
            sid[1] = 1;
            T_EQ_INT(store_session_create(d, sid, cid, csrf, 1000 + k), 0);
        }
        sid[1] = 2;
        T_EQ_INT(store_session_create(d, sid, 1000, csrf, 1), 0); /* somebody else's */
        T_EQ_INT(store_session_trim(d, cid, 50), 0);
        T_EQ_INT(store_session_trim(d, cid, 47), 0);
        for (k = 0; k < 50; k++) {
            sid[0] = (unsigned char)(k * 7);
            sid[1] = 1;
            T_EQ_INT(store_session_get(d, sid, &n, csrf2, &exp), k < 3 ? STORE_NOT_FOUND : 0);
        }
        T_EQ_INT(store_session_trim(d, cid, 5), 0); /* a part of them */
        T_EQ_INT(store_session_trim(d, cid, 5), 0);
        for (k = 0; k < 50; k++) {
            sid[0] = (unsigned char)(k * 7);
            left += store_session_get(d, sid, &n, csrf2, &exp) == 0;
            if (k >= 45)
                T_EQ_INT(store_session_get(d, sid, &n, csrf2, &exp), 0);
        }
        T_EQ_INT(left, 5);
        sid[1] = 2;
        sid[0] = (unsigned char)(49 * 7);
        T_EQ_INT(store_session_get(d, sid, &n, csrf2, &exp), 0);
        T_EQ_INT(store_session_purge(d, 2000), 0);
    }

    a.d = d;
    a.s = st;
    a.mem = NULL;
    a.pace = NULL;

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
        T_EQ_INT(store_token_purge(d, (long long)time(NULL)), 0);
    }
    T_EQ_INT(store_token_list(d, cid, toks, 4, &n), 0);
    T_EQ_INT(n, 1);
    T_ASSERT(toks[0].last_used_at > 0);
    T_EQ_INT(store_token_delete(d, id, cid + 1), STORE_NOT_FOUND);
    T_EQ_INT(store_token_delete(d, id, cid), 0);
    T_ASSERT(auth_api_token_check(&a, slice_cstr(tok), &got) != 0);

    T_CASE("fsd auth: password");
    fsd_login(&a, cid, "correct horse", 13, &r);
    T_EQ_INT(r.ok, 1);
    T_EQ_INT(r.max_rating, 7);
    T_ASSERT(strcmp(r.first_name, "Ada") == 0);
    fsd_login(&a, cid, "wrong horse", 11, &r);
    T_EQ_INT(r.ok, 0);
    fsd_login(&a, 424242, "correct horse", 13, &r);
    T_EQ_INT(r.ok, 0);

    T_CASE("fsd auth: token capped by current account rating");
    memset(&c, 0, sizeof c);
    memcpy(c.token_type, "fsd", 4);
    c.cid = cid;
    c.network_rating = 12;
    T_EQ_INT(store_user_get(d, cid, &got), 0);
    c.epoch = got.token_epoch; /* as web's sign() does */
    buf_init(&jb, 4096);
    settings_get(st, &sd);
    T_ASSERT(auth_jwt_sign(sd.jwt_secret, &c, (long long)time(NULL), 300, &jb) == 0);
    fsd_login(&a, cid, jb.p, jb.len, &r);
    T_EQ_INT(r.ok, 1);
    T_EQ_INT(r.max_rating, 7);
    fsd_login(&a, cid + 1, jb.p, jb.len, &r); /* cid mismatch */
    T_EQ_INT(r.ok, 0);
    T_EQ_INT(settings_rotate_secret(st), 0); /* rotation invalidates */
    fsd_login(&a, cid, jb.p, jb.len, &r);
    T_EQ_INT(r.ok, 0);
    buf_free(&jb);

    account_checks(d, &a, st);

    T_CASE("a recreated CID does not inherit the deleted account's tokens");
    {
        store_user v;
        int e1;
        memset(&v, 0, sizeof v);
        v.cid = 777;
        v.network_rating = 12;
        T_ASSERT(auth_hash_password(slice_cstr("first owner"), v.password_hash) == 0);
        T_EQ_INT(store_user_create(d, &v), 0);
        T_EQ_INT(store_user_get(d, 777, &got), 0);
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
        fsd_login(&a, 777, jb.p, jb.len, &r);
        T_EQ_INT(r.ok, 1);
        T_EQ_INT(store_user_delete(d, 777), 0);
        memset(&v, 0, sizeof v);
        v.cid = 777;
        v.network_rating = 1;
        T_ASSERT(auth_hash_password(slice_cstr("second owner"), v.password_hash) == 0);
        T_EQ_INT(store_user_create(d, &v), 0);
        fsd_login(&a, 777, jb.p, jb.len, &r);
        T_EQ_INT(r.ok, 0);
        buf_free(&jb);
        T_EQ_INT(store_user_delete(d, 777), 0);
    }

    T_CASE("CIDs past INT_MAX are refused, not truncated");
    {
        store_user v;
        memset(&v, 0, sizeof v);
        v.cid = 2147483647;
        v.network_rating = 1;
        memcpy(v.password_hash, "x", 2);
        T_EQ_INT(store_user_create(d, &v), 0); /* the largest CID that fits */
        memset(&v, 0, sizeof v);           /* auto-assign: would be 2^31 */
        v.network_rating = 1;
        memcpy(v.password_hash, "x", 2);
        T_ASSERT(store_user_create(d, &v) != 0);
        T_ASSERT(v.cid >= 0);
        T_EQ_INT(store_user_list(d, "", 0, list, 4, &n, &total), 0);
        for (i = 0; i < n; i++)
            T_ASSERT(list[i].cid > 0);
        T_EQ_INT(store_user_delete(d, 2147483647), 0);
    }

    T_CASE("deleting a user cascades");
    T_EQ_INT(store_session_create(d, h, cid, csrf, 1LL << 40), 0);
    T_EQ_INT(store_user_delete(d, cid), 0);
    T_EQ_INT(store_session_get(d, h, &n, csrf2, &exp), STORE_NOT_FOUND);
    T_EQ_INT(store_user_delete(d, cid), STORE_NOT_FOUND);

    settings_free(st);
}


static void test_flight_plans(store *d)
{
    store_user u = mkuser(0, 1);
    store_flightplan fp, got, list[4];
    int n;
    T_CASE("flight plans: file, amend (revision), keyed by account and label");
    T_EQ_INT(store_user_create(d, &u), 0);
    memset(&fp, 0, sizeof fp);
    fp.cid = u.cid;
    fp.session_id = (long long)0x8000000000000001ULL; /* a 64-bit session ID with the top bit set */
    memcpy(fp.callsign, "baw123", 7);                  /* the key is upper-cased */
    memcpy(fp.plan, "I:B738/L:450:EGLL:1200:1200:350:LFPG:1:5:2:0:LFPO:/V/:BPK Q295", 63);
    T_EQ_INT(store_fp_put(d, &fp, 1000), 0);
    T_ASSERT(fp.id > 0);
    T_EQ_STR(fp.callsign, "BAW123");
    T_EQ_INT(fp.revision, 1);
    T_EQ_INT(fp.filed_at, 1000);
    T_EQ_INT(fp.updated_at, 1000);
    T_EQ_INT(fp.active_at, 1000);
    /* Another session with the same label amends the same plan. */
    fp.session_id = 2;
    memcpy(fp.plan, "I:B738/L:450:EGLL:1200:1200:370:LFPG:1:5:2:0:LFPO:/V/:BPK Q295", 63);
    T_EQ_INT(store_fp_put(d, &fp, 1100), 0);
    T_EQ_INT(fp.revision, 2);
    T_EQ_INT(fp.filed_at, 1000);
    T_EQ_INT(fp.updated_at, 1100);
    T_EQ_INT(store_fp_get(d, u.cid, "Baw123", &got), 0);
    T_EQ_INT(got.id, fp.id);
    T_EQ_INT(got.cid, u.cid);
    T_EQ_STR(got.callsign, "BAW123");
    T_ASSERT(strstr(got.plan, ":370:") != NULL);
    T_EQ_INT(got.session_id, 2);
    T_EQ_INT(store_fp_get(d, u.cid, "BAW124", &got), STORE_NOT_FOUND);
    T_EQ_INT(store_fp_get(d, u.cid + 1, "BAW123", &got), STORE_NOT_FOUND);

    T_CASE("flight plans: relink window from the last activity");
    T_EQ_INT(store_fp_find(d, u.cid, "BAW123", 1100, &got), 0);
    T_EQ_INT(store_fp_find(d, u.cid, "BAW123", 1101, &got), STORE_NOT_FOUND);
    T_EQ_INT(store_fp_touch(d, u.cid, "BAW123", 0, 1500), 0); /* its session ended */
    T_EQ_INT(store_fp_get(d, u.cid, "BAW123", &got), 0);
    T_EQ_INT(got.active_at, 1500);
    T_EQ_INT(got.updated_at, 1100);
    T_EQ_INT(got.session_id, 2); /* session 0 keeps the last one */
    T_EQ_INT(store_fp_touch(d, u.cid, "BAW123", 7, 1600), 0); /* attached to session 7 */
    T_EQ_INT(store_fp_get(d, u.cid, "BAW123", &got), 0);
    T_EQ_INT(got.session_id, 7);
    T_EQ_INT(store_fp_find(d, u.cid, "BAW123", 1600, &got), 0);
    T_EQ_INT(store_fp_touch(d, u.cid, "NOPLAN", 7, 1600), STORE_NOT_FOUND);

    T_CASE("flight plans: writes ordered by when the plan changed");
    /* None given at the first filing: its own time; the amendment above
     * reused the row that came back, so the same time (taken). */
    T_EQ_INT(got.changed_ms, 1000000);
    memset(&fp, 0, sizeof fp);
    fp.cid = u.cid;
    fp.session_id = 9;
    memcpy(fp.callsign, "DLH1", 5);
    memcpy(fp.plan, "I:A320/L:450:EDDF:1200:1200:350:EDDM:1:5:2:0:::R.2", 51);
    fp.changed_ms = 1650250;
    T_EQ_INT(store_fp_put(d, &fp, 1700), 0); /* the newer change arrives first */
    T_EQ_INT(fp.changed_ms, 1650250);
    memcpy(fp.plan, "I:A320/L:450:EDDF:1200:1200:350:EDDM:1:5:2:0:::R.1", 51);
    fp.changed_ms = 1650249; /* an older change, delivered late */
    T_EQ_INT(store_fp_put(d, &fp, 1710), STORE_CONFLICT);
    T_ASSERT(strstr(fp.plan, "R.2") != NULL); /* the stored row comes back */
    T_EQ_INT(fp.revision, 1);
    T_EQ_INT(fp.updated_at, 1700);
    T_EQ_INT(store_fp_get(d, u.cid, "DLH1", &got), 0);
    T_ASSERT(strstr(got.plan, "R.2") != NULL);
    T_EQ_INT(got.changed_ms, 1650250);
    memcpy(fp.plan, "I:A320/L:450:EDDF:1200:1200:370:EDDM:1:5:2:0:::R.2", 51);
    fp.changed_ms = 1650250; /* the same change again (a retry) is taken */
    T_EQ_INT(store_fp_put(d, &fp, 1720), 0);
    T_EQ_INT(fp.revision, 2);
    memcpy(fp.plan, "I:A320/L:450:EDDF:1200:1200:370:EDDM:1:5:2:0:::R.3", 51);
    fp.changed_ms = 0; /* a prefiling: now */
    T_EQ_INT(store_fp_put(d, &fp, 1800), 0);
    T_EQ_INT(fp.changed_ms, 1800000);
    T_EQ_INT(fp.revision, 3);
    T_EQ_INT(store_fp_delete(d, u.cid, "DLH1"), 0);

    T_CASE("flight plans: one per label, list, purge, delete, cascade");
    memset(&fp, 0, sizeof fp);
    fp.cid = u.cid;
    memcpy(fp.callsign, "BAW9", 5); /* prefiled: no session */
    memcpy(fp.plan, "V:C172:100:EGKA:0900:0:2500:EGKA:0:30:2:0::/V/:", 48);
    T_EQ_INT(store_fp_put(d, &fp, 1200), 0);
    T_EQ_INT(fp.revision, 1);
    T_EQ_INT(fp.session_id, 0);
    T_EQ_INT(store_fp_list_cid(d, u.cid, 0, list, 4, &n), 0);
    T_EQ_INT(n, 2);
    T_EQ_STR(list[0].callsign, "BAW123"); /* most recently active first */
    T_EQ_STR(list[1].callsign, "BAW9");
    T_EQ_INT(store_fp_list_cid(d, u.cid, 1, list, 4, &n), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(store_fp_purge(d, 1300), 0);
    T_EQ_INT(store_fp_get(d, u.cid, "BAW9", &got), STORE_NOT_FOUND);
    T_EQ_INT(store_fp_get(d, u.cid, "BAW123", &got), 0);
    T_EQ_INT(store_fp_delete(d, u.cid, "baw123"), 0);
    T_EQ_INT(store_fp_delete(d, u.cid, "BAW123"), STORE_NOT_FOUND);
    T_EQ_INT(store_fp_put(d, &fp, 1300), 0);
    T_ASSERT(fp.id > got.id); /* IDs are never reused */
    T_EQ_INT(store_user_delete(d, u.cid), 0);
    T_EQ_INT(store_fp_get(d, u.cid, "BAW9", &got), STORE_NOT_FOUND);

    T_CASE("flight plans: bad input");
    fp.cid = 0;
    T_EQ_INT(store_fp_put(d, &fp, 1), -1);
    fp.cid = 1;
    fp.callsign[0] = '\0';
    T_EQ_INT(store_fp_put(d, &fp, 1), -1);
    T_EQ_INT(store_fp_get(d, 1, "", &got), -1);
    T_EQ_INT(store_fp_touch(d, 1, NULL, 0, 1), -1);
}

static store_sector claim(const char *name, int cid, long long session, long long until)
{
    store_sector c;
    memset(&c, 0, sizeof c);
    memcpy(c.name, name, strlen(name) + 1);
    c.owner_cid = cid;
    c.owner_session = session;
    memcpy(c.callsign, "EGTT_CTR", 9);
    c.lease_until = until;
    return c;
}

static void test_sectors(store *d)
{
    store_sector c, out, list[4];
    int n;
    T_CASE("sectors: claim, conflict, renew, lapse, release, fencing term");
    c = claim("EGTT_N", 100, 11, 200);
    T_EQ_INT(store_sector_claim(d, &c, 100, &out), 0);
    T_EQ_INT(out.term, 1);
    T_EQ_INT(out.owner_cid, 100);
    T_EQ_INT(out.claimed_at, 100);
    c = claim("EGTT_N", 101, 12, 300);
    T_EQ_INT(store_sector_claim(d, &c, 150, &out), STORE_CONFLICT);
    T_EQ_INT(out.owner_cid, 100); /* who holds it */
    c = claim("EGTT_N", 100, 11, 400);
    T_EQ_INT(store_sector_claim(d, &c, 190, &out), 0); /* renewal */
    T_EQ_INT(out.term, 1);
    T_EQ_INT(out.lease_until, 400);
    T_EQ_INT(out.claimed_at, 100);
    c = claim("EGTT_N", 101, 12, 500);
    T_EQ_INT(store_sector_claim(d, &c, 400, &out), 0); /* lease ended at 400 */
    T_EQ_INT(out.term, 2);
    T_EQ_INT(out.owner_cid, 101);
    T_EQ_INT(store_sector_release(d, "EGTT_N", 11), STORE_NOT_FOUND); /* no longer the holder */
    T_EQ_INT(store_sector_release(d, "EGTT_N", 12), 0);
    T_EQ_INT(store_sector_get(d, "EGTT_N", &out), 0);
    T_EQ_INT(out.owner_cid, 0);
    T_EQ_INT(out.term, 2);
    c = claim("EGTT_N", 100, 13, 600);
    T_EQ_INT(store_sector_claim(d, &c, 450, &out), 0);
    T_EQ_INT(out.term, 3);
    c = claim("EGTT_E", 102, 14, 600);
    T_EQ_INT(store_sector_claim(d, &c, 450, &out), 0);
    T_EQ_INT(store_sector_list(d, list, 4, &n), 0);
    T_EQ_INT(n, 2);
    T_EQ_STR(list[0].name, "EGTT_E");
    T_EQ_INT(store_sector_get(d, "NOPE", &out), STORE_NOT_FOUND);
    T_CASE("sectors: bad input");
    c = claim("EGTT_N", 100, 13, 10);
    T_EQ_INT(store_sector_claim(d, &c, 450, &out), -1); /* lease already over */
}

static store_booking booking(int cid, const char *cs, long long a, long long b)
{
    store_booking x;
    memset(&x, 0, sizeof x);
    x.cid = cid;
    memcpy(x.callsign, cs, strlen(cs) + 1);
    x.starts_at = a;
    x.ends_at = b;
    x.created_at = 1;
    return x;
}

static void test_bookings(store *d)
{
    store_user u = mkuser(0, 5);
    store_booking b, list[8];
    long long first, second;
    int n;
    T_CASE("bookings: create, overlap, adjacent, list, delete, IDs never reused");
    T_EQ_INT(store_user_create(d, &u), 0);
    b = booking(u.cid, "EGLL_TWR", 1000, 2000);
    T_EQ_INT(store_booking_create(d, &b), 0);
    first = b.id;
    T_ASSERT(first > 0);
    b = booking(u.cid, "EGLL_TWR", 1500, 2500);
    T_EQ_INT(store_booking_create(d, &b), STORE_CONFLICT);
    b = booking(u.cid, "EGLL_TWR", 500, 1001);
    T_EQ_INT(store_booking_create(d, &b), STORE_CONFLICT);
    b = booking(u.cid, "EGLL_TWR", 2000, 3000); /* starts as the other ends */
    T_EQ_INT(store_booking_create(d, &b), 0);
    second = b.id;
    T_ASSERT(second > first);
    b = booking(u.cid, "EGLL_GND", 1000, 2000);
    T_EQ_INT(store_booking_create(d, &b), 0);
    T_EQ_INT(store_booking_list(d, 1500, 2100, list, 8, &n), 0);
    T_EQ_INT(n, 3);
    T_EQ_INT(list[0].starts_at, 1000);
    T_EQ_INT(list[2].starts_at, 2000);
    T_EQ_INT(store_booking_list(d, 3000, 4000, list, 8, &n), 0);
    T_EQ_INT(n, 0);
    T_EQ_INT(store_booking_delete(d, b.id, u.cid + 1), STORE_NOT_FOUND);
    T_EQ_INT(store_booking_delete(d, b.id, u.cid), 0);
    T_EQ_INT(store_booking_delete(d, second, 0), 0); /* an administrator's delete */
    b = booking(u.cid, "EGLL_APP", 1, 2);
    T_EQ_INT(store_booking_create(d, &b), 0);
    T_ASSERT(b.id > second); /* the newest ID was deleted, and is not handed out again */
    T_CASE("bookings: bad input");
    b = booking(u.cid, "EGLL_APP", 5, 5);
    T_EQ_INT(store_booking_create(d, &b), -1);
    b = booking(u.cid + 1000, "EGLL_APP", 5, 6); /* no such account */
    T_ASSERT(store_booking_create(d, &b) != 0);
    T_EQ_INT(store_user_delete(d, u.cid), 0);
    T_EQ_INT(store_booking_list(d, 0, 1LL << 40, list, 8, &n), 0);
    T_EQ_INT(n, 0);
}

static void test_bans(store *d)
{
    store_ban b, got, list[4];
    long long forever;
    int n, total;
    T_CASE("bans: add, find the one in force, lift, expiry, list");
    memset(&b, 0, sizeof b);
    memcpy(b.kind, "cid", 4);
    memcpy(b.target, "1234567", 8);
    memcpy(b.reason, "abuse", 6);
    b.by_cid = 1;
    b.created_at = 100;
    b.expires_at = 1000;
    T_EQ_INT(store_ban_add(d, &b), 0);
    b.expires_at = 0;
    T_EQ_INT(store_ban_add(d, &b), 0);
    forever = b.id;
    memcpy(b.kind, "ip", 3);
    memcpy(b.target, "192.0.2.7", 10);
    b.expires_at = 50;
    T_EQ_INT(store_ban_add(d, &b), 0);
    T_EQ_INT(store_ban_find(d, "cid", "1234567", 500, &got), 0);
    T_EQ_INT(got.id, forever);
    T_EQ_INT(got.expires_at, 0);
    T_EQ_STR(got.reason, "abuse");
    T_EQ_INT(store_ban_lift(d, forever), 0);
    T_EQ_INT(store_ban_lift(d, forever), STORE_NOT_FOUND);
    T_EQ_INT(store_ban_find(d, "cid", "1234567", 500, &got), 0);
    T_EQ_INT(got.expires_at, 1000);
    T_EQ_INT(store_ban_find(d, "cid", "1234567", 1000, &got), STORE_NOT_FOUND);
    T_EQ_INT(store_ban_find(d, "ip", "192.0.2.7", 10, &got), 0);
    T_EQ_INT(store_ban_find(d, "ip", "192.0.2.7", 60, &got), STORE_NOT_FOUND);
    T_EQ_INT(store_ban_list(d, 0, list, 4, &n, &total), 0);
    T_EQ_INT(total, 2);
    T_EQ_INT(n, 2);
    T_EQ_STR(list[0].kind, "ip"); /* newest first */
    T_CASE("bans: bad input");
    memcpy(b.kind, "dns", 4);
    T_EQ_INT(store_ban_add(d, &b), -1);
}

static void test_audit(store *d)
{
    static const char detail[] = "network_rating 1 -> 5 'quoted' \\\\ \xc3\xa9";
    store_audit a, list[8];
    long long ids[5];
    int i, n;
    T_CASE("audit log: append in order, page newest first");
    for (i = 0; i < 5; i++) {
        memset(&a, 0, sizeof a);
        a.at = 1000 + i;
        a.actor_cid = 1;
        memcpy(a.action, "user.update", 12);
        snprintf(a.target, sizeof a.target, "cid:%d", 100 + i);
        memcpy(a.detail, detail, sizeof detail);
        T_EQ_INT(store_audit_append(d, &a), 0);
        ids[i] = a.id;
        T_ASSERT(i == 0 || ids[i] > ids[i - 1]);
    }
    T_EQ_INT(store_audit_list(d, 0, list, 3, &n), 0);
    T_EQ_INT(n, 3);
    T_EQ_INT(list[0].id, ids[4]);
    T_EQ_STR(list[0].target, "cid:104");
    T_EQ_STR(list[0].detail, detail);
    T_EQ_INT(store_audit_list(d, list[2].id, list, 8, &n), 0);
    T_EQ_INT(n, 2);
    T_EQ_INT(list[0].id, ids[1]);
    T_CASE("audit log: bad input");
    a.action[0] = '\0';
    T_EQ_INT(store_audit_append(d, &a), -1);
}

static void test_languages(store *d)
{
    store_user u = mkuser(0, 3);
    char tag[STORE_LANGUAGE_MAX];
    T_CASE("languages: none, choose, change, take back");
    T_EQ_INT(store_user_create(d, &u), 0);
    memcpy(tag, "xx", 3);
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "");
    T_EQ_INT(store_language_set(d, u.cid, "de"), 0);
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "de");
    T_EQ_INT(store_language_set(d, u.cid, "pt-BR"), 0);
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "pt-BR");
    u.network_rating = 4;
    T_EQ_INT(store_user_update(d, &u), 0); /* a change of the account leaves it alone */
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "pt-BR");
    T_EQ_INT(store_language_set(d, u.cid, ""), 0);
    T_EQ_INT(store_language_set(d, u.cid, ""), 0);
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "");
    T_CASE("languages: bad input, no such account, gone with the account");
    T_EQ_INT(store_language_set(d, u.cid, "de_DE"), -1);
    T_EQ_INT(store_language_set(d, u.cid, "de'"), -1);
    T_EQ_INT(store_language_set(d, u.cid, "a2345678901234567890123456789012345x"), -1);
    T_EQ_INT(store_language_set(d, u.cid, "a2345678901234567890123456789012345"), 0);
    T_EQ_INT(store_language_set(d, 0, "de"), -1);
    T_EQ_INT(store_language_set(d, u.cid + 1000, "de"), STORE_NOT_FOUND);
    T_EQ_INT(store_language_get(d, u.cid + 1000, tag, sizeof tag), 0);
    T_EQ_STR(tag, "");
    T_EQ_INT(store_user_delete(d, u.cid), 0);
    T_EQ_INT(store_language_get(d, u.cid, tag, sizeof tag), 0);
    T_EQ_STR(tag, "");
}

/* ---- many threads at once (the worker pool's view) ---- */

#define CONC_THREADS 4
#define CONC_EACH 15

typedef struct {
    store *d;
    int cids[CONC_EACH];
    int fails;
} conc_arg;

static void conc_worker(void *p)
{
    conc_arg *a = p;
    int i;
    for (i = 0; i < CONC_EACH; i++) {
        store_user u = mkuser(0, 1);
        store_audit e;
        a->cids[i] = 0;
        if (store_user_create(a->d, &u) != 0) {
            a->fails++;
            continue;
        }
        a->cids[i] = u.cid;
        memset(&e, 0, sizeof e);
        e.at = 1;
        memcpy(e.action, "user.create", 12);
        if (store_audit_append(a->d, &e) != 0)
            a->fails++;
    }
}

static int cmp_int(const void *x, const void *y)
{
    int a = *(const int *)x, b = *(const int *)y;
    return a < b ? -1 : a > b;
}

typedef struct {
    int n;
    char keys[8][32];
} prefix_seen;

static void prefix_collect(void *ctx, const char *key, const char *value)
{
    prefix_seen *p = ctx;
    (void)value;
    if (p->n < 8)
        snprintf(p->keys[p->n], sizeof p->keys[p->n], "%s", key);
    p->n++;
}

static void test_config_prefix(store *d)
{
    prefix_seen p;
    T_CASE("store: settings rows by key prefix");
    T_EQ_INT(store_config_set(d, "v2.devkey.12.b", "1 2 x"), 0);
    T_EQ_INT(store_config_set(d, "v2.devkey.12.a", "1 2 y"), 0);
    T_EQ_INT(store_config_set(d, "v2.devkey.123.a", "1 2 z"), 0); /* another account, not a prefix match */
    T_EQ_INT(store_config_set(d, "v2.devkey.12/", "edge"), 0);    /* the byte after '.' */
    T_EQ_INT(store_config_set(d, "v2.devkey.12", "edge"), 0);
    T_EQ_INT(store_config_set(d, "V2.DEVKEY.12.c", "case"), 0);
    memset(&p, 0, sizeof p);
    T_EQ_INT(store_config_prefix(d, "v2.devkey.12.", prefix_collect, &p), 0);
    T_EQ_INT(p.n, 2);
    T_EQ_STR(p.keys[0], "v2.devkey.12.a");
    T_EQ_STR(p.keys[1], "v2.devkey.12.b");
    memset(&p, 0, sizeof p);
    T_EQ_INT(store_config_prefix(d, "v2.devkey.99.", prefix_collect, &p), 0);
    T_EQ_INT(p.n, 0);
    memset(&p, 0, sizeof p);
    T_EQ_INT(store_config_prefix(d, "v2.devkey.12", prefix_collect, &p), 0);
    T_EQ_INT(p.n, 5);
    memset(&p, 0, sizeof p);
    T_EQ_INT(store_config_prefix(d, "\xff\xff", prefix_collect, &p), 0); /* no upper bound: filtered */
    T_EQ_INT(p.n, 0);
}

static void test_concurrent(store *d)
{
    thread_t th[CONC_THREADS];
    conc_arg args[CONC_THREADS];
    int all[CONC_THREADS * CONC_EACH], i, j, n = 0, dup = 0, count0 = 0, count1 = 0, got;
    store_audit list[CONC_THREADS * CONC_EACH + 1];
    T_CASE("concurrent creates from several threads: distinct CIDs, nothing lost");
    T_EQ_INT(store_user_count(d, &count0), 0);
    for (i = 0; i < CONC_THREADS; i++) {
        memset(&args[i], 0, sizeof args[i]);
        args[i].d = d;
        T_EQ_INT(thread_start(&th[i], conc_worker, &args[i]), 0);
    }
    for (i = 0; i < CONC_THREADS; i++)
        thread_join(th[i]);
    for (i = 0; i < CONC_THREADS; i++) {
        T_EQ_INT(args[i].fails, 0);
        for (j = 0; j < CONC_EACH; j++)
            all[n++] = args[i].cids[j];
    }
    qsort(all, (size_t)n, sizeof all[0], cmp_int);
    for (i = 1; i < n; i++)
        dup += all[i] == all[i - 1];
    T_EQ_INT(dup, 0);
    T_ASSERT(all[0] > 0);
    T_EQ_INT(store_user_count(d, &count1), 0);
    T_EQ_INT(count1 - count0, CONC_THREADS * CONC_EACH);
    T_EQ_INT(store_audit_list(d, 0, list, CONC_THREADS * CONC_EACH + 1, &got), 0);
    T_ASSERT(got >= CONC_THREADS * CONC_EACH);
}

/* ---- whole tables ---- */

static void fill(store *d)
{
    store_user u = mkuser(0, 3);
    unsigned char h[32], c[32];
    store_flightplan fp;
    store_booking b;
    store_ban ban;
    store_audit a;
    store_sector sc, out;
    long long id;
    memcpy(u.first_name, "Zo\xc3\xab", 5);
    memcpy(u.email, "zoe@example.org", 16);
    store_user_create(d, &u);
    store_config_set(d, "WELCOME_MESSAGE", "line one\nline two \xe2\x9c\x88");
    store_config_set(d, "A_KEY", "a");
    store_config_set(d, "b_key", "b"); /* key order must not depend on collation */
    memset(h, 0xa5, sizeof h);
    memset(c, 0x00, sizeof c);
    store_session_create(d, h, u.cid, c, 1LL << 40);
    h[0] = 0x01;
    store_session_create(d, h, u.cid, c, 1);
    store_token_create(d, u.cid, "ci", h, 0, &id);
    h[0] = 0xff;
    store_token_create(d, u.cid, "deploy", h, 1LL << 40, &id);
    memset(&fp, 0, sizeof fp);
    fp.cid = u.cid;
    fp.session_id = -5;
    memcpy(fp.callsign, "DLH4", 5);
    memcpy(fp.plan, "plan", 5);
    store_fp_put(d, &fp, 10);
    b = booking(u.cid, "EDDF_TWR", 10, 20);
    store_booking_create(d, &b);
    memset(&ban, 0, sizeof ban);
    memcpy(ban.kind, "ip", 3);
    memcpy(ban.target, "2001:db8::/64", 14);
    store_ban_add(d, &ban);
    memset(&a, 0, sizeof a);
    memcpy(a.action, "x", 2);
    store_audit_append(d, &a);
    sc = claim("EDGG_X", u.cid, 9, 100);
    store_sector_claim(d, &sc, 1, &out);
    store_language_set(d, u.cid, "pt-BR");
}

static void test_copy(store *src, store *dst, const char *what)
{
    long long rows[32];
    store_booking b;
    char tag[STORE_LANGUAGE_MAX];
    T_CASE(what);
    T_EQ_INT(store_copy(src, dst, rows), 0);
    T_EQ_INT(rows[0], 1); /* users */
    T_EQ_INT(rows[1], 3); /* config */
    T_EQ_INT(store_compare(src, dst, NULL), 0);
    /* counters moved past the copied IDs */
    b = booking(0, "EDDF_GND", 1, 2);
    {
        store_user list[1];
        int n, total;
        T_EQ_INT(store_user_list(dst, "Zo", 0, list, 1, &n, &total), 0);
        T_EQ_INT(n, 1);
        if (n == 1) {
            b.cid = list[0].cid;
            T_EQ_STR(list[0].first_name, "Zo\xc3\xab");
            T_EQ_INT(store_language_get(dst, list[0].cid, tag, sizeof tag), 0);
            T_EQ_STR(tag, "pt-BR");
        }
    }
    T_EQ_INT(store_booking_create(dst, &b), 0);
    T_ASSERT(b.id > 1);
    {
        size_t which = 99;
        T_EQ_INT(store_compare(src, dst, &which), 1); /* and now they differ */
        T_EQ_STR(store_tables[which].name, "bookings");
    }
}

static void run_backend(int backend)
{
    static char label[96]; /* T_CASE keeps the pointer */
    tstore t, t2;
    store *d = tstore_open(&t, backend);
    snprintf(label, sizeof label, "store[%s]: open + migrate", tstore_name(backend));
    T_CASE(label);
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    T_EQ_STR(store_backend(d), tstore_name(backend));
    T_EQ_INT(store_ping(d), 0);
    test_accounts_and_auth(d); /* leaves the CID counter at its limit: a fresh store for the rest */
    tstore_close(&t);
    d = tstore_open(&t, backend);
    if (d == NULL)
        return;
    test_flight_plans(d);
    test_sectors(d);
    test_bookings(d);
    test_bans(d);
    test_audit(d);
    test_languages(d);
    test_config_prefix(d);
    test_concurrent(d);
    tstore_close(&t);

    /* whole-table copy into a second store of the same backend */
    d = tstore_open(&t, backend);
    if (d && tstore_open(&t2, backend)) {
        fill(d);
        test_copy(d, t2.s, "store: copy and verify, same backend");
        tstore_close(&t2);
    }
    tstore_close(&t);
}

/* SQLite -> PostgreSQL -> SQLite: identical, row for row. */
static void run_round_trip(void)
{
    tstore a, p, b;
    T_CASE("store: SQLite -> PostgreSQL -> SQLite round trip is identical");
    T_ASSERT(tstore_open(&a, 0) != NULL && tstore_open(&p, 1) != NULL && tstore_open(&b, 0) != NULL);
    if (a.s && p.s && b.s) {
        fill(a.s);
        T_EQ_INT(store_copy(a.s, p.s, NULL), 0);
        T_EQ_INT(store_copy(p.s, b.s, NULL), 0);
        T_EQ_INT(store_compare(a.s, b.s, NULL), 0);
        T_EQ_INT(store_compare(a.s, p.s, NULL), 0);
    }
    tstore_close(&a);
    tstore_close(&p);
    tstore_close(&b);
}

/* Servers started together on one new file: one makes the tables, the others wait and use them. */
typedef struct {
    thread_t t;
    int ok;
} opener;
static const char OPEN_RACE[] = "build/unit-open-race.db";

static void open_run(void *arg)
{
    opener *o = arg;
    store *s = store_open(OPEN_RACE);
    store_user u = mkuser(0, 1);
    o->ok = s != NULL && store_user_create(s, &u) == 0;
    if (s != NULL)
        store_close(s);
}

static void test_open_race(void)
{
    static const char *const SUFFIX[] = {"", "-wal", "-shm"};
    int round, i, failed = 0;
    size_t k;
    char path[64];
    T_CASE("store: many open one new database at once");
    for (round = 0; round < 10; round++) {
        opener o[6];
        for (k = 0; k < 3; k++) {
            snprintf(path, sizeof path, "%s%s", OPEN_RACE, SUFFIX[k]);
            remove(path);
        }
        for (i = 0; i < 6; i++)
            T_EQ_INT(thread_start(&o[i].t, open_run, &o[i]), 0);
        for (i = 0; i < 6; i++) {
            thread_join(o[i].t);
            failed += !o[i].ok;
        }
    }
    T_EQ_INT(failed, 0);
    for (k = 0; k < 3; k++) {
        snprintf(path, sizeof path, "%s%s", OPEN_RACE, SUFFIX[k]);
        remove(path);
    }
}

/* A store that is handed over: writes wait, reads do not. */
typedef struct {
    store *d;

    int rc;
    a32 at;
} frozen_write;

static void frozen_run(void *arg)
{
    frozen_write *w = arg;
    w->rc = store_config_set(w->d, "frozen", "written");
    a32_store(&w->at, 1);
}

static void test_freeze(void)
{
    store *d = store_open(":memory:");
    frozen_write w;
    char v[32];
    int i;
    T_CASE("a frozen store: writes wait, reads go on");
    T_ASSERT(d != NULL);
    T_EQ_INT(store_freeze(d), -1); /* nobody prepared it */
    T_EQ_INT(store_config_set(d, "frozen", "before"), 0);
    T_EQ_INT(store_freeze_prepare(d), 0);
    for (i = 0; i < 2; i++) {
        thread_t t;
        memset(&w, 0, sizeof w);
        w.d = d;
        T_EQ_INT(store_freeze(d), 0);
        T_EQ_INT(store_freeze(d), -1);
        T_EQ_INT(thread_start(&t, frozen_run, &w), 0);
        thread_sleep_ms(50);
        T_EQ_INT((int)a32_load(&w.at), 0);
        T_EQ_INT(store_config_get(d, "frozen", v, sizeof v), 0);
        T_EQ_STR(v, i == 0 ? "before" : "written");
        T_ASSERT(store_unavailable(d) == NULL);
        if (i == 0)
            store_thaw(d);
        else
            store_moved_away(d);
        thread_join(t);
        T_EQ_INT(w.rc, i == 0 ? 0 : -1);
    }
    T_ASSERT(store_unavailable(d) != NULL);
    T_EQ_INT(store_config_set(d, "frozen", "after"), -1);
    T_EQ_INT(store_config_get(d, "frozen", v, sizeof v), 0);
    T_EQ_STR(v, "written");
    store_thaw(d); /* there is no way back */
    T_EQ_INT(store_config_set(d, "frozen", "after"), -1);
    store_close(d);
}

void suite_store(void)
{
    int i;
    test_freeze();
    test_open_race();
    for (i = 0; i < tstore_backends(); i++)
        run_backend(i);
    if (tstore_backends() > 1)
        run_round_trip();
}
