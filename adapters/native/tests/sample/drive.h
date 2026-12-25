// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a user at the sweatbox's window (adapters/native/sweatbox.h), for the sample client.
#ifndef DRIVE_H
#define DRIVE_H

#include <windows.h>

#include <stdio.h>

struct drive {
    HWND main;             // the client's window, with the entries
    FILE *out;             // a line "sbx.WHAT=1" for every check that passed, "=0 (why)" for the others
    const char *pictures;  // the beginning of the names of the pictures
    const char *mode;      // what is to be done
    const char *files;     // the folder with files to upload
    volatile int *ticks;   // counts on as long as the client's own thread is well
    void (*fail)(void);    // makes the adapter fail
    volatile LONG done;
};

// On a thread of its own; it sets done.
DWORD WINAPI drive_run(void *d);

#endif
