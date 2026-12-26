/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* sw_targets.h as the target list of the native framework: one exported symbol each. */
#include "sw_glue.h"
#include "sw_targets.h"

sw_fns sw;
sw_fns sw_real; /* the originals of the gates, always: for sw_refuse.c alone */

#define DETOUR_C(id)
#define DETOUR_H(id) SW_DETOUR(id);
#define DETOUR_G(id) SW_DETOUR(id); SW_REFUSAL(id);
#define X_DETOUR(kind, id, module, symbol) DETOUR_##kind(id)
#ifndef SW_TYPES_ONLY
SW_TARGETS(X_DETOUR)
#endif

#define X_STEPS(kind, id, module, symbol) \
    static const oan_step steps_##id[] = {{OAN_S_SYMBOL, symbol, 0}, {OAN_S_END, NULL, 0}};
SW_TARGETS(X_STEPS)

#define ENTRY_C(id, module) {#id, #module ".dll", 0, steps_##id, NULL, &sw.id, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
#ifdef SW_TYPES_ONLY
#define ENTRY_H(id, module) ENTRY_C(id, module)
#define ENTRY_G(id, module) ENTRY_C(id, module)
/* The test's only hook, tests/typetest/glue.c: without the adapter's gates swift would ask its own network for data. */
#define LAST_ENTRY \
    {SW_NAME_h_webdata, "core.dll", 0, steps_h_webdata, NULL, NULL, OAN_HOOK_INLINE, (oan_fn)tt_webdata, &tt_real, \
     OAN_GATE, (oan_fn)tt_webdata_off, &tt_real_off},
#else /* "Gates and passes" in client.h */
#define ENTRY_H(id, module) \
    {SW_NAME_##id, #module ".dll", 0, steps_##id, NULL, NULL, OAN_HOOK_INLINE, (oan_fn)hk_##id, &sw.id, OAN_PASS, NULL, NULL},
#define ENTRY_G(id, module) \
    {SW_NAME_##id, #module ".dll", 0, steps_##id, NULL, NULL, OAN_HOOK_INLINE, (oan_fn)hk_##id, &sw.id, OAN_GATE, (oan_fn)rf_##id, &sw_real.id},
#endif
#define X_ENTRY(kind, id, module, symbol) ENTRY_##kind(id, module)
#ifndef LAST_ENTRY
#define LAST_ENTRY
#endif
static const oan_target targets[] = {SW_TARGETS(X_ENTRY) LAST_ENTRY};

const oan_client oan_client_glue = {
    OAN_ABI, targets, sizeof targets / sizeof targets[0],
    sw_on_loaded, sw_on_start, sw_on_event, sw_on_shutdown, sw_on_disabled,
};
