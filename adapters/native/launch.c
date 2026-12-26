/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-ID.exe: starts the client ID with its openfsd adapter in memory and
 * watches it. The command line is the same for every adapter (docs/adapters.md):
 *
 *   openfsd-ID.exe --join LINK --cid N [--name NAME] [--network NAME] [--password-stdin]
 *                  [--p2p off|group|nearby] [--p2p-group CODE] [--state DIR] [--client DIR]
 *                  [--hold SECONDS] [--voice FILE] [--headless] [--no-dialogs] [--no-prepare] [-- client options]
 *
 * --headless is there because every adapter has it: this launcher has no
 * window but its messages, which --no-dialogs turns off. --no-prepare leaves
 * out the program that a product runs once before the client (oan_prepare).
 *
 * It runs as the user, changes no file of the client, and keeps status.json in
 * the state directory up to date for the openfsd client. Exit codes: wire.h. */
#include "launch.h"

#include <shellapi.h>
#include <shlobj.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const oan_product *p;
    wchar_t *state;         /* the state directory, once it is there */
    HANDLE log;
    int dialogs;
} run;

/* ---- status.json --------------------------------------------------------- */

static int write_status(const run *r, const oan_status *s, int stopped, const char *error, const char *preparing)
{
    wchar_t *path, *tmp;
    buf b;
    int ok = 0, i;
    if (r->state == NULL)
        return -1;
    path = oan_join(r->state, L"status.json");
    tmp = oan_join(r->state, L"status.json.new");
    buf_init(&b, 16384);
    oan_status_json(&b, s, stopped, error, preparing);
    if (path != NULL && tmp != NULL && !b.err) {
        DWORD done = 0;
        HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = WriteFile(h, b.p, (DWORD)b.len, &done, NULL) && done == b.len;
            CloseHandle(h);
        }
        /* a reader may have it open for a moment; the last one has to arrive */
        for (i = 0; ok && !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING); i++) {
            if (i == (stopped ? 40 : 2))
                ok = 0;
            else
                Sleep(25);
        }
    }
    buf_free(&b);
    free(path);
    free(tmp);
    return ok ? 0 : -1;
}

/* While files are checked and the adapter is loaded, which security software
 * can make slow, status.json is written once a second like later: who reads it
 * takes an old one for a launcher that is gone. */
static HANDLE busy_stop, busy_thread;

static DWORD WINAPI busy(void *arg)
{
    const run *r = arg;
    oan_status none;
    memset(&none, 0, sizeof none);
    while (WaitForSingleObject(busy_stop, 1000) == WAIT_TIMEOUT)
        (void)write_status(r, &none, 0, "", NULL);
    return 0;
}

static void busy_begin(run *r)
{
    busy_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    busy_thread = busy_stop != NULL ? CreateThread(NULL, 0, busy, r, 0, NULL) : NULL;
}

static void busy_end(void) /* before anyone else writes it */
{
    if (busy_thread == NULL)
        return;
    SetEvent(busy_stop);
    (void)WaitForSingleObject(busy_thread, INFINITE);
    CloseHandle(busy_thread);
    CloseHandle(busy_stop);
    busy_thread = NULL;
}

/* The end, with something to say. */
static int fail(const run *r, const oan_status *s, int code, const char *text)
{
    oan_status none;
    busy_end();
    memset(&none, 0, sizeof none);
    oan_log_line(r->log, text);
    (void)write_status(r, s != NULL ? s : &none, 1, text, NULL);
    (void)fprintf(stderr, "%s\n", text);
    if (r->dialogs) {
        wchar_t *w = oan_wide(text), title[128];
        (void)_snwprintf_s(title, 128, _TRUNCATE, L"openfsd for %hs", r->p->name);
        if (w != NULL)
            (void)MessageBoxW(NULL, w, title, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        free(w);
    }
    return code;
}

/* ---- small steps --------------------------------------------------------- */

/* The first line of standard input. 0, or -1: longer than a password may be. */
static int read_password(char out[OAN_PASSWORD_MAX + 1u])
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    size_t n = 0;
    DWORD got = 0;
    char c = 0;
    out[0] = '\0';
    if (h == NULL || h == INVALID_HANDLE_VALUE)
        return 0;
    while (ReadFile(h, &c, 1, &got, NULL) && got == 1 && c != '\n') {
        if (n == OAN_PASSWORD_MAX)
            return -1;
        out[n++] = c;
    }
    if (n > 0 && out[n - 1u] == '\r')
        n--;
    out[n] = '\0';
    return 0;
}

static wchar_t *full_path(const wchar_t *p)
{
    DWORD n = GetFullPathNameW(p, 0, NULL, NULL);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w != NULL && GetFullPathNameW(p, n, w, NULL) >= n) {
        free(w);
        w = NULL;
    }
    return w;
}

static wchar_t *state_dir(const oan_product *p, const oan_opts *o)
{
    wchar_t *given = o->state != NULL ? oan_wide(o->state) : NULL, *dir = NULL;
    if (given != NULL) {
        dir = full_path(given);
    } else {
        PWSTR known = NULL;
        wchar_t name[80];
        (void)_snwprintf_s(name, 80, _TRUNCATE, L"openfsd-%hs", p->id);
        if (SHGetKnownFolderPath(&FOLDERID_RoamingAppData, 0, NULL, &known) == S_OK)
            dir = oan_join(known, name);
        CoTaskMemFree(known);
    }
    free(given);
    if (dir != NULL && SHCreateDirectoryExW(NULL, dir, NULL) != ERROR_SUCCESS) {
        DWORD a = GetFileAttributesW(dir);
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            free(dir);
            dir = NULL;
        }
    }
    return dir;
}

static wchar_t *own_dir(void)
{
    wchar_t p[1100], *s;
    DWORD n = GetModuleFileNameW(NULL, p, 1100);
    if (n == 0 || n >= 1100u || (s = wcsrchr(p, L'\\')) == NULL)
        return NULL;
    *s = L'\0';
    return _wcsdup(p);
}

static int copy_text(char *out, size_t cap, const char *s)
{
    size_t n = s != NULL ? strlen(s) : 0;
    if (n >= cap)
        return -1;
    memcpy(out, s != NULL ? s : "", n);
    out[n] = '\0';
    return 0;
}

static int copy_wide(char *out, size_t cap, const wchar_t *w)
{
    char *s = oan_utf8(w);
    int r = s != NULL ? copy_text(out, cap, s) : -1;
    free(s);
    return r;
}

/* ---- watching ------------------------------------------------------------ */

typedef struct {
    HANDLE from;
    SRWLOCK lock;
    oan_status st;
    char error[400];
    uint32_t how;           /* the frame that said it: OAN_F_* */
} watch;

static DWORD WINAPI reader(void *arg)
{
    watch *w = arg;
    uint32_t type;
    char *p;
    size_t n;
    while (oan_frame_read(w->from, &type, &p, &n) == 0) {
        AcquireSRWLockExclusive(&w->lock);
        if (type == OAN_F_STATUS && n == sizeof w->st) {
            memcpy(&w->st, p, sizeof w->st);
            w->st.callsign[sizeof w->st.callsign - 1u] = '\0';
            w->st.voice_error[sizeof w->st.voice_error - 1u] = '\0';
        } else if (((type == OAN_F_DISABLED || type == OAN_F_LOST) && w->error[0] == '\0') || type == OAN_F_FAILED ||
                   type == OAN_F_REMOVED) {
            (void)snprintf(w->error, sizeof w->error, "%s", p);
            w->how = type;
        }
        ReleaseSRWLockExclusive(&w->lock);
        free(p);
    }
    return 0;
}

static int watch_client(const run *r, oan_child *c)
{
    static watch w;
    HANDLE th;
    oan_status st;
    char error[640] = "", why[400];
    const char *name = r->p->name;
    uint32_t how;
    DWORD code = 0, end;
    InitializeSRWLock(&w.lock);
    w.from = c->from;
    th = CreateThread(NULL, 0, reader, &w, 0, NULL);
    do {
        int told = error[0] != '\0';
        end = WaitForSingleObject(c->process, 1000);
        if (end == WAIT_OBJECT_0 && th != NULL) /* what it said last */
            (void)WaitForSingleObject(th, 1000);
        AcquireSRWLockShared(&w.lock);
        st = w.st;
        (void)snprintf(why, sizeof why, "%s", w.error);
        how = w.how;
        ReleaseSRWLockShared(&w.lock);
        if (why[0] != '\0' && !told) {
            oan_log_line(r->log, why);
            if (how == OAN_F_LOST)
                (void)snprintf(error, sizeof error,
                               "Something else in %s, such as a plug-in, has taken out a part of the openfsd adapter (%.100s), so it "
                               "has stopped. Close %s and start it again from the openfsd app.", name, why, name);
            else
                (void)snprintf(error, sizeof error,
                               "The openfsd adapter in %s stopped after a fault. Close %s and start it again from the openfsd app.",
                               name, name);
        }
        if (end != WAIT_OBJECT_0)
            (void)write_status(r, &st, 0, error, NULL);
    } while (end == WAIT_TIMEOUT);
    if (th != NULL)
        CloseHandle(th);
    (void)GetExitCodeProcess(c->process, &code);
    CloseHandle(c->process);
    st.attached = st.client_connected = st.online = st.reconnecting = 0;
    st.voice = OA_VOICE_STOPPED;
    st.voice_error[0] = '\0';
    if (code >= 0xC0000000u) {
        char at[128];
        (void)snprintf(at, sizeof at, "the client ended with 0x%08lX", (unsigned long)code);
        oan_log_line(r->log, at);
        (void)snprintf(error, sizeof error, "%s stopped unexpectedly (0x%08lX).", r->p->name, (unsigned long)code);
        return fail(r, &st, OAN_EXIT_CRASHED, error);
    }
    if (how == OAN_F_FAILED)
        (void)snprintf(error, sizeof error, "%s was closed, because the openfsd adapter does not fit it (%.200s).", name, why);
    if (how == OAN_F_REMOVED)
        (void)snprintf(error, sizeof error,
                       "%s was closed, because something else in it, such as a plug-in, has taken out a part of the openfsd adapter "
                       "(%.100s). Start it again from the openfsd app.", name, why);
    if (error[0] != '\0')
        return fail(r, &st, OAN_EXIT_ADAPTER, error);
    (void)write_status(r, &st, 1, "", NULL);
    return OAN_EXIT_OK;
}

/* ---- before the client --------------------------------------------------- */

/* oan_start_dir, with a line in the log when the product names a folder that is not there. */
static wchar_t *start_dir(const run *r, const wchar_t *client)
{
    wchar_t *d = oan_start_dir(r->p, client);
    if (d == NULL && r->p->start_in != NULL)
        oan_log_line(r->log, "the folder that the client's own shortcut starts in is not there or closed: started in its install directory");
    return d;
}

/* oan_prepare: whatever happens here, the client is started afterwards. 1: a program ran. */
static int prepare(const run *r, const oan_opts *o, const wchar_t *client)
{
    const oan_prepare *q = r->p->prepare;
    char *client8, *state8, *exe8 = NULL, line[160];
    wchar_t *rel = NULL, *exe = NULL, *cmd = NULL, *start = NULL;
    oan_status none;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 0;
    size_t i;
    int need, ran = 0;
    buf b;
    if (q == NULL || q->needed == NULL)
        return 0;
    client8 = oan_utf8(client);
    state8 = oan_utf8(r->state);
    need = client8 != NULL && state8 != NULL && q->needed(client8, state8);
    free(client8);
    free(state8);
    if (!need)
        return 0;
    if (o->no_prepare) {
        oan_log_line(r->log, "the client's own preparation is needed, but left out (--no-prepare)");
        return 0;
    }
    memset(&none, 0, sizeof none);
    (void)write_status(r, &none, 0, "", q->text);
    if (r->dialogs) {
        wchar_t *w = oan_wide(q->text), title[128];
        (void)_snwprintf_s(title, 128, _TRUNCATE, L"openfsd for %hs", r->p->name);
        if (w != NULL)
            (void)MessageBoxW(NULL, w, title, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        free(w);
    }
    buf_init(&b, 32000);
    rel = oan_wide(q->exe);
    exe = rel != NULL ? oan_join(client, rel) : NULL;
    exe8 = exe != NULL ? oan_utf8(exe) : NULL;
    if (exe8 != NULL)
        oan_quote_arg(&b, exe8);
    for (i = 0; i < q->nargs; i++)
        oan_quote_arg(&b, q->args[i]);
    buf_putc(&b, '\0');
    cmd = exe8 == NULL || b.err ? NULL : oan_wide(b.p);
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    start = start_dir(r, client);
    if (cmd != NULL && CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, start != NULL ? start : client, &si, &pi)) {
        ran = 1;
        CloseHandle(pi.hThread);
        while (WaitForSingleObject(pi.hProcess, 1000) == WAIT_TIMEOUT)
            (void)write_status(r, &none, 0, "", q->text);
        (void)GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        (void)snprintf(line, sizeof line, "the client's own preparation ended with %lu", (unsigned long)code);
    } else {
        (void)snprintf(line, sizeof line, "the client's own preparation could not be started (error %lu)", GetLastError());
    }
    oan_log_line(r->log, line);
    (void)write_status(r, &none, 0, "", NULL);
    buf_free(&b);
    free(rel);
    free(exe);
    free(exe8);
    free(cmd);
    free(start);
    return ran;
}

/* ---- main ---------------------------------------------------------------- */

static int launch(run *r, const oan_opts *o, int argc, char *const *argv)
{
    const oan_product *p = r->p;
    const oan_build *build = NULL;
    static oan_wire_settings s;
    oan_status none;
    oan_child child;
    HANDLE held = INVALID_HANDLE_VALUE, running = INVALID_HANDLE_VALUE;
    wchar_t *client = NULL, *exe = NULL, *exe_rel = oan_wide(p->exe), *cmd = NULL, *own = own_dir(), *lock = NULL, *given = NULL;
    wchar_t *start = NULL;
    char why[900] = "";
    buf b;
    int code = OAN_EXIT_USAGE, i;
    size_t k;
    buf_init(&b, 32000);
    memset(&none, 0, sizeof none);
    lock = oan_join(r->state, L"running.lock");
    if (lock != NULL)
        running = CreateFileW(lock, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (running == INVALID_HANDLE_VALUE) {
        /* the running one's status.json stays */
        wchar_t *state = r->state;
        r->state = NULL;
        (void)snprintf(why, sizeof why, "%s with the openfsd adapter is running already.", p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        r->state = state;
        goto out;
    }
    (void)write_status(r, &none, 0, "", NULL);
    if (o->password_stdin && read_password(s.password) != 0) {
        code = fail(r, NULL, OAN_EXIT_USAGE, "The password is too long.");
        goto out;
    }
    if (o->join == NULL || o->join[0] == '\0') {
        (void)snprintf(why, sizeof why, "Start %s from the openfsd client, which knows your network and account.", p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        goto out;
    }
    if (o->client != NULL) {
        given = oan_wide(o->client);
        client = given != NULL ? full_path(given) : NULL;
    } else {
        client = oan_find_client(p);
    }
    exe = client != NULL && exe_rel != NULL ? oan_join(client, exe_rel) : NULL;
    if (exe == NULL || GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        if (o->client != NULL)
            (void)snprintf(why, sizeof why, "%s is not in %.500s.", p->name, o->client);
        else
            (void)snprintf(why, sizeof why, "%s is not installed, or not where it usually is. Choose its folder.", p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        goto out;
    }
    build = oan_check_build(p, client, &held, why, sizeof why);
    if (build != NULL && prepare(r, o, client)) { /* it may have changed something */
        CloseHandle(held);
        busy_begin(r);
        build = oan_check_build(p, client, &held, why, sizeof why);
    } else if (build != NULL) {
        busy_begin(r);
    }
    if (build == NULL) {
        if (why[0] == '\0')
            oan_unsupported_text(p, why, sizeof why);
        code = fail(r, NULL, OAN_EXIT_UNSUPPORTED, why);
        goto out;
    }
    s.p2p = o->p2p;
    s.hold_s = o->hold_s;
    s.cid = o->cid;
    s.build = build->bit;
    oan_network_name(o->network, o->join, s.network, sizeof s.network);
    oan_clean_text(o->name, s.name, sizeof s.name, 100);
    if (copy_text(s.join, sizeof s.join, o->join) != 0 || copy_text(s.p2p_group, sizeof s.p2p_group, o->p2p_group) != 0 ||
        copy_text(s.voice, sizeof s.voice, o->voice) != 0 ||
        copy_text(s.version, sizeof s.version, build->version) != 0 || copy_wide(s.client_dir, sizeof s.client_dir, client) != 0 ||
        copy_wide(s.state_dir, sizeof s.state_dir, r->state) != 0) {
        code = fail(r, NULL, OAN_EXIT_USAGE, "An option is too long.");
        goto out;
    }
    {
        char *exe8 = oan_utf8(exe);
        if (exe8 != NULL)
            oan_quote_arg(&b, exe8);
        free(exe8);
    }
    for (k = 0; k < p->nargs; k++)
        oan_quote_arg(&b, p->args[k]);
    for (i = o->rest; i < argc; i++)
        oan_quote_arg(&b, argv[i]);
    buf_putc(&b, '\0');
    cmd = b.err ? NULL : oan_wide(b.p);
    if (cmd == NULL || own == NULL) {
        code = fail(r, NULL, OAN_EXIT_USAGE, "The client's options are too long.");
        goto out;
    }
    start = start_dir(r, client); /* only now: the preparation may have made it */
    i = oan_inject(p, &s, exe, cmd, start != NULL ? start : client, own, &child, why, sizeof why);
    SecureZeroMemory(&s, sizeof s);
    if (i != 0) {
        code = fail(r, NULL, OAN_EXIT_ADAPTER, why);
        goto out;
    }
    (void)ResumeThread(child.thread);
    CloseHandle(child.thread);
    CloseHandle(held); /* the client's own updater may want the file */
    held = INVALID_HANDLE_VALUE;
    (void)snprintf(why, sizeof why, "started %s %s", p->name, build->version);
    oan_log_line(r->log, why);
    busy_end();
    code = watch_client(r, &child);
out:
    SecureZeroMemory(&s, sizeof s);
    if (held != INVALID_HANDLE_VALUE)
        CloseHandle(held);
    if (running != INVALID_HANDLE_VALUE)
        CloseHandle(running);
    buf_free(&b);
    free(client);
    free(start);
    free(given);
    free(exe);
    free(exe_rel);
    free(cmd);
    free(own);
    free(lock);
    return code;
}

int WINAPI wWinMain(HINSTANCE h, HINSTANCE prev, LPWSTR line, int show)
{
    int argc = 0, i, code;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc), *path;
    char **argv = wargv != NULL ? calloc((size_t)argc + 1u, sizeof *argv) : NULL, why[300] = "";
    oan_opts o;
    run r;
    (void)h;
    (void)prev;
    (void)line;
    (void)show;
    memset(&r, 0, sizeof r);
    r.p = &oan_product_info;
    r.log = INVALID_HANDLE_VALUE;
    r.dialogs = 1;
    if (argv == NULL)
        return OAN_EXIT_USAGE;
    for (i = 0; i < argc; i++) {
        if ((argv[i] = oan_utf8(wargv[i])) == NULL)
            return OAN_EXIT_USAGE;
        if (strcmp(argv[i], "--no-dialogs") == 0) /* also when the rest is wrong */
            r.dialogs = 0;
    }
    code = oan_opts_parse(argc, argv, r.p, &o, why, sizeof why);
    r.state = state_dir(r.p, &o);
    if (r.state == NULL)
        return fail(&r, NULL, OAN_EXIT_USAGE, "The adapter's folder cannot be created.");
    path = oan_join(r.state, L"launcher.log");
    if (path != NULL)
        r.log = oan_log_open(path);
    free(path);
    if (code != 0)
        return fail(&r, NULL, OAN_EXIT_USAGE, why);
    return launch(&r, &o, argc, argv);
}
