/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's own files, for sessions of openfsd: its settings and logs go to a directory of ours, so
 * that nothing it writes reaches the user's own xPilot, and nothing of the user's VATSIM account reaches us. And
 * the requests to VATSIM, which have no place on another network. */
#include "xp.h"

#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "guard.h"

void (*o_tc_validate)(void *, qstr *);

int g_defaults; /* the user's settings could not be read: said once, when there is a window to say it in */
QS_STATIC(g_root, 600);
static WCHAR g_user[MAX_PATH + 40]; /* the user's own data directory of the client: only read */

/* 1: read; 0: there is no such file; -1: there is one, but it is empty, too long or cannot be read. */
int store_read(const WCHAR *path, size_t max, char **out, size_t *n)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    DWORD got = 0;
    char *p = NULL;
    if (f == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? 0 : -1;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && (uint64_t)size.QuadPart <= max && (p = malloc((size_t)size.QuadPart)) != NULL &&
        ReadFile(f, p, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart) {
        CloseHandle(f);
        *out = p;
        *n = got;
        return 1;
    }
    if (p != NULL)
        SecureZeroMemory(p, (size_t)size.QuadPart);
    free(p);
    CloseHandle(f);
    return -1;
}

int store_prepare(void) /* before the client runs: only system calls */
{
    WCHAR dir[600], file[640], tmp[640], local[MAX_PATH];
    size_t n = 0, i;
    buf out;
    HANDLE f;
    DWORD put = 0;
    int k, taken = 0;
    buf_init(&out, CONF_MAX + 4096);
    k = MultiByteToWideChar(CP_UTF8, 0, oan_get_settings()->state_dir, -1, dir, 560);
    if (k <= 0) {
        oan_log("the state directory's name is too long");
        return -1;
    }
    wcscat(dir, L"\\client\\");
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        oan_log("cannot make the client's data directory (%lu)", (unsigned long)GetLastError());
        return -1;
    }
    for (i = 0; dir[i] != 0; i++)
        g_root_buf[i] = dir[i] == L'\\' ? L'/' : dir[i];
    g_root.p = g_root_buf;
    g_root.n = (int64_t)i;
    if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, SHGFP_TYPE_CURRENT, local) == S_OK)
        (void)_snwprintf(g_user, sizeof g_user / sizeof g_user[0] - 1, L"%s\\org.vatsim.xpilot\\", local);

    (void)_snwprintf(file, 639, L"%sAppConfig.json", dir);
    (void)_snwprintf(tmp, 639, L"%sAppConfig.new", dir);
    file[639] = tmp[639] = 0;
    /* What the last session left, and before the first one what the user has set in the client by itself. */
    for (k = 0; k < 2 && !taken; k++) {
        const oan_settings *s = oan_get_settings();
        WCHAR theirs[MAX_PATH + 80];
        char *in = NULL;
        int r;
        if (k == 1 && !g_user[0])
            break;
        (void)_snwprintf(theirs, sizeof theirs / sizeof theirs[0] - 1, L"%sAppConfig.json", g_user);
        theirs[sizeof theirs / sizeof theirs[0] - 1] = 0;
        n = 0;
        r = store_read(k == 0 ? file : theirs, CONF_MAX, &in, &n);
        buf_free(&out);
        buf_init(&out, CONF_MAX + 4096);
        taken = conf_make(r == 1 ? in : NULL, n, s->cid, s->real_name, &out);
        if (r != 0 && !taken)
            g_defaults = 1;
        if (in != NULL) {
            SecureZeroMemory(in, n);
            free(in);
        }
    }
    if (taken)
        g_defaults = 0;
    else if (g_defaults)
        oan_log("the client's settings cannot be read: starting with its defaults");
    f = out.err ? INVALID_HANDLE_VALUE : CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    k = f != INVALID_HANDLE_VALUE && WriteFile(f, out.p, (DWORD)out.len, &put, NULL) && put == out.len;
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    buf_free(&out);
    if (!k || !MoveFileExW(tmp, file, MOVEFILE_REPLACE_EXISTING)) {
        oan_log("cannot write the client's settings for openfsd (%lu)", (unsigned long)GetLastError());
        return -1;
    }
    return 0;
}

/* Gates: the same in every state, also when the adapter is off and when the client saves its settings at its end. */
const qstr *h_cfg_root(void) { return &g_root; }
/* "Is an account set up?" The client answers a no by asking for network credentials, so it is never one: the way to
 * connect that opens then is a gate too (life.c). */
uint8_t h_cfg_required(void *cfg) { (void)cfg; return 0; }

/* ---- downloads ------------------------------------------------------------ */
/* What asks VATSIM (the server list, the login for the model download, the frequency lookup) is off, after a fault of
 * ours too. The client's own project server (its version check, the list of aircraft types) stays as it is. */

void h_net_servers(void *self, const qstr *url) { (void)self; (void)url; }
/* An xPilot that this adapter does not know yet would not start from the openfsd app any more. xPilot started by
 * itself still offers its new versions. */
void h_net_version(void *self) { (void)self; }
void h_net_models(void *self)
{
    OAN_TRY_ALWAYS {
        qstr s = qs("To install aircraft models, start xPilot by itself (not from the openfsd app) and enter .downloadcsl there.");
        void *args[2];
        args[0] = NULL;
        args[1] = &s;
        f_im_meta(self, 0, SIG_IM_ERROR, args);
        qs_free(&s);
    } OAN_END;
}
void h_net_ctaf(void *nm, qstr *station)
{
    OAN_TRY_ALWAYS {
        g_nm = nm;
        qs_free(station);
        note(MSG_ERROR, "Looking up common frequencies is not available on this network.");
    } OAN_END;
}

void h_tc_validate(void *self, qstr *code)
{
    volatile int ours = 0;
    OAN_TRY {
        if (AT(self, TC_LIST, qlist).n == 0) { /* its list did not come: take what the user entered */
            uint8_t valid = 1;
            void *args[2];
            ours = 1;
            qs_free(code);
            args[0] = NULL;
            args[1] = &valid;
            f_tc_meta(self, 0, SIG_TC_VALID, args);
        }
    } OAN_END;
    if (!ours)
        o_tc_validate(self, code);
}
