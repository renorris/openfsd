/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The glue of the type test: hooks nothing, waits until swift's types are registered, runs the test, says so in
 * adapter.log. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "sw_glue.h"

int sw_self_test(void);

static int tries;

static void CALLBACK on_timer(HWND h, UINT m, UINT_PTR id, DWORD t)
{
    (void)h; (void)m; (void)t;
    OAN_TRY {
        char why[300];
        if (sw_check_sizes(why, sizeof why) != 0) {
            if (++tries % 20 == 0)
                oan_log("types: not yet: %s", why);
            if (tries < 240)
                return;
        }
        KillTimer(NULL, id);
        oan_log("types: result %d", sw_self_test());
    } OAN_END;
}

int sw_on_loaded(void) { return 0; }
void sw_on_start(void) { SetTimer(NULL, 0, 250, on_timer); }
void sw_on_event(const oa_event *ev) { (void)ev; }
void sw_on_shutdown(void) {}
void sw_on_disabled(const char *why) { (void)why; }
