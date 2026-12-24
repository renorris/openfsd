/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Minimal unit-test harness. No dependencies.
 *
 * A suite is a function `void suite_xxx(void)` listed in tests/unit/main.c.
 * Assertions record the failure location and keep going, so one run shows
 * every failure.
 */
#ifndef OPENFSD_TEST_HARNESS_H
#define OPENFSD_TEST_HARNESS_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int t_checks;
extern int t_failures;
extern const char *t_current;
extern const char *t_program; /* argv[0] */

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
void t_fail(const char *file, int line, const char *fmt, ...);

#define T_CASE(name) (t_current = (name))

#define T_ASSERT(cond)                                                       \
    do {                                                                     \
        t_checks++;                                                          \
        if (!(cond))                                                         \
            t_fail(__FILE__, __LINE__, "assertion failed: %s", #cond);       \
    } while (0)

#define T_EQ_INT(got, want)                                                  \
    do {                                                                     \
        long long g_ = (long long)(got), w_ = (long long)(want);             \
        t_checks++;                                                          \
        if (g_ != w_)                                                        \
            t_fail(__FILE__, __LINE__, "%s == %lld, want %lld", #got, g_, w_); \
    } while (0)

/* Compare a (pointer, length) byte range with a C string. */
#define T_EQ_MEM(p, n, want)                                                 \
    do {                                                                     \
        const char *w_ = (want);                                             \
        size_t n_ = (size_t)(n);                                             \
        t_checks++;                                                          \
        if (n_ != strlen(w_) || (n_ && memcmp((p), w_, n_) != 0))            \
            t_fail(__FILE__, __LINE__, "%s == \"%.*s\", want \"%s\"", #p,    \
                   (int)n_, (const char *)(p), w_);                          \
    } while (0)

#define T_EQ_SLICE(s, want) T_EQ_MEM((s).p, (s).n, want)
#define T_EQ_STR(got, want) T_EQ_MEM((got), strlen(got), want)

#endif
