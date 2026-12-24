/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Resolving targets in this process and installing their hooks, all or none. */
#ifndef OPENFSD_ADAPTERS_NATIVE_HOOK_H
#define OPENFSD_ADAPTERS_NATIVE_HOOK_H

#include "client.h"

/* Find every target of the build (0, or -1 with the reason): writes `where`,
 * changes nothing in the client. Addresses are kept for anchors, oan_address
 * and oan_hooks_commit. */
int oan_hooks_resolve(const oan_target *t, size_t n, uint32_t build, char *why, size_t cap);
/* Install the hooks of targets that were resolved: all, or none and -1. */
int oan_hooks_commit(const oan_target *t, size_t n, uint32_t build, char *why, size_t cap);
/* One inline hook at a known address (the library's own). */
int oan_hook_function(void *fn, oan_fn detour, void *original);

#endif
