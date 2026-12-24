/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Starting the client with the adapter in it. The client's process is created
 * suspended; a thread in it loads the DLLs, which also makes Windows load the
 * client's own libraries, and another one runs the adapter's start. The
 * client's first instruction runs only when the caller resumes its main
 * thread. The launcher needs no rights beyond those over its own child. */
#include "launch.h"

#include <tlhelp32.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STEP_MS 30000u

/* Run fn(param) on a thread of the child. 0 and its exit code, or -1. */
static int remote_call(HANDLE process, LPTHREAD_START_ROUTINE fn, void *param, DWORD *code)
{
    HANDLE w[2];
    int r = -1;
    HANDLE t = CreateRemoteThread(process, NULL, 0, fn, param, 0, NULL);
    if (t == NULL)
        return -1;
    w[0] = t;
    w[1] = process;
    if (WaitForMultipleObjects(2, w, FALSE, STEP_MS) == WAIT_OBJECT_0 && GetExitCodeThread(t, code))
        r = 0;
    CloseHandle(t);
    return r;
}

static void *remote_copy(HANDLE process, const void *p, size_t n)
{
    void *r = VirtualAllocEx(process, NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (r != NULL && !WriteProcessMemory(process, r, p, n, NULL)) {
        (void)VirtualFreeEx(process, r, 0, MEM_RELEASE);
        r = NULL;
    }
    return r;
}

/* Where a DLL is loaded in the child, by its full path. */
static BYTE *remote_module(DWORD pid, const wchar_t *path)
{
    BYTE *base = NULL;
    MODULEENTRY32W m;
    HANDLE s;
    int tries;
    for (tries = 0, s = INVALID_HANDLE_VALUE; tries < 50 && s == INVALID_HANDLE_VALUE; tries++) {
        s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (s == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_BAD_LENGTH)
                break;
            Sleep(10);
        }
    }
    if (s == INVALID_HANDLE_VALUE)
        return NULL;
    m.dwSize = sizeof m;
    if (Module32FirstW(s, &m))
        do {
            if (_wcsicmp(m.szExePath, path) == 0)
                base = m.modBaseAddr;
        } while (base == NULL && Module32NextW(s, &m));
    CloseHandle(s);
    return base;
}

/* LoadLibraryW(path) in the child: system libraries are at the same address
 * in every process of one architecture. */
static BYTE *remote_load(const oan_child *c, const wchar_t *path)
{
    LPTHREAD_START_ROUTINE load;
    FARPROC f = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    void *arg = remote_copy(c->process, path, (wcslen(path) + 1u) * sizeof *path);
    DWORD code = 0;
    int r = -1;
    memcpy(&load, &f, sizeof load);
    if (arg != NULL && load != NULL)
        r = remote_call(c->process, load, arg, &code);
    if (r == 0) {
        (void)VirtualFreeEx(c->process, arg, 0, MEM_RELEASE);
        return remote_module(GetProcessId(c->process), path);
    }
    return NULL;
}

/* The offset of the DLL's entry point, from a copy that is mapped but not run. */
static ptrdiff_t entry_offset(const wchar_t *dll)
{
    HMODULE m = LoadLibraryExW(dll, NULL, DONT_RESOLVE_DLL_REFERENCES);
    FARPROC f = m != NULL ? GetProcAddress(m, "oan_entry") : NULL;
    ptrdiff_t off = 0;
    if (f != NULL) {
        const BYTE *p;
        memcpy(&p, &f, sizeof p);
        off = p - (const BYTE *)m;
    }
    if (m != NULL)
        FreeLibrary(m);
    return off;
}

static int create(const wchar_t *exe, wchar_t *cmdline, const wchar_t *cwd, HANDLE in, HANDLE out, PROCESS_INFORMATION *pi)
{
    STARTUPINFOEXW si;
    HANDLE give[2];
    SIZE_T n = 0;
    BOOL ok = FALSE;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    give[0] = in;
    give[1] = out;
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &n);
    si.lpAttributeList = malloc(n);
    if (si.lpAttributeList == NULL)
        return -1;
    if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &n)) {
        /* the two pipe ends and nothing else, whatever the launcher itself inherited */
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof give, NULL, NULL) &&
             CreateProcessW(exe, cmdline, NULL, NULL, TRUE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, NULL, cwd,
                            &si.StartupInfo, pi);
        if (!ok) {
            DWORD e = GetLastError();
            DeleteProcThreadAttributeList(si.lpAttributeList);
            SetLastError(e);
        } else {
            DeleteProcThreadAttributeList(si.lpAttributeList);
        }
    }
    {
        DWORD e = GetLastError();
        free(si.lpAttributeList);
        SetLastError(e);
    }
    return ok ? 0 : -1;
}

int oan_inject(const oan_product *p, const oan_wire_settings *s, const wchar_t *exe, wchar_t *cmdline, const wchar_t *cwd,
               const wchar_t *own_dir, oan_child *c, char *why, size_t cap)
{
    SECURITY_ATTRIBUTES sa;
    PROCESS_INFORMATION pi;
    HANDLE child_in = NULL, to = NULL, from = NULL, child_out = NULL;
    wchar_t name[64], *lib = oan_join(own_dir, L"openfsd_adapter.dll"), *dll = NULL;
    BYTE *base = NULL;
    ptrdiff_t entry = 0;
    oan_start st;
    void *arg = NULL;
    DWORD code = 1;
    BOOL wow_child = FALSE, wow_me = FALSE;
    int r = -1, sent = -1;
    buf b;
    memset(c, 0, sizeof *c);
    memset(&pi, 0, sizeof pi);
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    (void)_snwprintf_s(name, 64, _TRUNCATE, L"openfsd-%hs.dll", p->id);
    dll = oan_join(own_dir, name);
    if (lib != NULL && dll != NULL)
        entry = entry_offset(dll);
    if (entry == 0 || GetFileAttributesW(lib) == INVALID_FILE_ATTRIBUTES) {
        (void)snprintf(why, cap, "The openfsd adapter for %s is not complete. Install it again.", p->name);
        goto out;
    }
    if (!CreatePipe(&child_in, &to, &sa, OAN_FRAME_MAX + 64u) || !CreatePipe(&from, &child_out, &sa, OAN_FRAME_MAX + 64u) ||
        !SetHandleInformation(to, HANDLE_FLAG_INHERIT, 0) || !SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0)) {
        (void)snprintf(why, cap, "%s could not be started (no pipes, error %lu).", p->name, GetLastError());
        goto out;
    }
    if (create(exe, cmdline, cwd, child_in, child_out, &pi) != 0) {
        DWORD e = GetLastError();
        if (e == ERROR_ELEVATION_REQUIRED)
            (void)snprintf(why, cap, "%s is set to run as administrator. Turn that off in its properties: the openfsd adapter "
                                     "works without it.", p->name);
        else
            (void)snprintf(why, cap, "%s could not be started (error %lu).", p->name, e);
        goto out;
    }
    c->process = pi.hProcess;
    c->thread = pi.hThread;
    memset(&st, 0, sizeof st);
    st.magic = OAN_START_MAGIC;
    st.abi = OAN_ABI;
    st.in = (uint64_t)(uintptr_t)child_in; /* inherited: the same values there */
    st.out = (uint64_t)(uintptr_t)child_out;
    st.main_tid = pi.dwThreadId;
    CloseHandle(child_in);
    CloseHandle(child_out);
    child_in = child_out = NULL;
    (void)IsWow64Process(pi.hProcess, &wow_child);
    (void)IsWow64Process(GetCurrentProcess(), &wow_me);
    if (wow_child != wow_me) {
        (void)snprintf(why, cap, "The openfsd adapter for %s was built for another architecture.", p->name);
        goto out;
    }
    buf_init(&b, OAN_FRAME_MAX);
    if (buf_reserve(&b, OAN_FRAME_MAX / 2u) == 0) { /* once: growing would leave copies of the password */
        oan_settings_put(&b, s);
        if (!b.err)
            sent = oan_frame_write(to, OAN_F_SETTINGS, b.p, b.len);
        SecureZeroMemory(b.p, b.cap);
    }
    buf_free(&b);
    /* the adapter library first: the adapter DLL then binds to it, not to one on the search path */
    if (sent == 0 && remote_load(c, lib) != NULL)
        base = remote_load(c, dll);
    if (base == NULL) {
        (void)snprintf(why, cap, "The openfsd adapter could not be loaded into %s. Security software may have blocked it.", p->name);
        goto out;
    }
    arg = remote_copy(c->process, &st, sizeof st);
    if (arg != NULL) {
        LPTHREAD_START_ROUTINE fn;
        BYTE *at = base + entry;
        uint32_t type = 0;
        char *text = NULL;
        size_t n = 0;
        memcpy(&fn, &at, sizeof fn);
        if (remote_call(c->process, fn, arg, &code) == 0) {
            DWORD ready = 0;
            if (PeekNamedPipe(from, NULL, 0, NULL, &ready, NULL) && ready > 0 && oan_frame_read(from, &type, &text, &n) == 0 &&
                code == 0 && type == OAN_F_READY)
                r = 0;
        }
        if (r != 0)
            (void)snprintf(why, cap, "%s was not started, because the openfsd adapter does not fit it (%.200s).", p->name,
                           type == OAN_F_FAILED && text[0] ? text : "it did not answer");
        free(text);
    }
out:
    if (child_in != NULL)
        CloseHandle(child_in);
    if (child_out != NULL)
        CloseHandle(child_out);
    if (to != NULL)
        CloseHandle(to);
    if (r == 0) {
        c->from = from;
    } else {
        if (from != NULL)
            CloseHandle(from);
        if (c->process != NULL) { /* it has not run an instruction of its own */
            (void)TerminateProcess(c->process, 1);
            (void)WaitForSingleObject(c->process, 5000);
            CloseHandle(c->process);
            CloseHandle(c->thread);
        }
        memset(c, 0, sizeof *c);
    }
    free(lib);
    free(dll);
    return r;
}
