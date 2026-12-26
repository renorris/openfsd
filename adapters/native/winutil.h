/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Small Windows helpers of the launcher and the DLL. */
#ifndef OPENFSD_ADAPTERS_NATIVE_WINUTIL_H
#define OPENFSD_ADAPTERS_NATIVE_WINUTIL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>
#include <stdint.h>

/* UTF-8 <-> UTF-16, NUL-terminated. malloc'd, or NULL. */
wchar_t *oan_wide(const char *s);
char *oan_utf8(const wchar_t *w);
/* The language Windows shows this user, a BCP 47 tag; "" if it does not say. */
void oan_windows_language(char *out, size_t cap);
/* "dir\name", malloc'd, or NULL. */
wchar_t *oan_join(const wchar_t *dir, const wchar_t *name);
/* The folder rel (UTF-8) below base, malloc'd, or NULL: a program cannot be started in it, because it is not
 * there, is no folder, may not be entered by this user, or its path is too long for that. */
wchar_t *oan_folder_below(const wchar_t *base, const char *rel);
/* A whole frame (wire.h). 0, or -1: the other end is gone. payload: malloc'd, NUL after it. */
int oan_frame_write(HANDLE h, uint32_t type, const void *p, size_t n);
int oan_frame_read(HANDLE h, uint32_t *type, char **payload, size_t *n);
/* "2026-12-23 19:00:00 line\r\n" at the end of the file. */
void oan_log_line(HANDLE file, const char *line);
HANDLE oan_log_open(const wchar_t *path); /* appends; starts again above 4 MB */

/* The same from a thread of the log's own, so that nobody who logs waits for
 * the disk: the adapter library calls its log on the thread with the socket,
 * and a session whose thread stands still for seconds is lost. */
#define OAN_LOG_LINE 2300u
#define OAN_LOG_QUEUE 65536u                /* more than this behind the disk is left out, and counted */
int oan_log_start(HANDLE file);             /* 0, or -1: oan_log_line is all there is */
int oan_log_put(const char *line);          /* with the time of now. 0, or -1: not started, write it yourself */
/* Waits until all is written, at most this long. end: and until its thread has ended, for good, as the end of
 * a process wants it (host.c, on_exit_process); from then on oan_log_put takes lines and leaves them out, for the
 * file may hang. 0, or -1: something is left. */
int oan_log_flush(DWORD ms, int end);

#endif
