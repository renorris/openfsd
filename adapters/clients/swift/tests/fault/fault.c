/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Test build only (build.sh here), never shipped. Obeys files in the state directory, looked for 20 times a second:
 * An error before swift's window is up: OPENFSD_TEST_FAULT=before-ready in the launcher's environment (adapters/native/tests/fault.c).
 *   fault     an error on swift's main thread, now
 *   simc      loads the synthetic MSFS (tests/sim/simc.c) before swift can load the real SimConnect library; kept for the next start
 *   seed      swift's own function saves a made-up server and account, as a user of another network has them
 *   press     clicks the login page's button, also when it is hidden
 * A file is deleted when it was obeyed. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

void sw_test_start(void);
extern const void *sw_test_setup; /* swift's object that keeps the last servers, as a hook saw it */
const void *sw_test_setup;
extern void *sw_test_ok, *sw_test_cs; /* the login page's button and callsign */
void *sw_test_ok, *sw_test_cs;

static volatile long *volatile nowhere;

static void fault(void *arg)
{
    oan_log("test: an error on purpose (%s)", (const char *)arg);
    *nowhere = 1;
}

static void seed(void *arg)
{
    sw_user u;
    sw_server s;
    sw_setup f;
    sw_callsign none;
    static sw_msg m[2];
    void *setup = (void *)(uintptr_t)sw_test_setup;
    sw_str a, b, c, d;
    (void)arg;
    if (setup == NULL) { oan_log("test: nothing to save to"); return; }
    sw_make_callsign(&none, "", SW_CS_ANY);
    sw.user_ctor(&u, sw_qs(&a, "7654321"), sw_qs(&b, "Made Up"), sw_qs(&c, ""), sw_qs(&d, "made-up-password"), &none);
    sw.cs_dtor(&none);
    sw.q_str_dtor(&a); sw.q_str_dtor(&b); sw.q_str_dtor(&c); sw.q_str_dtor(&d);
    sw.setup_ctor(&f, 0);
    sw.server_ctor(&s, sw_qs(&a, "MADEUP-SERVER"), sw_qs(&b, "a made-up server"), sw_qs(&c, "fsd.made-up-network.example"), 6809,
                   &u, &f, sw.eco_private(), SW_SERVER_FSD, 1);
    sw.q_str_dtor(&a); sw.q_str_dtor(&b); sw.q_str_dtor(&c);
    (void)sw.h_set_last(setup, &m[0], &s);
    (void)sw.h_set_vatsim(setup, &m[1], &s);
    oan_log("test: saved a made-up server and account");
    sw.server_dtor(&s);
    sw.setup_dtor(&f);
    sw.user_dtor(&u);
}

/* As if the button could still be reached. Not through sw_on_main, which does nothing once the adapter is off. */
static void press_slot(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    (void)self; (void)args; (void)ret;
    if (which == 1) {
        void (*click)(void *) = (void (*)(void *))(void *)GetProcAddress(GetModuleHandleW(L"Qt6Widgets.dll"), "?click@QAbstractButton@@QEAAXXZ");
        sw_str s;
        if (sw_test_cs != NULL) { /* else swift stops at the empty field, before it tries to connect */
            sw.w_line_set(sw_test_cs, sw_qs(&s, "EIN15"));
            sw.q_str_dtor(&s);
        }
        if (click != NULL) click(receiver);
    }
}

static void press(void)
{
    static sw_slot slot = {.ref = 1 << 30, .impl = press_slot};
    if (sw_test_ok == NULL) { oan_log("test: no button"); return; }
    oan_log("test: the login button is pressed");
    (void)sw.q_invoke(sw_test_ok, &slot, SW_QT_QUEUED, NULL);
}

static int told(const char *what)
{
    char p[700];
    (void)snprintf(p, sizeof p, "%s\\%s", oan_get_settings()->state_dir, what);
    return DeleteFileA(p) != 0;
}

static DWORD WINAPI watch(void *arg)
{
    (void)arg;
    for (;; Sleep(50)) {
        if (told("fault")) (void)sw_on_main(fault, "now");
        if (told("press")) press();
        if (told("seed")) (void)sw_on_main(seed, NULL);
    }
    return 0;
}

void sw_test_start(void)
{
    HANDLE t;
    char p[700];
    (void)snprintf(p, sizeof p, "%s\\simc", oan_get_settings()->state_dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES)
        oan_log("test: synthetic MSFS %s", LoadLibraryA("C:\\openfsd-test\\swift\\sim\\SimConnect.MSFS.dll") ? "loaded" : "NOT loaded");
    t = CreateThread(NULL, 0, watch, NULL, 0, NULL);
    if (t != NULL) CloseHandle(t);
}
