/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The few file-system operations backups need that standard C lacks
 * (POSIX or Win32). Blocking: call from workers or at startup.
 */
#ifndef OPENFSD_NET_FS_H
#define OPENFSD_NET_FS_H

#include <stddef.h>

/* Call fn with the name (not the path) of each entry in dir, "." and ".."
 * excluded, in no particular order. 0, or -1 if dir cannot be read. */
int fs_list_dir(const char *dir, void (*fn)(void *ctx, const char *name), void *ctx);
/* Create dir (owner-only on POSIX) unless it exists. 0 if it exists now. */
int fs_mkdir(const char *dir);
/* Make a rename in dir durable (fsync the directory; a no-op on Windows,
 * where NTFS journals renames). 0 on success. */
int fs_sync_dir(const char *dir);
/* When path was last written (unix seconds). 0, or -1 if it cannot be read. */
int fs_mtime(const char *path, long long *unix_s);
/* unix time as "YYYYMMDDTHHMMSSZ" (UTC, 16 characters plus NUL). */
void fs_utc_stamp(long long unix_s, char out[17]);
/* The directory part of path ("." if none) into out. */
void fs_dirname(const char *path, char *out, size_t cap);

#endif
