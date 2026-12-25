/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What makes the sweatbox's commands easy to give, the same in every
 * adapter's window (adapter.h): which ones fit an aircraft, and how a line
 * goes on. PURE. */
#ifndef OPENFSD_ADAPTER_SBXHELP_H
#define OPENFSD_ADAPTER_SBXHELP_H

#include <stddef.h>

#include "adapter/adapter.h"

#define SBXHELP_ACTIONS_MAX 12u
/* The likeliest first; how many (at most SBXHELP_ACTIONS_MAX). */
size_t sbxhelp_actions(const oa_sbx_aircraft *ac, oa_sbx_action out[SBXHELP_ACTIONS_MAX]);

typedef struct {
    const oa_sbx_session *sessions;
    const oa_sbx_aircraft *ac;
    const oa_sbx_file *files;
    size_t nsessions, nac, nfiles;
    int have_aircraft;         /* the line would go to one */
    int admin;
} sbxhelp_ctx;
/* line: up to the cursor. How many, at most cap. */
size_t sbxhelp_complete(const sbxhelp_ctx *x, const char *line, size_t n, oa_sbx_completion *out, size_t cap);

#endif
