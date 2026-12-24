/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher's parts: finding the client, starting it with the DLL. */
#ifndef OPENFSD_ADAPTERS_NATIVE_LAUNCH_H
#define OPENFSD_ADAPTERS_NATIVE_LAUNCH_H

#include "winutil.h"

#include "client.h"
#include "wire.h"

/* The install directory (malloc'd), or NULL. */
wchar_t *oan_find_client(const oan_product *p);
/* The product's start_in (malloc'd) for the client in that directory, or NULL: it has none, or it is not there. */
wchar_t *oan_start_dir(const oan_product *p, const wchar_t *client);
/* The build installed in dir, or NULL: why is "" when the program is there
 * but is no supported build. On success *held keeps the program's file from
 * being changed until it is closed. */
const oan_build *oan_check_build(const oan_product *p, const wchar_t *dir, HANDLE *held, char *why, size_t cap);

typedef struct {
    HANDLE process, thread; /* the client, its main thread suspended */
    HANDLE from;            /* frames from the DLL */
} oan_child;

/* Start the program suspended, load the two DLLs from own_dir and run the
 * adapter's start in it. 0: ready, resume c->thread. -1: it was stopped
 * before it ran, why says why. */
int oan_inject(const oan_product *p, const oan_wire_settings *s, const wchar_t *exe, wchar_t *cmdline, const wchar_t *cwd,
               const wchar_t *own_dir, oan_child *c, char *why, size_t cap);

#endif
