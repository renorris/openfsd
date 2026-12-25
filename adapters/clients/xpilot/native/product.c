/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the launcher needs to know about xPilot. */
#include "client.h"

static const oan_find FIND[] = {
    {OAN_FIND_REG, OAN_ROOT_HKLM, "Software\\xPilot for VATSIM", "Location"},
    {OAN_FIND_UNINSTALL, 0, NULL, "xPilot"},
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES, "xPilot", NULL},
};
static const oan_build BUILDS[] = {
    {"3.0.2", "c8f0e07b09003011fbd6d76fc49351547874b901bff6300b275882a26dcd0596", 1u, NULL, 0},
};
const oan_product oan_product_info = {
    OAN_ABI, "xpilot", "xPilot", "xPilot.exe",
    FIND, sizeof FIND / sizeof FIND[0],
    BUILDS, sizeof BUILDS / sizeof BUILDS[0],
    NULL, 0, NULL, 0,
    0, /* no position events for aircraft: peers.c asks for each pose when it writes it */
    NULL, NULL
};
