/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The implementations behind aead_seal_many and aead_open_many (crypto/aead.h),
 * one by one: for tests/unit/test_aead_many.c, which compares them, and
 * tests/bench/bench_seal.c, which times them. Everything else calls the two
 * functions in aead.h, which take the first of the list. */
#ifndef OPENFSD_CRYPTO_AEAD_MANY_H
#define OPENFSD_CRYPTO_AEAD_MANY_H

#include "crypto/aead.h"

typedef struct {
    const char *name;
    void (*seal)(const aead_job *job, size_t njobs);
    void (*open)(const aead_job *job, size_t njobs, uint8_t *ok);
} aead_many_impl;

/* Those this build has and this processor can run: the one in use first,
 * "portable" always last. Returns how many. */
size_t aead_many_impls(const aead_many_impl **list);

#endif
