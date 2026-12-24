/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The glue for the sample client: an example of a client's private part, and
 * the test of every kind of target and hook. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "client.h"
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
    s_missing[] = {{OAN_S_STRING, "no such text in the sample client", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_END, NULL, 0}},
    s_twice[] = {{OAN_S_CODE, "55", 0}, {OAN_S_END, NULL, 0}};

static const oan_target targets[] = {
    {"add", NULL, 0, s_add, SIG_sample_add, NULL, OAN_HOOK_INLINE, FN(on_add), &add_orig},
    {"std", NULL, 0, s_std, SIG_sample_std, NULL, OAN_HOOK_INLINE, FN(on_std), &std_orig},
    {"fast", NULL, 0, s_fast, SIG_sample_fast, NULL, OAN_HOOK_INLINE, FN(on_fast), &fast_orig},
    {"tune", NULL, 0, s_tune, SIG_RADIO_TUNE, NULL, OAN_HOOK_POINTER, FN(on_tune), &tune_orig},
    {"say", NULL, 0, s_say, SIG_RADIO_SAY, NULL, OAN_HOOK_POINTER, FN(on_say), &say_orig},
    {"scale", "sample-lib.dll", 0, s_scale, NULL, NULL, OAN_HOOK_INLINE, FN(on_scale), &scale_orig},
    {"pid", NULL, 0, s_pid, NULL, NULL, OAN_HOOK_POINTER, FN(on_pid), &pid_orig},
    {"receive", NULL, 0, s_receive, SIG_sample_receive, &receive, OAN_HOOK_NONE, NULL, NULL},
    {"connected", NULL, 0, s_connected, SIG_sample_connected, &connected, OAN_HOOK_NONE, NULL, NULL},
    {"fragile", NULL, 0, s_fragile, SIG_sample_fragile, &fragile, OAN_HOOK_NONE, NULL, NULL},
    /* wrong on purpose, for the other builds */
    {"missing", NULL, 2, s_missing, "55", NULL, OAN_HOOK_NONE, NULL, NULL},
    {"twice", NULL, 4, s_twice, "55", NULL, OAN_HOOK_NONE, NULL, NULL},
    {"bytes", NULL, 8, s_add, "CC CC CC CC", NULL, OAN_HOOK_NONE, NULL, NULL},
};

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
     sizeof connect_edits / sizeof connect_edits[0], 0, NULL, connect_opened},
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
    if (strcmp(mode, "not-loaded") == 0)
        return -1;
    if (strcmp(mode, "fault-loaded") == 0)
        *(volatile int *)nowhere = 1;
    return add_orig == NULL && oan_address("add") != NULL ? 0 : -1;
}

static void on_start(void)
{
    oa_login l;
    memset(&l, 0, sizeof l);
    l.role = OA_PILOT;
    l.callsign = "SAMPLE1";
    l.rating = 1;
    oan_log("sample: connect: %d, home %d", oan_connect(&l), oan_is_home());
}

static void on_event(const oa_event *ev)
{
    switch (ev->type) {
    case OA_EV_ONLINE: connected(1); break;
    case OA_EV_OFFLINE: connected(0); break;
    case OA_EV_PEER_APPEAR: oan_log("sample: peer %s", ev->peer.callsign); break;
    case OA_EV_MESSAGE:
        if (strcmp(mode, "fault-event") == 0)
            *(volatile int *)nowhere = 1;
        receive(ev->msg.text);
        break;
    default: break;
    }
}

static void on_shutdown(void) { oan_log("sample: shutdown"); }

static void on_disabled(const char *why)
{
    oan_log("sample: disabled (%s), home %d", why, oan_is_home());
    connected(0);
}

const oan_client oan_client_glue = {
    OAN_ABI, targets, sizeof targets / sizeof targets[0], on_loaded, on_start, on_event, on_shutdown, on_disabled,
};
