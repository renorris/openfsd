// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a user at the sweatbox's window, for the sample clients: that of the native adapters
// (adapters/native/sweatbox.h), and that of the .NET ones (adapters/managed), which has the same parts with the
// same numbers. The .NET sample client uses this as a library (sweatbox-drive.dll).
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
    // Only a .NET client, whose menu bar is not one of Windows' own: is the entry there; it is clicked.
    int (*entry)(void);
    void (*open)(void);
    void (*settle)(void); // what waits for .NET's garbage collection is gone when it returns
};

// On a thread of its own; it sets done.
DWORD WINAPI drive_run(void *d);

#endif
