/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Minimal threads: POSIX threads or Win32. Used by the worker pool and the
 * socket write pool (net/). Also the two durable-file calls that need the
 * platform (fsync and atomic replace), since platform code lives here. */
#ifndef OPENFSD_CORE_THREAD_H
#define OPENFSD_CORE_THREAD_H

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
void thread_join(thread_t t);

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

/* Processors this process may run on (at least 1). */
unsigned thread_cpu_count(void);

/* Flush stdio buffers and force the file's data to stable storage
 * (fsync / _commit). 0 ok, -1 on error. */
int file_sync(FILE *f);

/* Atomically replace `to` with `from` (rename over an existing file), then
 * make the rename itself durable (POSIX: fsync the containing directory).
 * `from` must already be synced. 0 ok, -1 on error. */
int file_replace(const char *from, const char *to);

/* Block the calling thread for about ms milliseconds (worker threads only:
 * the storage backends back off with it between retries). */
void thread_sleep_ms(unsigned ms);

/* 1 if standard input is an interactive terminal (a person can answer). */
int stdin_is_terminal(void);

#endif
