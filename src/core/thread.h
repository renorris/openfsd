/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Minimal threads: POSIX threads or Win32. Used by the worker pool and the
 * socket write pool (net/). Also the few file calls that need the platform
 * (by path, fsync and atomic replace), since platform code lives here. */
#ifndef OPENFSD_CORE_THREAD_H
#define OPENFSD_CORE_THREAD_H

#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
typedef HANDLE thread_t;
typedef CRITICAL_SECTION mutex_t;
typedef CONDITION_VARIABLE cond_t;
#else
#include <pthread.h>
typedef pthread_t thread_t;
typedef pthread_mutex_t mutex_t;
typedef pthread_cond_t cond_t;
#endif

typedef void (*thread_fn)(void *arg);

int thread_start(thread_t *t, thread_fn fn, void *arg);
/* Tests: so many more threads, and then thread_start fails as when the system
 * gives none. -1: as many as it gives. Set while nothing starts any. */
void thread_start_allow(int more);
void thread_join(thread_t t);
/* Nobody will join it. It may outlive the caller's wish to be gone, so on
 * Windows the DLL whose code it runs then stays loaded until the process
 * ends. Elsewhere a library that does this must not be unloaded. */
void thread_detach(thread_t t);

void mutex_init(mutex_t *m);
void mutex_destroy(mutex_t *m);
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);

/* One lock for the whole process, ready without initialization: for the few
 * things a library keeps per process (one-time setup, shared files). Code
 * that holds it may log. */
void process_lock(void);
void process_unlock(void);
/* A second one, for a library's log sink alone. It is taken inside every
 * log_* call, so code that holds it must not log. */
void process_log_lock(void);
void process_log_unlock(void);

void cond_init(cond_t *c);
void cond_destroy(cond_t *c);
void cond_wait(cond_t *c, mutex_t *m);
void cond_signal(cond_t *c);
void cond_broadcast(cond_t *c);

/* Processors' worth of time this process can have (at least 1): those that
 * are online, or fewer when it may not run on all of them (Linux: taskset,
 * CPUAffinity= of systemd, a container's set) or has a quota for the CPU (a
 * container's, or CPUQuota= of systemd). A quota is rounded up. Reads files:
 * ask at the start, not again and again. */
unsigned thread_cpu_count(void);
/* The quota alone, as Linux has it: proc is /proc/self/cgroup, and mount where
 * the cgroups are, /sys/fs/cgroup. That of the process's own group and those
 * above it, the least of all; v2 and v1. 0: none. */
unsigned thread_cpu_quota(const char *proc, const char *mount);
/* The time in microseconds that the calling thread has worked, or -1 if the
 * system does not say. Windows counts it in steps of some 16 ms. */
long long thread_cpu_us(void);

/* Files whose path is UTF-8 on every system: what the adapter library and the
 * GUI client have. Windows' own fopen takes a path as text in the computer's
 * code page, and finds nothing in the folder of a user whose name has an
 * accent. The path is taken as UTF-8 or not at all: one that is not valid, or
 * longer than the system takes, is an error (errno says so), never another
 * file. The server's paths come from its command line and environment, in the
 * code page: those stay with fopen and file_replace. */
FILE *file_open(const char *path, const char *mode);
int file_remove(const char *path);                 /* 0 ok, -1 on error */
int file_move(const char *from, const char *to);   /* as file_replace */
#ifdef _WIN32
/* The path for the ...W calls, for platform code elsewhere; free() it after
 * GetLastError was read. NULL: not valid UTF-8, or out of memory. */
wchar_t *file_wide(const char *path);
#endif

/* Flush stdio buffers and force the file's data to stable storage
 * (fsync / _commit). 0 ok, -1 on error. */
int file_sync(FILE *f);

/* Atomically replace `to` with `from` (rename over an existing file), then
 * make the rename itself durable (POSIX: fsync the containing directory).
 * `from` must already be synced. Paths as fopen takes them. 0 ok, -1 on error. */
int file_replace(const char *from, const char *to);
/* Remove a file, and make that durable too. 0: it is gone, or was not there. */
int file_erase(const char *path);
/* fseek from the start of the file, for files of any size (a long has 32 bits
 * on Windows). 0 or -1. */
int file_seek(FILE *f, uint64_t at);

/* Block the calling thread for about ms milliseconds (worker threads only:
 * the storage backends back off with it between retries). */
void thread_sleep_ms(unsigned ms);
/* The same, as exactly as the system can. */
void thread_sleep_us(long long us);

#endif
