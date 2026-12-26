/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* 32-bit atomics: C99 has none, and <stdatomic.h> is C11. For handing data
 * from one thread to another without a lock (voice/ring.h) and for numbers
 * one thread writes and others look at.
 *
 * a32_load acquires and a32_store releases: whoever loads a value sees all
 * that was written before it was stored. a32_add and a32_swap do both. None
 * of them orders a store before a later load of something else (Dekker's
 * algorithm); where that is needed, a32_swap both sides.
 *
 * 32 bits only: on i686 and 32-bit ARM wider ones may need libatomic. */
#ifndef OPENFSD_CORE_ATOMIC_H
#define OPENFSD_CORE_ATOMIC_H

#include <stdint.h>
#include <string.h>

/* A struct, so that nothing reads or writes one by accident. */
typedef struct {
    uint32_t v;
} a32;

#if defined(__GNUC__) || defined(__clang__) /* mingw too: x86, x64, ARM */

static inline uint32_t a32_load(const a32 *a) { return __atomic_load_n(&a->v, __ATOMIC_ACQUIRE); }
static inline void a32_store(a32 *a, uint32_t v) { __atomic_store_n(&a->v, v, __ATOMIC_RELEASE); }
/* Both return the value from before. */
static inline uint32_t a32_add(a32 *a, uint32_t d) { return __atomic_fetch_add(&a->v, d, __ATOMIC_ACQ_REL); }
static inline uint32_t a32_swap(a32 *a, uint32_t v) { return __atomic_exchange_n(&a->v, v, __ATOMIC_ACQ_REL); }

#else
#error "core/atomic.h: this compiler's atomics are missing"
#endif

static inline float a32_load_f(const a32 *a)
{
    uint32_t v = a32_load(a);
    float f;
    memcpy(&f, &v, sizeof f);
    return f;
}

static inline void a32_store_f(a32 *a, float f)
{
    uint32_t v;
    memcpy(&v, &f, sizeof v);
    a32_store(a, v);
}

#endif
