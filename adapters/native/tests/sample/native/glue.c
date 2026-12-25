/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The glue for the sample client: an example of a client's own part, and
 * the test of every kind of target and hook. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "client.h"
#include "sweatbox.h"
#include "ui.h"

#include "sample_gen.h" /* SIG_*: the first bytes of the functions, from the build */

static const char *mode = "";
static void *volatile nowhere; /* NULL, but the compiler cannot know */

/* ---- the client's functions ---------------------------------------------- */

static int(OAN_CDECL *add_orig)(int a, int b);
static int(OAN_STDCALL *std_orig)(int a, double b, int c);
static int(OAN_FASTCALL *fast_orig)(int a, int b, int c);
static int(OAN_THISCALL *tune_orig)(void *self, int f);
static int(OAN_THISCALL *say_orig)(void *self, const char *text);
static double(OAN_THISCALL *scale_orig)(void *self, double v);
static DWORD(WINAPI *pid_orig)(void);
static void(OAN_CDECL *receive)(const char *text);
static void(OAN_CDECL *connected)(int on);
static int(OAN_CDECL *fragile)(int *p);
static int(OAN_STDCALL *dial_orig)(const char *host, int port);
static const char *(OAN_CDECL *setting_orig)(const char *name);
static const char *(OAN_CDECL *setting_real)(const char *name);
static void(OAN_CDECL *hangup_orig)(void);

/* ---- detours ------------------------------------------------------------- */

static int OAN_CDECL on_add(int a, int b)
{
    int r = add_orig(a, b);
    volatile int more = 0;
    OAN_TRY {
        SetLastError(5); /* the client must not see this */
        more = 1000;
    } OAN_END;
    return r + more;
}

static int OAN_STDCALL on_std(int a, double b, int c) { return std_orig(a, b, c) + 1000; }
static int OAN_FASTCALL on_fast(int a, int b, int c) { return fast_orig(a, b, c) + 1000; }

static int OAN_THISCALL on_tune(void *self, int f)
{
    volatile int more = 0;
    OAN_TRY {
        if (strcmp(mode, "fault") == 0)
            *(volatile int *)nowhere = 1;
        if (strcmp(mode, "fault-strlen") == 0)
            more = (int)strlen(nowhere);
        if (strcmp(mode, "fault-call") == 0)
            ((void (*)(void))(uintptr_t)nowhere)();
        if ((strcmp(mode, "fault-race") == 0 || strcmp(mode, "dialog-gate") == 0 ||
             strcmp(mode, "sweatbox-fault") == 0) && f == 121500)
            *(volatile int *)nowhere = 1;
        more = 5;
    } OAN_END;
    return tune_orig(self, f) + more;
}

static int OAN_THISCALL on_say(void *self, const char *text)
{
    volatile int sent = 0;
    OAN_TRY {
        oa_msg m;
        memset(&m, 0, sizeof m);
        m.size = (uint32_t)sizeof m;
        m.type = OA_MSG_TEXT;
        m.dest = OA_TO_ALL;
        m.text = text;
        sent = oa_send(oan_session(), &m) == 0;
    } OAN_END;
    return sent ? 1 : say_orig(self, text);
}

static double OAN_THISCALL on_scale(void *self, double v) { return scale_orig(self, v) + 0.5; }
static DWORD WINAPI on_pid(void) { return pid_orig() != 0 ? 4242 : 0; }

/* ---- gates --------------------------------------------------------------- */

/* From here on no other thread of the client runs before this one waits: what
 * the adapter's own thread has to do comes after what this one does next. */
static void alone(void)
{
    (void)SetProcessAffinityMask(GetCurrentProcess(), 1);
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}

/* The detours below go on to the original when the adapter is off, as a pass
 * would: wrong for a gate, and on purpose. It has to hold all the same. */
static int OAN_STDCALL on_dial(const char *host, int port)
{
    static volatile LONG dials;
    volatile int r = -1;
    OAN_TRY {
        LONG n = InterlockedIncrement(&dials);
        if (strcmp(mode, "fault-refusal") == 0 && n == 2)
            alone();
        if ((strcmp(mode, "fault-early") == 0 && n == 1) || (strcmp(mode, "fault-online") == 0 && n == 2) ||
            (strcmp(mode, "fault-late") == 0 && n == 3) || (strcmp(mode, "fault-box") == 0 && n == 4) ||
            (strcmp(mode, "fault-refusal") == 0 && n == 2))
            *(volatile int *)nowhere = 1;
        r = 77;
    } OAN_END;
    return r == 77 && strcmp(mode, "careless") != 0 ? r : dial_orig(host, port);
}

static int OAN_STDCALL no_dial(const char *host, int port)
{
    (void)host;
    (void)port;
    oan_refused();
    OAN_TRY_ALWAYS {
        if (strcmp(mode, "fault-refusal") == 0)
            *(volatile int *)nowhere = 1;
    } OAN_END;
    return -7;
}

static const char *OAN_CDECL on_setting(const char *name)
{
    const char *volatile r = NULL;
    OAN_TRY {
        if (strcmp(name, "account") == 0)
            r = "openfsd";
    } OAN_END;
    return r != NULL ? r : setting_orig(name);
}

static const char *OAN_CDECL no_setting(const char *name) { return strcmp(name, "account") == 0 ? "" : setting_real(name); }

static int OAN_THISCALL on_fetch(void *self, int what) { return self != NULL && what != 0 ? 5 : 0; }
static int OAN_THISCALL no_fetch(void *self, int what) { return self != NULL && what != 0 ? -5 : 0; }

static void OAN_CDECL on_hangup(void)
{
    OAN_TRY {
        oa_disconnect(oan_session());
    } OAN_END;
    hangup_orig();
}

/* ---- targets ------------------------------------------------------------- */

#define PTR ((int64_t)sizeof(void *))
#define FN(f) ((oan_fn)(f))
static const oan_step
    s_add[] = {{OAN_S_SYMBOL, "sample_add", 0}, {OAN_S_END, NULL, 0}},
    s_std[] = {{OAN_S_CODE, SIG_sample_std, 0}, {OAN_S_END, NULL, 0}},
    s_fast[] = {{OAN_S_ANCHOR, "add", 0}, {OAN_S_ADD, NULL, OFF_sample_fast}, {OAN_S_END, NULL, 0}},
    /* an Itanium virtual table: offset to top, type, two destructors, tune, say */
    s_tune[] = {{OAN_S_SYMBOL, SAMPLE_RADIO_VTABLE, 0}, {OAN_S_ADD, NULL, 4 * PTR}, {OAN_S_END, NULL, 0}},
    s_say[] = {{OAN_S_SYMBOL, SAMPLE_RADIO_VTABLE, 0}, {OAN_S_ADD, NULL, 5 * PTR}, {OAN_S_END, NULL, 0}},
    s_scale[] = {{OAN_S_SYMBOL, SAMPLE_SCALE_SYMBOL, 0}, {OAN_S_END, NULL, 0}},
    s_pid[] = {{OAN_S_IMPORT, "kernel32.dll!GetCurrentProcessId", 0}, {OAN_S_END, NULL, 0}},
    /* text <- the pointer variable that holds it <- the code that reads it, then the function's start */
    s_receive[] = {{OAN_S_STRING, "sample client: a message arrived", 0}, {OAN_S_DREF, NULL, 0}, {OAN_S_XREF, NULL, 0},
                   {OAN_S_BACK, SIG_sample_receive, 256}, {OAN_S_END, NULL, 0}},
    s_connected[] = {{OAN_S_WSTRING, "sample client: state", 0}, {OAN_S_DREF, NULL, 0}, {OAN_S_XREF, NULL, 0},
                     {OAN_S_BACK, SIG_sample_connected, 256}, {OAN_S_END, NULL, 0}},
    s_fragile[] = {{OAN_S_SYMBOL, "sample_fragile", 0}, {OAN_S_END, NULL, 0}},
    s_dial[] = {{OAN_S_CODE, SIG_sample_dial, 0}, {OAN_S_END, NULL, 0}},
    s_setting[] = {{OAN_S_SYMBOL, "sample_setting", 0}, {OAN_S_END, NULL, 0}},
    s_fetch[] = {{OAN_S_SYMBOL, SAMPLE_RADIO_VTABLE, 0}, {OAN_S_ADD, NULL, 6 * PTR}, {OAN_S_END, NULL, 0}},
    s_hangup[] = {{OAN_S_SYMBOL, "sample_hangup", 0}, {OAN_S_END, NULL, 0}},
    s_missing[] = {{OAN_S_STRING, "no such text in the sample client", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_END, NULL, 0}},
    s_twice[] = {{OAN_S_CODE, "0F 1F 84 00 12 34 56 78", 0}, {OAN_S_END, NULL, 0}};

static const oan_target targets[] = {
    {"add", NULL, 0, s_add, SIG_sample_add, NULL, OAN_HOOK_INLINE, FN(on_add), &add_orig, OAN_PASS, NULL, NULL},
    {"std", NULL, 0, s_std, SIG_sample_std, NULL, OAN_HOOK_INLINE, FN(on_std), &std_orig, OAN_PASS, NULL, NULL},
    {"fast", NULL, 0, s_fast, SIG_sample_fast, NULL, OAN_HOOK_INLINE, FN(on_fast), &fast_orig, OAN_PASS, NULL, NULL},
    {"tune", NULL, 0, s_tune, SIG_RADIO_TUNE, NULL, OAN_HOOK_POINTER, FN(on_tune), &tune_orig, OAN_PASS, NULL, NULL},
    {"say", NULL, 0, s_say, SIG_RADIO_SAY, NULL, OAN_HOOK_POINTER, FN(on_say), &say_orig, OAN_PASS, NULL, NULL},
    {"scale", "sample-lib.dll", 0, s_scale, NULL, NULL, OAN_HOOK_INLINE, FN(on_scale), &scale_orig, OAN_PASS, NULL, NULL},
    {"pid", NULL, 0, s_pid, NULL, NULL, OAN_HOOK_POINTER, FN(on_pid), &pid_orig, OAN_PASS, NULL, NULL},
    {"hangup", NULL, 0, s_hangup, SIG_sample_hangup, NULL, OAN_HOOK_INLINE, FN(on_hangup), &hangup_orig, OAN_PASS, NULL, NULL},
    {"dial", NULL, 0, s_dial, SIG_sample_dial, NULL, OAN_HOOK_INLINE, FN(on_dial), &dial_orig, OAN_GATE, FN(no_dial), NULL},
    {"setting", NULL, 0, s_setting, SIG_sample_setting, NULL, OAN_HOOK_INLINE, FN(on_setting), &setting_orig, OAN_GATE,
     FN(no_setting), &setting_real},
    {"fetch", NULL, 0, s_fetch, SIG_RADIO_FETCH, NULL, OAN_HOOK_POINTER, FN(on_fetch), NULL, OAN_GATE, FN(no_fetch), NULL},
    {"receive", NULL, 0, s_receive, SIG_sample_receive, &receive, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"connected", NULL, 0, s_connected, SIG_sample_connected, &connected, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"fragile", NULL, 0, s_fragile, SIG_sample_fragile, &fragile, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    /* wrong on purpose, for the other builds */
    {"missing", NULL, 2, s_missing, "55", NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"twice", NULL, 4, s_twice, "0F", NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {"bytes", NULL, 8, s_add, "CC CC CC CC", NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
};

/* What another plug-in in the client may do to our hooks: put back what was
 * there before (kept in on_loaded, when no hook is in yet), or hook over them. */
static unsigned char before_dial[16], before_add[16];
static void *before_fetch;
static int(OAN_THISCALL *under)(void *self, int what);
static int OAN_THISCALL over_fetch(void *self, int what) { return under(self, what); }

static void write_over(void *at, const void *with, size_t n)
{
    DWORD was;
    (void)VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &was);
    memcpy(at, with, n);
    (void)VirtualProtect(at, n, was, &was);
    (void)FlushInstructionCache(GetCurrentProcess(), at, n);
}

static int(OAN_STDCALL *under_dial)(const char *host, int port);
static int OAN_STDCALL over_dial(const char *host, int port) { return under_dial(host, port); }

/* A hook over ours that goes on to it, and later the function as it was. */
static DWORD WINAPI over_and_back(void *arg)
{
    unsigned char jump[14] = {0xe9}, *at = oan_address("dial");
    void *cell = oan_address("fetch"), *over;
    int(OAN_THISCALL *f)(void *, int) = over_fetch;
    int(OAN_STDCALL *g)(const char *, int) = over_dial;
    int32_t rel;
    (void)arg;
    if (strcmp(mode, "lost-then-gate") == 0) {
        memcpy(&rel, at + 1, sizeof rel);
        over = at + 5 + rel;
        memcpy(&under_dial, &over, sizeof under_dial);
        memcpy(&over, &g, sizeof over);
#ifdef __x86_64__
        jump[0] = 0xff; /* jmp [rip], and the address behind it */
        jump[1] = 0x25;
        memcpy(jump + 6, &over, sizeof over);
        write_over(at, jump, sizeof jump);
#else
        rel = (int32_t)((unsigned char *)over - at - 5);
        memcpy(jump + 1, &rel, sizeof rel);
        write_over(at, jump, 5);
#endif
        Sleep(2600);
        write_over(at, before_dial, sizeof before_dial);
    } else {
        memcpy(&under, cell, sizeof under);
        memcpy(&over, &f, sizeof over);
        write_over(cell, &over, sizeof over);
        Sleep(2600);
        write_over(cell, &before_fetch, sizeof before_fetch);
    }
    return 0;
}

static void meddle(void)
{
    void *cell = oan_address("fetch"), *over;
    if (strcmp(mode, "lost-gate") == 0)
        write_over(oan_address("dial"), before_dial, 5);
    if (strcmp(mode, "lost-pass") == 0)
        write_over(oan_address("add"), before_add, 5);
    if (strcmp(mode, "lost-cell") == 0)
        write_over(cell, &before_fetch, sizeof before_fetch);
    if (strncmp(mode, "lost-then", 9) == 0) {
        HANDLE t = CreateThread(NULL, 0, over_and_back, NULL, 0, NULL);
        Sleep(100); /* the other hook is in before the client goes on */
        CloseHandle(t);
    }
    if (strcmp(mode, "lost-over") == 0) {
        int(OAN_THISCALL *f)(void *, int) = over_fetch;
        memcpy(&under, cell, sizeof under);
        memcpy(&over, &f, sizeof over);
        write_over(cell, &over, sizeof over);
    }
}

/* Hooks that must not get in. */
static int(OAN_CDECL *more_orig)(int a, int b);
static const oan_target undeclared[] = {
    {"undeclared", NULL, 0, s_fragile, SIG_sample_fragile, NULL, OAN_HOOK_INLINE, FN(on_add), &more_orig, 0, NULL, NULL}};
static const oan_target unplaced[] = {
    {"unplaced", NULL, 0, s_missing, "55", NULL, OAN_HOOK_INLINE, FN(on_dial), &more_orig, OAN_GATE, FN(no_dial), NULL}};

/* ---- the client's windows ------------------------------------------------ */

static char account[200]; /* "Test Network \xc2\xb7 Test Pilot (1000001)" */

static const oan_ctl connect_has[] = {{101, "ComboBox", NULL}, {110, "Edit", NULL}, {120, "Edit", NULL}, {3, "Button", "Connect"}};
#define LABEL -1
static const oan_ui_edit connect_edits[] = {
    {OAN_UI_HIDE, {100, "Button", "Server"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {LABEL, "Static", "Server:"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {101, "ComboBox", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {102, "Button", "Refresh"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {LABEL, "Static", "Protocol:"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {103, "Edit", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_LABEL_INSTEAD, {LABEL, "Static", "CID:"}, account, "Change in the openfsd app", 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {110, "Edit", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {LABEL, "Static", "Password:"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {111, "Edit", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {LABEL, "Static", "Real name:"}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {112, "Edit", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_MOVE, {120, "Edit", NULL}, NULL, NULL, 0, 0, 20, 0, 0},
    {OAN_UI_MOVE, {121, "ComboBox", NULL}, NULL, NULL, 0, 0, 20, 0, 0},
    /* callsign, aircraft, connect, cancel */
    {OAN_UI_TAB_AFTER, {121, "ComboBox", NULL}, NULL, NULL, 0, 0, 0, 0, 120},
    {OAN_UI_TAB_AFTER, {3, "Button", "Connect"}, NULL, NULL, 0, 0, 0, 0, 121},
    {OAN_UI_FOCUS, {120, "Edit", NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_DEFAULT, {3, "Button", "Connect"}, NULL, NULL, 0, 0, 0, 0, 0},
    /* not there, and not what is expected: skipped */
    {OAN_UI_HIDE, {999, NULL, NULL}, NULL, NULL, 0, 0, 0, 0, 0},
    {OAN_UI_HIDE, {2, "Button", "Close"}, NULL, NULL, 0, 0, 0, 0, 0},
};

static void connect_opened(HWND dialog)
{
    if (strcmp(mode, "dialog-fault") == 0)
        *(volatile int *)nowhere = 1;
    (void)SetDlgItemTextA(dialog, 120, "SAMPLE1");
}

static const oan_ui_dialog dialogs[] = {
    {"connect", "Connect", connect_has, sizeof connect_has / sizeof connect_has[0], connect_edits,
     sizeof connect_edits / sizeof connect_edits[0], 0, NULL, connect_opened, 1},
};

/* ---- the glue ------------------------------------------------------------ */

static int on_loaded(void)
{
    const char *m = strstr(GetCommandLineA(), "--mode ");
    static char name[32];
    size_t i;
    for (i = 0; m != NULL && i + 1 < sizeof name && m[7 + i] > ' '; i++)
        name[i] = m[7 + i];
    mode = name;
    oan_log("sample: loaded, network \"%s\", user \"%s\" (%u)", oan_get_settings()->network,
            oan_get_settings()->real_name, (unsigned)oan_get_settings()->cid);
    (void)snprintf(account, sizeof account, "%s \xc2\xb7 %s (%u)", oan_get_settings()->network, oan_get_settings()->real_name,
                   (unsigned)oan_get_settings()->cid);
    (void)oan_dialogs_adapt(dialogs, sizeof dialogs / sizeof dialogs[0]);
    (void)oan_title_add("sample", "Sample Client", oan_get_settings()->network);
    oan_sweatbox_use();
    if (strcmp(mode, "sweatbox-button") == 0) { /* as in a client without menus of Windows' */
        static const oan_sweatbox_look look = {.right = 40, .width = 84, .height = 24, .taken = 200, .face = RGB(0, 64, 48),
                                               .over = RGB(0, 96, 72), .light = RGB(96, 160, 144), .dark = RGB(0, 24, 16),
                                               .text = RGB(255, 255, 255)};
        (void)oan_sweatbox_button("sample", "Sample Client", &look);
    } else {
        (void)oan_sweatbox_entry("sample", "Sample Client", OAN_MENU_SYSTEM);
    }
    if (strcmp(mode, "slow-load") == 0)
        Sleep(4000);
    memcpy(before_dial, oan_address("dial"), sizeof before_dial);
    memcpy(before_add, oan_address("add"), sizeof before_add);
    memcpy(&before_fetch, oan_address("fetch"), sizeof before_fetch);
    if (strcmp(mode, "gate-undeclared") == 0)
        return oan_hooks_add(undeclared, 1);
    if (strcmp(mode, "gate-unplaced") == 0)
        (void)oan_hooks_add(unplaced, 1); /* carelessly goes on */
    if (strcmp(mode, "not-loaded") == 0)
        return -1;
    if (strcmp(mode, "fault-loaded") == 0)
        *(volatile int *)nowhere = 1;
    return add_orig == NULL && oan_address("add") != NULL ? 0 : -1;
}

static BOOL CALLBACK with_menu(HWND h, LPARAM l)
{
    (void)l;
    if (GetMenu(h) != NULL && strcmp(mode, "sweatbox-button") != 0)
        (void)oan_sweatbox_entry_in(h, OAN_MENU_BAR);
    return TRUE;
}

static void on_start(void)
{
    oa_login l;
    int operator_ = strcmp(mode, "sweatbox-server") == 0;
    memset(&l, 0, sizeof l);
    l.role = operator_ ? OA_ATC : OA_PILOT;
    l.callsign = operator_ ? "EIDW_I" : "SAMPLE1";
    l.rating = operator_ ? 8 : 1;
    (void)EnumThreadWindows(GetCurrentThreadId(), with_menu, 0);
    oan_log("sample: connect: %d, home %d", oan_connect(&l), oan_is_home());
}

static void on_event(const oa_event *ev)
{
    switch (ev->type) {
    case OA_EV_ONLINE:
        if (strcmp(mode, "gate-late") == 0)
            (void)oan_hooks_add(unplaced, 1);
        meddle();
        connected(1);
        break;
    case OA_EV_OFFLINE: connected(0); break;
    case OA_EV_SWEATBOX: {
        const char *news = oan_sweatbox_news();
        if (news != NULL)
            oan_log("sample: news: %s", news);
        break;
    }
    case OA_EV_PEER_APPEAR: oan_log("sample: peer %s", ev->peer.callsign); break;
    case OA_EV_MESSAGE:
        if (strcmp(mode, "fault-event") == 0)
            *(volatile int *)nowhere = 1;
        receive(ev->msg.text);
        break;
    default: break;
    }
}

static void on_shutdown(void)
{
    oan_log("sample: shutdown");
    if (strcmp(mode, "fault-shutdown") == 0) {
        alone();
        *(volatile int *)nowhere = 1;
    }
}

static void on_disabled(const char *why)
{
    oan_log("sample: disabled (%s), home %d, was online %d", why, oan_is_home(), oan_was_online());
    connected(0);
}

const oan_client oan_client_glue = {
    OAN_ABI, targets, sizeof targets / sizeof targets[0], on_loaded, on_start, on_event, on_shutdown, on_disabled,
};
