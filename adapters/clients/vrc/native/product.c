/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* What the launcher needs to know about VRC. */
#include "client.h"

static const oan_find FIND[] = {
    {OAN_FIND_UNINSTALL, 0, NULL, "VRC"},
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES_X86, "VRC", NULL},
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES, "VRC", NULL},
};
static const oan_build BUILDS[] = {
    {"1.3.0", "35fd844bc61104bc31741d395a15548b77d4c0d33c4af4728c8fe0d09d0fd70a", 1u, NULL, 0},
};
/* VRC's own shortcut starts it here. Its file dialogs open there, and a profile's sector, alias or position file without a folder
 * in its name is looked for there. (Sounds, settings and logs are not: VRC puts Documents\VRC in front of them itself.) */
static const oan_find START_IN = {OAN_FIND_DIR, OAN_ROOT_DOCUMENTS, "VRC\\Sounds", NULL};
const oan_product oan_product_info = {
    OAN_ABI, "vrc", "VRC", "VRC.exe",
    FIND, sizeof FIND / sizeof FIND[0],
    BUILDS, sizeof BUILDS / sizeof BUILDS[0],
    NULL, 0, NULL, 0,
    5000, /* a radar sweep: the client expects an update every 5 s */
    "If an update or another program has changed VRC, install VRC 1.3.0 again.",
    NULL,
    &START_IN
};
