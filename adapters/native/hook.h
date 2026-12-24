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
/* One pointer cell (oan_hook_pointer). real as in oan_target; *was: what it held, when it was replaced now. */
int oan_hook_cell(void *cell, oan_fn detour, void *original, int kind, oan_fn refuse, void *real, const void **was);
/* Are the hooks still there? Called about once a second by one thread.
 * 0; or 1 when the client's own function runs again instead of one: *name is
 * the target's, *gate says what it was. A pass is told once, a gate each time:
 * the client has to end. */
int oan_hooks_look(const char **name, int *gate);
/* One inline hook at a known address, a pass (the library's own). */
int oan_hook_function(void *fn, oan_fn detour, void *original);

#endif
