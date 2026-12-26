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
/* Watches the threads and locks of the adapter library, before it has any: see
 * guard.c. 0, or -1: a fault in one of its threads ends the client. */
int oan_lib_watch(HMODULE m);
/* After a fault in it: it does nothing any more, and nobody waits for it: a
 * call to it ends at the guard it is in (OAN_TRY). So a thread of the glue's
 * own calls it in one, always; a call in none may give any answer. */
int oan_lib_gone(void);
/* Is this one of its threads? */
int oan_lib_thread(void);
/* Puts `to` in the place of a function the library imports by name, or only looks (NULL): what was there, or NULL. */
oan_fn oan_lib_import(const char *name, oan_fn to);
/* A guard for work the adapter can do without: a fault is logged and sets
 * *broken instead of turning the adapter off. 0: broken already, or off. */
typedef struct {
    oan_guard g;
    volatile LONG *broken;
} oan_soft;
int oan_soft_begin(oan_soft *s, volatile LONG *broken);
int oan_soft_begin_always(oan_soft *s, volatile LONG *broken); /* also when the adapter is off */
void oan_soft_end(oan_soft *s);
/* "0xC0000005 at openfsd-x.dll+0x1234" */
void oan_describe_address(const void *p, char *out, size_t cap);

#endif
