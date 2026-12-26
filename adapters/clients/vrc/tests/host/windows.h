/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Just enough of Windows to compile glue.c and profile.c without Windows, for host_test.c. */
#ifndef HOST_WINDOWS_H
#define HOST_WINDOWS_H
#include <ctype.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
typedef void *HWND; typedef unsigned UINT; typedef intptr_t INT_PTR, LPARAM; typedef uintptr_t WPARAM; typedef int SOCKET;
typedef unsigned short WCHAR; typedef unsigned long long ULONGLONG;
#define CP_ACP 0
#define CP_UTF8 65001
#define WSAAPI
#define SOCKET_ERROR (-1)
#define WSAHOST_NOT_FOUND 11001
#define WSAECONNREFUSED 10061
#define WSAEACCES 10013
#define WSASetLastError(x) ((void)(x))
#define lstrcmpiA strcasecmp
extern ULONGLONG host_ms;
#define GetTickCount64() host_ms
#define IsWindow(h) ((h) != NULL)
#define CharUpperA(s) do { char *p_; for (p_ = (s); *p_; p_++) *p_ = (char)toupper((unsigned char)*p_); } while (0)
/* Latin-1 stands for the ANSI code page: so a path in UTF-8 that goes to fopen names another folder, as on Windows */
static inline const char *host_ansi(const char *p)
{
    static char b[2048]; size_t o = 0;
    for (; *p != 0 && o < sizeof b - 3u; p++) { unsigned c = (unsigned char)*p; if (c < 0x80) b[o++] = (char)c; else { b[o++] = (char)(0xc0u | c >> 6); b[o++] = (char)(0x80u | (c & 63u)); } }
    b[o] = 0; return b;
}
#define fopen(p, m) (fopen)(host_ansi(p), m)
#define remove(p) (remove)(host_ansi(p))
static inline int MultiByteToWideChar(UINT cp, int f, const char *s, int n, WCHAR *w, int cap)
{
    int o = 0, i; (void)f;
    for (i = 0; n < 0 || i < n; i++) {
        unsigned c = (unsigned char)s[i];
        if (cp == CP_UTF8 && c >= 0xc0 && c < 0xe0) { c = (c & 31u) << 6 | ((unsigned char)s[++i] & 63u); }
        if (o >= cap) return 0;
        w[o++] = (WCHAR)c;
        if (c == 0 && n < 0) break;
    }
    return o;
}
static inline int WideCharToMultiByte(UINT cp, int f, const WCHAR *w, int n, char *s, int cap, void *a, void *b)
{
    int o = 0; (void)f; (void)a; (void)b; (void)n;
    for (;; w++) {
        unsigned c = *w;
        if (cp == CP_UTF8 && c >= 0x80) { if (s && o + 1 < cap) { s[o] = (char)(0xc0u | c >> 6); s[o + 1] = (char)(0x80u | (c & 63u)); } o += 2; }
        else { if (s && o < cap) s[o] = (char)c; o++; }
        if (c == 0) return o;
    }
}
#endif
