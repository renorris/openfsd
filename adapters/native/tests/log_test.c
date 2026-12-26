/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The log's own thread (winutil.h): who logs never waits for the disk. The
 * "file" here is a pipe that nobody reads from, which is a disk that stands
 * still for good: a line written by the thread that logs would never return.
 * No client, desktop or network. Exit code 0: all passed. */
#include "text/adapters.h"
#include "winutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THREADS 4
#define EACH 50
#define MANY 5000

static int fails;
static void check(int ok, const char *what)
{
    if (!ok) {
        fails++;
        printf("FAIL log: %s\n", what);
        (void)fflush(stdout);
    }
}

static DWORD WINAPI watchdog(void *arg)
{
    (void)arg;
    Sleep(30000);
    printf("FAIL log: somebody waits for the file\n");
    (void)fflush(stdout);
    ExitProcess(1);
}

static DWORD WINAPI writer(void *arg)
{
    char line[80];
    int i;
    for (i = 0; i < EACH; i++) {
        (void)snprintf(line, sizeof line, "thread %d line %d", (int)(INT_PTR)arg, i);
        if (oan_log_put(line) != 0)
            return 1;
    }
    return 0;
}

static char text[1024 * 1024];
static size_t len;
static DWORD WINAPI reader(void *in)
{
    DWORD n;
    while (len < sizeof text - 1u && ReadFile((HANDLE)in, text + len, (DWORD)(sizeof text - 1u - len), &n, NULL) && n > 0)
        len += n;
    return 0;
}

/* The disk still stands still when the process ends: the last flush gives up, and who logs after it does not wait either.
 * In a process of its own, for the end is for good. */
static int hung(void)
{
    static const char late[] = "after the end";
    HANDLE in, out;
    char line[80];
    int i;
    if (!CreatePipe(&in, &out, NULL, 1024))
        return 2;
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    check(oan_log_start(out) == 0, "it does not start");
    for (i = 0; i < 100; i++) {
        (void)snprintf(line, sizeof line, "line %d", i);
        (void)oan_log_put(line);
    }
    check(oan_log_flush(100, 1) == -1, "it says that all is written, and nobody has read");
    if (oan_log_put(late) != 0) { /* as oan_log does it (host.c) */
        check(0, "a line after the end is given back");
        oan_log_line(out, late);
    }
    return fails;
}

static int again(const char *mode)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 40];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    (void)GetModuleFileNameA(NULL, exe, sizeof exe);
    (void)snprintf(cmd, sizeof cmd, "\"%s\" %s", exe, mode);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return 1;
    (void)WaitForSingleObject(pi.hProcess, 60000);
    (void)GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

int main(int argc, char **argv)
{
    HANDLE in, out, t[THREADS], r;
    char line[80], *p, *next;
    int i, seen[THREADS] = {0}, many = 0, missing = 0, whole = 1, lost_said = 0;
    if (argc > 1 && strcmp(argv[1], "hung") == 0)
        return hung();
    check(again("hung") == 0, "the process that ends with a hung disk");
    check(oan_log_put("too early") == -1 && oan_log_flush(0, 0) == 0, "it runs before it is started");
    check(oan_log_start(INVALID_HANDLE_VALUE) == -1, "it starts without a file");
    if (!CreatePipe(&in, &out, NULL, 1024))
        return 2;
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    check(oan_log_start(out) == 0, "it does not start");
    for (i = 0; i < THREADS; i++)
        t[i] = CreateThread(NULL, 0, writer, (void *)(INT_PTR)i, 0, NULL);
    (void)WaitForMultipleObjects(THREADS, t, TRUE, INFINITE);
    for (i = 0; i < THREADS; i++) {
        DWORD code = 1;
        (void)GetExitCodeThread(t[i], &code);
        check(code == 0, "a line is not taken");
    }
    for (i = 0; i < MANY; i++) { /* more than there is room for */
        (void)snprintf(line, sizeof line, "many %d", i);
        (void)oan_log_put(line);
    }
    check(oan_log_flush(50, 0) == -1, "it says that all is written, and nobody has read");
    r = CreateThread(NULL, 0, reader, in, 0, NULL);
    check(oan_log_flush(10000, 0) == 0, "the lines do not come out");
    (void)oan_log_put("after the gap");
    check(oan_log_flush(10000, 1) == 0, "the last line does not come out");
    check(oan_log_put("too late") == 0 && oan_log_start(out) == -1, "it goes on after the end"); /* and is not in the file */
    CloseHandle(out);
    (void)WaitForSingleObject(r, 10000);
    text[len] = '\0';
    for (p = text; *p != '\0'; p = next) {
        int a, b;
        unsigned long lost;
        next = strstr(p, "\r\n");
        if (next == NULL || next - p < 24 || p[4] != '-' || p[23] != ' ') {
            whole = 0;
            break;
        }
        *next = '\0';
        next += 2;
        p += 24;
        if (sscanf(p, "thread %d line %d", &a, &b) == 2 && a >= 0 && a < THREADS)
            whole &= b == seen[a]++;
        else if (sscanf(p, "many %d", &b) == 1)
            whole &= b == many++ + missing;
        else if (sscanf(p, TE(adapters_log_lines_missing), &lost) == 1) {
            missing += (int)lost;
            lost_said++;
        } else
            whole &= strcmp(p, "after the gap") == 0 && *next == '\0';
    }
    check(whole, "a line is torn, or in the wrong place");
    for (i = 0; i < THREADS; i++)
        check(seen[i] == EACH, "a line of a thread is missing");
    check(many + missing == MANY && lost_said > 0, "what was left out is not counted");
    printf("log: %d lines written, %d left out and said so, %d failed\n", THREADS * EACH + many, missing, fails);
    return fails != 0;
}
