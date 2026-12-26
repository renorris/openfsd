/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The glue of the type test: hooks only what makes swift read its own network's data (never here), waits until swift's types are registered, runs the test, says so in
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

tt_webdata_fn tt_real, tt_real_off;

void *tt_webdata(void *self, uint32_t readers, const void *config, void *owner)
{
    oan_log("types: data readers: %x of %x", (unsigned)(readers & ~SW_VATSIM_READERS), (unsigned)readers);
    return tt_real(self, readers & ~SW_VATSIM_READERS, config, owner);
}

void *tt_webdata_off(void *self, uint32_t readers, const void *config, void *owner)
{
    return tt_real_off(self, readers & ~SW_VATSIM_READERS, config, owner);
}

int sw_on_loaded(void) { return 0; }
void sw_on_start(void) { SetTimer(NULL, 0, 250, on_timer); }
void sw_on_event(const oa_event *ev) { (void)ev; }
void sw_on_shutdown(void) {}
void sw_on_disabled(const char *why) { (void)why; }
