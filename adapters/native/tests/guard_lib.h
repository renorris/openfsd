/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What tests/guard_test.c asks of its stand-in for the adapter library. */
#ifndef GUARD_LIB_H
#define GUARD_LIB_H

#ifdef GUARD_LIB
#define LIB __declspec(dllexport)
#else
#define LIB __declspec(dllimport)
#endif

enum { AT_NOTHING, AT_PLAIN, AT_LOCKED, AT_SLIM, AT_SYSTEM, AT_OVERFLOW, AT_HANDLED };

LIB void lib_open(void);
LIB void lib_begin(int fault, int after_ms); /* on a thread of its own, holding the lock from the start when LOCKED */
LIB int lib_ask(void);                       /* takes the lock and gives it back: 42 */
LIB int lib_ask_slim(void);
LIB void *lib_sleeper(void);                 /* a thread that waits for something for ever; its handle */
LIB int lib_join(void *thread);              /* waits for it, for ever */
LIB int lib_fault_here(int locked);          /* on the caller's thread */
LIB int lib_works(void);                     /* threads, locks and waits as they are meant: 0 */

#endif
