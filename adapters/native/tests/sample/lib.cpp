/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* sample-lib.dll: a C++ library of the sample client (client.cpp), hooked by its decorated name. */
#define SAMPLE_LIB_BUILD
#include "lib.h"

#include <windows.h>

static void (*last)(void);
void sample_at_exit(void (*fn)(void)) { last = fn; }

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_DETACH && last != NULL)
        last();
    return TRUE;
}

double Scaler::scale(double v) { return v * factor; }
