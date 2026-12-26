/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* guard.c by itself: a fault in the adapter library, on a thread of its own or
 * on the client's, must leave the client running and nobody waiting. No
 * client, desktop or network; guard_lib.c is the library. Each case is a
 * process of its own. Exit code 0: all passed. */
#include "guard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "guard_lib.h"
#include "text/adapters.h"

/* ---- host.c's part ------------------------------------------------------- */

static volatile LONG off, closed;
static char why_off[400];

void oan_log(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    printf("     ");
    (void)vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
int oan_enabled(void) { return off == 0; }
void oan_gates_close(void) { closed = 1; }
void oan_disable(const char *why)
{
    oan_gates_close();
    if (off == 0)
        (void)snprintf(why_off, sizeof why_off, "%s", why);
    InterlockedExchange(&off, 1);
}

/* ---- checks -------------------------------------------------------------- */

static int fails;
static void check(int ok, const char *what)
{
    if (!ok) {
        fails++;
        printf("FAIL %s\n", what);
    }
    (void)fflush(stdout);
}

/* Asks the library as a hook does. -1: taken out of the call. */
enum { ASK, ASK_SLIM, JOIN, FAULT, FAULT_LOCKED };
static int ask(int what, void *arg)
{
    volatile int r = -1;
    OAN_TRY_ALWAYS {
        switch (what) {
        case ASK: r = lib_ask(); break;
        case ASK_SLIM: r = lib_ask_slim(); break;
        case JOIN: r = lib_join(arg); break;
        default: r = lib_fault_here(what == FAULT_LOCKED); break;
        }
    } OAN_END;
    return r;
}

/* Whether why_off is this text of locale/, whatever its values are: its pieces, in their order. */
static int is_text(const char *text)
{
    char t[400], *p = t;
    const char *at = why_off;
    size_t n;
    (void)snprintf(t, sizeof t, text, "\n", "\n");
    for (; *p != '\0'; p += n) {
        n = strcspn(p, "\n");
        if (p[n] != '\0')
            p[n++] = '\0';
        if ((at = strstr(at, p)) == NULL)
            return 0;
        at += strlen(p);
    }
    return 1;
}

/* fault: the reason that is expected, a text; where: something it has to say besides. */
static void is_off(const char *fault, const char *where)
{
    int i;
    for (i = 0; i < 100 && off == 0; i++)
        Sleep(20);
    check(off && closed && oan_lib_gone(), "the adapter is off, its gates are closed");
    printf("     %s\n", why_off);
    check(is_text(fault) && strstr(why_off, "0xC00000") != NULL, "the reason is a fault");
    check(strstr(why_off, where) != NULL, "the reason says where");
}

static const char *const NAMES[] = {"works", "handled", "plain", "locked", "slim", "system", "overflow", "join", "here", "here-locked"};
enum { WORKS, HANDLED, PLAIN, LOCKED, SLIM, SYSTEM, OVERFLOW, JOINED, HERE, HERE_LOCKED, NCASES };

static int run(int c)
{
    static const char ours[] = "guard-lib.dll", here[] = TE(adapters_off_fault), thread[] = TE(adapters_off_fault_library);
    DWORD t0;
    void *s;
    if (oan_guard_init(GetModuleHandleW(NULL)) != 0)
        return 2;
    oan_guard_add_module(GetModuleHandleW(L"guard-lib.dll"));
    check(oan_lib_watch(GetModuleHandleW(L"guard-lib.dll")) == 0, "the library is watched");
    lib_open();
    t0 = GetTickCount();
    switch (c) {
    case WORKS: {
        int r = lib_works();
        if (r != 0)
            printf("     step %d\n", r);
        check(r == 0, "threads, locks and waits work as before");
        check(ask(ASK, NULL) == 42 && ask(ASK_SLIM, NULL) == 42, "it answers");
        check(!off && !oan_lib_gone() && !oan_lib_thread(), "nothing is off");
        break;
    }
    case HANDLED: /* a fault that a system function deals with itself is none */
        lib_begin(AT_HANDLED, 0);
        Sleep(500);
        check(!off && !oan_lib_gone() && ask(ASK, NULL) == 42, "nothing is off");
        break;
    case PLAIN:
        lib_begin(AT_PLAIN, 100);
        is_off(thread, ours); /* and whose thread */
        check(ask(ASK, NULL) == -1, "the library is not asked any more");
        lib_begin(AT_NOTHING, 0); /* not in a guard: no thread, and no waiting for it either */
        check(lib_ask() == 42, "outside a guard a lock is had, not waited for");
        {
            HANDLE never = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD t = GetTickCount();
            check(lib_join(never) == 42, "nor a thread");
            check(GetTickCount() - t >= 80u && GetTickCount() - t < 1000u, "but without spinning");
        }
        break;
    case LOCKED: /* the client waits for the lock at that moment */
        lib_begin(AT_LOCKED, 300);
        check(ask(ASK, NULL) == -1, "the client comes out of the wait");
        is_off(thread, ours);
        check(ask(ASK, NULL) == -1, "and is not held up again");
        break;
    case SLIM:
        lib_begin(AT_SLIM, 300);
        check(ask(ASK_SLIM, NULL) == -1, "the client comes out of the wait");
        is_off(thread, ours);
        break;
    case SYSTEM: /* in a function the library called */
        lib_begin(AT_SYSTEM, 0);
        is_off(thread, "0xC00000");
        break;
    case OVERFLOW:
        lib_begin(AT_OVERFLOW, 0);
        is_off(thread, "0xC00000");
        break;
    case JOINED: /* the client waits for a thread of the library, and that one for ever */
        s = lib_sleeper();
        lib_begin(AT_PLAIN, 300);
        check(ask(JOIN, s) == -1, "the client comes out of the wait");
        check(WaitForSingleObject(s, 3000) == WAIT_OBJECT_0, "the library's other threads end");
        is_off(thread, ours);
        break;
    case HERE:
    case HERE_LOCKED: /* on the client's own thread, inside the library */
        check(ask(c == HERE ? FAULT : FAULT_LOCKED, NULL) == -1, "the fault is caught");
        is_off(here, ours);
        check(ask(ASK, NULL) == -1, "the library is not asked any more");
        lib_ask(); /* and has no lock left behind */
        break;
    default: return 2;
    }
    check(GetTickCount() - t0 < 10000u, "nobody waited long");
    {
        volatile int still = 0; /* faults in the client's own calls are still caught */
        OAN_TRY_ALWAYS {
            still = 1;
        } OAN_END;
        check(still || off, "the guard works on");
    }
    return fails != 0;
}

int main(int argc, char **argv)
{
    char exe[MAX_PATH], line[MAX_PATH + 40];
    int i, bad = 0;
    if (argc == 2)
        return run(atoi(argv[1]));
    (void)GetModuleFileNameA(NULL, exe, sizeof exe);
    for (i = 0; i < NCASES; i++) {
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        DWORD code = 99;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        (void)snprintf(line, sizeof line, "\"%s\" %d", exe, i);
        printf("%s\n", NAMES[i]);
        (void)fflush(stdout);
        if (CreateProcessA(exe, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
            if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0)
                (void)TerminateProcess(pi.hProcess, 98);
            (void)WaitForSingleObject(pi.hProcess, 5000);
            (void)GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (code != 0) {
            bad++;
            printf("FAIL %s: exit code 0x%lX\n", NAMES[i], (unsigned long)code);
        }
    }
    printf("guard: %d cases, %d failed\n", (int)NCASES, bad);
    return bad != 0;
}
