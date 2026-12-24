/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What host.c calls in ui.c. */
#ifndef OPENFSD_ADAPTERS_NATIVE_UI_INT_H
#define OPENFSD_ADAPTERS_NATIVE_UI_INT_H

/* On the home thread, once a second and before on_start: titles of windows
 * that are there already. */
void oan_ui_home(void);
/* The adapter is off and its gates are closed: cancel the dialogs that are
 * gates and open. Any thread; waits for nothing. */
void oan_ui_off(void);
/* Puts the window hook on the calling thread, once. */
void oan_ui_thread(void);

#endif
