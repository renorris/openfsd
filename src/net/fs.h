/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The few file-system operations that backups and the terrain file need and
 * standard C lacks (POSIX or Win32). Blocking: call from workers or at startup.
 */
#ifndef OPENFSD_NET_FS_H
#define OPENFSD_NET_FS_H

#include <stddef.h>

/* Call fn with the name (not the path) of each entry in dir, "." and ".."
 * excluded, in no particular order. 0, or -1 if dir cannot be read. */
int fs_list_dir(const char *dir, void (*fn)(void *ctx, const char *name), void *ctx);
/* Create dir (owner-only on POSIX) unless it exists. 0 if it exists now. */
int fs_mkdir(const char *dir);
/* The same for a path that is UTF-8 on Windows too (core/thread.h, file_open). */
int fs_mkdir_utf8(const char *dir);
/* Make a rename in dir durable (fsync the directory; a no-op on Windows,
 * where NTFS journals renames). 0 on success. */
int fs_sync_dir(const char *dir);
/* unix time as "YYYYMMDDTHHMMSSZ" (UTC, 16 characters plus NUL). */
void fs_utc_stamp(long long unix_s, char out[17]);
/* The directory part of path ("." if none) into out. */
void fs_dirname(const char *path, char *out, size_t cap);
/* The directory of the running program. 0, or -1 if the system does not say. */
int fs_exe_dir(char *out, size_t cap);
/* A whole file, read-only, in memory shared with every process that maps it;
 * its pages are read when they are touched. NULL if it cannot be read or is
 * empty, or if there are 16 already. Replace such a file by renaming another
 * over it: writing to it changes what is mapped, so whoever checked it has to
 * check it again (fs_identify tells), or to be content with whatever is there.
 * Making it shorter takes away what was mapped: all of it is zeros from when
 * the first byte that is gone is read, also if the disk fails, and
 * fs_map_broken is 1. For that the first call of fs_map installs a handler for
 * SIGBUS, which leaves every other one to the handler from before. */
const void *fs_map(const char *path, size_t *len);
void fs_unmap(const void *p, size_t len);
int fs_map_broken(const void *p);
/* Asks the system to read n bytes from off on of such a file soon, so that
 * whoever touches them first need not wait for the disk. Returns at once; a
 * hint, and what cannot be done is left out. */
void fs_will_need(const void *p, size_t len, size_t off, size_t n);
/* What tells one version of a file from the next: size, mtime and ino are
 * equal for as long as nobody writes to it or puts another in its place. The
 * times are in nanoseconds of Unix time, as exact as the system has them.
 * changed cannot be set as mtime can, but is another one also when only the
 * file's name or owner changes. All zero: there is none. */
typedef struct {
    unsigned long long size, mtime, ino; /* ino: 0 on Windows */
    unsigned long long changed;          /* ctime; on Windows when the file was made */
} fs_id;
/* 0, or -1 and all zero when path is no regular file that can be looked at. */
int fs_identify(const char *path, fs_id *id);
/* path with these bytes in it, owner-only on POSIX, in place of the file there
 * was: the old one or the new one, whatever happens, and path.new meanwhile.
 * For files that one thread of one program writes. 0, or -1. */
int fs_write(const char *path, const void *p, size_t n);
/* How many bytes this program can still write to the disk that dir is on. 0, or -1 if the system does not say. */
int fs_free_bytes(const char *dir, unsigned long long *out);

/* A lock between programs of one user: only one at a time holds path, which is
 * made if it is not there and stays. It is let go by fs_unlock and when the
 * program ends, however it does. Two locks of one path within one program do
 * not exclude each other everywhere: keep count of them yourself. path is
 * UTF-8 (core/thread.h, file_open). */
typedef struct fs_lock fs_lock;
/* *busy: another program has it. NULL also when the file cannot be opened. */
fs_lock *fs_lock_take(const char *path, int *busy);
void fs_unlock(fs_lock *l);

#endif
