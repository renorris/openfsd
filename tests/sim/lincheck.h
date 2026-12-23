/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Linearizability checker for a single register with read, write and
 * compare-and-swap (Wing & Gong's search with Lowe's memoization of
 * (linearized set, state) pairs). Histories are checked per key. */
#ifndef OPENFSD_TESTS_LINCHECK_H
#define OPENFSD_TESTS_LINCHECK_H

#include <stddef.h>
#include <stdint.h>

#define LIN_PENDING UINT64_MAX /* return time of an operation whose outcome is unknown */

enum { LIN_READ = 0, LIN_WRITE = 1, LIN_CAS = 2 };

typedef struct {
    int kind;
    uint64_t a, b;     /* write: a = value; cas: a = expected, b = new */
    uint64_t out;      /* read: value seen; cas: value before */
    int ok;            /* cas: swapped */
    int any_out;       /* cas that failed without reporting the value it saw (a release) */
    uint64_t call, ret; /* ret == LIN_PENDING: may or may not have taken effect */
} lin_op;

/* 1 linearizable, 0 not, -1 gave up (search exceeded max_states). Pending
 * reads should be left out: they constrain nothing. */
int lin_check(const lin_op *ops, size_t n, size_t max_states);

#endif
