/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Passwords that bcrypt has found right, remembered (docs/crypto.md,
 * "Passwords").
 *
 * bcrypt takes 40 to 60 ms of CPU for each check, on purpose: it protects the
 * hashes in the store from whoever gets hold of them. It does not have to run
 * again for a password it has just found right. So for each account the last
 * right password is kept here as a fingerprint: HMAC-SHA256, with a key made at
 * random when the server starts, over the CID, the stored hash and the
 * password. The next check of that account against that hash is answered from
 * it, right or wrong. Another hash in the store, after a change of password,
 * fits no fingerprint: bcrypt decides again.
 *
 * What goes into the fingerprint of a password is what bcrypt itself takes
 * from it (bcrypt_key), so the answer is bcrypt's: two passwords that are one
 * to bcrypt have one fingerprint here.
 *
 * In memory only: nothing of it may go to the store, a log or an answer.
 * Thread-safe; no lock is held while bcrypt runs. Time is passed in, and
 * nothing here needs a timer: what is too old is not used, and goes the next
 * time anything is asked.
 *
 * How long the answer takes tells whether the password was remembered: whoever
 * gives it to a user hides that (pwpace.h).
 */
#ifndef OPENFSD_APP_PWMEM_H
#define OPENFSD_APP_PWMEM_H

#include <stddef.h>

#include "core/slice.h"

/* Accounts remembered at most, about 100 bytes each. The table begins with
 * nothing and grows as they come; when it is full, the one that has not logged
 * in for the longest time goes. */
#define PWMEM_MAX 16384u
/* This long after bcrypt last ran for an account, it has to run again. */
#define PWMEM_KEEP_MS (24LL * 3600 * 1000)

typedef struct pwmem pwmem;

/* max: accounts at most (0: PWMEM_MAX). NULL: out of memory, or no random key. */
pwmem *pwmem_new(size_t max);
/* Wipes everything. No thread may still use it. */
void pwmem_free(pwmem *m);

/* 1 if password fits stored (a bcrypt hash), else 0: always what bcrypt_verify
 * says, and without running it if this account's password is remembered. now_ms:
 * a clock that never goes back. ran, if not NULL: whether bcrypt ran. m NULL:
 * bcrypt_verify alone. */
int pwmem_verify(pwmem *m, int cid, slice password, slice stored, long long now_ms, int *ran);
/* 1 if it is remembered that password fits stored. 0: it does not, or only
 * pwmem_verify can tell. Never runs bcrypt. m NULL: 0. */
int pwmem_knows(pwmem *m, int cid, slice password, slice stored, long long now_ms);

typedef struct {
    size_t entries;               /* accounts remembered, those too old included until they go */
    unsigned long long bcrypts;   /* checks that bcrypt had to do */
    unsigned long long right, wrong; /* checks answered from memory */
} pwmem_stats;
/* m NULL: zeros. */
void pwmem_get_stats(pwmem *m, pwmem_stats *out);

#endif
