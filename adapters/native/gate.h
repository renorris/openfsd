/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Gates (OAN_GATE in client.h): hooks that never lead back to the client's
 * own function once the adapter is off. What is hooked jumps to a small piece
 * of code here, and so does what the glue calls as the original; both go on
 * through a pointer that only this file writes:
 *
 *                     hooked place   the glue's "original"
 *   until on_start    detour         refuse
 *   the adapter runs  detour         the real original
 *   closed            refuse         refuse
 *
 * Closed is for good. A call that is inside a detour when that happens finds
 * the original closed too. */
#ifndef OPENFSD_ADAPTERS_NATIVE_GATE_H
#define OPENFSD_ADAPTERS_NATIVE_GATE_H

#include "client.h"

#define OAN_GATES 256u

/* A new gate: entry is what the hooked place gets, original what the glue
 * gets. Its number, or -1: too many, or closed already. */
int oan_gate_new(oan_fn detour, oan_fn refuse, const void **entry, const void **original);
/* The real original, before the hook is in place. */
void oan_gate_real(int gate, const void *real);
/* Is p the entry of a gate with this detour? */
int oan_gate_is(const void *p, oan_fn detour);
/* The adapter runs: the originals can be reached. Nothing, once closed. */
void oan_gates_open(void);
/* When this returns, nothing reaches an original any more. Any thread, any number of times. */
void oan_gates_close(void);
int oan_gates_closed(void);

#endif
