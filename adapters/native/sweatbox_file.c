/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Files on this computer for the sweatbox's window (sweatbox_int.h). What
 * ole32.dll has is looked up when it is needed: the client may do without. */
#define COBJMACROS /* the file dialog, from C */
#include "sweatbox_int.h"

#include <objbase.h>
#include <shobjidl.h>

#include <stdlib.h>
#include <string.h>

#include "client.h"

static FARPROC ole(const char *name)
{
    HMODULE m = GetModuleHandleW(L"ole32.dll"); /* osw_run has loaded it */
    return m != NULL ? GetProcAddress(m, name) : NULL;
}

static const GUID clsid_open = {0xDC1C5A9C, 0xE88A, 0x4dde, {0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7}};
static const GUID clsid_save = {0xC0B4E2F3, 0xBA21, 0x4773, {0x8D, 0xBA, 0x33, 0x5E, 0xC9, 0x46, 0xEB, 0x8B}};
static const GUID iid_dialog = {0x42f85136, 0xdb7e, 0x439c, {0x85, 0xf1, 0xe4, 0x07, 0x5d, 0x13, 0x5f, 0xc8}};

wchar_t *osw_file_ask(HWND owner, int kind, const wchar_t *name)
{
    static const COMDLG_FILTERSPEC types[2][2] = {
        {{L"Airports (*.airport.json;*.apt)", L"*.airport.json;*.apt"}, {L"All files", L"*.*"}},
        {{L"Scenarios (*.scenario.json;*.air)", L"*.scenario.json;*.air"}, {L"All files", L"*.*"}}};
    static const COMDLG_FILTERSPEC own[2] = {{L"Airports (*.airport.json)", L"*.airport.json"},
                                             {L"Scenarios (*.scenario.json)", L"*.scenario.json"}};
    HRESULT(WINAPI * create)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
    int s = kind == OA_SBX_SCENARIO;
    IFileDialog *d = NULL;
    IShellItem *item = NULL;
    wchar_t *path = NULL;
    DWORD o = 0;
    HRESULT r;
    FARPROC p = ole("CoCreateInstance");
    memcpy(&create, &p, sizeof create);
    if (create == NULL ||
        FAILED(create(name != NULL ? &clsid_save : &clsid_open, NULL, CLSCTX_INPROC_SERVER, &iid_dialog, (void **)&d)) ||
        d == NULL) {
        oan_log("sweatbox: no file dialog");
        return NULL;
    }
    if (SUCCEEDED(IFileDialog_GetOptions(d, &o)))
        (void)IFileDialog_SetOptions(d, o | FOS_NOCHANGEDIR | FOS_FORCEFILESYSTEM |
                                            (name != NULL ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
    if (name != NULL) {
        (void)IFileDialog_SetFileTypes(d, 1, &own[s]);
        (void)IFileDialog_SetFileName(d, name);
        (void)IFileDialog_SetTitle(d, s ? L"Save the scenario on this computer" : L"Save the airport on this computer");
    } else {
        (void)IFileDialog_SetFileTypes(d, 2, types[s]);
        (void)IFileDialog_SetTitle(d, s ? L"Upload a scenario" : L"Upload an airport");
    }
    osw_asking(1);
    r = IFileDialog_Show(d, owner);
    osw_asking(-1);
    if (SUCCEEDED(r) && SUCCEEDED(IFileDialog_GetResult(d, &item)) && item != NULL) {
        if (FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)))
            path = NULL;
        (void)IShellItem_Release(item);
    }
    (void)IFileDialog_Release(d);
    return path;
}

void osw_file_free(wchar_t *path)
{
    void(WINAPI * f)(LPVOID);
    FARPROC p = ole("CoTaskMemFree");
    memcpy(&f, &p, sizeof f);
    if (path != NULL && f != NULL)
        f(path);
}

char *osw_file_read(const wchar_t *path, size_t *n, const wchar_t **why)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size;
    char *p = NULL;
    DWORD got = 0;
    *why = L"The file cannot be read.";
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    if (GetFileSizeEx(h, &size)) {
        if (size.QuadPart == 0)
            *why = L"The file is empty.";
        else if (size.QuadPart > (LONGLONG)OA_SBX_FILE_MAX)
            *why = L"The file is larger than 1 MB: the server does not take it.";
        else if ((p = malloc((size_t)size.QuadPart)) != NULL &&
                 (!ReadFile(h, p, (DWORD)size.QuadPart, &got, NULL) || got != (DWORD)size.QuadPart)) {
            free(p);
            p = NULL;
        }
    }
    (void)CloseHandle(h);
    *n = got;
    return p;
}

int osw_file_write(const wchar_t *path, const void *data, size_t n)
{
    DWORD done = 0;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    int ok = h != INVALID_HANDLE_VALUE && WriteFile(h, data, (DWORD)n, &done, NULL) && done == n;
    if (h != INVALID_HANDLE_VALUE && !CloseHandle(h))
        ok = 0;
    return ok ? 0 : -1;
}
