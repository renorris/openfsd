/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope: what the launcher needs to know. */
#include "client.h"
#include "builds.h"

static const oan_find find[] = {
    {OAN_FIND_UNINSTALL, 0, NULL, "EuroScope"},
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES_X86, "EuroScope", NULL},
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES, "EuroScope", NULL},
};

static const oan_build builds[] = {
    {"3.2.14", "7315855159474ac8481fad706bd5b9f0ceb809da40b2ac7ff7d58627c39bef07", ES_3214, NULL, 0},
};

/* Its own shortcut starts it here, and its profiles name their files relative to it ("Hungary\\...sct"). */
static const oan_find start_in = {OAN_FIND_DIR, OAN_ROOT_APPDATA, "EuroScope", NULL};

const oan_product oan_product_info = {
    .abi = OAN_ABI,
    .id = "euroscope",
    .name = "EuroScope",
    .exe = "EuroScope.exe",
    .find = find,
    .nfind = sizeof find / sizeof *find,
    .builds = builds,
    .nbuilds = sizeof builds / sizeof *builds,
    .position_ms = 5000,
    .start_in = &start_in,
};
