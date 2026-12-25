// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: the driver as a library, for the .NET sample client (adapters/managed/tests).
#include "drive.h"

static drive the;

extern "C" __declspec(dllexport) int drive_start(HWND main, const wchar_t *out, const char *mode, const char *files, volatile int *ticks,
                                                 void (*fail)(void), int (*entry)(void), void (*open)(void), void (*settle)(void))
{
    static char pictures[2 * MAX_PATH], what[100], from[MAX_PATH];
    BOOL odd = FALSE;
    WideCharToMultiByte(CP_ACP, 0, out, -1, pictures, sizeof pictures, NULL, &odd);
    the.out = _wfopen(out, L"w");
    if (the.out == NULL || odd)
        return -1;
    snprintf(what, sizeof what, "%s", mode);
    snprintf(from, sizeof from, "%s", files);
    the.main = main;
    the.pictures = pictures;
    the.mode = what;
    the.files = from;
    the.ticks = ticks;
    the.fail = fail;
    the.entry = entry;
    the.open = open;
    the.settle = settle;
    HANDLE t = CreateThread(NULL, 0, drive_run, &the, 0, NULL);
    if (t == NULL)
        return -1;
    CloseHandle(t);
    return 0;
}

extern "C" __declspec(dllexport) int drive_done(void) { return the.done; }
