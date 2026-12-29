/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the launcher needs to know about xPilot for macOS: a program for .NET, another one than the xPilot for Windows
 * that ../../native/ is for. */
#include "adapters/native/client.h"

static const oan_build BUILDS[] = {
    {"4.0.0-beta.9", "85cfcf78a735a0ef75555f351e364a6ebeb1ee10739aae6ca7132f321b3c296f", 1u, NULL, 0},
};
const oan_product oan_product_info = {
    OAN_ABI, "xpilot", "xPilot", "Contents/MacOS/xPilot",
    NULL, 0, /* launch.c looks where programs are on macOS */
    BUILDS, sizeof BUILDS / sizeof BUILDS[0],
    NULL, 0, NULL, 0,
    0, /* no position events for aircraft: the glue asks for each pose when it needs it */
    NULL, NULL, NULL
};
