/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which vector instructions this build and this processor have. Vector code
 * is an addition: every function that has it also has a portable C99 version
 * with the same results, used where neither macro below is set or the
 * processor lacks the instructions, and the tests compare the two.
 *
 *   CPU_X86  AVX2 code can be compiled here. Mark its functions CPU_AVX2 and
 *            call them only when cpu_has_avx2() says so.
 *   CPU_NEON AArch64: NEON is always there, no question to ask.
 *
 * No AVX-512: there is no machine to test it on, and code that was never run
 * is not shipped. */
#ifndef OPENFSD_CORE_CPU_H
#define OPENFSD_CORE_CPU_H

#if !defined(OPENFSD_NO_SIMD) && (defined(__GNUC__) || defined(__clang__))
#if defined(__x86_64__)
#define CPU_X86 1
#define CPU_AVX2 __attribute__((target("avx2,fma")))
#elif defined(__aarch64__)
#define CPU_NEON 1
#endif
#endif

/* Cheap (a load and a test) and safe on any thread. */
static inline int cpu_has_avx2(void)
{
#if defined(CPU_X86)
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#else
    return 0;
#endif
}

#endif
