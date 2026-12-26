/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where the client is installed, and which build it is. */
#include "launch.h"

#include <shlobj.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "crypto/crypto.h"
#include "text/adapters.h"

/* ---- finding ------------------------------------------------------------- */

static int is_file(const wchar_t *path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* dir if the program is in it, else NULL (and dir is freed). */
static wchar_t *with_program(const oan_product *p, wchar_t *dir)
{
    wchar_t *exe = oan_wide(p->exe), *path = dir != NULL && exe != NULL ? oan_join(dir, exe) : NULL;
    int ok = path != NULL && is_file(path);
    free(exe);
    free(path);
    if (ok)
        return dir;
    free(dir);
    return NULL;
}

/* A directory from a registry value: a directory, a program in it, or a
 * command line that begins with one. */
static wchar_t *value_dir(const oan_product *p, const wchar_t *v)
{
    wchar_t *s, *e, *dir;
    while (*v == L' ')
        v++;
    s = _wcsdup(*v == L'"' ? v + 1 : v);
    if (s == NULL)
        return NULL;
    if (*v == L'"' && (e = wcschr(s, L'"')) != NULL)
        *e = L'\0';
    dir = with_program(p, _wcsdup(s));
    for (e = wcsrchr(s, L'\\'); dir == NULL && e != NULL; e = wcsrchr(s, L'\\')) {
        *e = L'\0';
        if (wcschr(s, L'\\') == NULL)
            break;
        dir = with_program(p, _wcsdup(s));
        break;
    }
    free(s);
    return dir;
}

static wchar_t *reg_text(HKEY k, const wchar_t *name)
{
    DWORD n = 0;
    wchar_t *v;
    if (RegGetValueW(k, NULL, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, NULL, &n) != ERROR_SUCCESS || n > 65536u)
        return NULL;
    v = calloc(1, (size_t)n + 2u * sizeof *v);
    if (v != NULL && RegGetValueW(k, NULL, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, v, &n) != ERROR_SUCCESS) {
        free(v);
        v = NULL;
    }
    return v;
}

static wchar_t *from_reg(const oan_product *p, const oan_find *f)
{
    wchar_t *path = oan_wide(f->path), *name = f->name != NULL ? oan_wide(f->name) : NULL, *v = NULL, *dir = NULL;
    HKEY k;
    REGSAM view = f->root == OAN_ROOT_HKLM32 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
    if (path != NULL &&
        RegOpenKeyExW(f->root == OAN_ROOT_HKCU ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, path, 0, KEY_READ | view, &k) ==
            ERROR_SUCCESS) {
        v = reg_text(k, name);
        RegCloseKey(k);
    }
    if (v != NULL)
        dir = value_dir(p, v);
    free(v);
    free(name);
    free(path);
    return dir;
}

static wchar_t *from_uninstall(const oan_product *p, const char *prefix)
{
    static const wchar_t path[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    static const wchar_t *const values[] = {L"InstallLocation", L"DisplayIcon", L"UninstallString"};
    static const struct {
        HKEY root;
        REGSAM view;
    } places[] = {{HKEY_CURRENT_USER, 0}, {HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY}, {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY}};
    wchar_t *want = oan_wide(prefix), *dir = NULL;
    size_t i, v;
    DWORD k;
    for (i = 0; want != NULL && dir == NULL && i < sizeof places / sizeof places[0]; i++) {
        HKEY all, one;
        wchar_t sub[256];
        if (RegOpenKeyExW(places[i].root, path, 0, KEY_READ | places[i].view, &all) != ERROR_SUCCESS)
            continue;
        for (k = 0; dir == NULL; k++) {
            DWORD n = 256;
            wchar_t *name;
            LSTATUS r = RegEnumKeyExW(all, k, sub, &n, NULL, NULL, NULL, NULL);
            if (r == ERROR_MORE_DATA)
                continue;
            if (r != ERROR_SUCCESS)
                break;
            if (RegOpenKeyExW(all, sub, 0, KEY_READ | places[i].view, &one) != ERROR_SUCCESS)
                continue;
            name = reg_text(one, L"DisplayName");
            if (name != NULL && _wcsnicmp(name, want, wcslen(want)) == 0)
                for (v = 0; dir == NULL && v < sizeof values / sizeof values[0]; v++) {
                    wchar_t *t = reg_text(one, values[v]);
                    if (t != NULL)
                        dir = value_dir(p, t);
                    free(t);
                }
            free(name);
            RegCloseKey(one);
        }
        RegCloseKey(all);
    }
    free(want);
    return dir;
}

/* One of OAN_ROOT_* for the user who runs this (malloc'd), or NULL. */
static wchar_t *root_dir(int root)
{
    wchar_t *base = NULL;
    PWSTR known = NULL;
    const KNOWNFOLDERID *id = root == OAN_ROOT_LOCALAPPDATA       ? &FOLDERID_LocalAppData
                              : root == OAN_ROOT_APPDATA          ? &FOLDERID_RoamingAppData
                              : root == OAN_ROOT_PROGRAMFILES_X86 ? &FOLDERID_ProgramFilesX86
                              : root == OAN_ROOT_DOCUMENTS        ? &FOLDERID_Documents
                                                                  : NULL;
    if (id != NULL && SHGetKnownFolderPath(id, 0, NULL, &known) == S_OK)
        base = _wcsdup(known);
    CoTaskMemFree(known);
    if (root == OAN_ROOT_SYSTEMDRIVE || root == OAN_ROOT_PROGRAMFILES) { /* the 64-bit folder also for a 32-bit launcher */
        wchar_t v[MAX_PATH];
        const wchar_t *name = root == OAN_ROOT_SYSTEMDRIVE ? L"SystemDrive" : L"ProgramW6432";
        DWORD n = GetEnvironmentVariableW(name, v, MAX_PATH);
        if (n > 0 && n < MAX_PATH - 1u) {
            if (root == OAN_ROOT_SYSTEMDRIVE)
                (void)wcscpy_s(v + n, MAX_PATH - n, L"\\");
            base = _wcsdup(v);
        }
    }
    return base;
}

static wchar_t *from_dir(const oan_product *p, const oan_find *f)
{
    wchar_t *rel = oan_wide(f->path), *base = root_dir(f->root), *dir = NULL;
    if (base != NULL && rel != NULL)
        dir = with_program(p, oan_join(base, rel));
    free(base);
    free(rel);
    return dir;
}

wchar_t *oan_start_dir(const oan_product *p, const wchar_t *client)
{
    const oan_find *f = p->start_in;
    wchar_t *base, *dir;
    if (f == NULL || f->kind != OAN_FIND_DIR)
        return NULL;
    base = f->root == OAN_ROOT_INSTALL ? _wcsdup(client) : root_dir(f->root);
    dir = base != NULL ? oan_folder_below(base, f->path) : NULL;
    free(base);
    return dir;
}

wchar_t *oan_find_client(const oan_product *p)
{
    wchar_t *dir = NULL;
    size_t i;
    for (i = 0; dir == NULL && i < p->nfind; i++) {
        const oan_find *f = &p->find[i];
        dir = f->kind == OAN_FIND_REG         ? from_reg(p, f)
              : f->kind == OAN_FIND_UNINSTALL ? from_uninstall(p, f->name)
                                              : from_dir(p, f);
    }
    return dir;
}

/* ---- the build ----------------------------------------------------------- */

/* The file stays open, so nobody can change it meanwhile. */
static HANDLE hash_file(const wchar_t *path, char out[65])
{
    unsigned char *b = malloc(65536), d[32];
    sha256_ctx c;
    DWORD n = 0;
    BOOL ok = FALSE;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h != INVALID_HANDLE_VALUE && b != NULL) {
        sha256_init(&c);
        while ((ok = ReadFile(h, b, 65536, &n, NULL)) != 0 && n > 0)
            sha256_update(&c, b, n);
        sha256_final(&c, d);
        hex_encode(d, sizeof d, out);
        out[64] = '\0';
    }
    free(b);
    if (!ok && h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    return h;
}

const oan_build *oan_check_build(const oan_product *p, const wchar_t *dir, HANDLE *held, char *why, size_t cap)
{
    wchar_t *exe = oan_wide(p->exe), *path = exe != NULL ? oan_join(dir, exe) : NULL;
    const oan_build *b = NULL;
    char hex[65];
    size_t i, k;
    HANDLE h = path != NULL ? hash_file(path, hex) : INVALID_HANDLE_VALUE;
    free(path);
    free(exe);
    *held = INVALID_HANDLE_VALUE;
    why[0] = '\0';
    if (h == INVALID_HANDLE_VALUE) {
        (void)text_snprintf(why, cap, T(adapters_launch_unreadable), p->name);
        return NULL;
    }
    for (i = 0; b == NULL && i < p->nbuilds; i++)
        if (strcmp(p->builds[i].sha256, hex) == 0)
            b = &p->builds[i];
    for (k = 0; b != NULL && k < b->nfiles; k++) {
        wchar_t *rel = oan_wide(b->files[k].path), *f = rel != NULL ? oan_join(dir, rel) : NULL;
        HANDLE fh = f != NULL ? hash_file(f, hex) : INVALID_HANDLE_VALUE;
        if (fh == INVALID_HANDLE_VALUE || strcmp(b->files[k].sha256, hex) != 0)
            b = NULL; /* the same program with other libraries: another build */
        if (fh != INVALID_HANDLE_VALUE)
            CloseHandle(fh);
        free(f);
        free(rel);
        if (b == NULL)
            break;
    }
    if (b == NULL)
        CloseHandle(h);
    else
        *held = h;
    return b;
}
