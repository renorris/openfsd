/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The fault guard behind OAN_TRY (client.h). */
#ifndef OPENFSD_ADAPTERS_NATIVE_GUARD_H
#define OPENFSD_ADAPTERS_NATIVE_GUARD_H

#include "winutil.h"

#include "client.h"

/* self: the adapter DLL. 0, or -1. Before any guard is used. */
int oan_guard_init(HMODULE self);
/* The adapter library: its faults are the adapter's too. */
void oan_guard_add_module(HMODULE m);
/* As oan_guard_begin, also when the adapter is off (for on_disabled and on_shutdown). */
int oan_guard_begin_always(oan_guard *g);
/* "0xC0000005 at openfsd-x.dll+0x1234" */
void oan_describe_address(const void *p, char *out, size_t cap);

#endif
