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

#include "app/pwmem.h"
#include "app/pwpace.h"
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
    pwmem *mem;   /* passwords bcrypt has found right (app/pwmem.h); NULL: bcrypt for every check */
    pwpace *pace; /* how long a check takes that has nothing to check; NULL: it runs a bcrypt too */
} auth;

/* Append a signed token to out. ttl in seconds. */
int auth_jwt_sign(const char *secret, const auth_claims *c, long long now, long long ttl, buf *out);
/* Verify signature, issuer, exp and nbf. 0 if valid. */
int auth_jwt_verify(const char *secret, slice token, long long now, auth_claims *out);
/* Heuristic used by main: three base64url parts, header starting "eyJ". */
int auth_looks_like_jwt(slice token);

/* Password check against the DB, in up to three runs of a job at a gate
 * (net/gate.h). Worker thread. t is all zero at first and kept between them.
 *
 *     1. JOBGATE_PLAIN: reads the account. If a->mem knows that the password is
 *        right, that is the answer; if the store fails, that is.
 *     2. JOBGATE_CHECK: bcrypt, 40 to 60 ms of CPU. If there is nothing to find
 *        out (no such account, no usable hash, or a->mem knows that the password
 *        is wrong), it takes as long all the same (a->pace).
 *     3. JOBGATE_PLAIN, only if the password is right: reads the account again.
 *        If its password was changed meanwhile, this one is wrong.
 *
 * So a wrong password, whatever the reason, is one of the gate's checks and takes
 * the time of one, for whoever is told and for whoever waits behind it.
 *
 * Returns 0 and fills *u if the password is right, or one of the values below. If
 * > 0, set gate_job.then to it and call this again in that run. below: an account
 * with a lower rating is refused, and does not differ from one that is not there
 * (0: no such rule). */
enum {
    AUTH_NEXT_CHECK = JOBGATE_CHECK,
    AUTH_NEXT_PLAIN = JOBGATE_PLAIN,
    AUTH_WRONG = -1,
    AUTH_NO_ANSWER = -2 /* the store failed */
};
int auth_password(auth *a, fsd_auth_state *t, int cid, slice password, int below, store_user *u);
/* NULL if `password` is acceptable as a new password (AUTH_MIN_PASSWORD to
 * AUTH_MAX_PASSWORD bytes), else a message to show the user. */
text_ref auth_password_problem(slice password);
/* bcrypt hash for storage. Worker thread. Fails (-1) if auth_password_problem
 * objects, so callers should check that first to give a useful message. */
int auth_hash_password(slice password, char out[STORE_HASH_MAX]);

/* Create an opaque API token for cid: writes "ofsd_<43 chars>" into out. */
int auth_api_token_create(auth *a, int cid, const char *name, long long expires_at, char out[64], long long *id);
/* The same for somebody who asks for one, u: as they were signed in. If their
 * account was changed meanwhile (token_epoch), its tokens may have been revoked
 * already: there is none, and -1. */
int auth_api_token_create_for(auth *a, const store_user *u, const char *name, long long expires_at, char out[64],
                              long long *id);
/* Resolve an opaque API token to its user. Worker thread. */
int auth_api_token_check(auth *a, slice token, store_user *u);

/* fsd_auth_fn for fsd_config.auth: accepts an "fsd" JWT or a password, told
 * apart by their form alone. */
void auth_fsd_callback(void *ctx, int cid, const char *secret, size_t secret_len, fsd_auth_result *out);

/* After a password change or demotion: bump u->token_epoch before saving
 * (callers do that), then drop web sessions except `keep_session` (may be
 * NULL) and, if revoke_api_tokens, the user's API tokens. Worker thread. */
void auth_revoke_sessions(auth *a, int cid, const unsigned char *keep_session, int revoke_api_tokens);

/* Random URL-safe string of `bytes` random bytes; out needs 4*bytes/3+2. */
int auth_random_string(size_t bytes, char *out, size_t cap);

#endif
