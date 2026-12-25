/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window (docs/adapters.md, "The sweatbox"), for the glue of a
 * controller client: a window of openfsd's own from which an instructor runs
 * the training aircraft that the server flies. It uses the adapter library
 * alone and nothing of the client: it has a thread of its own, no owner among
 * the client's windows, and closes with the client or when the adapter is
 * turned off. A fault in it closes it and nothing else.
 *
 * The user opens it from an entry that is there only while the server says
 * that it has a sweatbox. */
#ifndef OPENFSD_ADAPTERS_NATIVE_SWEATBOX_H
#define OPENFSD_ADAPTERS_NATIVE_SWEATBOX_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where the entry "openfsd sweatbox..." goes in a top-level window. */
enum {
    OAN_MENU_SYSTEM = 1,    /* the system menu: a right click on the title bar, or Alt+Space */
    OAN_MENU_BAR = 2        /* at the end of the menu bar. The client may rebuild it: the entry comes back */
};

/* on_loaded: this client has the window. */
void oan_sweatbox_use(void);
/* The windows that get the entry, each time one is there: those of the home
 * thread whose class is cls and whose title begins with `begins` (as in
 * oan_title_add), or one that the glue has at hand. At most 4 and 32 of them.
 * 0, or -1. The second one on the home thread only, again as often as it likes. */
int oan_sweatbox_entry(const char *cls, const char *begins, int where);
int oan_sweatbox_entry_in(HWND window, int where);

/* on_event, OA_EV_SWEATBOX: a sentence for the client's own messages that says
 * where the entry is, once, for a user who can do something there; else NULL. */
const char *oan_sweatbox_news(void);

/* For an entry of the glue's own. Any thread; they return at once. */
int oan_sweatbox_offered(void); /* 1: the server has a sweatbox */
void oan_sweatbox_open(void);   /* or bring it to the front */

#ifdef __cplusplus
}
#endif

#endif
