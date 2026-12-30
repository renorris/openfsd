/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The system's clocks, in nanoseconds. Any thread, at any time; they never
 * fail. loop.h has the same clocks in milliseconds and microseconds.
 *
 * They are those of clock_gettime(), so what either of them says can be
 * compared with the other. On Linux the kernel's code for it is called where
 * the kernel put it (vdso.h), not through the C library. That costs a tenth of
 * a system call, and musl, which the released server is built with, does not
 * find it on newer arm64 kernels: those lack the one hash table it looks in,
 * and it asks the kernel each time. When we do not find it either, or it gives
 * an error, it is the C library's function after all. */
#ifndef OPENFSD_NET_CLOCK_H
#define OPENFSD_NET_CLOCK_H

#include <stdint.h>

/* Monotonic: since some moment in the past. */
int64_t clock_mono_ns(void);
/* Unix time: the system's clock, which can be set or slewed. */
int64_t clock_unix_ns(void);
/* The same in whole seconds, as time() gives them. */
int64_t clock_unix_s(void);

/* Where they come from: "vdso", straight from the kernel's code; "libc"; or "windows". */
const char *clock_backend(void);

#endif
