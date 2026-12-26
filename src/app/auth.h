/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Accounts and credentials, shared by FSD login, web login and the API.
 *
 * Tokens are HS256 JWTs with main's claim names (iss "openfsd", token_type,
 * cid, first_name, last_name, network_rating), so tokens issued by either
 * server verify on the other. API tokens are opaque random strings whose
 * SHA-256 is stored, so they can be listed and revoked.
 */
#ifndef OPENFSD_APP_AUTH_H
#define OPENFSD_APP_AUTH_H

#include <stddef.h>

#include "app/settings.h"
#include "core/buf.h"
#include "core/slice.h"
#include "core/text.h"
#include "store/store.h"
#include "fsd/server.h"

#define AUTH_BCRYPT_COST 10
#define AUTH_MIN_PASSWORD 8
/* bcrypt reads only the first 72 bytes; longer passwords would be silently
 * truncated, so new passwords are refused above this (Go's x/crypto does the
 * same). Existing hashes still verify with any length, truncated. */
#define AUTH_MAX_PASSWORD 72
#define AUTH_API_TOKEN_PREFIX "ofsd_"

typedef struct {
    char token_type[16]; /* "fsd", "access", "refresh" */
    int cid;
    char first_name[STORE_NAME_MAX];
    char last_name[STORE_NAME_MAX];
    int network_rating;
    int epoch;           /* users.token_epoch when issued; absent (Go tokens) = 0 */
    long long exp;
} auth_claims;

typedef struct {
    store *d;
    settings *s;
} auth;

/* Append a signed token to out. ttl in seconds. */
int auth_jwt_sign(const char *secret, const auth_claims *c, long long now, long long ttl, buf *out);
/* Verify signature, issuer, exp and nbf. 0 if valid. */
int auth_jwt_verify(const char *secret, slice token, long long now, auth_claims *out);
/* Heuristic used by main: three base64url parts, header starting "eyJ". */
int auth_looks_like_jwt(slice token);

/* Password check against the DB (worker thread: bcrypt takes ~40 ms).
 * Returns 0 and fills *u on success. Spends the same time on unknown CIDs. */
int auth_check_password(auth *a, int cid, slice password, store_user *u);
/* NULL if `password` is acceptable as a new password (AUTH_MIN_PASSWORD to
 * AUTH_MAX_PASSWORD bytes), else a message to show the user. */
text_ref auth_password_problem(slice password);
/* bcrypt hash for storage. Worker thread. Fails (-1) if auth_password_problem
 * objects, so callers should check that first to give a useful message. */
int auth_hash_password(slice password, char out[STORE_HASH_MAX]);

/* Create an opaque API token for cid: writes "ofsd_<43 chars>" into out. */
int auth_api_token_create(auth *a, int cid, const char *name, long long expires_at, char out[64], long long *id);
/* Resolve an opaque API token to its user. Worker thread. */
int auth_api_token_check(auth *a, slice token, store_user *u);

/* fsd_auth_fn for fsd_config.auth: accepts an "fsd" JWT or a password. */
void auth_fsd_callback(void *ctx, int cid, const char *secret, size_t secret_len, fsd_auth_result *out);

/* After a password change or demotion: bump u->token_epoch before saving
 * (callers do that), then drop web sessions except `keep_session` (may be
 * NULL) and, if revoke_api_tokens, the user's API tokens. Worker thread. */
void auth_revoke_sessions(auth *a, int cid, const unsigned char *keep_session, int revoke_api_tokens);

/* Random URL-safe string of `bytes` random bytes; out needs 4*bytes/3+2. */
int auth_random_string(size_t bytes, char *out, size_t cap);

#endif
