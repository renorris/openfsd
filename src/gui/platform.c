/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's operating-system helpers (platform.h): POSIX and Win32. */
/* realpath() is XSI: glibc hides it under plain _POSIX_C_SOURCE */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "gui/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "gui/request.h"

/* A name beside path for what is to take its place. */
static int beside(const char *path, int i, char *out, size_t cap)
{
    static const char ext[] = ".new";
    size_t n = strlen(path);
    if (n + sizeof ext + 1u > cap)
        return -1;
    memcpy(out, path, n);
    memcpy(out + n, ext, sizeof ext);
    if (i > 0) {
        out[n + sizeof ext - 1u] = (char)('0' + i);
        out[n + sizeof ext] = '\0';
    }
    return 0;
}

#ifdef _WIN32

#include <windows.h>
#include <io.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wincred.h>

struct plat_proc {
    HANDLE h;
};

/* UTF-8 -> a new wide string (free it), or NULL. */
static wchar_t *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0)
        return NULL;
    w = malloc((size_t)n * sizeof *w);
    if (w != NULL && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

static wchar_t *command_line(const char *const *argv)
{
    size_t cap = 65536, at = 0, i;
    char *cl = malloc(cap);
    wchar_t *w = NULL;
    if (cl == NULL)
        return NULL;
    for (i = 0; argv[i] != NULL && greq_quote(cl, cap, &at, argv[i]) == 0; i++) {
    }
    if (i > 0 && argv[i] == NULL)
        w = wide(cl);
    free(cl);
    if (w != NULL && wcslen(w) >= 32767u) { /* as long as Windows takes */
        free(w);
        w = NULL;
    }
    return w;
}

static HANDLE out_file(const char *path)
{
    SECURITY_ATTRIBUTES sa;
    wchar_t *w;
    HANDLE h;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    w = wide(path != NULL ? path : "NUL");
    if (w == NULL)
        return INVALID_HANDLE_VALUE;
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, &sa, path != NULL ? CREATE_ALWAYS : OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    return h;
}

static int start(const char *const *argv, const char *out_path, const char *err_path, HANDLE in, DWORD flags,
                 HANDLE *proc)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t *app = wide(argv[0]), *cl = command_line(argv);
    HANDLE o = out_file(out_path), e = out_file(err_path);
    BOOL ok = FALSE;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = o;
    si.hStdError = e;
    if (app != NULL && cl != NULL && o != INVALID_HANDLE_VALUE && e != INVALID_HANDLE_VALUE)
        ok = CreateProcessW(app, cl, NULL, NULL, TRUE, flags, NULL, NULL, &si, &pi);
    free(app);
    free(cl);
    if (o != INVALID_HANDLE_VALUE)
        CloseHandle(o);
    if (e != INVALID_HANDLE_VALUE)
        CloseHandle(e);
    if (!ok)
        return -1;
    CloseHandle(pi.hThread);
    *proc = pi.hProcess;
    return 0;
}

plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path)
{
    plat_proc *p = malloc(sizeof *p);
    if (p == NULL)
        return NULL;
    if (start(argv, out_path, err_path, NULL, CREATE_NO_WINDOW, &p->h) != 0) {
        free(p);
        return NULL;
    }
    return p;
}

int plat_poll(plat_proc *p, int *code)
{
    DWORD c = 0;
    if (WaitForSingleObject(p->h, 0) != WAIT_OBJECT_0)
        return 0;
    *code = GetExitCodeProcess(p->h, &c) ? (int)c : -1;
    CloseHandle(p->h);
    free(p);
    return 1;
}

void plat_kill(plat_proc *p)
{
    if (p == NULL)
        return;
    TerminateProcess(p->h, 1);
    WaitForSingleObject(p->h, 2000);
    CloseHandle(p->h);
    free(p);
}

int plat_detach(const char *const *argv)
{
    HANDLE h;
    if (start(argv, NULL, NULL, NULL, DETACHED_PROCESS, &h) != 0)
        return -1;
    CloseHandle(h);
    return 0;
}

plat_proc *plat_spawn_input(const char *const *argv, const char *input, size_t n)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE rd, wr;
    DWORD put = 0;
    plat_proc *p = malloc(sizeof *p);
    int r;
    if (p == NULL)
        return NULL;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    if (n > 65536u || !CreatePipe(&rd, &wr, &sa, 65536)) {
        free(p);
        return NULL;
    }
    (void)SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
    r = n > 0 && (!WriteFile(wr, input, (DWORD)n, &put, NULL) || put != (DWORD)n) ? -1 : 0;
    CloseHandle(wr);
    if (r == 0 && start(argv, NULL, NULL, rd, CREATE_NO_WINDOW, &p->h) != 0)
        r = -1;
    CloseHandle(rd);
    if (r != 0) {
        free(p);
        return NULL;
    }
    return p;
}

void plat_release(plat_proc *p)
{
    if (p == NULL)
        return;
    CloseHandle(p->h);
    free(p);
}

/* ---- a started program's windows ---- */

plat_proc *plat_follow(const plat_proc *p)
{
    plat_proc *f = p != NULL ? malloc(sizeof *f) : NULL;
    HANDLE me = GetCurrentProcess();
    /* while a handle is open the system gives the process's number to no other */
    if (f != NULL && !DuplicateHandle(me, p->h, me, &f->h, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        free(f);
        f = NULL;
    }
    return f;
}

#define FAMILY_MAX 64
typedef struct {
    DWORD pid[FAMILY_MAX];
    ULONGLONG born[FAMILY_MAX];
    int n;
    HWND w;
} family;

static int born(HANDLE h, ULONGLONG *t)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u))
        return -1;
    *t = (ULONGLONG)c.dwHighDateTime << 32 | c.dwLowDateTime;
    return 0;
}

/* p and every process below it. A process names its parent by a number that
 * may have been given out again since: a child older than its parent is
 * someone else's. */
static void family_of(const plat_proc *p, family *f)
{
    HANDLE s;
    PROCESSENTRY32W e;
    int before;
    memset(f, 0, sizeof *f);
    if (p == NULL || (f->pid[0] = GetProcessId(p->h)) == 0 || born(p->h, &f->born[0]) != 0)
        return;
    f->n = 1;
    s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE)
        return;
    do { /* children may be listed before their parents: until nothing is new */
        BOOL more;
        before = f->n;
        e.dwSize = sizeof e;
        for (more = Process32FirstW(s, &e); more && f->n < FAMILY_MAX; more = Process32NextW(s, &e)) {
            int i, parent = -1, known = 0;
            ULONGLONG t = 0;
            HANDLE h;
            for (i = 0; i < f->n; i++) {
                known |= f->pid[i] == e.th32ProcessID;
                if (f->pid[i] == e.th32ParentProcessID)
                    parent = i;
            }
            if (known || parent < 0 ||
                (h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) == NULL)
                continue;
            if (born(h, &t) == 0 && t >= f->born[parent]) {
                f->pid[f->n] = e.th32ProcessID;
                f->born[f->n++] = t;
            }
            CloseHandle(h);
        }
    } while (f->n > before);
    CloseHandle(s);
}

/* Nothing here waits for the other program: only what the system itself knows
 * is asked for, and a window that does not answer (its program is busy with
 * its start) is not there yet. */
static BOOL CALLBACK family_window(HWND w, LPARAM ud)
{
    family *f = (family *)ud;
    DWORD pid = 0;
    RECT r;
    int i;
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) != NULL ||
        (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0 || !GetWindowRect(w, &r) || r.right <= r.left ||
        r.bottom <= r.top || IsHungAppWindow(w))
        return TRUE;
    (void)GetWindowThreadProcessId(w, &pid);
    for (i = 0; i < f->n && f->pid[i] != pid; i++)
        ;
    if (i == f->n)
        return TRUE;
    f->w = w;
    return FALSE; /* the topmost one */
}

static HWND window_of(const plat_proc *p)
{
    family f;
    family_of(p, &f);
    if (f.n > 0)
        (void)EnumWindows(family_window, (LPARAM)&f);
    return f.w;
}

int plat_window(const plat_proc *p) { return p == NULL ? -1 : window_of(p) != NULL; }

void plat_raise(const plat_proc *p)
{
    HWND w = window_of(p);
    if (w != NULL && !IsIconic(w) && plat_in_front()) /* asked last: the user may just have left */
        (void)SetForegroundWindow(w);
}

int plat_in_front(void)
{
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (w != NULL)
        (void)GetWindowThreadProcessId(w, &pid);
    return w != NULL && pid == GetCurrentProcessId();
}

/* ---- the Windows Credential Manager ---- */

static wchar_t *cred_target(const char *account)
{
    static const char pre[] = "openfsd-client:";
    char t[600];
    size_t n = strlen(account);
    if (n + sizeof pre > sizeof t)
        return NULL;
    memcpy(t, pre, sizeof pre - 1u);
    memcpy(t + sizeof pre - 1u, account, n + 1u);
    return wide(t);
}

void plat_alert(const char *title, const char *text)
{
    wchar_t *t = wide(title), *x = wide(text);
    if (t != NULL && x != NULL)
        (void)MessageBoxW(NULL, x, t, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    free(t);
    free(x);
}

int plat_secret_store(void) { return PLAT_STORE_WINDOWS; }

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    CREDENTIALW c;
    wchar_t *t = cred_target(account), *l = wide(label), *u = wide("openfsd");
    size_t n = strlen(secret);
    BYTE blob[1024];
    BOOL ok = FALSE;
    if (t != NULL && l != NULL && u != NULL && n <= sizeof blob) {
        memcpy(blob, secret, n);
        memset(&c, 0, sizeof c);
        c.Type = CRED_TYPE_GENERIC;
        c.TargetName = t;
        c.Comment = l;
        c.UserName = u;
        c.CredentialBlobSize = (DWORD)n;
        c.CredentialBlob = blob;
        c.Persist = CRED_PERSIST_LOCAL_MACHINE;
        ok = CredWriteW(&c, 0);
        SecureZeroMemory(blob, sizeof blob);
    }
    free(t);
    free(l);
    free(u);
    return ok ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    wchar_t *t = cred_target(account);
    PCREDENTIALW c = NULL;
    int r = -1;
    if (t == NULL)
        return -1;
    if (CredReadW(t, CRED_TYPE_GENERIC, 0, &c)) {
        if (c->CredentialBlobSize < cap) {
            memcpy(out, c->CredentialBlob, c->CredentialBlobSize);
            out[c->CredentialBlobSize] = '\0';
            r = 1;
        }
        SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize);
        CredFree(c);
    } else if (GetLastError() == ERROR_NOT_FOUND) {
        r = 0;
    }
    free(t);
    return r;
}

int plat_secret_delete(const char *account)
{
    wchar_t *t = cred_target(account);
    int r = -1;
    if (t == NULL)
        return -1;
    if (CredDeleteW(t, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND)
        r = 0;
    free(t);
    return r;
}

int plat_self_path(char *out, size_t cap)
{
    wchar_t w[32768];
    DWORD n = GetModuleFileNameW(NULL, w, (DWORD)(sizeof w / sizeof w[0]));
    int k;
    if (n == 0 || n >= sizeof w / sizeof w[0] || cap > 0x7fffffff)
        return -1;
    k = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    return k > 0 ? 0 : -1;
}

const char *plat_curl(void)
{
    static char path[MAX_PATH * 3];
    wchar_t w[MAX_PATH];
    UINT n = GetSystemDirectoryW(w, MAX_PATH);
    if (n == 0 || n + 10u >= MAX_PATH)
        return "curl.exe";
    wcscat(w, L"\\curl.exe");
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, path, (int)sizeof path, NULL, NULL) <= 0)
        return "curl.exe";
    return path;
}

int plat_rename(const char *from, const char *to)
{
    wchar_t *f = wide(from), *t = wide(to);
    BOOL ok = f != NULL && t != NULL && MoveFileExW(f, t, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    free(f);
    free(t);
    return ok ? 0 : -1;
}

int plat_remove(const char *path)
{
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && DeleteFileW(w);
    free(w);
    return ok ? 0 : -1;
}

int plat_exists(const char *path, uint64_t *size)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok)
        return 0;
    if (size != NULL)
        *size = (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
    return 1;
}

int plat_age_s(const char *path, double *age)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    FILETIME now;
    ULARGE_INTEGER a, b;
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok)
        return -1;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = d.ftLastWriteTime.dwLowDateTime;
    a.HighPart = d.ftLastWriteTime.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    *age = b.QuadPart >= a.QuadPart ? (double)(b.QuadPart - a.QuadPart) / 1e7 : 0.0;
    return 0;
}

/* Every entry of dir to fn, by its whole path: 0, or -1 once fn said so or
 * memory ran out; the others are still visited. */
static int each_w(const wchar_t *dir, int (*fn)(const wchar_t *path, DWORD attr))
{
    size_t n = wcslen(dir);
    wchar_t *pat = malloc((n + 3u) * sizeof *pat), *child;
    WIN32_FIND_DATAW d;
    HANDLE f;
    int bad = 0;
    if (pat == NULL)
        return -1;
    memcpy(pat, dir, n * sizeof *pat);
    pat[n] = L'\\';
    pat[n + 1u] = L'*';
    pat[n + 2u] = L'\0';
    f = FindFirstFileW(pat, &d);
    free(pat);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    do {
        size_t k = wcslen(d.cFileName);
        if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0)
            continue;
        child = malloc((n + k + 2u) * sizeof *child);
        if (child == NULL) {
            bad = 1;
            continue;
        }
        memcpy(child, dir, n * sizeof *child);
        child[n] = L'\\';
        memcpy(child + n + 1u, d.cFileName, (k + 1u) * sizeof *child);
        bad |= fn(child, d.dwFileAttributes) != 0;
        free(child);
    } while (FindNextFileW(f, &d));
    FindClose(f);
    return bad ? -1 : 0;
}

static int is_dir(DWORD attr) { return (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT); }

static int remove_tree_w(const wchar_t *dir);

static int remove_w(const wchar_t *path, DWORD attr)
{
    if (is_dir(attr))
        return remove_tree_w(path);
    return DeleteFileW(path) || ((attr & FILE_ATTRIBUTE_DIRECTORY) && RemoveDirectoryW(path)) ? 0 : -1;
}

static int remove_tree_w(const wchar_t *dir)
{
    int bad = each_w(dir, remove_w) != 0;
    if (!RemoveDirectoryW(dir) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
        bad = 1;
    return bad ? -1 : 0;
}

/* A program that runs and a library that is loaded cannot be opened for
 * writing. (Their directory can be renamed, so that says nothing.) */
static int held_w(const wchar_t *path, DWORD attr)
{
    HANDLE h;
    if (is_dir(attr))
        return each_w(path, held_w);
    if (attr & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    h = CreateFileW(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    CloseHandle(h);
    return 0;
}

int plat_tree_held(const char *path)
{
    wchar_t *w = wide(path);
    int r = w == NULL || each_w(w, held_w) != 0;
    free(w);
    return r;
}

int plat_remove_tree(const char *path)
{
    wchar_t *w = wide(path);
    int r = w != NULL ? remove_tree_w(w) : -1;
    free(w);
    return r;
}

int plat_mkdir(const char *path)
{
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && (CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(w);
    return ok ? 0 : -1;
}

int plat_make_exec(const char *path)
{
    (void)path;
    return 0;
}

FILE *plat_fopen(const char *path, const char *mode)
{
    wchar_t *w = wide(path), *m = wide(mode);
    FILE *f = w != NULL && m != NULL ? _wfopen(w, m) : NULL;
    free(w);
    free(m);
    return f;
}

/* Fill f and close it; what it says is on the disk then. */
static int fill(FILE *f, const void *data, size_t n)
{
    int bad = (n > 0 && fwrite(data, 1, n, f) != n) || fflush(f) != 0 || _commit(_fileno(f)) != 0;
    return fclose(f) != 0 || bad ? -1 : 0;
}

/* Where a link leads; anything else as it is. */
static int link_end(const char *path, char *out, size_t cap)
{
    wchar_t *w = wide(path), full[1024];
    const wchar_t *z = full;
    DWORD a = w != NULL ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES, n;
    size_t at = 0;
    HANDLE h;
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        free(w);
        if (strlen(path) >= cap)
            return -1;
        memcpy(out, path, strlen(path) + 1u);
        return 0;
    }
    h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    n = GetFinalPathNameByHandleW(h, full, 1024, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= 1024 || cap < 8)
        return -1;
    if (wcsncmp(z, L"\\\\?\\UNC\\", 8) == 0) {
        z += 8;
        out[at++] = '\\';
        out[at++] = '\\';
    } else if (wcsncmp(z, L"\\\\?\\", 4) == 0)
        z += 4;
    return WideCharToMultiByte(CP_UTF8, 0, z, -1, out + at, (int)(cap - at), NULL, NULL) > 0 ? 0 : -1;
}

int plat_save(const char *path, const void *data, size_t n)
{
    char to[2048], tmp[2060];
    wchar_t *w;
    DWORD a;
    FILE *f;
    int i;
    if (link_end(path, to, sizeof to) != 0 || (w = wide(to)) == NULL)
        return -1;
    a = GetFileAttributesW(w);
    free(w);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
        return PLAT_READ_ONLY;
    for (i = 0; i < 10; i++) {
        if (beside(to, i, tmp, sizeof tmp) != 0)
            return -1;
        if (!plat_exists(tmp, NULL))
            break;
    }
    if (i == 10 || (f = plat_fopen(tmp, "wb")) == NULL)
        return -1;
    if (fill(f, data, n) != 0 || plat_rename(tmp, to) != 0) {
        (void)plat_remove(tmp);
        return -1;
    }
    return 0;
}

int plat_open_url(const char *url)
{
    wchar_t *w = wide(url);
    INT_PTR r = w != NULL ? (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) : 0;
    free(w);
    return r > 32 ? 0 : -1;
}

int plat_is_windows(void) { return 1; }

int plat_language(char *out, size_t cap)
{
    wchar_t list[512]; /* names with a NUL after each, the most wanted first */
    ULONG n = 0, len = (ULONG)(sizeof list / sizeof list[0]);
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, list, &len) || n == 0 || cap > 0x7fffffffu)
        return -1;
    return WideCharToMultiByte(CP_UTF8, 0, list, -1, out, (int)cap, NULL, NULL) > 0 ? 0 : -1;
}

/* ---- where programs are installed ---- */

static int utf8(const wchar_t *w, char *out, size_t cap)
{
    return cap <= 0x7fffffffu && WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0 ? 0 : -1;
}

int plat_list(const char *path, void (*fn)(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime),
              void *ud)
{
    size_t n = strlen(path);
    char *pat = malloc(n + 3u), name[1024];
    wchar_t *w;
    WIN32_FIND_DATAW d;
    HANDLE h;
    if (pat == NULL)
        return -1;
    memcpy(pat, path, n);
    if (n > 0 && path[n - 1u] != '\\' && path[n - 1u] != '/')
        pat[n++] = '\\';
    pat[n++] = '*';
    pat[n] = '\0';
    w = wide(pat);
    free(pat);
    h = w != NULL ? FindFirstFileW(w, &d) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    do {
        uint64_t t = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
        if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0 ||
            (d.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0 ||
            utf8(d.cFileName, name, sizeof name) != 0)
            continue;
        fn(ud, name, (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
           (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow, (int64_t)(t / 10000000u) - 11644473600);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    return 0;
}

void plat_places(void (*fn)(void *ud, const char *name, const char *path), void *ud)
{
    static const struct {
        text_ref name;
        int id;
    } known[] = {{TR(gui_places_documents), CSIDL_PERSONAL},
                 {TR(gui_places_desktop), CSIDL_DESKTOPDIRECTORY},
                 {TR(gui_places_home), CSIDL_PROFILE}};
    wchar_t w[MAX_PATH];
    char path[1024];
    DWORD drives = GetLogicalDrives();
    size_t i;
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (SHGetFolderPathW(NULL, known[i].id, NULL, 0, w) == S_OK && utf8(w, path, sizeof path) == 0)
            fn(ud, text_get(text_lang_now, known[i].name), path);
    if (plat_downloads(path, sizeof path) == 0)
        fn(ud, T(gui_places_downloads), path);
    for (i = 0; i < 26; i++)
        if (drives & 1u << i) {
            char d[4] = {(char)('A' + i), ':', '\\', '\0'};
            fn(ud, d, d);
        }
}

int plat_home(char *out, size_t cap)
{
    wchar_t w[MAX_PATH];
    return SHGetFolderPathW(NULL, CSIDL_PROFILE, NULL, 0, w) == S_OK ? utf8(w, out, cap) : -1;
}

int plat_env(const char *name, char *out, size_t cap)
{
    wchar_t *n = wide(name), v[2048];
    DWORD k = n != NULL ? GetEnvironmentVariableW(n, v, 2048) : 0;
    free(n);
    return k > 0 && k < 2048 ? utf8(v, out, cap) : -1;
}

/* A string value of an open key. The registry's strings need not end in a
 * NUL, so one is kept free for it. */
static int reg_value(HKEY k, const wchar_t *value, wchar_t *out, size_t cap)
{
    DWORD type = 0, n = (DWORD)((cap - 1u) * sizeof *out);
    if (RegQueryValueExW(k, value, NULL, &type, (BYTE *)out, &n) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ))
        return -1;
    out[n / sizeof *out] = L'\0';
    return 0;
}

/* The hives programs register in: this user's, then the machine's two. */
static const struct {
    HKEY root;
    REGSAM view;
} hives[] = {{HKEY_CURRENT_USER, 0}, {HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY}, {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY}};

int plat_reg_string(const char *key, const char *value, char *out, size_t cap)
{
    wchar_t *k = wide(key), *v = wide(value), z[1024];
    size_t i;
    int r = -1;
    for (i = 0; k != NULL && v != NULL && r != 0 && i < sizeof hives / sizeof hives[0]; i++) {
        HKEY h;
        if (RegOpenKeyExW(hives[i].root, k, 0, KEY_READ | hives[i].view, &h) != ERROR_SUCCESS)
            continue;
        if (reg_value(h, v, z, 1024) == 0 && z[0])
            r = utf8(z, out, cap);
        RegCloseKey(h);
    }
    free(k);
    free(v);
    return r;
}

/* The directory part of a program's path, quotes and an icon's ",0" gone. */
static void dir_of(wchar_t *z)
{
    size_t n = wcslen(z);
    wchar_t *s;
    if (z[0] == L'"') {
        memmove(z, z + 1, n * sizeof *z);
        s = wcschr(z, L'"');
        if (s != NULL)
            *s = L'\0';
    }
    s = wcsrchr(z, L'\\');
    if (s != NULL)
        *s = L'\0';
    else
        z[0] = L'\0';
}

int plat_installed(const char *listed, int i, char *dir, size_t cap)
{
    static const wchar_t list[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    wchar_t *want = wide(listed), sub[256], name[256], z[1024];
    size_t h, n = want != NULL ? wcslen(want) : 0;
    int r = -1;
    for (h = 0; n > 0 && r != 0 && h < sizeof hives / sizeof hives[0]; h++) {
        HKEY k, e;
        DWORD at;
        if (RegOpenKeyExW(hives[h].root, list, 0, KEY_READ | hives[h].view, &k) != ERROR_SUCCESS)
            continue;
        for (at = 0; r != 0; at++) {
            DWORD sn = 256;
            LONG got = RegEnumKeyExW(k, at, sub, &sn, NULL, NULL, NULL, NULL);
            if (got == ERROR_MORE_DATA)
                continue;
            if (got != ERROR_SUCCESS)
                break;
            if (RegOpenKeyExW(k, sub, 0, KEY_READ | hives[h].view, &e) != ERROR_SUCCESS)
                continue;
            if (reg_value(e, L"DisplayName", name, 256) == 0 && _wcsnicmp(name, want, n) == 0) {
                /* some installers give the directory, others only a program in it */
                if (reg_value(e, L"InstallLocation", z, 1024) != 0 || z[0] == L'\0') {
                    if (reg_value(e, L"DisplayIcon", z, 1024) != 0 && reg_value(e, L"UninstallString", z, 1024) != 0)
                        z[0] = L'\0';
                    dir_of(z);
                }
                if (z[0] && i-- == 0)
                    r = utf8(z, dir, cap);
            }
            RegCloseKey(e);
        }
        RegCloseKey(k);
    }
    free(want);
    return r;
}

int plat_file_version(const char *path, char *out, size_t cap)
{
    wchar_t *w = wide(path);
    DWORD skip, n = w != NULL ? GetFileVersionInfoSizeW(w, &skip) : 0;
    void *p = n > 0 && n < (1u << 20) ? malloc(n) : NULL;
    VS_FIXEDFILEINFO *f = NULL;
    UINT fn = 0;
    int r = -1;
    if (p != NULL && GetFileVersionInfoW(w, 0, n, p) && VerQueryValueW(p, L"\\", (void **)&f, &fn) &&
        fn >= sizeof *f) {
        DWORD v[4];
        int k = 4;
        v[0] = f->dwProductVersionMS >> 16;
        v[1] = f->dwProductVersionMS & 0xffffu;
        v[2] = f->dwProductVersionLS >> 16;
        v[3] = f->dwProductVersionLS & 0xffffu;
        if (v[0] == 0 && v[1] == 0 && v[2] == 0) { /* only the file has one */
            v[0] = f->dwFileVersionMS >> 16;
            v[1] = f->dwFileVersionMS & 0xffffu;
            v[2] = f->dwFileVersionLS >> 16;
            v[3] = f->dwFileVersionLS & 0xffffu;
        }
        while (k > 2 && v[k - 1] == 0)
            k--;
        if (v[0] != 0 || v[1] != 0 || k > 2) {
            int len = k == 2   ? snprintf(out, cap, "%lu.%lu", v[0], v[1])
                      : k == 3 ? snprintf(out, cap, "%lu.%lu.%lu", v[0], v[1], v[2])
                               : snprintf(out, cap, "%lu.%lu.%lu.%lu", v[0], v[1], v[2], v[3]);
            r = len > 0 && (size_t)len < cap ? 0 : -1;
        }
    }
    free(p);
    free(w);
    return r;
}

/* ---- one launcher, and the links that open it ---- */

static HANDLE lock_h = INVALID_HANDLE_VALUE;

int plat_lock(const char *path)
{
    wchar_t *w = wide(path);
    DWORD e;
    if (w == NULL)
        return -1;
    lock_h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    e = GetLastError();
    free(w);
    return lock_h != INVALID_HANDLE_VALUE ? 1 : e == ERROR_SHARING_VIOLATION ? 0 : -1;
}

void plat_unlock(void)
{
    if (lock_h != INVALID_HANDLE_VALUE)
        CloseHandle(lock_h);
    lock_h = INVALID_HANDLE_VALUE;
}

void plat_allow_front(void) { (void)AllowSetForegroundWindow(ASFW_ANY); }

void plat_on_url(void (*fn)(void *ud, const char *url), void *ud)
{
    (void)fn;
    (void)ud;
}

static int reg_put(const wchar_t *key, const wchar_t *value, const wchar_t *text)
{
    HKEY k;
    LONG r;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS)
        return -1;
    r = RegSetValueExW(k, value, 0, REG_SZ, (const BYTE *)text, (DWORD)((wcslen(text) + 1u) * sizeof *text));
    RegCloseKey(k);
    return r == ERROR_SUCCESS ? 0 : -1;
}

void plat_register_links(void)
{
    /* as tools/client-setup.nsi writes them */
    static const wchar_t cls[] = L"Software\\Classes\\openfsd";
    static const wchar_t cmd[] = L"Software\\Classes\\openfsd\\shell\\open\\command";
    wchar_t self[2048], dir[2048], want[2100], have[2100];
    DWORD n = GetModuleFileNameW(NULL, self, 2048);
    size_t d;
    HKEY k;
    int is = -1;
    if (n == 0 || n >= 2048)
        return;
    /* only the copy the installer put there */
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\openfsd-client", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return;
    if (reg_value(k, L"InstallDir", dir, 2048) != 0)
        dir[0] = L'\0';
    RegCloseKey(k);
    d = wcslen(dir);
    if (d == 0 || _wcsnicmp(self, dir, d) != 0 || self[d] != L'\\' || wcschr(self + d + 1u, L'\\') != NULL)
        return;
    want[0] = L'"';
    memcpy(want + 1, self, n * sizeof *self);
    memcpy(want + 1 + n, L"\" --url \"%1\"", sizeof L"\" --url \"%1\"");
    if (RegOpenKeyExW(HKEY_CURRENT_USER, cmd, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        is = reg_value(k, NULL, have, 2100);
        RegCloseKey(k);
    }
    if (is == 0 && wcscmp(have, want) == 0)
        return;
    if (reg_put(cls, NULL, L"URL:openfsd join link") == 0 && reg_put(cls, L"URL Protocol", L"") == 0)
        (void)reg_put(cmd, NULL, want);
}

/* ---- the terminal ---- */

static struct {
    HANDLE in, out, err, tty; /* tty: the console's screen, NULL none */
    int typed, own;
    DWORD in_mode, out_mode;
    int have_in, have_out, raw, end;
    wchar_t high;             /* the first half of a character that came in two */
    char left[64];            /* read, and not yet taken */
    size_t nleft;
} term;
static volatile LONG term_stop;

static BOOL WINAPI term_ctrl(DWORD what)
{
    InterlockedExchange(&term_stop, 1);
    if (what == CTRL_CLOSE_EVENT || what == CTRL_LOGOFF_EVENT || what == CTRL_SHUTDOWN_EVENT)
        Sleep(2000); /* the process ends when this returns: time to log off */
    return TRUE;
}

/* A pipe or a file, given by whoever started us. */
static int given(HANDLE h)
{
    DWORD m;
    return h != NULL && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN && !GetConsoleMode(h, &m);
}

static HANDLE console(const wchar_t *name)
{
    HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

unsigned plat_term_open(int typed)
{
    unsigned r = 0;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    memset(&term, 0, sizeof term);
    term.in = given(in) ? in : NULL;
    term.out = given(out) ? out : NULL;
    term.err = given(err) ? err : NULL;
    term.typed = typed && term.in == NULL;
    if (term.typed) {
        term.own = AllocConsole() != 0;
        if (term.own) {
            wchar_t *title = wide(T(gui_common_sweatbox_console));
            if (title != NULL)
                (void)SetConsoleTitleW(title);
            free(title);
        }
    } else
        (void)AttachConsole(ATTACH_PARENT_PROCESS);
    term.tty = console(L"CONOUT$");
    if (term.typed && term.tty != NULL)
        term.in = console(L"CONIN$");
    if (term.typed && term.in != NULL && GetConsoleMode(term.in, &term.in_mode))
        term.have_in = 1;
    if (term.tty != NULL && GetConsoleMode(term.tty, &term.out_mode)) {
        term.have_out = 1;
        if (!SetConsoleMode(term.tty, term.out_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | 0x0004 /* VT */))
            r |= PLAT_TERM_PLAIN; /* before Windows 10 */
    }
    if (term.out == NULL && term.tty != NULL) {
        term.out = term.tty;
        r |= PLAT_TERM_OUT;
    }
    if (term.err == NULL && term.tty != NULL) {
        term.err = term.tty;
        r |= PLAT_TERM_ERR;
    }
    (void)SetConsoleCtrlHandler(term_ctrl, TRUE);
    return r | (term.have_in ? PLAT_TERM_IN : 0u) | (term.own ? PLAT_TERM_OWN : 0u);
}

void plat_term_close(void)
{
    if (term.have_in)
        (void)SetConsoleMode(term.in, term.in_mode);
    if (term.have_out)
        (void)SetConsoleMode(term.tty, term.out_mode);
    if (term.typed && term.in != NULL)
        CloseHandle(term.in);
    if (term.tty != NULL)
        CloseHandle(term.tty);
    memset(&term, 0, sizeof term);
    (void)FreeConsole();
}

int plat_term_raw(int on)
{
    DWORD m;
    if (!term.have_in)
        return -1;
    /* what the user set stays (selecting with the mouse); lines, echo and Ctrl+C go */
    m = on ? term.in_mode & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_MOUSE_INPUT |
                                     ENABLE_WINDOW_INPUT | 0x0200 /* VT input: the keys are put into words here */)
           : term.in_mode;
    term.raw = on;
    return SetConsoleMode(term.in, m) ? 0 : -1;
}

static void left_put(const char *z, size_t n)
{
    if (term.nleft + n <= sizeof term.left) {
        memcpy(term.left + term.nleft, z, n);
        term.nleft += n;
    }
}

static void key_down(const KEY_EVENT_RECORD *k)
{
    static const struct {
        WORD vk;
        const char *plain, *ctrl;
    } keys[] = {{VK_UP, "\x1b[A", "\x1b[A"},      {VK_DOWN, "\x1b[B", "\x1b[B"},     {VK_RIGHT, "\x1b[C", "\x1b[1;5C"},
                {VK_LEFT, "\x1b[D", "\x1b[1;5D"}, {VK_HOME, "\x1b[H", "\x1b[H"},     {VK_END, "\x1b[F", "\x1b[F"},
                {VK_DELETE, "\x1b[3~", "\x1b" "d"}};
    int ctrl = (k->dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    wchar_t w[2];
    char z[8];
    int n = 0, i;
    if (k->uChar.UnicodeChar == 0) {
        for (i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++)
            if (keys[i].vk == k->wVirtualKeyCode)
                left_put(ctrl ? keys[i].ctrl : keys[i].plain, strlen(ctrl ? keys[i].ctrl : keys[i].plain));
        return;
    }
    if (k->uChar.UnicodeChar == 0x7f) { /* Ctrl+Backspace */
        left_put("\x1b\x7f", 2);
        return;
    }
    if (k->uChar.UnicodeChar >= 0xD800 && k->uChar.UnicodeChar < 0xDC00) {
        term.high = k->uChar.UnicodeChar;
        return;
    }
    if (k->uChar.UnicodeChar >= 0xDC00 && k->uChar.UnicodeChar < 0xE000)
        w[n++] = term.high;
    w[n++] = k->uChar.UnicodeChar;
    n = WideCharToMultiByte(CP_UTF8, 0, w, n, z, (int)sizeof z, NULL, NULL);
    if (n > 0)
        left_put(z, (size_t)n);
}

static int term_take(char *out, size_t cap)
{
    size_t n = term.nleft < cap ? term.nleft : cap;
    memcpy(out, term.left, n);
    memmove(term.left, term.left + n, term.nleft - n);
    term.nleft -= n;
    return (int)n;
}

int plat_term_read(char *out, size_t cap)
{
    DWORD n = 0;
    if (term.nleft > 0)
        return term_take(out, cap);
    if (term.in == NULL || term.end)
        return -1;
    if (term.typed) {
        while (term.nleft + 16u < sizeof term.left && GetNumberOfConsoleInputEvents(term.in, &n) && n > 0) {
            INPUT_RECORD r;
            DWORD got = 0;
            WORD i;
            if (!ReadConsoleInputW(term.in, &r, 1, &got) || got == 0)
                break;
            /* Alt and digits: the character comes when Alt is let go */
            if (r.EventType == KEY_EVENT && (r.Event.KeyEvent.bKeyDown ||
                                             (r.Event.KeyEvent.wVirtualKeyCode == VK_MENU && r.Event.KeyEvent.uChar.UnicodeChar != 0)))
                for (i = 0; i < r.Event.KeyEvent.wRepeatCount && i < 4; i++)
                    key_down(&r.Event.KeyEvent);
        }
        return term_take(out, cap);
    }
    if (GetFileType(term.in) == FILE_TYPE_PIPE) {
        if (!PeekNamedPipe(term.in, NULL, 0, NULL, &n, NULL)) {
            term.end = 1;
            return -1;
        }
        if (n == 0)
            return 0;
        cap = cap < n ? cap : n;
    }
    if (!ReadFile(term.in, out, (DWORD)(cap < 65536u ? cap : 65536u), &n, NULL) || n == 0) {
        term.end = 1;
        return -1;
    }
    return (int)n;
}

int plat_term_write(int to, const char *p, size_t n)
{
    HANDLE h = to == PLAT_TERM_IN ? term.tty : to == PLAT_TERM_ERR ? term.err : term.out;
    DWORD done;
    if (h == NULL)
        return to == PLAT_TERM_OUT ? -1 : 0;
    if (h == term.tty) {
        int k = n > 0 && n < 0x1000000u ? MultiByteToWideChar(CP_UTF8, 0, p, (int)n, NULL, 0) : 0, at = 0;
        wchar_t *w = k > 0 ? malloc((size_t)k * sizeof *w) : NULL;
        if (w == NULL)
            return n > 0 ? -1 : 0;
        (void)MultiByteToWideChar(CP_UTF8, 0, p, (int)n, w, k);
        while (at < k) {
            DWORD part = (DWORD)(k - at < 8000 ? k - at : 8000);
            if (!WriteConsoleW(h, w + at, part, &done, NULL) || done == 0)
                break;
            at += (int)done;
        }
        free(w);
        return at == k ? 0 : -1;
    }
    while (n > 0) {
        if (!WriteFile(h, p, (DWORD)(n < 65536u ? n : 65536u), &done, NULL) || done == 0)
            return -1;
        p += done;
        n -= done;
    }
    return 0;
}

void plat_term_size(int *w, int *h)
{
    CONSOLE_SCREEN_BUFFER_INFO i;
    *w = 80;
    *h = 25;
    if (term.tty != NULL && GetConsoleScreenBufferInfo(term.tty, &i)) {
        *w = i.srWindow.Right - i.srWindow.Left + 1;
        *h = i.srWindow.Bottom - i.srWindow.Top + 1;
    }
}

int plat_term_stopped(void) { return InterlockedCompareExchange(&term_stop, 0, 0) != 0; }

#else /* POSIX */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

struct plat_proc {
    pid_t pid;
};

/* in[0] >= 0: the child's standard input (in[1], the other end, closed in it) */
static int start_in(const char *const *argv, const int in[2], const char *out_path, const char *err_path, pid_t *pid)
{
    posix_spawn_file_actions_t fa;
    int rc;
    if (posix_spawn_file_actions_init(&fa) != 0)
        return -1;
    if (in != NULL) {
        rc = posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        if (rc == 0)
            rc = posix_spawn_file_actions_addclose(&fa, in[1]);
        if (rc == 0)
            rc = posix_spawn_file_actions_addclose(&fa, in[0]);
    } else {
        rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    }
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 1, out_path ? out_path : "/dev/null",
                                              O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 2, err_path ? err_path : "/dev/null",
                                              O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (rc == 0) {
        /* posix_spawn's argv is char *const[]: it does not write to them */
        char *const *av = (char *const *)(void *)(uintptr_t)argv;
        rc = strchr(argv[0], '/') != NULL ? posix_spawn(pid, argv[0], &fa, NULL, av, environ)
                                          : posix_spawnp(pid, argv[0], &fa, NULL, av, environ);
    }
    posix_spawn_file_actions_destroy(&fa);
    return rc == 0 ? 0 : -1;
}

static int start(const char *const *argv, const char *out_path, const char *err_path, pid_t *pid)
{
    return start_in(argv, NULL, out_path, err_path, pid);
}

plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path)
{
    plat_proc *p = malloc(sizeof *p);
    if (p == NULL)
        return NULL;
    if (start(argv, out_path, err_path, &p->pid) != 0) {
        free(p);
        return NULL;
    }
    return p;
}

int plat_poll(plat_proc *p, int *code)
{
    int st = 0;
    pid_t r = waitpid(p->pid, &st, WNOHANG);
    if (r == 0 || (r < 0 && errno == EINTR))
        return 0;
    *code = r > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    free(p);
    return 1;
}

void plat_kill(plat_proc *p)
{
    int st;
    if (p == NULL)
        return;
    kill(p->pid, SIGTERM);
    while (waitpid(p->pid, &st, 0) < 0 && errno == EINTR) {
    }
    free(p);
}

int plat_detach(const char *const *argv)
{
    pid_t pid;
    /* The child outlives this process; init reaps it. */
    return start(argv, NULL, NULL, &pid);
}

plat_proc *plat_spawn_input(const char *const *argv, const char *input, size_t n)
{
    int fd[2], r = 0;
    plat_proc *p;
    if (n > 4096u || (p = malloc(sizeof *p)) == NULL)
        return NULL;
    if (pipe(fd) != 0) {
        free(p);
        return NULL;
    }
    if (n > 0 && write(fd[1], input, n) != (ssize_t)n)
        r = -1;
    if (r == 0)
        r = start_in(argv, fd, NULL, NULL, &p->pid);
    close(fd[0]);
    close(fd[1]);
    if (r != 0) {
        free(p);
        return NULL;
    }
    return p;
}

void plat_release(plat_proc *p) { free(p); }

plat_proc *plat_follow(const plat_proc *p)
{
    (void)p;
    return NULL;
}
int plat_window(const plat_proc *p)
{
    (void)p;
    return -1;
}
void plat_raise(const plat_proc *p) { (void)p; }
int plat_in_front(void) { return 0; }

int plat_self_path(char *out, size_t cap)
{
    char raw[4096];
#ifdef __APPLE__
    uint32_t n = sizeof raw;
    if (_NSGetExecutablePath(raw, &n) != 0)
        return -1;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1u);
    if (n <= 0 || (size_t)n >= sizeof raw - 1u)
        return -1;
    raw[n] = '\0';
#else
    (void)raw;
    (void)out;
    (void)cap;
    return -1;
#endif
#if defined(__APPLE__) || defined(__linux__)
    {
        char *r = realpath(raw, NULL);
        size_t k;
        if (r == NULL)
            return -1;
        k = strlen(r);
        if (k + 1u > cap) {
            free(r);
            return -1;
        }
        memcpy(out, r, k + 1u);
        free(r);
        return 0;
    }
#endif
}

void plat_alert(const char *title, const char *text)
{
    (void)title;
    (void)text;
}

const char *plat_curl(void)
{
    if (access("/usr/bin/curl", X_OK) == 0)
        return "/usr/bin/curl";
    if (access("/bin/curl", X_OK) == 0)
        return "/bin/curl";
    return "curl";
}

int plat_rename(const char *from, const char *to) { return rename(from, to) == 0 ? 0 : -1; }

int plat_remove(const char *path) { return unlink(path) == 0 ? 0 : -1; }

int plat_tree_held(const char *path)
{
    (void)path;
    return 0; /* a removed file stays whole for those who have it open */
}

int plat_remove_tree(const char *path)
{
    const char *argv[] = {"/bin/rm", "-rf", path, NULL};
    pid_t pid;
    int st = 0;
    if (start(argv, NULL, NULL, &pid) != 0)
        return -1;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

int plat_exists(const char *path, uint64_t *size)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return 0;
    if (size != NULL)
        *size = (uint64_t)st.st_size;
    return 1;
}

int plat_age_s(const char *path, double *age)
{
    struct stat st;
    time_t now = time(NULL);
    if (stat(path, &st) != 0)
        return -1;
    *age = now >= st.st_mtime ? difftime(now, st.st_mtime) : 0.0;
    return 0;
}

int plat_mkdir(const char *path) { return mkdir(path, 0700) == 0 || errno == EEXIST ? 0 : -1; }

int plat_make_exec(const char *path) { return chmod(path, 0755) == 0 ? 0 : -1; }

FILE *plat_fopen(const char *path, const char *mode) { return fopen(path, mode); }

/* Fill f and close it; what it says is on the disk then. */
static int fill(FILE *f, const void *data, size_t n)
{
    int bad = (n > 0 && fwrite(data, 1, n, f) != n) || fflush(f) != 0 || fsync(fileno(f)) != 0;
    return fclose(f) != 0 || bad ? -1 : 0;
}

/* Where a link leads, also when nothing is there yet; anything else as it is. */
static int link_end(const char *path, char *out, size_t cap)
{
    char l[2048];
    const char *slash;
    size_t dir;
    ssize_t n;
    int i;
    if (strlen(path) >= cap)
        return -1;
    memcpy(out, path, strlen(path) + 1u);
    for (i = 0; i < 40; i++) {
        n = readlink(out, l, sizeof l - 1u);
        if (n < 0)
            return 0;
        slash = strrchr(out, '/');
        dir = l[0] != '/' && slash != NULL ? (size_t)(slash - out) + 1u : 0;
        if (dir + (size_t)n >= cap)
            return -1;
        memcpy(out + dir, l, (size_t)n);
        out[dir + (size_t)n] = '\0';
    }
    return -1; /* round and round */
}

int plat_save(const char *path, const void *data, size_t n)
{
    char to[2048], tmp[2060];
    struct stat st;
    mode_t mode;
    FILE *f;
    int fd = -1, i, there;
    if (stat(path, &st) == 0 && !S_ISREG(st.st_mode)) { /* /dev/stdout: nothing to replace */
        int bad;
        if (S_ISDIR(st.st_mode) || (f = fopen(path, "wb")) == NULL)
            return -1;
        bad = n > 0 && fwrite(data, 1, n, f) != n;
        return fclose(f) != 0 || bad ? -1 : 0;
    }
    if (link_end(path, to, sizeof to) != 0)
        return -1;
    there = stat(to, &st) == 0;
    if (there && ((st.st_mode & 0222) == 0 || access(to, W_OK) != 0))
        return PLAT_READ_ONLY;
    for (i = 0; i < 10 && fd < 0; i++) {
        if (beside(to, i, tmp, sizeof tmp) != 0)
            return -1;
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, there ? 0600 : 0666);
        if (fd < 0 && errno != EEXIST)
            return -1;
    }
    if (fd < 0)
        return -1;
    if (there) {
        mode = st.st_mode & 0777;
        if (fchown(fd, (uid_t)-1, st.st_gid) != 0)
            mode &= (mode_t)~070; /* what its group may is not for another one */
        (void)fchmod(fd, mode);
    }
    f = fdopen(fd, "wb");
    if (f == NULL)
        (void)close(fd);
    if (f == NULL || fill(f, data, n) != 0 || rename(tmp, to) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

int plat_open_url(const char *url)
{
#ifdef __APPLE__
    const char *argv[] = {"/usr/bin/open", url, NULL};
#else
    const char *argv[] = {"xdg-open", url, NULL};
#endif
    return plat_detach(argv);
}

int plat_is_windows(void) { return 0; }

int plat_list(const char *path, void (*fn)(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime),
              void *ud)
{
    DIR *d = opendir(path);
    size_t n = strlen(path);
    struct dirent *e;
    if (d == NULL)
        return -1;
    while ((e = readdir(d)) != NULL) {
        char full[2048];
        size_t k = strlen(e->d_name);
        struct stat st;
        if (e->d_name[0] == '.' || n + k + 2u > sizeof full)
            continue; /* hidden ones too */
        memcpy(full, path, n);
        full[n] = '/';
        memcpy(full + n + 1u, e->d_name, k + 1u);
        if (stat(full, &st) != 0) /* a link to nowhere */
            continue;
        fn(ud, e->d_name, S_ISDIR(st.st_mode) != 0, (uint64_t)st.st_size, (int64_t)st.st_mtime);
    }
    closedir(d);
    return 0;
}

void plat_places(void (*fn)(void *ud, const char *name, const char *path), void *ud)
{
    static const struct {
        const char *dir;
        text_ref name;
    } sub[] = {{"Documents", TR(gui_places_documents)},
               {"Desktop", TR(gui_places_desktop)},
               {"Downloads", TR(gui_places_downloads)}};
    const char *home = getenv("HOME");
    char path[1024];
    size_t i, n = home != NULL ? strlen(home) : 0;
    struct stat st;
    if (n == 0 || n + 16u > sizeof path)
        return;
    fn(ud, T(gui_places_home), home);
    for (i = 0; i < sizeof sub / sizeof sub[0]; i++) {
        memcpy(path, home, n);
        path[n] = '/';
        memcpy(path + n + 1u, sub[i].dir, strlen(sub[i].dir) + 1u);
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
            fn(ud, text_get(text_lang_now, sub[i].name), path);
    }
}

int plat_home(char *out, size_t cap) { return plat_env("HOME", out, cap); }

int plat_env(const char *name, char *out, size_t cap)
{
    const char *v = getenv(name);
    size_t n = v != NULL ? strlen(v) : 0;
    if (n == 0 || n >= cap)
        return -1;
    memcpy(out, v, n + 1u);
    return 0;
}

int plat_reg_string(const char *key, const char *value, char *out, size_t cap)
{
    (void)key;
    (void)value;
    (void)out;
    (void)cap;
    return -1;
}

int plat_installed(const char *listed, int i, char *dir, size_t cap)
{
    (void)listed;
    (void)i;
    (void)dir;
    (void)cap;
    return -1;
}

/* A record lock: the programs this one starts do not inherit it. */
static int lock_fd = -1;

int plat_lock(const char *path)
{
    struct flock l;
    int fd = open(path, O_RDWR | O_CREAT, 0600);
    if (fd < 0)
        return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    memset(&l, 0, sizeof l);
    l.l_type = F_WRLCK;
    l.l_whence = SEEK_SET;
    if (fcntl(fd, F_SETLK, &l) != 0) {
        int held = errno == EACCES || errno == EAGAIN;
        close(fd);
        return held ? 0 : -1;
    }
    lock_fd = fd;
    return 1;
}

void plat_unlock(void)
{
    if (lock_fd >= 0)
        close(lock_fd);
    lock_fd = -1;
}

void plat_allow_front(void) {}

#ifdef __APPLE__

/* Apple's headers are not all -Wpedantic C99 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpedantic"
#include <CoreServices/CoreServices.h>
#pragma clang diagnostic pop

int plat_file_version(const char *path, char *out, size_t cap)
{
    CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), 1);
    CFDictionaryRef info = u != NULL ? CFBundleCopyInfoDictionaryInDirectory(u) : NULL;
    CFTypeRef v = info != NULL ? CFDictionaryGetValue(info, CFSTR("CFBundleShortVersionString")) : NULL;
    int ok = v != NULL && CFGetTypeID(v) == CFStringGetTypeID() &&
             CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8) && out[0] != '\0';
    if (info != NULL)
        CFRelease(info);
    if (u != NULL)
        CFRelease(u);
    return ok ? 0 : -1;
}

static void (*url_fn)(void *ud, const char *url);
static void *url_ud;

static OSErr on_get_url(const AppleEvent *ev, AppleEvent *reply, SRefCon ref)
{
    char url[1024];
    DescType type;
    Size n = 0;
    (void)reply;
    (void)ref;
    if (AEGetParamPtr(ev, keyDirectObject, typeUTF8Text, &type, url, (Size)sizeof url - 1, &n) != noErr || n < 0 ||
        n >= (Size)sizeof url)
        return errAECoercionFail;
    url[n] = '\0';
    if (url_fn != NULL)
        url_fn(url_ud, url);
    return noErr;
}

void plat_on_url(void (*fn)(void *ud, const char *url), void *ud)
{
    static const FourCharCode gurl = 0x4755524cu; /* 'GURL', both class and id */
    url_fn = fn;
    url_ud = ud;
    (void)AEInstallEventHandler(gurl, gurl, NewAEEventHandlerUPP(on_get_url), 0, false);
}

void plat_register_links(void) {} /* the app's Info.plist says it */

#else

int plat_file_version(const char *path, char *out, size_t cap)
{
    (void)path;
    (void)out;
    (void)cap;
    return -1;
}

void plat_on_url(void (*fn)(void *ud, const char *url), void *ud)
{
    (void)fn;
    (void)ud;
}

void plat_register_links(void)
{
    /* as tools/client-dist.sh's install.sh writes them */
    char self[1024], home[512], apps[700], path[800], tmp[820], line[1200], exec[1200];
    FILE *f, *o;
    int mine = 0, has = 0, bad = 0;
    if (plat_self_path(self, sizeof self) != 0)
        return;
    if (plat_env("XDG_DATA_HOME", home, sizeof home) == 0)
        (void)snprintf(apps, sizeof apps, "%s/applications", home);
    else if (plat_env("HOME", home, sizeof home) == 0)
        (void)snprintf(apps, sizeof apps, "%s/.local/share/applications", home);
    else
        return;
    (void)snprintf(path, sizeof path, "%s/openfsd-client.desktop", apps);
    (void)snprintf(tmp, sizeof tmp, "%s.new", path);
    (void)snprintf(exec, sizeof exec, "Exec=%s\n", self);
    f = fopen(path, "rb");
    if (f == NULL)
        return;
    while (fgets(line, (int)sizeof line, f) != NULL) {
        mine |= strcmp(line, exec) == 0; /* as install.sh wrote it before links */
        has |= strncmp(line, "MimeType=", 9) == 0;
    }
    if (!mine || has || (o = fopen(tmp, "wb")) == NULL) {
        fclose(f);
        return;
    }
    rewind(f);
    while (fgets(line, (int)sizeof line, f) != NULL) {
        if (strcmp(line, exec) == 0)
            bad |= fprintf(o, "Exec=%s %%u\nMimeType=x-scheme-handler/openfsd;\n", self) < 0;
        else
            bad |= fputs(line, o) < 0;
    }
    fclose(f);
    bad |= fclose(o) != 0;
    if (bad || rename(tmp, path) != 0) {
        (void)unlink(tmp);
    } else {
        const char *mime[] = {"xdg-mime", "default", "openfsd-client.desktop", "x-scheme-handler/openfsd", NULL};
        const char *db[] = {"update-desktop-database", apps, NULL};
        (void)plat_detach(mime);
        (void)plat_detach(db);
    }
}

#endif

/* ---- the terminal ---- */

static struct {
    struct termios was;
    int have, raw, tty, end, typed;
} term;
static volatile sig_atomic_t term_stop;

static void term_signal(int s)
{
    (void)s;
    term_stop = 1;
}

unsigned plat_term_open(int typed)
{
    static const int stops[] = {SIGINT, SIGTERM, SIGHUP};
    struct sigaction sa;
    const char *t = getenv("TERM");
    unsigned r = 0;
    size_t i;
    memset(&term, 0, sizeof term);
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = term_signal;
    for (i = 0; i < sizeof stops / sizeof stops[0]; i++)
        (void)sigaction(stops[i], &sa, NULL);
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL); /* a write says so */
    r |= isatty(1) ? PLAT_TERM_OUT : 0u;
    r |= isatty(2) ? PLAT_TERM_ERR : 0u;
    term.tty = -1;
    if (isatty(0) && tcgetattr(0, &term.was) == 0) {
        term.have = 1;
        term.typed = typed;
        r |= PLAT_TERM_IN;
        term.tty = open("/dev/tty", O_WRONLY);
        if (t == NULL || strcmp(t, "dumb") == 0)
            r |= PLAT_TERM_PLAIN;
    }
    return r;
}

void plat_term_close(void)
{
    (void)plat_term_raw(0);
    if (term.tty >= 0)
        (void)close(term.tty);
    term.tty = -1;
}

int plat_term_raw(int on)
{
    struct termios t = term.was;
    if (!term.have)
        return -1;
    if (term.raw == on)
        return 0;
    if (on) {
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR | IGNCR | ISTRIP | BRKINT);
        t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
    }
    if (tcsetattr(0, on ? TCSADRAIN : TCSAFLUSH, &t) != 0)
        return -1;
    term.raw = on;
    return 0;
}

int plat_term_read(char *out, size_t cap)
{
    fd_set f;
    struct timeval now;
    ssize_t n;
    if (term.end)
        return -1;
    FD_ZERO(&f);
    FD_SET(0, &f);
    now.tv_sec = 0;
    now.tv_usec = 0;
    if (select(1, &f, NULL, NULL, &now) <= 0)
        return 0;
    n = read(0, out, cap);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return 0;
    if (n <= 0) {
        term.end = 1;
        return -1;
    }
    return (int)n;
}

int plat_term_write(int to, const char *p, size_t n)
{
    int fd = to == PLAT_TERM_OUT ? 1 : to == PLAT_TERM_ERR || term.tty < 0 ? 2 : term.tty;
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k < 0 && errno == EAGAIN) { /* someone made it so: wait for room */
            fd_set f;
            FD_ZERO(&f);
            FD_SET(fd, &f);
            (void)select(fd + 1, NULL, &f, NULL, NULL);
            continue;
        }
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

void plat_term_size(int *w, int *h)
{
    *w = 80;
    *h = 24;
#ifdef TIOCGWINSZ
    {
        struct winsize s;
        if (ioctl(term.tty >= 0 ? term.tty : 0, TIOCGWINSZ, &s) == 0 && s.ws_col > 0 && s.ws_row > 0) {
            *w = s.ws_col;
            *h = s.ws_row;
        }
    }
#endif
}

int plat_term_stopped(void) { return term_stop != 0; }

#ifndef __APPLE__
int plat_language(char *out, size_t cap)
{
    const char *z = text_env_tag();
    size_t n = strlen(z);
    if (n == 0 || n >= cap)
        return -1;
    memcpy(out, z, n + 1u);
    return 0;
}
#endif

/* ---- the OS key store ---- */

#if defined(__APPLE__)

/* Apple's headers are not all -Wpedantic C99 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpedantic"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#pragma clang diagnostic pop

int plat_language(char *out, size_t cap)
{
    CFArrayRef a = CFLocaleCopyPreferredLanguages(); /* the most wanted first */
    int ok = a != NULL && CFArrayGetCount(a) > 0 &&
             CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(a, 0), out, (CFIndex)cap, kCFStringEncodingUTF8);
    if (a != NULL)
        CFRelease(a);
    return ok ? 0 : -1;
}

int plat_secret_store(void) { return PLAT_STORE_KEYCHAIN; }

/* {class: generic password, service: openfsd-client, account}, plus up to two more */
static CFMutableDictionaryRef kc_query(const char *account)
{
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFStringRef a = CFStringCreateWithCString(NULL, account, kCFStringEncodingUTF8);
    if (q == NULL || a == NULL) {
        if (q != NULL)
            CFRelease(q);
        if (a != NULL)
            CFRelease(a);
        return NULL;
    }
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, CFSTR("openfsd-client"));
    CFDictionarySetValue(q, kSecAttrAccount, a);
    CFRelease(a);
    return q;
}

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    CFMutableDictionaryRef q = kc_query(account);
    CFDataRef d;
    CFStringRef l;
    OSStatus st;
    if (q == NULL)
        return -1;
    (void)SecItemDelete(q);
    d = CFDataCreate(NULL, (const UInt8 *)secret, (CFIndex)strlen(secret));
    l = CFStringCreateWithCString(NULL, label, kCFStringEncodingUTF8);
    if (d == NULL || l == NULL) {
        if (d != NULL)
            CFRelease(d);
        if (l != NULL)
            CFRelease(l);
        CFRelease(q);
        return -1;
    }
    CFDictionarySetValue(q, kSecValueData, d);
    CFDictionarySetValue(q, kSecAttrLabel, l);
    st = SecItemAdd(q, NULL);
    CFRelease(d);
    CFRelease(l);
    CFRelease(q);
    return st == errSecSuccess ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    CFMutableDictionaryRef q = kc_query(account);
    CFTypeRef res = NULL;
    OSStatus st;
    int r = -1;
    if (q == NULL)
        return -1;
    CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    st = SecItemCopyMatching(q, &res);
    CFRelease(q);
    if (st == errSecItemNotFound)
        return 0;
    if (st == errSecSuccess && res != NULL && CFGetTypeID(res) == CFDataGetTypeID()) {
        CFIndex n = CFDataGetLength((CFDataRef)res);
        if (n >= 0 && (size_t)n < cap) {
            memcpy(out, CFDataGetBytePtr((CFDataRef)res), (size_t)n);
            out[n] = '\0';
            r = 1;
        }
    }
    if (res != NULL)
        CFRelease(res);
    return r;
}

int plat_secret_delete(const char *account)
{
    CFMutableDictionaryRef q = kc_query(account);
    OSStatus st;
    if (q == NULL)
        return -1;
    st = SecItemDelete(q);
    CFRelease(q);
    return st == errSecSuccess || st == errSecItemNotFound ? 0 : -1;
}

#elif defined(__linux__)

/* libsecret, loaded when it is there (no build dependency). Its schema and
 * calls, as its stable C API declares them. */
#include <dlfcn.h>

typedef struct {
    const char *name;
    int type; /* SECRET_SCHEMA_ATTRIBUTE_STRING = 0 */
} ss_attribute;
typedef struct {
    const char *name;
    int flags;
    ss_attribute attributes[32];
    int reserved;
    void *reserved1, *reserved2, *reserved3, *reserved4, *reserved5, *reserved6, *reserved7;
} ss_schema;
typedef int (*ss_store_fn)(const ss_schema *, const char *collection, const char *label, const char *password,
                           void *cancellable, void **error, ...);
typedef char *(*ss_lookup_fn)(const ss_schema *, void *cancellable, void **error, ...);
typedef int (*ss_clear_fn)(const ss_schema *, void *cancellable, void **error, ...);
typedef void (*ss_free_fn)(char *);

static const ss_schema ss_openfsd = {"org.openfsd.Client", 0, {{"account", 0}, {NULL, 0}}, 0,
                                     NULL, NULL, NULL, NULL, NULL, NULL, NULL};
static struct {
    int tried, ok;
    ss_store_fn store;
    ss_lookup_fn lookup;
    ss_clear_fn clear;
    ss_free_fn free_pw;
} ss;

static int ss_load(void)
{
    void *h;
    if (ss.tried)
        return ss.ok;
    ss.tried = 1;
    h = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
    if (h == NULL)
        return 0;
    /* POSIX's way to take a function from dlsym */
    *(void **)(&ss.store) = dlsym(h, "secret_password_store_sync");
    *(void **)(&ss.lookup) = dlsym(h, "secret_password_lookup_sync");
    *(void **)(&ss.clear) = dlsym(h, "secret_password_clear_sync");
    *(void **)(&ss.free_pw) = dlsym(h, "secret_password_free");
    ss.ok = ss.store != NULL && ss.lookup != NULL && ss.clear != NULL && ss.free_pw != NULL;
    return ss.ok;
}

int plat_secret_store(void) { return ss_load() ? PLAT_STORE_KEYRING : PLAT_STORE_NONE; }

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    if (!ss_load())
        return -1;
    return ss.store(&ss_openfsd, NULL, label, secret, NULL, NULL, "account", account, (char *)NULL) ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    char *pw;
    size_t n;
    if (!ss_load())
        return -1;
    pw = ss.lookup(&ss_openfsd, NULL, NULL, "account", account, (char *)NULL);
    if (pw == NULL)
        return 0;
    n = strlen(pw);
    if (n >= cap) {
        ss.free_pw(pw);
        return -1;
    }
    memcpy(out, pw, n + 1u);
    ss.free_pw(pw); /* libsecret wipes it */
    return 1;
}

int plat_secret_delete(const char *account)
{
    if (!ss_load())
        return -1;
    (void)ss.clear(&ss_openfsd, NULL, NULL, "account", account, (char *)NULL);
    return 0;
}

#else

int plat_secret_store(void) { return PLAT_STORE_NONE; }
int plat_secret_set(const char *account, const char *label, const char *secret)
{
    (void)account;
    (void)label;
    (void)secret;
    return -1;
}
int plat_secret_get(const char *account, char *out, size_t cap)
{
    (void)account;
    (void)out;
    (void)cap;
    return -1;
}
int plat_secret_delete(const char *account)
{
    (void)account;
    return -1;
}

#endif

#endif

/* ---- everywhere ---- */

int plat_downloads(char *out, size_t cap)
{
    static const char NAME[] = "Downloads";
    size_t n;
    if (plat_home(out, cap) != 0 || (n = strlen(out)) == 0 || n + sizeof NAME + 1u > cap)
        return -1;
    if (out[n - 1u] != '/' && out[n - 1u] != '\\')
        out[n++] = plat_is_windows() ? '\\' : '/';
    memcpy(out + n, NAME, sizeof NAME);
    return plat_exists(out, NULL) ? 0 : -1;
}
