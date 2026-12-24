/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Runs the sample client with its adapter through the launcher, once per
 * case, and checks the exit code, status.json, the logs and what the client
 * wrote down. Everything it uses is beside it (tests/build.sh). Exit code 0:
 * all passed. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <tlhelp32.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
static const char *current = "";
static char dir[MAX_PATH], out_text[65536], status_text[65536], log_text[262144];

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
                   "\"%s\\adapter\\openfsd-sample.exe\" --headless --no-dialogs --join openfsd://127.0.0.1:1#key --cid 1000001 "
                   "--name \"Test Pilot\" --network \"Test\tNetwork\" --p2p off --state \"%s\" --client \"%s\\%s\" --password-stdin "
                   "%s-- --mode %s --out \"%s\\client.txt\"",
                   dir, path, dir, client, more, mode, path);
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
    if (WaitForSingleObject(p, 40000) != WAIT_OBJECT_0) {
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

static void start_case(const char *name)
{
    current = name;
    printf("     %s\n", name);
    fflush(stdout);
}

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
    no_text(log_text, "too long", "adapter.log");
    want_text(status_text, "\"error\":\"\"", "status.json");
}

/* The adapter fails in one place: the client goes on as if it were not there. */
static void faulty(const char *name, const char *mode, long long tune)
{
    run_case(name, "client", mode, "test-password", 4);
    want("tune", tune);
    want("khz", 118500);
    want("end", 1);
    want_text(log_text, "turned off: fault 0xC0000005", "adapter.log");
    want_text(log_text, "sample: disabled", "adapter.log");
    want_text(log_text, "home 1", "adapter.log");
    want_text(status_text, "stopped after a fault", "status.json");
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

int main(void)
{
    HANDLE a, b;
    char *s;
    GetModuleFileNameA(NULL, dir, sizeof dir);
    if ((s = strrchr(dir, '\\')) != NULL)
        *s = '\0';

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

    run_case("client-crash", "client", "crash", "test-password", 5);
    hooked();
    want("never", -1);
    want_text(status_text, "stopped unexpectedly (0xC0000005)", "status.json");

    refused("other-build", "client-other", "normal", 3, "It works with versions 1.0, 1.1, 1.2 and 1.3.");
    refused("other-library", "client-otherlib", "normal", 3, "It works with versions");
    refused("no-client", "client-none", "normal", 2, "Sample Client is not in ");
    refused("missing", "client-missing", "normal", 4, "missing: step 1: not found");
    refused("twice", "client-twice", "normal", 4, " times, not once)");
    refused("bytes", "client-bytes", "normal", 4, "bytes: other bytes there than expected");
    refused("not-loaded", "client", "not-loaded", 4, "could not prepare");
    refused("fault-loaded", "client", "fault-loaded", 4, "fault 0xC0000005");

    /* one client per state directory; the running one is not disturbed */
    start_case("second-start");
    a = begin("client", "slow", "test-password", "", "second-start");
    Sleep(500);
    b = begin("client", "normal", "test-password", "", "second-start");
    check(finish(b, "second-start") == 2, "the second start is not refused");
    no_text(status_text, "running already", "status.json");
    check(finish(a, "second-start") == 0, "the first start failed");

    /* abrupt ends: no shutdown runs, and the launcher still says that it is over */
    run_case("terminate", "client", "terminate", "test-password", 0);
    hooked();
    want("end", -1);
    no_text(log_text, "sample: shutdown", "adapter.log");
    start_case("killed");
    a = begin("client", "slow", "test-password", "", "killed");
    Sleep(500);
    b = OpenProcess(PROCESS_TERMINATE, FALSE, client_pid());
    check(b != NULL && TerminateProcess(b, 1), "no client to kill");
    CloseHandle(b);
    check(finish(a, "killed") == 0, "exit code after a kill");
    want_text(status_text, "\"stopped\":true", "status.json");
    want("end", -1);

    /* the launcher dies: the client goes on as before, to its orderly end */
    start_case("launcher-killed");
    a = begin("client", "slow", "test-password", "", "launcher-killed");
    Sleep(500);
    TerminateProcess(a, 1);
    b = OpenProcess(SYNCHRONIZE, FALSE, client_pid());
    check(b != NULL && WaitForSingleObject(b, 20000) == WAIT_OBJECT_0, "the client did not end by itself");
    CloseHandle(b);
    (void)finish(a, "launcher-killed");
    hooked();
    want("end", 1);
    want_text(log_text, "sample: shutdown", "adapter.log");

    start_case("refused-option");
    a = begin("client", "normal -Server=x", "test-password", "", "refused-option");
    check(finish(a, "refused-option") == 2, "a refused option is taken");
    want_text(status_text, "-Server=x does not work", "status.json");

    printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "passed", checks, failures);
    return failures ? 1 : 0;
}
