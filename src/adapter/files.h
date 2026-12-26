/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* File work of the adapter library, on threads of its own. A busy disk takes
 * seconds for a few bytes, and the library's thread has packets and voice to
 * move meanwhile: while there is a session it must not wait for a file.
 *
 * One set of threads for the process, however many adapters it has: they may
 * share a state directory, and what one writes there must not overtake what
 * another wrote. Two threads: what is saved, and what is asked, so that a slow
 * save does not hold up who waits for an answer. They start with the first
 * work and end with the last files_release.
 *
 * All calls from any thread. */
#ifndef OPENFSD_ADAPTER_FILES_H
#define OPENFSD_ADAPTER_FILES_H

#include <stddef.h>

#define FILES_WAIT_MS 1000u      /* files_release waits so long for what is not written yet */

void files_use(void);
/* The last one waits until everything is written, FILES_WAIT_MS at most: a
 * program that ends must not hang on a disk. What takes longer is still
 * finished if the program lives so long. */
void files_release(void);

/* Save: fn(key, data, n) will be called. It gets a copy of the data, which is
 * wiped afterwards. Only the newest counts for a key: one that still waits is
 * replaced, and one that is being done is followed by the new one, so the
 * last one put is always what remains. */
typedef void (*files_fn)(const char *key, const void *data, size_t n);
void files_put(const char *key, files_fn fn, const void *data, size_t n);
/* What will be there soon: 1 and a copy of the newest data put for key (n and
 * cap: bytes; more than cap is cut), as long as fn is not back from it. 0: look at the disk. */
int files_waiting(const char *key, void *data, size_t cap, size_t *n);

/* Ask: run(job) is called with a copy of *job (size bytes), and then told(ud),
 * which must not wait or call anything here. drop (may be NULL) releases what
 * run left in the job, once, whatever happened. */
typedef struct files_ask files_ask;
typedef struct {
    size_t size;
    void (*run)(void *job);
    void (*drop)(void *job);
} files_kind;
files_ask *files_ask_new(const files_kind *kind, const void *job, void (*told)(void *ud), void *ud); /* NULL: out of memory */
void *files_ask_done(files_ask *q);  /* the job with its answer, until files_ask_free; NULL: not yet */
/* Also before it is done: then nobody is told any more. NULL is fine. */
void files_ask_free(files_ask *q);

/* For whoever changes a file that is read, changed and written back. Held as
 * long as the disk takes: never on the library's thread. */
void files_lock(void);
void files_unlock(void);

/* For tests. at is called on the threads before each piece of work, with the
 * key, or NULL for a question. files_settle: 1 when nothing is left to do
 * within ms. */
void files_set_test(void (*at)(void *ud, const char *key), void *ud);
int files_settle(unsigned ms);

#endif
