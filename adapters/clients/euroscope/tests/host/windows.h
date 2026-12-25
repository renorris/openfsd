/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What session.c needs of Windows beyond the stand-in for VRC's test. */
#ifndef ES_HOST_WINDOWS_H
#define ES_HOST_WINDOWS_H
#include "../../../vrc/tests/host/windows.h"
#define CALLBACK
#define MB_OK 0
#define MB_ICONINFORMATION 0
typedef void VOID;
typedef unsigned DWORD;
typedef uintptr_t UINT_PTR;
#define GetActiveWindow() ((HWND)0)
#define MessageBoxA(h, text, title, how) ((void)(text), 0)
#define SetTimer(h, id, ms, fn) ((void)(fn), (UINT_PTR)1)
#define KillTimer(h, id) ((void)0)
#endif
