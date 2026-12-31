/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Run another program (curl, or the one of --dns) and read what it writes.
 *
 * No shell: the arguments reach the program as they are given. The child
 * gets nothing of the server's but its standard output: no sockets, no
 * database, no log, whatever flags those descriptors have, and whatever the
 * server's other threads are doing. It is always waited for, so it leaves no
 * zombie, and it is killed when its time is over.
 */
#ifndef OPENFSD_NET_CHILD_H
#define OPENFSD_NET_CHILD_H

#include <stddef.h>

#include "core/buf.h"

typedef struct {
    const char *const *argv; /* argv[0]: the program's path (child_find); ends with NULL */
    /* The only environment variables of ours the child gets, by name; ends
     * with NULL. The server's own may hold passwords. Windows: ignored, the
     * child gets them all (its programs do not start without some). */
    const char *const *env;
    int timeout_ms;          /* the child is killed after this long */
    /* 1: a program that starts others, such as a script: it gets a process
     * group of its own, and whoever is still in it is killed together with it.
     * Windows: only the program itself is. */
    int group;
    /* Optional, asked at least every 50 ms: 1 = kill the child now. */
    int (*stop)(void *ud);
    void *ud;
} child_spec;

enum {
    CHILD_ESTART = -1, /* it could not be started */
    CHILD_ETIME = -2,  /* killed: timeout_ms */
    CHILD_ESIZE = -3,  /* killed: more output than out's limit */
    CHILD_ESTOP = -4,  /* killed: stop() */
    CHILD_ECRASH = -5  /* a signal ended it */
};

/* Once, before the first child_run, in a program of our own (not in a
 * library: it may change what the process does with SIGCHLD). */
void child_setup(void);

/* Run it to its end: its exit code (0 or more), or CHILD_E*. Standard output
 * is appended to out; input and errors go nowhere. Blocks: worker threads
 * only. Any number of threads may be in here at once. */
int child_run(const child_spec *c, buf *out);

/* The path of an installed program: in $PATH, on Windows in the system
 * directory (name without .exe). 0, or -1 if it is not there. */
int child_find(const char *name, char *out, size_t cap);

#endif
