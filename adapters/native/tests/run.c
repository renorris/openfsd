/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Runs the sample client with its adapter through the launcher, once per
 * case, and checks the exit code, status.json, the logs and what the client
 * wrote down. Everything it uses is beside it (tests/build.sh). Exit code 0:
 * all passed.
 *
 *   run.exe                     all of that
 *   run.exe COUNT               one client that ends, that many times
 *   run.exe sweatbox            the sweatbox's window alone, with the stand-in library
 *   run.exe server OPENFSD.EXE FILES
 *                               the window with the real library (in adapter-real/) and a server that
 *                               this starts on 127.0.0.1 and ends again; FILES has EIDW.apt and EIDW.air
 *   run.exe ... managed         either of the last two for the .NET sample client and its adapter, which
 *                               tests/adapter/sweatbox-pack.sh puts beside it in the same way
 *
 * The sweatbox's window needs a desktop. Its pictures are in state/, beside
 * what the client wrote down. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <tlhelp32.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "launch.h" /* its search for folders is tested here directly too */
#include "text/adapters.h"

static int checks, failures;
static const char *current = "";
static char dir[MAX_PATH], out_text[1048576], status_text[65536], log_text[262144];

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL %s: %s\n", current, what);
    }
}

static void read_text(const char *path, char *b, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n = f != NULL ? fread(b, 1, cap - 1, f) : 0;
    b[n] = '\0';
    if (f != NULL)
        fclose(f);
}

/* The value of key= in what the client wrote, or -1. */
static long long value(const char *key)
{
    char line[80];
    const char *p;
    (void)snprintf(line, sizeof line, "%s=", key);
    p = strncmp(out_text, line, strlen(line)) == 0 ? out_text : NULL;
    if (p == NULL) {
        (void)snprintf(line, sizeof line, "\n%s=", key);
        p = strstr(out_text, line);
    }
    return p != NULL ? strtoll(strchr(p, '=') + 1, NULL, 10) : -1;
}

static void want(const char *key, long long v)
{
    char what[160];
    long long got = value(key);
    (void)snprintf(what, sizeof what, "%s is %lld, want %lld", key, got, v);
    check(got == v, what);
}

/* A text of locale/ with its values, good for the next three as well. A value that is not known here is given
 * as "\n": then it is the longest part of the text without one. */
static const char *said(const char *text, ...)
{
    static char all[4][1000];
    static unsigned at;
    char *t = all[at++ % 4u], *p, *best = t;
    size_t most = 0, n;
    va_list ap;
    va_start(ap, text);
    (void)vsnprintf(t, sizeof all[0], text, ap);
    va_end(ap);
    for (p = t; *p != '\0'; p += n + (p[n] == '\n')) {
        n = strcspn(p, "\n");
        if (n > most) {
            most = n;
            best = p;
        }
    }
    best[most] = '\0';
    return best;
}

/* In adapter.log after a fault. */
static const char *fault_said(void)
{
    return said(TE(adapters_log_turned_off), said(TE(adapters_off_fault), "0xC0000005", "\n"));
}

static void want_text(const char *text, const char *part, const char *where)
{
    char what[400];
    (void)snprintf(what, sizeof what, "%s has no \"%s\"", where, part);
    check(strstr(text, part) != NULL, what);
}

static void no_text(const char *text, const char *part, const char *where)
{
    char what[400];
    (void)snprintf(what, sizeof what, "%s has \"%s\"", where, part);
    check(strstr(text, part) == NULL, what);
}

#define PRODUCT "Sample Client" /* its product.c */

/* What the launcher is given; the server's case changes it. */
static const char *adapter_dir = "adapter", *join = "openfsd://127.0.0.1:1#key", *cid = "1000001";
static DWORD patience = 40000;
static int managed; /* the .NET sample client (adapters/managed/tests), whose own exit code is 7 */

static HANDLE begin(const char *client, const char *mode, const char *password, const char *more, const char *name)
{
    char cmd[4096], path[2 * MAX_PATH];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa;
    HANDLE r, w;
    DWORD n;
    (void)snprintf(path, sizeof path, "%s\\state", dir);
    CreateDirectoryA(path, NULL);
    (void)snprintf(path, sizeof path, "%s\\state\\%s", dir, name);
    CreateDirectoryA(path, NULL);
    (void)snprintf(cmd, sizeof cmd,
                   "\"%s\\%s\\openfsd-sample.exe\" --headless --no-dialogs --join %s --cid %s "
                   "--name \"Test Pilot\" --network \"Test\tNetwork\" --p2p off --state \"%s\" --client \"%s\\%s\" --password-stdin "
                   "%s-- --mode %s --out \"%s\\client.txt\"",
                   dir, adapter_dir, join, cid, path, dir, client, more, mode, path);
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    CreatePipe(&r, &w, &sa, 0);
    SetHandleInformation(w, HANDLE_FLAG_INHERIT, 0);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = r;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = NULL;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        printf("FAIL %s: cannot start the launcher (%lu)\n", name, GetLastError());
        exit(1);
    }
    CloseHandle(r);
    WriteFile(w, password, (DWORD)strlen(password), &n, NULL);
    WriteFile(w, "\r\n", 2, &n, NULL);
    CloseHandle(w);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static DWORD finish(HANDLE p, const char *name)
{
    char path[2 * MAX_PATH];
    DWORD code = 999;
    if (WaitForSingleObject(p, patience) != WAIT_OBJECT_0) {
        check(0, "did not end");
        TerminateProcess(p, 998);
        WaitForSingleObject(p, 5000);
    }
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\client.txt", dir, name);
    read_text(path, out_text, sizeof out_text);
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\status.json", dir, name);
    read_text(path, status_text, sizeof status_text);
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\adapter.log", dir, name);
    read_text(path, log_text, sizeof log_text);
    return code;
}

/* A file of a case's state directory. */
static void read_state(const char *name, const char *file, char *b, size_t cap)
{
    char path[2 * MAX_PATH];
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\%s", dir, name, file);
    read_text(path, b, cap);
}

/* The process id of the sample client that runs, or 0. */
static DWORD client_pid(void)
{
    PROCESSENTRY32 e;
    DWORD pid = 0;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    e.dwSize = sizeof e;
    if (s != INVALID_HANDLE_VALUE && Process32First(s, &e))
        do {
            if (_stricmp(e.szExeFile, "sample.exe") == 0)
                pid = e.th32ProcessID;
        } while (pid == 0 && Process32Next(s, &e));
    CloseHandle(s);
    return pid;
}

/* What an earlier run left there would count as this one's. */
static void start_case(const char *name)
{
    char path[2 * MAX_PATH], file[2 * MAX_PATH + 300];
    WIN32_FIND_DATAA e;
    HANDLE h;
    current = name;
    printf("     %s\n", name);
    fflush(stdout);
    (void)snprintf(path, sizeof path, "%s\\state\\%s", dir, name);
    (void)snprintf(file, sizeof file, "%s\\*", path);
    h = FindFirstFileA(file, &e);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        (void)snprintf(file, sizeof file, "%s\\%s", path, e.cFileName);
        (void)DeleteFileA(file); /* not the directories */
    } while (FindNextFileA(h, &e));
    (void)FindClose(h);
}

/* Until that is in the file: a busy computer starts a client in seconds, not in half of one. */
static void wait_text(const char *name, const char *file, const char *text)
{
    static char b[65536];
    char what[200];
    int i;
    for (i = 0; i < 1500; i++) {
        read_state(name, file, b, sizeof b);
        if (strstr(b, text) != NULL)
            return;
        Sleep(20);
    }
    (void)snprintf(what, sizeof what, "%s did not get \"%s\" in 30 s", file, text);
    check(0, what);
}

static void wait_up(const char *name) { wait_text(name, "adapter.log", TE(adapters_log_client_up)); }

static void run_case(const char *name, const char *client, const char *mode, const char *password, DWORD code)
{
    char what[80];
    DWORD got;
    start_case(name);
    got = finish(begin(client, mode, password, "", name), name);
    (void)snprintf(what, sizeof what, "exit code %lu, want %lu", got, code);
    check(got == code, what);
    want_text(status_text, "\"stopped\":true", "status.json");
    no_text(status_text, "test-password", "status.json");
    no_text(log_text, "test-password", "adapter.log");
}

/* What every hook does to the client's results. */
static void hooked(void)
{
    want("early", 1003);
    want("add", 1005);
    want("last_error", 77);
    want("std", 1007);
    want("fast", 1123);
    want("khz", 118500);
    want("scale", 425);
    want("pid", 4242);
    want("password_seen", 0);
}

/* What the client's own connect, fetch and settings functions gave at one moment. */
static void gates(const char *when, int dial, int fetch, const char *account)
{
    char key[40], line[80];
    (void)snprintf(key, sizeof key, "dial_%s", when);
    want(key, dial);
    (void)snprintf(key, sizeof key, "fetch_%s", when);
    want(key, fetch);
    (void)snprintf(line, sizeof line, "\naccount_%s=%s.\r\n", when, account);
    want_text(out_text, line, "the client's file");
    (void)snprintf(line, sizeof line, "\ncolour_%s=blue.\r\n", when); /* the harmless ones get through */
    want_text(out_text, line, "the client's file");
}
static void gates_on(const char *when) { gates(when, 77, 5, "openfsd"); }
static void gates_off(const char *when) { gates(when, -7, -5, ""); }

/* From the client's last breath: it has not reached its own network, nor read the user's account. */
static void sealed(void)
{
    want("dial_exit", -7);
    want_text(out_text, "\naccount_exit=.\r\n", "the client's file");
    want("own_network", 0);
    want("account_read", 0);
}

static void normal(const char *name, const char *mode)
{
    run_case(name, "client", mode, "test-password", 0);
    hooked();
    want("tune", 118505);
    want("tune_again", strcmp(mode, "exitprocess") == 0 ? -1 : 119005);
    want("connected", 1);
    want("say", 1);
    want("said_by_client", -1);
    want("received_on_ui", 1);
    want_text(out_text, "received=hello from the client", "the client's file");
    want_text(log_text, "network \"Test Network\", user \"Test Pilot\" (1000001)", "adapter.log");
    want_text(log_text, "sample: peer EIN123", "adapter.log");
    want_text(log_text, "sample: connect: 0, home 1", "adapter.log");
    want_text(log_text, "sample: shutdown", "adapter.log");
    no_text(log_text, TE(adapters_log_logoff_slow), "adapter.log");
    want_text(status_text, "\"error\":\"\"", "status.json");
    gates_on("early");
    gates_on("online");
    if (strcmp(mode, "exitprocess") != 0) /* there another thread ends it at any time */
        gates_on("late");
    sealed();
}

/* The adapter fails in one place: the client goes on as if it were not there. */
static void faulty(const char *name, const char *mode, long long tune)
{
    run_case(name, "client", mode, "test-password", 4);
    want("tune", tune);
    want("khz", 118500);
    want("end", 1);
    want_text(log_text, fault_said(), "adapter.log");
    if (strcmp(mode, "fault-event") == 0) {
        want_text(log_text, "sample: disabled", "adapter.log");
        want_text(log_text, "home 1", "adapter.log");
    } else { /* before on_start: nothing to undo */
        want_text(log_text, TE(adapters_log_off_early), "adapter.log");
        no_text(log_text, "sample: disabled", "adapter.log");
    }
    want_text(status_text, said(TE(adapters_status_stopped), PRODUCT, PRODUCT), "status.json");
    sealed();
}

static void refused(const char *name, const char *client, const char *mode, DWORD code, const char *reason);

/* Gates: whatever goes wrong and whenever, the client does not become the original program. */
static void gate_cases(void)
{
    static const char streams[] = TE(adapters_log_library_sound);
    static const char *const moments[] = {"before-ready", "online", "after-logoff", "library", "library-locked"};
    char box[600];
    const char *p;
    size_t i;
    run_case("gate-early", "client", "fault-early", "test-password", 4); /* before the client handles messages */
    gates_off("early");
    gates_off("online");
    gates_off("late");
    sealed();
    run_case("gate-online", "client", "fault-online", "test-password", 4);
    gates_on("early");
    gates_off("online");
    gates_off("late");
    sealed();
    run_case("gate-late", "client", "fault-late", "test-password", 4);
    gates_on("early");
    gates_on("online");
    gates_off("late");
    sealed();
    run_case("gate-refusal", "client", "fault-refusal", "test-password", 4); /* the refusal has a fault too */
    gates_off("online");
    gates_off("late");
    sealed();
    run_case("gate-race", "client", "fault-race", "test-password", 4); /* four threads connect while it happens */
    want("race_after", -7);
    want("race_bad", 0);
    want("race_both", 1);
    sealed();

    run_case("gate-shutdown", "client", "fault-shutdown", "test-password", 4); /* the last thing it does */
    gates_on("late");
    sealed();

    /* The glue goes to the original on purpose: closed until on_start, then open, and closed at the end. */
    run_case("gate-original", "client", "careless", "test-password", 0);
    want("dial_early", -7);
    want("dial_online", 6809);
    want("dial_exit", -7);
    want("own_network", 2);
    want_text(log_text, TE(adapters_log_original_early), "adapter.log");
    no_text(log_text, TE(adapters_log_refused), "adapter.log"); /* nothing has stopped */

    /* A reconnect refused 20 times a second shows the sentence once, and a key press once more. */
    run_case("gate-box", "client", "fault-box", "test-password", 4);
    want("boxes", 2);
    (void)snprintf(box, sizeof box, "\nbox=%s", said(TE(adapters_status_refusal), PRODUCT));
    p = strstr(out_text, box);
    check(p != NULL, "the sentence is not shown");
    sealed();

    refused("gate-undeclared", "client", "gate-undeclared", 4, said(TE(adapters_fit_neither), "undeclared"));
    refused("gate-unplaced", "client", "gate-unplaced", 4, said(TE(adapters_fit_step_not_found), "unplaced", 1u));
    run_case("gate-unplaced-late", "client", "gate-late", "test-password", 4); /* while it runs: ended */
    want("connected", -1);
    want("end", -1);
    want_text(status_text, said(TE(adapters_status_closed_does_not_fit), PRODUCT, said(TE(adapters_fit_step_not_found), "unplaced", 1u)),
              "status.json");

    /* Something else in the client takes a hook out, or puts its own over it. */
    run_case("lost-gate", "client", "lost-gate", "test-password", 4);
    want("connected", 1);
    want("end", -1);
    want_text(status_text, said(TE(adapters_status_closed_part_lost), PRODUCT, "dial"), "status.json");
    want_text(log_text, said(TE(adapters_log_hook_out), "dial"), "adapter.log");
    run_case("lost-cell", "client", "lost-cell", "test-password", 4);
    want("end", -1);
    want_text(status_text, said(TE(adapters_status_closed_part_lost), PRODUCT, "fetch"), "status.json");
    run_case("lost-pass", "client", "lost-pass", "test-password", 4);
    want("end", 1);
    want_text(status_text, said(TE(adapters_status_part_lost), PRODUCT, "add", PRODUCT), "status.json");
    want_text(log_text, said(TE(adapters_log_turned_off), said(TE(adapters_off_part_lost), "add")), "adapter.log");
    gates_off("late");
    sealed();
    run_case("lost-over", "client", "lost-over", "test-password", 0);
    want("end", 1);
    want_text(log_text, said(TE(adapters_log_hook_over), "fetch"), "adapter.log");
    no_text(log_text, said(TE(adapters_log_hook_out), "\n"), "adapter.log");
    gates_on("late");
    sealed();
    /* and when that other hook goes, and leaves the original behind */
    for (i = 0; i < 2; i++) {
        const char *over;
        run_case(i == 0 ? "lost-then-gate" : "lost-then-cell", "client", i == 0 ? "lost-then-gate" : "lost-then-cell", "test-password", 4);
        gates_on("online"); /* through both hooks */
        want("end", -1);
        want_text(status_text, said(TE(adapters_status_closed_part_lost), PRODUCT, i == 0 ? "dial" : "fetch"), "status.json");
        want_text(log_text, said(TE(adapters_log_hook_out), "\n"), "adapter.log");
        over = said(TE(adapters_log_hook_over), "\n");
        p = strstr(log_text, over);
        check(p != NULL && strstr(p + 1, over) == NULL, "the other hook is not logged exactly once");
    }

    /* the common switch of test builds */
    for (i = 0; i < 5; i++) {
        char name[60];
        (void)snprintf(name, sizeof name, "forced-%s", moments[i]);
        (void)SetEnvironmentVariableA("OPENFSD_TEST_FAULT", moments[i]);
        run_case(name, "client", "normal", "test-password", 4);
        (void)snprintf(name, sizeof name, "test build: a fault, %s", moments[i]);
        want_text(log_text, name, "adapter.log");
        if (i <= 2)
            want_text(log_text, fault_said(), "adapter.log");
        want("end", 1); /* the client went on to its normal end */
        if (i == 0) {
            want("said_by_client", 1); /* never online */
            want_text(log_text, TE(adapters_log_off_early), "adapter.log");
            no_text(log_text, "sample: disabled", "adapter.log");
        } else {
            want_text(log_text, i != 2 ? "home 1, was online 1" : "home 1, was online 0", "adapter.log");
        }
        if (i > 2) { /* on a thread of the library: the client did not notice, and nobody waited */
            want_text(log_text, said(TE(adapters_log_turned_off), "\n"), "adapter.log");
            want_text(log_text, "0xC0000005", "adapter.log");
            want_text(log_text, said(TE(adapters_off_fault_library), "\n", "\n"), "adapter.log");
            no_text(log_text, TE(adapters_log_logoff_slow), "adapter.log");
        }
        gates_on("early");
        gates_off("late");
        sealed();
    }
    /* the library dies after the adapter was turned off for something else: its sound streams are looked after all the
     * same, once. The stand-in has no function for that, which the log says. */
    (void)SetEnvironmentVariableA("OPENFSD_TEST_FAULT", "library-late");
    run_case("forced-library-late", "client", "normal", "test-password", 4);
    want_text(log_text, "test build: a fault, library-late", "adapter.log");
    p = strstr(log_text, "test build: a fault, library\r\n");
    check(p != NULL && strstr(p, streams) != NULL && strstr(strstr(p, streams) + 1, streams) == NULL, "its streams are not looked after once");
    want("end", 1);
    sealed();
    (void)SetEnvironmentVariableA("OPENFSD_TEST_FAULT", NULL);
}

/* One control in what the client wrote down: "dialog.ctl id=N", the nth of that id. */
typedef struct {
    int shown, on, left, top, right, bottom;
    char rest[200];
} ctl;

static ctl control(const char *dialog, int id, const char *with)
{
    ctl c;
    char head[64];
    const char *p = out_text;
    memset(&c, 0, sizeof c);
    c.shown = -1;
    (void)snprintf(head, sizeof head, "%s.ctl id=%d ", dialog, id);
    while ((p = strstr(p, head)) != NULL) {
        char line[400];
        size_t n = strcspn(p, "\r\n");
        (void)snprintf(line, sizeof line, "%.*s", (int)n, p);
        p += n;
        if (with != NULL && strstr(line, with) == NULL)
            continue;
        (void)sscanf(line + strlen(head), "shown=%d on=%d at=%d %d %d %d %199[^\r\n]", &c.shown, &c.on, &c.left, &c.top, &c.right,
                     &c.bottom, c.rest);
        break;
    }
    return c;
}

static void adapted(const char *d)
{
    static const int gone[] = {100, 101, 102, 103, 109 + 1000, 110, 111, 112}, kept[] = {109, 119, 120, 121, 2, 3};
    static const char *const gone_labels[] = {"S&erver:", "rotocol:", "C&ID:", "&Password:", "Real &name:"};
    char what[300], key[64];
    int width = 0, height = 0, unit;
    size_t i;
    const char *p;
    ctl line = control(d, 0x6f00, "Static"), account = control(d, 109, NULL), flight = control(d, 119, NULL), call, craft, connect, cancel;
    for (i = 0; i < sizeof gone / sizeof gone[0]; i++) {
        ctl c = control(d, gone[i], NULL);
        (void)snprintf(what, sizeof what, "%s: control %d is still shown", d, gone[i]);
        check(gone[i] > 1000 || (c.shown == 0 && !c.on), what);
    }
    for (i = 0; i < sizeof gone_labels / sizeof gone_labels[0]; i++) {
        ctl c = control(d, -1, gone_labels[i]);
        if (c.shown < 0)
            c = control(d, 65535, gone_labels[i]);
        (void)snprintf(what, sizeof what, "%s: label %s is still shown", d, gone_labels[i]);
        check(c.shown == 0, what);
    }
    for (i = 0; i < sizeof kept / sizeof kept[0]; i++) {
        ctl c = control(d, kept[i], NULL);
        (void)snprintf(what, sizeof what, "%s: control %d is gone", d, kept[i]);
        check(c.shown == 1 && c.on, what);
    }
    (void)snprintf(what, sizeof what, "%s: the account line is wrong: %s", d, line.rest);
    check(line.shown == 1 && strstr(line.rest, "Test Network \xb7 Test Pilot (1000001)") != NULL, what);

    /* the order from the top, no holes, nothing over anything else; `unit` is the height of a line */
    call = control(d, 120, NULL);
    craft = control(d, 121, NULL);
    connect = control(d, 3, NULL);
    cancel = control(d, 2, NULL);
    (void)snprintf(key, sizeof key, "%s.size=", d);
    p = strstr(out_text, key);
    if (p != NULL)
        (void)sscanf(p + strlen(key), "%d %d", &width, &height);
    unit = line.bottom - line.top;
    (void)snprintf(what, sizeof what,
                   "%s: layout: line %d, account %d-%d, text %d-%d, flight %d-%d, callsign %d-%d, aircraft %d-%d, buttons %d-%d, height %d", d,
                   unit, account.top, account.bottom, line.top, line.bottom, flight.top, flight.bottom, call.top, call.bottom, craft.top,
                   craft.bottom, connect.top, connect.bottom, height);
    check(unit >= 10 && account.top >= 0 && account.top <= unit && line.top > account.top && line.bottom < account.bottom &&
              account.bottom - account.top <= 4 * unit && flight.top >= account.bottom && flight.top - account.bottom <= unit &&
              call.top > flight.top && craft.top >= call.bottom && craft.bottom < flight.bottom && connect.top >= flight.bottom &&
              connect.top == cancel.top && height - connect.bottom <= unit && height > connect.bottom && craft.bottom - craft.top < 3 * unit,
          what);
    check(line.left >= account.left && line.right <= account.right && width > 0, "the line is not inside its frame");

    (void)snprintf(key, sizeof key, "%s.tabs=120 121 3 2 ", d);
    want_text(out_text, key, "the client's file");
    (void)snprintf(key, sizeof key, "%s.focus", d);
    want(key, 120);
    (void)snprintf(key, sizeof key, "%s.pressed", d);
    want(key, 3);
    (void)snprintf(key, sizeof key, "%s.cid", d);
    want(key, 7654321); /* the client reads its own values as before */
    (void)snprintf(key, sizeof key, "%s.secret_kept", d);
    want(key, 1);
    (void)snprintf(key, sizeof key, "%s.visible_at_init", d);
    want(key, 0);
    (void)snprintf(key, sizeof key, "%s.visible_at_app", d); /* the client showed control 111 again that early */
    want(key, 0);
    (void)snprintf(key, sizeof key, "%s.callsign=SAMPLE1", d);
    want_text(out_text, key, "the client's file");
}

static void dialogs(const char *name, const char *mode)
{
    ctl c;
    run_case(name, "client", mode, "test-password", 0);
    adapted("first");
    adapted("again");
    c = control("about", 110, NULL); /* another dialog with one of the same ids */
    check(c.shown == 1 && c.on && strstr(c.rest, "Copyright of the sample client") != NULL, "the about box was changed");
    want_text(log_text, said(TE(adapters_window_log_control_missing), 999), "adapter.log");
    want_text(log_text, said(TE(adapters_window_log_control_other), 2), "adapter.log");
    want_text(out_text, "\ntitle=Sample Client - Test Network\r\n", "the client's file");
    want_text(out_text, "\ntitle_changed=Sample Client: EINN - Test Network\r\n", "the client's file");
    want_text(out_text, "\ntitle_set_back=Sample Client: EINN - Test Network\r\n", "the client's file");
    want("say", 1);
}

/* The program that has to run once before the client. */
static ULONGLONG written(const char *name) /* when its status.json was */
{
    char path[2 * MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA a;
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\status.json", dir, name);
    return GetFileAttributesExA(path, GetFileExInfoStandard, &a)
               ? ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime) / 10000u : 0;
}

/* oan_start_dir for a folder below `root`: the same as `want`, or NULL as well. */
static void starts(int root, const char *path, const wchar_t *client, const wchar_t *want, const char *what)
{
    oan_find f = {OAN_FIND_DIR, 0, NULL, NULL};
    oan_product p;
    wchar_t *got;
    f.root = root;
    f.path = path;
    memset(&p, 0, sizeof p);
    p.start_in = &f;
    got = oan_start_dir(&p, client);
    check(want == NULL ? got == NULL : got != NULL && _wcsicmp(got, want) == 0, what);
    free(got);
}

/* An administrator's session can have it, and then every folder opens. A user who starts a client has not. */
static void drop_backup_privilege(void)
{
    TOKEN_PRIVILEGES t;
    HANDLE h = NULL;
    memset(&t, 0, sizeof t);
    t.PrivilegeCount = 1; /* Attributes 0: off */
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &h) &&
        LookupPrivilegeValueW(NULL, L"SeBackupPrivilege", &t.Privileges[0].Luid))
        (void)AdjustTokenPrivileges(h, FALSE, &t, 0, NULL, NULL);
    if (h != NULL)
        CloseHandle(h);
}

/* The folder that the client's own shortcut would start it in. */
static void start_folder(void)
{
    static const char zoe[] = "openfsd-sample Zo\xc3\xab \xd0\x96\xd1\x83\xd0\xba"; /* as in the sample's product.c */
    static const char gone[] = TE(adapters_launch_log_shortcut_folder);
    SECURITY_DESCRIPTOR nobody;
    ACL empty;
    char install[2 * MAX_PATH], text[8192], *u;
    wchar_t local[MAX_PATH] = L"", *folder, *here = oan_wide(dir), *client, *moved, *sub;
    oan_product none;
    HANDLE f;
    (void)GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    u = oan_utf8(local);
    (void)snprintf(text, sizeof text, "%s\\%s", u, zoe);
    folder = oan_wide(text);
    free(u);
    (void)snprintf(install, sizeof install, "started_in=%.400s\\client.", dir);
    (void)RemoveDirectoryW(folder); /* left by a run that was cut off */

    /* not there, or no folder: as without the field */
    run_case("start-none", "client", "normal", "test-password", 0);
    hooked();
    want_text(out_text, install, "client.txt");
    read_state("start-none", "launcher.log", text, sizeof text);
    want_text(text, gone, "launcher.log");
    check(GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES, "the start folder was created");
    f = CreateFileW(folder, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    check(f != INVALID_HANDLE_VALUE, "no file in the place of the start folder");
    CloseHandle(f);
    run_case("start-file", "client", "normal", "test-password", 0);
    want_text(out_text, install, "client.txt");
    (void)DeleteFileW(folder);

    /* there: the set-up and the client both start in it */
    check(CreateDirectoryW(folder, NULL) != 0, "no start folder");
    (void)snprintf(text, sizeof text, "%.400s\\state\\start-there\\setup.txt", dir);
    (void)DeleteFileA(text);
    (void)SetEnvironmentVariableA("OPENFSD_SAMPLE_SETUP", text);
    run_case("start-there", "client", "normal", "test-password", 0);
    (void)SetEnvironmentVariableA("OPENFSD_SAMPLE_SETUP", NULL);
    hooked(); /* found, checked, loaded and hooked as ever */
    want_text(out_text, "started_in=", "client.txt");
    want_text(out_text, zoe, "client.txt");
    read_state("start-there", "setup.txt", text, sizeof text);
    want_text(text, "set up, adapter 0, value 1, in ", "setup.txt");
    want_text(text, zoe, "setup.txt");
    read_state("start-there", "launcher.log", text, sizeof text);
    no_text(text, gone, "launcher.log");
    starts(OAN_ROOT_LOCALAPPDATA, zoe, L"C:\\nowhere", folder, "a folder of the user's is not found");
    check(RemoveDirectoryW(folder) != 0, "something was written into the start folder");
    starts(OAN_ROOT_LOCALAPPDATA, zoe, L"C:\\nowhere", NULL, "a folder that is gone is found");

    /* below the install directory, and none at all */
    client = oan_join(here, L"client");
    sub = oan_join(client, L"bin");
    starts(OAN_ROOT_INSTALL, "bin", client, NULL, "a folder that is not in the install directory is found");
    starts(OAN_ROOT_INSTALL, "sample.exe", client, NULL, "a file is taken for a folder");
    (void)CreateDirectoryW(sub, NULL);
    starts(OAN_ROOT_INSTALL, "bin", client, sub, "a folder in the install directory is not found");
    (void)RemoveDirectoryW(sub);
    memset(&none, 0, sizeof none);
    check(oan_start_dir(&none, client) == NULL, "a start folder without the field");

    /* what Windows says for a user whose documents were moved, with letters outside any one code page */
    moved = oan_join(here, L"OneDrive - Zo\u00eb & S\u00f6hne \u0416\u0443\u043a \u98db\u884c");
    (void)CreateDirectoryW(moved, NULL);
    sub = (free(sub), oan_join(moved, L"T\u00f6ne"));
    (void)CreateDirectoryW(sub, NULL);
    folder = (free(folder), oan_folder_below(moved, "T\xc3\xb6ne"));
    check(folder != NULL && wcscmp(folder, sub) == 0, "a folder below moved documents is not found");
    free(folder);
    folder = oan_folder_below(moved, "Tone");
    check(folder == NULL, "another folder below moved documents is found");
    InitializeSecurityDescriptor(&nobody, SECURITY_DESCRIPTOR_REVISION); /* there, but nobody may enter */
    InitializeAcl(&empty, sizeof empty, ACL_REVISION);
    SetSecurityDescriptorDacl(&nobody, TRUE, &empty, FALSE);
    check(SetFileSecurityW(sub, DACL_SECURITY_INFORMATION, &nobody) != 0, "the folder cannot be closed");
    check(GetFileAttributesW(sub) != INVALID_FILE_ATTRIBUTES, "the closed folder is not to be seen");
    drop_backup_privilege();
    check(oan_folder_below(moved, "T\xc3\xb6ne") == NULL, "a folder that nobody may enter is taken");
    SetSecurityDescriptorDacl(&nobody, TRUE, NULL, FALSE); /* open again, to remove it */
    (void)SetFileSecurityW(sub, DACL_SECURITY_INFORMATION, &nobody);
    (void)RemoveDirectoryW(sub);
    check(RemoveDirectoryW(moved) != 0, "the moved documents are not empty");
    free(folder);
    free(moved);
    free(sub);
    free(client);
    free(here);
}

static void slow_load(void)
{
    ULONGLONG t;
    HANDLE p;
    start_case("slow-load");
    p = begin("client", "slow-load", "test-password", "", "slow-load");
    Sleep(1800);
    t = written("slow-load");
    Sleep(1800); /* still loading */
    check(t != 0 && written("slow-load") >= t + 900u, "status.json is not kept fresh while the adapter is loaded");
    read_state("slow-load", "status.json", status_text, sizeof status_text);
    want_text(status_text, "\"stopped\":false", "status.json");
    check(finish(p, "slow-load") == 0, "the exit code is not 0");
    hooked();
}

static void setup(void)
{
    static char text[4096];
    char path[2 * MAX_PATH], other[2 * MAX_PATH];
    HANDLE p;
    (void)snprintf(path, sizeof path, "%s\\state\\setup\\setup.txt", dir);
    (void)snprintf(other, sizeof other, "%s\\state\\no-prepare\\setup.txt", dir);
    (void)DeleteFileA(path);
    (void)DeleteFileA(other);
    start_case("setup");
    (void)SetEnvironmentVariableA("OPENFSD_SAMPLE_SETUP", path);
    p = begin("client", "normal", "test-password", "", "setup"); /* with --headless --no-dialogs, as always */
    wait_text("setup", "status.json", "\"preparing\":true"); /* the set-up takes 2.5 s */
    read_state("setup", "status.json", status_text, sizeof status_text);
    want_text(status_text, "\"preparing\":true,\"message\":\"Sample Client has to be set up once. Its own window opens now.\"",
              "status.json");
    want_text(status_text, "\"stopped\":false", "status.json");
    read_state("setup", "client.txt", text, sizeof text);
    check(text[0] == '\0', "the client did not wait");
    check(finish(p, "setup") == 0, "the exit code is not 0");
    hooked();
    no_text(status_text, "preparing", "status.json");
    read_state("setup", "setup.txt", text, sizeof text);
    (void)snprintf(other, sizeof other, "set up, adapter 0, value 1, in %.400s\\client.\r\n", dir);
    check(strcmp(text, other) == 0, "the set-up did not run exactly once and as it is");
    (void)snprintf(other, sizeof other, "%s\\state\\no-prepare\\setup.txt", dir);
    read_state("setup", "launcher.log", text, sizeof text);
    want_text(text, said(TE(adapters_launch_log_preparation_ended), 7u), "launcher.log");

    (void)SetEnvironmentVariableA("OPENFSD_SAMPLE_SETUP", other);
    start_case("no-prepare");
    check(finish(begin("client", "normal", "test-password", "--no-prepare ", "no-prepare"), "no-prepare") == 0, "the exit code is not 0");
    hooked();
    no_text(status_text, "preparing", "status.json");
    read_state("no-prepare", "setup.txt", text, sizeof text);
    check(text[0] == '\0', "the set-up ran with --no-prepare");
    read_state("no-prepare", "launcher.log", text, sizeof text);
    want_text(text, TE(adapters_launch_log_preparation_left_out), "launcher.log");
    (void)SetEnvironmentVariableA("OPENFSD_SAMPLE_SETUP", NULL);
}

/* The client must not have run, and the reason names the target. */
static void refused(const char *name, const char *client, const char *mode, DWORD code, const char *reason)
{
    char path[2 * MAX_PATH];
    (void)snprintf(path, sizeof path, "%s\\state\\%s\\client.txt", dir, name);
    DeleteFileA(path);
    run_case(name, client, mode, "test-password", code);
    check(GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES, "the client ran");
    want_text(status_text, reason, "status.json");
}

/* ---- the sweatbox's window ----------------------------------------------- */

/* What the user at the window found (sample/drive.cpp): every line that begins with "sbx.". */
static void looks(const char *name, const char *mode, const char *password, DWORD code, int least)
{
    char line[1200];
    const char *p, *end;
    int n = 0;
    patience = 400000;
    run_case(name, "client", mode, password, managed ? 7 : code);
    patience = 40000;
    for (p = out_text; *p != '\0'; p = *end != '\0' ? end + 1 : end) {
        const char *eq;
        end = p + strcspn(p, "\n");
        if (strncmp(p, "skip.", 5) == 0)
            printf("     SKIPPED: %.*s\n", (int)(end - p - 5), p + 5);
        if (strncmp(p, "sbx.", 4) != 0 || (eq = strchr(p, '=')) == NULL || eq > end)
            continue;
        n++;
        (void)snprintf(line, sizeof line, "%.*s", (int)(end - p), p);
        check(eq[1] == '1', line);
    }
    (void)snprintf(line, sizeof line, "only %d of %d looks at the window", n, least);
    check(n >= least, line);
    want_text(log_text, TE(adapters_sweatbox_log_opened), "adapter.log");
    no_text(log_text, said(TE(adapters_log_part_off), "\n"), "adapter.log");
    no_text(log_text, managed ? "too long" : TE(adapters_log_logoff_slow), "adapter.log");
}

static void window_case(const char *name, const char *mode, const char *password, DWORD code, int least)
{
    looks(name, mode, password, code, least);
    want_text(log_text, TE(adapters_sweatbox_log_closed), "adapter.log");
    no_text(log_text, TE(adapters_sweatbox_log_stuck), "adapter.log");
    if (strstr(log_text, TE(adapters_sweatbox_log_slow)) != NULL) /* no failure, but good to know */
        printf("     it took long: see adapter.log\n");
}

static void ended(void)
{
    if (managed)
        return;
    want("end", 1);
    sealed();
}

static void window_cases(void)
{
    static const char *const ends[] = {"sweatbox-open", "sweatbox-question", "sweatbox-quit"};
    char name[40];
    ULONGLONG t0;
    size_t i;
    window_case("sweatbox", "sweatbox", "test-password", 0, 70);
    if (managed) {
        window_case("sweatbox-classic", "sweatbox-classic", "test-password", 0, 1);
        window_case("sweatbox-restart", "sweatbox-restart", "test-password", 0, 1);
        no_text(log_text, "did not end cleanly", "adapter.log");
        want_text(log_text, "the client starts again", "adapter.log");
    } else {
        window_case("sweatbox-system", "sweatbox-open --dpi system", "test-password", 0, 1);
        window_case("sweatbox-monitor", "sweatbox-open --dpi monitor", "test-password", 0, 1);
        window_case("sweatbox-button", "sweatbox-button", "test-password", 0, 9);
    }
    window_case("sweatbox-fault", "sweatbox-fault", "test-password", 4, 3);
    if (!managed)
        want("end", 1);
    for (i = 0; i < sizeof ends / sizeof ends[0]; i++) { /* the client ends with the window open */
        window_case(ends[i], ends[i], "test-password", 0, 1);
        if (!managed)
            sealed();
    }
    for (i = 0; i < 20; i++) { /* or a file dialog, that has just appeared or been there for a while */
        (void)snprintf(name, sizeof name, "sweatbox-dialog%u", (unsigned)i * 50u);
        window_case(name, name, "test-password", 0, 2);
        ended();
    }
    /* the window's thread does not end, whatever is done: the client does, a little later and in order */
    t0 = GetTickCount64();
    looks("sweatbox-stuck", "sweatbox-stuck", "test-password", 0, 3);
    want_text(log_text, TE(adapters_sweatbox_log_stuck_in_dialog), "adapter.log");
    ended();
    check(GetTickCount64() - t0 < 15000, "the client took long to end");
}

/* After `label` in the server's log, up to a blank. */
static int from_log(const char *text, const char *label, char *out, size_t cap)
{
    const char *p = strstr(text, label);
    size_t n;
    if (p == NULL)
        return -1;
    p += strlen(label);
    n = strcspn(p, " \r\n");
    (void)snprintf(out, cap, "%.*s", (int)n, p);
    return n > 0 ? 0 : -1;
}

/* A server of its own on loopback, with nothing in it. */
static int server_case(const char *exe, const char *files)
{
    static char text[65536], link[400], password[100], mode[2 * MAX_PATH];
    char cmd[4 * MAX_PATH], path[2 * MAX_PATH], full[MAX_PATH], from[MAX_PATH];
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE log;
    int i, up = 0;
    start_case("sweatbox-server");
    if (GetFullPathNameA(exe, sizeof full, full, NULL) == 0 || GetFullPathNameA(files, sizeof from, from, NULL) == 0)
        return 1;
    (void)snprintf(path, sizeof path, "%s\\state", dir);
    CreateDirectoryA(path, NULL);
    (void)snprintf(path, sizeof path, "%s\\state\\server-%lu", dir, GetTickCount());
    CreateDirectoryA(path, NULL);
    (void)snprintf(cmd, sizeof cmd, "\"%s\" --db \"%s\\t.db\" --http 127.0.0.1:18180 --v2-listen 127.0.0.1:16810 --fsd-legacy off", full, path);
    (void)snprintf(path + strlen(path), sizeof path - strlen(path), "\\server.log");
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        printf("FAIL cannot start %s (%lu)\n", full, GetLastError());
        return 1;
    }
    CloseHandle(log);
    CloseHandle(pi.hThread);
    for (i = 0; i < 100 && !up; i++) {
        Sleep(200);
        read_text(path, text, sizeof text);
        up = from_log(text, "v2 join link: ", link, sizeof link) == 0 &&
             from_log(text, "created administrator: CID 1, password ", password, sizeof password) == 0;
    }
    check(up, "the server is not up: see server.log");
    if (up) {
        adapter_dir = "adapter-real";
        join = link;
        cid = "1";
        (void)snprintf(mode, sizeof mode, "sweatbox-server --files \"%s\"", from);
        window_case("sweatbox-server", mode, password, 0, 15);
        want_text(log_text, said("sample: news: %s", said(TE(adapters_sweatbox_offer_news_bar), TE(adapters_sweatbox_offer_entry))), "adapter.log");
        no_text(log_text, password, "adapter.log");
    }
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    return 0;
}

static int summary(void)
{
    printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "passed", checks, failures);
    return failures ? 1 : 0;
}

/* A test of its own, beside this one: what it says goes where ours goes. */
static void alone(const char *exe)
{
    char path[MAX_PATH + 40];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 99;
    current = exe;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    (void)snprintf(path, sizeof path, "%s\\%s", dir, exe);
    (void)fflush(stdout);
    if (CreateProcessA(path, NULL, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        (void)WaitForSingleObject(pi.hProcess, 300000);
        (void)GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    check(code == 0, "it failed");
}

int main(int argc, char **argv)
{
    HANDLE a, b;
    char *s;
    ctl c;
    char works[400];
    const char *works_all;
    int again = argc > 1 ? atoi(argv[1]) : 0;
    GetModuleFileNameA(NULL, dir, sizeof dir);
    if ((s = strrchr(dir, '\\')) != NULL)
        *s = '\0';
    if (argc > 2 && strcmp(argv[argc - 1], "managed") == 0) {
        managed = 1;
        argc--;
    }
    if (argc == 2 && strcmp(argv[1], "sweatbox") == 0) {
        window_cases();
        return summary();
    }
    if (argc == 4 && strcmp(argv[1], "server") == 0)
        return server_case(argv[2], argv[3]) != 0 ? 1 : summary();

    while (again-- > 0) {
        const char *m = argc > 3 ? argv[2] : again % 2 != 0 ? "fault-late" : "normal";
        run_case(m, "client", m, "test-password", argc > 3 ? atoi(argv[3]) : again % 2 != 0 ? 4 : 0);
        sealed();
        if (value("exit_error") != 0)
            printf("     the client's file was in use: error %lld, %lld times\n", value("exit_error"), value("exit_tries"));
        if (again == 0)
            return summary();
    }

    alone("guard-test.exe");
    alone("log-test.exe");

    normal("normal", "normal");
    normal("modal", "modal");
    normal("exitprocess", "exitprocess");
    normal("hammer", "hammer");
    want("bad", 0);

    run_case("wrong-password", "client", "normal", "something-else", 0);
    hooked();
    want("say", 0);
    want("said_by_client", 1);

    run_case("empty-password", "client", "normal", "", 0);
    want("connected", 0);

    faulty("fault", "fault", 118500);
    faulty("fault-strlen", "fault-strlen", 118500);
    faulty("fault-call", "fault-call", 118500);
    faulty("fault-event", "fault-event", 118505);

    gate_cases();

    run_case("client-crash", "client", "crash", "test-password", 5);
    hooked();
    want("never", -1);
    want_text(status_text, said(TE(adapters_status_client_crashed), PRODUCT, "0xC0000005"), "status.json");

    (void)snprintf(works, sizeof works, "%s", said(TE(adapters_launch_versions_more), "1.0", "1.1"));
    (void)snprintf(works, sizeof works, "%s", said(TE(adapters_launch_versions_last),
                                                   said(TE(adapters_launch_versions_more), works, "1.2"), "1.3"));
    works_all = said(TE(adapters_launch_unsupported_other), PRODUCT, works);
    (void)snprintf(works, sizeof works, "%s", works_all);
    refused("other-build", "client-other", "normal", 3, works);
    refused("other-library", "client-otherlib", "normal", 3, works);
    refused("no-client", "client-none", "normal", 2, said(TE(adapters_launch_not_in_folder), PRODUCT, "\n"));
    refused("missing", "client-missing", "normal", 4, said(TE(adapters_fit_step_not_found), "missing", 1u));
    refused("twice", "client-twice", "normal", 4, said(TE(adapters_fit_found_times), "twice", 2u));
    refused("bytes", "client-bytes", "normal", 4, said(TE(adapters_fit_other_bytes), "bytes"));
    refused("not-loaded", "client", "not-loaded", 4, TE(adapters_fit_not_prepared));
    refused("fault-loaded", "client", "fault-loaded", 4, said(TE(adapters_off_fault), "0xC0000005", "\n"));

    /* one client per state directory; the running one is not disturbed */
    start_case("second-start");
    a = begin("client", "slow", "test-password", "", "second-start");
    wait_up("second-start");
    b = begin("client", "normal", "test-password", "", "second-start");
    check(finish(b, "second-start") == 2, "the second start is not refused");
    no_text(status_text, said(TE(adapters_launch_running), PRODUCT), "status.json");
    check(finish(a, "second-start") == 0, "the first start failed");

    /* abrupt ends: no shutdown runs, and the launcher still says that it is over */
    run_case("terminate", "client", "terminate", "test-password", 0);
    hooked();
    want("end", -1);
    no_text(log_text, "sample: shutdown", "adapter.log");
    start_case("killed");
    a = begin("client", "slow", "test-password", "", "killed");
    wait_up("killed");
    b = OpenProcess(PROCESS_TERMINATE, FALSE, client_pid());
    check(b != NULL && TerminateProcess(b, 1), "no client to kill");
    CloseHandle(b);
    check(finish(a, "killed") == 0, "exit code after a kill");
    want_text(status_text, "\"stopped\":true", "status.json");
    want("end", -1);

    /* the launcher dies: the client goes on as before, to its orderly end */
    start_case("launcher-killed");
    a = begin("client", "slow", "test-password", "", "launcher-killed");
    wait_up("launcher-killed");
    TerminateProcess(a, 1);
    b = OpenProcess(SYNCHRONIZE, FALSE, client_pid());
    check(b != NULL && WaitForSingleObject(b, 20000) == WAIT_OBJECT_0, "the client did not end by itself");
    CloseHandle(b);
    (void)finish(a, "launcher-killed");
    hooked();
    want("end", 1);
    want_text(log_text, "sample: shutdown", "adapter.log");

    dialogs("dialog", "dialog --font 9");
    dialogs("dialog-150", "dialog --font 14");
    dialogs("dialog-200", "dialog --font 18");
    dialogs("dialog-focus", "dialog-focus");
    run_case("dialog-fault", "client", "dialog-fault", "test-password", 0); /* only the window changes stop */
    want("say", 1);
    want_text(log_text, said(TE(adapters_log_part_off), "\n"), "adapter.log");

    /* The window for connecting: open when the adapter fails, and opened again after that. */
    run_case("dialog-gate", "client", "dialog-gate", "test-password", 4);
    want("first.pressed", 2);
    want("first.steps", 2);
    want("first.seen", 0);
    want("again.pressed", 2);
    want("again.steps", 0); /* at once */
    want("again.seen", 0);
    c = control("about", 110, NULL); /* the others open as ever */
    check(c.shown == 1 && c.on, "the about box did not open");
    want_text(log_text, TE(adapters_window_log_closed), "adapter.log");
    want_text(log_text, said(TE(adapters_window_log_not_opened), "connect"), "adapter.log");
    want_text(log_text, TE(adapters_log_refused), "adapter.log");
    want("end", 1);
    sealed();

    window_cases();
    setup();
    slow_load();
    start_folder();

    start_case("refused-option");
    a = begin("client", "normal -Server=x", "test-password", "", "refused-option");
    check(finish(a, "refused-option") == 2, "a refused option is taken");
    want_text(status_text, said(TE(adapters_launch_option_refused), PRODUCT, "-Server=x"), "status.json");

    return summary();
}
