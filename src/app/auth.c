/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "app/auth.h"

#include <string.h>
#include <time.h>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "net/loop.h"
#include "text/server.h"

static const char JWT_HEADER[] = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";
static const char ISSUER[] = "openfsd";

static void put_b64url(buf *b, const void *p, size_t n)
{
    size_t need = base64_encoded_len(n, 1);
    if (buf_reserve(b, need + 1) != 0)
        return;
    b->len += base64_encode(p, n, b->p + b->len, 1);
}

int auth_random_string(size_t bytes, char *out, size_t cap)
{
    unsigned char raw[64];
    if (bytes > sizeof raw || base64_encoded_len(bytes, 1) + 1 > cap || crypto_random(raw, bytes) != 0)
        return -1;
    out[base64_encode(raw, bytes, out, 1)] = '\0';
    return 0;
}

int auth_jwt_sign(const char *secret, const auth_claims *c, long long now, long long ttl, buf *out)
{
    buf payload;
    unsigned char jti[16], mac[32];
    char jti_hex[33];
    size_t start = out->len;

    if (crypto_random(jti, sizeof jti) != 0)
        return -1;
    hex_encode(jti, sizeof jti, jti_hex);
    jti_hex[32] = '\0';

    buf_init(&payload, 4096);
    buf_puts(&payload, "{\"iss\":\"openfsd\",\"exp\":");
    buf_put_i64(&payload, now + ttl);
    buf_puts(&payload, ",\"nbf\":");
    buf_put_i64(&payload, now - 30);
    buf_puts(&payload, ",\"iat\":");
    buf_put_i64(&payload, now);
    buf_puts(&payload, ",\"jti\":\"");
    buf_puts(&payload, jti_hex);
    buf_puts(&payload, "\",\"token_type\":");
    json_put_string(&payload, c->token_type);
    buf_puts(&payload, ",\"cid\":");
    buf_put_i64(&payload, c->cid);
    if (c->first_name[0]) {
        buf_puts(&payload, ",\"first_name\":");
        json_put_string(&payload, c->first_name);
    }
    if (c->last_name[0]) {
        buf_puts(&payload, ",\"last_name\":");
        json_put_string(&payload, c->last_name);
    }
    buf_puts(&payload, ",\"network_rating\":");
    buf_put_i64(&payload, c->network_rating);
    if (c->epoch) {
        buf_puts(&payload, ",\"epoch\":");
        buf_put_i64(&payload, c->epoch);
    }
    buf_putc(&payload, '}');

    put_b64url(out, JWT_HEADER, sizeof JWT_HEADER - 1);
    buf_putc(out, '.');
    put_b64url(out, payload.p, payload.len);
    if (payload.err || out->err) {
        buf_free(&payload);
        return -1;
    }
    hmac_sha256(secret, strlen(secret), out->p + start, out->len - start, mac);
    buf_putc(out, '.');
    put_b64url(out, mac, sizeof mac);
    buf_free(&payload);
    return out->err ? -1 : 0;
}

int auth_looks_like_jwt(slice t)
{
    size_t i, dots = 0;
    if (t.n < 20 || !slice_has_prefix(t, "eyJ"))
        return 0;
    for (i = 0; i < t.n; i++) {
        char c = t.p[i];
        if (c == '.')
            dots++;
        else if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                   c == '_' || c == '='))
            return 0;
    }
    return dots == 2;
}

/* golang-jwt decodes claims with encoding/json, which lets the last of
 * duplicate keys win and unescapes key names; json_get takes the first and
 * compares raw bytes. Refuse objects where the two could disagree. */
static int keys_unambiguous(const json_tok *t, int obj)
{
    int i = obj + 1, j, k, m;
    for (k = 0; k < t[obj].size; k++) {
        if (t[i].raw.n && memchr(t[i].raw.p, '\\', t[i].raw.n))
            return 0;
        for (j = obj + 1, m = 0; m < k; m++) {
            if (slice_eq(t[j].raw, t[i].raw))
                return 0;
            j = t[j + 1].end;
        }
        i = t[i + 1].end;
    }
    return 1;
}

/* Claim readers: 0 = present and valid, 1 = absent, -1 = present but the
 * wrong type or out of range (the token is then rejected, as Go would). */
static int claim_int(const json_tok *t, int obj, const char *key, int64_t min, int64_t max, int64_t *out)
{
    int i = json_get(t, obj, key);
    if (i < 0)
        return 1;
    return json_int(&t[i], min, max, out) == 0 ? 0 : -1;
}

/* NumericDate (exp, nbf, iat). Go writes integers; a decimal fraction is
 * accepted and rounded up, so nbf never opens early. Exponents are refused. */
static int claim_time(const json_tok *t, int obj, const char *key, int64_t *out)
{
    int i = json_get(t, obj, key), frac = 0;
    json_tok n;
    size_t k, f;
    if (i < 0)
        return 1;
    n = t[i];
    if (n.kind != JSON_NUMBER)
        return -1;
    for (k = 0; k < n.raw.n; k++) {
        if (n.raw.p[k] != '.')
            continue;
        for (f = k + 1; f < n.raw.n; f++) {
            if (n.raw.p[f] < '0' || n.raw.p[f] > '9')
                return -1;
            frac |= n.raw.p[f] != '0';
        }
        n.raw.n = k;
        break;
    }
    if (json_int(&n, 0, INT64_MAX - 1, out) != 0)
        return -1;
    *out += frac;
    return 0;
}

/* String claim. Overlong values read as empty (names are display-only). */
static int claim_str(const json_tok *t, int obj, const char *key, char *out, size_t cap)
{
    int i = json_get(t, obj, key);
    out[0] = '\0';
    if (i < 0)
        return 1;
    if (t[i].kind != JSON_STRING)
        return -1;
    if (json_string(&t[i], out, cap) != 0)
        out[0] = '\0';
    return 0;
}

int auth_jwt_verify(const char *secret, slice token, long long now, auth_claims *out)
{
    const char *dot1, *dot2;
    unsigned char mac[32], sig[40], payload[2048], header[256];
    size_t sig_n, pay_n, hdr_n;
    json_tok t[64];
    int i;
    int64_t v;
    char iss[16], alg[16], scratch[STORE_NAME_MAX];

    /* golang-jwt uses unpadded base64url; '=' would let several strings
     * carry the same signature. */
    if (!auth_looks_like_jwt(token) || memchr(token.p, '=', token.n))
        return -1;
    dot1 = memchr(token.p, '.', token.n);
    dot2 = memchr(dot1 + 1, '.', token.n - (size_t)(dot1 + 1 - token.p));

    hmac_sha256(secret, strlen(secret), token.p, (size_t)(dot2 - token.p), mac);
    sig_n = base64_decode(slice_make(dot2 + 1, token.n - (size_t)(dot2 + 1 - token.p)), sig, sizeof sig);
    if (sig_n != 32 || !crypto_equal(mac, sig, 32))
        return -1;

    /* Header must say HS256 (reject alg confusion) and carry no critical
     * extensions we would be obliged to understand (RFC 7515 4.1.11). */
    hdr_n = base64_decode(slice_make(token.p, (size_t)(dot1 - token.p)), header, sizeof header);
    if (hdr_n == 0 || hdr_n == (size_t)-1 || json_parse(slice_make((char *)header, hdr_n), t, 64) < 0 ||
        t[0].kind != JSON_OBJECT || !keys_unambiguous(t, 0) || json_get(t, 0, "crit") >= 0)
        return -1;
    i = json_get(t, 0, "alg");
    if (i < 0 || json_string(&t[i], alg, sizeof alg) != 0 || strcmp(alg, "HS256") != 0)
        return -1;

    pay_n = base64_decode(slice_make(dot1 + 1, (size_t)(dot2 - dot1 - 1)), payload, sizeof payload);
    if (pay_n == 0 || pay_n == (size_t)-1 || json_parse(slice_make((char *)payload, pay_n), t, 64) < 0 ||
        t[0].kind != JSON_OBJECT || !keys_unambiguous(t, 0))
        return -1;

    memset(out, 0, sizeof *out);
    if (claim_str(t, 0, "iss", iss, sizeof iss) != 0 || strcmp(iss, ISSUER) != 0)
        return -1;
    if (claim_time(t, 0, "exp", &v) != 0 || v <= now)
        return -1;
    out->exp = v;
    switch (claim_time(t, 0, "nbf", &v)) {
    case 0:
        if (v > now)
            return -1;
        break;
    case 1:
        break;
    default:
        return -1;
    }
    if (claim_time(t, 0, "iat", &v) < 0 || claim_str(t, 0, "jti", scratch, sizeof scratch) < 0)
        return -1;
    if (claim_str(t, 0, "token_type", out->token_type, sizeof out->token_type) != 0 || !out->token_type[0])
        return -1;
    if (claim_int(t, 0, "cid", -1, 2147483647, &v) != 0)
        return -1;
    out->cid = (int)v;
    if (claim_int(t, 0, "network_rating", -1, 12, &v) != 0)
        return -1;
    out->network_rating = (int)v;
    switch (claim_int(t, 0, "epoch", 0, 2147483647, &v)) {
    case 0:
        out->epoch = (int)v;
        break;
    case 1:
        break; /* Go tokens: epoch 0 */
    default:
        return -1;
    }
    if (claim_str(t, 0, "first_name", out->first_name, sizeof out->first_name) < 0 ||
        claim_str(t, 0, "last_name", out->last_name, sizeof out->last_name) < 0)
        return -1;
    return 0;
}

/* A hash that nobody's password is checked against, of the usual cost. */
static const char NOBODY[] = "$2b$10$N9qo8uLOickgx2ZMRZoMyeIjZAgcfl7p92ldGxad68LJZdL17lhWy";

enum { STEP_LOOK, STEP_CHECK, STEP_AFTER };

/* 0, AUTH_WRONG (no such account) or AUTH_NO_ANSWER. */
static int account(auth *a, int cid, store_user *u)
{
    int rc = cid > 0 ? store_user_get(a->d, cid, u) : STORE_NOT_FOUND;
    return rc == 0 ? 0 : rc == STORE_NOT_FOUND ? AUTH_WRONG : AUTH_NO_ANSWER;
}

static int too_low(const store_user *u, int below) { return below != 0 && u->network_rating < below; }

int auth_password(auth *a, fsd_auth_state *t, int cid, slice password, int below, store_user *u)
{
    int rc, ran, right, cost;
    long long begin;
    if (t->step == STEP_CHECK) {
        begin = pwpace_begin(a->pace);
        cost = bcrypt_cost(slice_cstr(t->hash));
        if (cost > BCRYPT_MAX_VERIFY_COST)
            log_warn(TE(server_account_log_hash_too_costly), cid, BCRYPT_MAX_VERIFY_COST);
        /* If it is known already, the memory has answered, and has counted that. */
        ran = 0;
        right = !t->known && pwmem_verify(a->mem, cid, password, slice_cstr(t->hash), loop_now_ms(), &ran) == 1 &&
                !t->refused;
        if (ran && cost == AUTH_BCRYPT_COST) {
            pwpace_took(a->pace, begin);
        } else if (!right && pwpace_wait(a->pace, begin) != 0) {
            (void)bcrypt_verify(password, slice_cstr(NOBODY));
            pwpace_took(a->pace, begin);
        }
        t->step = STEP_AFTER;
        return right ? AUTH_NEXT_PLAIN : AUTH_WRONG;
    }
    rc = account(a, cid, u);
    if (rc == AUTH_NO_ANSWER)
        return rc;
    if (t->step == STEP_AFTER)
        return rc == 0 && strcmp(u->password_hash, t->hash) == 0 && !too_low(u, below) ? 0 : AUTH_WRONG;
    if (rc == 0)
        memcpy(t->hash, u->password_hash, sizeof t->hash);
    t->refused = rc != 0 || too_low(u, below);
    /* Asked for everybody: it takes a few microseconds. */
    t->known = pwmem_knows(a->mem, cid, password, slice_cstr(rc == 0 ? t->hash : NOBODY), loop_now_ms());
    if (t->known && !t->refused)
        return 0;
    t->step = STEP_CHECK;
    return AUTH_NEXT_CHECK;
}

text_ref auth_password_problem(slice password)
{
    if (password.n < AUTH_MIN_PASSWORD)
        return TR(server_account_password_too_short);
    if (password.n > AUTH_MAX_PASSWORD)
        return TR(server_account_password_too_long);
    return NULL;
}

int auth_hash_password(slice password, char out[STORE_HASH_MAX])
{
    char h[BCRYPT_HASH_LEN + 1];
    if (auth_password_problem(password) != NULL || bcrypt_hash(password, AUTH_BCRYPT_COST, h) != 0)
        return -1;
    memcpy(out, h, sizeof h);
    return 0;
}

int auth_api_token_create(auth *a, int cid, const char *name, long long expires_at, char out[64], long long *id)
{
    unsigned char hash[32];
    size_t plen = sizeof AUTH_API_TOKEN_PREFIX - 1;
    memcpy(out, AUTH_API_TOKEN_PREFIX, plen);
    if (auth_random_string(32, out + plen, 64 - plen) != 0)
        return -1;
    sha256(out, strlen(out), hash);
    return store_token_create(a->d, cid, name, hash, expires_at, id);
}

int auth_api_token_create_for(auth *a, const store_user *u, const char *name, long long expires_at, char out[64],
                              long long *id)
{
    store_user now;
    if (auth_api_token_create(a, u->cid, name, expires_at, out, id) != 0)
        return -1;
    if (store_user_get(a->d, u->cid, &now) == 0 && now.token_epoch == u->token_epoch)
        return 0;
    (void)store_token_delete(a->d, *id, u->cid);
    return -1;
}

int auth_api_token_check(auth *a, slice token, store_user *u)
{
    unsigned char hash[32];
    store_token t;
    if (!slice_has_prefix(token, AUTH_API_TOKEN_PREFIX) || token.n > 128)
        return -1;
    sha256(token.p, token.n, hash);
    if (store_token_find(a->d, hash, (long long)time(NULL), &t) != 0)
        return -1;
    return store_user_get(a->d, t.cid, u) == 0 ? 0 : -1;
}

/* What a session knows of its account besides the rating. A language that
 * cannot be read is no reason to refuse the login. */
static void fill_person(store *d, fsd_auth_result *out, const store_user *u)
{
    size_t n = strlen(u->first_name);
    (void)store_language_get(d, u->cid, out->language, sizeof out->language);
    if (n >= sizeof out->first_name)
        n = sizeof out->first_name - 1;
    memcpy(out->first_name, u->first_name, n);
    out->first_name[n] = '\0';
    n = strlen(u->last_name);
    if (n >= sizeof out->last_name)
        n = sizeof out->last_name - 1;
    memcpy(out->last_name, u->last_name, n);
    out->last_name[n] = '\0';
}

void auth_fsd_callback(void *ctx, int cid, const char *secret, size_t secret_len, fsd_auth_result *out)
{
    auth *a = ctx;
    slice cred = slice_make(secret, secret_len);
    store_user u;
    int rc;

    out->then = 0;
    if (auth_looks_like_jwt(cred)) {
        char key[129];
        auth_claims c;
        settings_jwt_secret(a->s, key);
        if (auth_jwt_verify(key, cred, (long long)time(NULL), &c) != 0 || strcmp(c.token_type, "fsd") != 0 ||
            c.cid != cid)
            return;
        /* Unlike main, re-read the account: a token minted before a
         * suspension or demotion must not outlive it. */
        rc = account(a, cid, &u);
        if (rc != 0 || u.token_epoch != c.epoch) {
            out->unavailable = rc == AUTH_NO_ANSWER || store_unavailable(a->d) != NULL;
            return;
        }
        out->ok = 1;
        out->max_rating = u.network_rating < c.network_rating ? u.network_rating : c.network_rating;
        out->epoch = (unsigned)u.token_epoch;
        fill_person(a->d, out, &u);
        return;
    }
    rc = auth_password(a, &out->state, cid, cred, 0, &u);
    if (rc > 0) {
        out->then = rc;
        return;
    }
    if (rc != 0) {
        out->unavailable = rc == AUTH_NO_ANSWER || store_unavailable(a->d) != NULL;
        return;
    }
    out->ok = 1;
    out->max_rating = u.network_rating;
    out->epoch = (unsigned)u.token_epoch;
    fill_person(a->d, out, &u);
}

void auth_revoke_sessions(auth *a, int cid, const unsigned char *keep_session, int revoke_api_tokens)
{
    store_session_delete_cid_except(a->d, cid, keep_session);
    if (revoke_api_tokens)
        store_token_delete_cid(a->d, cid);
}
