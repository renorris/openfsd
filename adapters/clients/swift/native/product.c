/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The official swift pilot client as a product: where it is, which builds, how it starts. */
#include "client.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

static const oan_file files_0_15_170[] = {
    {"bin\\swiftlauncher.exe", "a23b2597123fa688295dae89de5475ff252a73c3d7c997c72ed2006ae061dc1b"},
    {"bin\\core.dll", "b2710b30e3bc67868c535f369a7d2d9e98113e6c2636cec406a23f8b226b1ce3"},
    {"bin\\misc.dll", "284c856fcfb42bc357fa7f47325a99b69974f80c78aa4dcba5c540112a44c874"},
    {"bin\\gui.dll", "9a0e562d7a8a00e3c4a74971c1a2ad5571d4581a383194272ee57bb5f7306180"},
    {"bin\\sound.dll", "b97a182b7a7ebd36efb160e82b7fc25dba679e8d5f1b9b4e39c198b5099a3c8b"},
    {"bin\\opus.dll", "c505961acd75c60db9e7c5d7410f898ecf8d39786d522b5735345b6e06860f15"},
    {"bin\\Qt6Core.dll", "9fbea00b87ceae5f9e319c23010eacb903ed460c661b9b1b17bcabd02bf1eec2"},
    {"bin\\Qt6Gui.dll", "63c31e9f79faee8e6ac3919f13be59d293c4fa5f091d200cb683c9f1ea4e6ae7"},
    {"bin\\Qt6Widgets.dll", "6c139cf501fd4a4cf2b690520df79dd02687df061d51eb6b3c91757d503ef909"},
    {"bin\\Qt6DBus.dll", "18824332246a85bf90aea392c4cb72ca2119d685002b1c5c5931e80f09d0086f"},
};

static const oan_build builds[] = {
    {"0.15.170", "6d00363234134276e277c770f86d9f64caf5e7f656af511529bce44cd1680b3e", 1,
     files_0_15_170, sizeof files_0_15_170 / sizeof files_0_15_170[0]},
};

/* The installer proposes a folder named after the first two numbers of the version. A computer that has only
 * another swift is found by the second entry, so that the user is told which version works. */
static const oan_find find[] = {
    {OAN_FIND_DIR, OAN_ROOT_PROGRAMFILES, "swift-0.15-64bit", NULL},
    {OAN_FIND_UNINSTALL, 0, NULL, "swift"},
};

/* The mode of swift's own launcher: user interface and core in one program. */
static const char *const args[] = {"--core", "standalone", "--window", "normal"};
static const char *const refused[] = {"-c", "--core"};

/* swift keeps what the user chose under a folder named after its program folder, percent-encoded. Without a choice of
 * simulators nobody has been through swift's own set-up there. It is offered once: whoever leaves it early did that on
 * purpose, and swift works without it. */
static int put_wide(wchar_t *to, size_t cap, size_t *n, const wchar_t *s)
{
    while (*s != 0) {
        if (*n + 1 >= cap)
            return -1;
        to[(*n)++] = *s++;
    }
    to[*n] = 0;
    return 0;
}

static int never_set_up(const char *client_dir, const char *state_dir)
{
    static const wchar_t hex[] = L"0123456789ABCDEF";
    wchar_t path[1200], mark[600], base[400];
    size_t n = 0, i, len = strlen(client_dir);
    DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", base, sizeof base / sizeof base[0]);
    HANDLE f;
    int k;
    if (got == 0 || got >= sizeof base / sizeof base[0] || put_wide(path, 1200, &n, base) != 0 ||
        put_wide(path, 1200, &n, L"\\org.swift-project\\") != 0)
        return 0;
    while (len > 0 && (client_dir[len - 1] == '\\' || client_dir[len - 1] == '/'))
        len--;
    for (i = 0; i < len + 4; i++) {
        unsigned char c = (unsigned char)(i < len ? client_dir[i] : "/bin"[i - len]);
        wchar_t one[4] = {0};
        if (c == '\\')
            c = '/';
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("-._~", c) != NULL) {
            one[0] = c;
        } else {
            one[0] = '%';
            one[1] = hex[c >> 4];
            one[2] = hex[c & 15];
        }
        if (put_wide(path, 1200, &n, one) != 0)
            return 0;
    }
    if (put_wide(path, 1200, &n, L"\\settings\\core\\application\\enabledsimulators.json") != 0 ||
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return 0;
    k = MultiByteToWideChar(CP_UTF8, 0, state_dir, -1, mark, 560);
    if (k <= 0)
        return 0;
    n = (size_t)k - 1;
    if (put_wide(mark, 600, &n, L"\\swift-set-up-offered") != 0)
        return 0;
    f = CreateFileW(mark, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) /* offered before */
        return 0;
    CloseHandle(f);
    return 1;
}

static const oan_prepare set_up = {
    never_set_up,
    "swift is new on this computer: go through its own set-up once, then close swift's launcher window, and swift opens for "
    "openfsd.",
    "bin\\swiftlauncher.exe", NULL, 0,
};

/* swift's own shortcuts start all its programs in the program folder. */
static const oan_find start_in = {OAN_FIND_DIR, OAN_ROOT_INSTALL, "bin", NULL};

const oan_product oan_product_info = {
    OAN_ABI, "swift", "swift", "bin\\swiftguistd.exe",
    find, sizeof find / sizeof find[0],
    builds, sizeof builds / sizeof builds[0],
    args, sizeof args / sizeof args[0],
    refused, sizeof refused / sizeof refused[0],
    0, /* positions are asked for when they are written */
    "You get it at https://github.com/swift-project/pilotclient/releases (swift's own page).",
    &set_up,
    &start_in,
};
