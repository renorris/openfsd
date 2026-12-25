/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What host.c, sweatbox.c and sweatbox_win.c call of each other. */
#ifndef OPENFSD_ADAPTERS_NATIVE_SWEATBOX_INT_H
#define OPENFSD_ADAPTERS_NATIVE_SWEATBOX_INT_H

#include "winutil.h"

#include "adapter/adapter.h"

/* ---- for host.c ---------------------------------------------------------- */

/* On the home thread, once a second, also when the adapter is off: entries
 * that are missing, or that are there and should not be. */
void oan_sweatbox_home(void);
/* The adapter is off: the window closes. Any thread; does not wait. */
void oan_sweatbox_off(void);
/* The process ends: when this returns nothing uses the session any more, and
 * the window's thread is gone unless it is stuck. */
void oan_sweatbox_end(void);

/* ---- between the two halves ---------------------------------------------- */

#define OSW_CLASS L"openfsd-sweatbox"
#define OSW_M_SHOW (WM_APP + 1)  /* to the window: come to the front */

/* The session, for a few calls, with osw_done after them; NULL: it is over, no osw_done. */
oa *osw_session(void);
void osw_done(void);
/* The window, for as long as it is there. Runs on its own thread; returns when it is closed. */
void osw_run(HINSTANCE self);
/* From osw_run: where messages go; NULL: it is about to be gone. */
void osw_window(HWND h);
/* A fault closed the window: there is none any more. */
int osw_broken(void);
/* The window's thread is in a dialog, whose messages are not ours to handle. Counted around each. */
void osw_asking(int by);

/* ---- sweatbox_file.c ----------------------------------------------------- */

/* The system's dialog for files. It runs on the calling thread, so the client
 * goes on; and it leaves the program's current folder alone, which older ones
 * do not. kind: OA_SBX_AIRPORT or OA_SBX_SCENARIO. name: NULL to open one, or
 * what to call the file that is saved. Freed with osw_file_free; or NULL. */
wchar_t *osw_file_ask(HWND owner, int kind, const wchar_t *name);
void osw_file_free(wchar_t *path);
/* All of it, malloc'd, or NULL and the reason in *why. */
char *osw_file_read(const wchar_t *path, size_t *n, const wchar_t **why);
int osw_file_write(const wchar_t *path, const void *data, size_t n); /* 0, or -1 */

#endif
