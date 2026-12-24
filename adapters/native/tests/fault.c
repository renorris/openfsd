/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Only in what `build.sh --test-faults` makes, never in a package: a fault on
 * demand, to see what a client does after its adapter was turned off.
 *
 *   OPENFSD_TEST_FAULT=before-ready | online | after-logoff
 *
 * in the environment of the launcher. The fault happens in guarded code on the
 * home thread: before the glue's on_start, or right after its on_event has had
 * OA_EV_ONLINE or, after that, OA_EV_OFFLINE. adapter.log says so. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

#include "client.h"

/* build.sh compiles the glue with oan_client_glue renamed to this. */
extern const oan_client oan_client_glue_tested;

#ifdef __x86_64__
#define GLUE "oan_client_glue"
#else
#define GLUE "_oan_client_glue"
#endif
/* The one the generic part takes; written before it looks. */
oan_client oan_test_client __asm__(GLUE);

/* tools that check packages look for this text */
__attribute__((used)) static const char mark[] = "openfsd test build with forced faults: never publish this file";

static char moment[32];
static int was_online;

static void fault(const char *at)
{
    static int *volatile nowhere;
    if (strcmp(moment, at) != 0)
        return;
    oan_log("test build: a fault, %s", at);
    moment[0] = '\0';
    *(volatile int *)nowhere = 1;
}

static void on_start(void)
{
    fault("before-ready");
    if (oan_client_glue_tested.on_start != NULL)
        oan_client_glue_tested.on_start();
}

static void on_event(const oa_event *ev)
{
    int type = ev->type;
    oan_client_glue_tested.on_event(ev);
    if (type == OA_EV_ONLINE) {
        was_online = 1;
        fault("online");
    } else if (type == OA_EV_OFFLINE && was_online) {
        fault("after-logoff");
    }
}

/* Runs when the DLL is loaded, before the launcher starts anything in it. */
__attribute__((constructor)) static void wrap(void)
{
    if (GetEnvironmentVariableA("OPENFSD_TEST_FAULT", moment, sizeof moment) >= sizeof moment)
        moment[0] = '\0';
    oan_test_client = oan_client_glue_tested;
    oan_test_client.on_start = on_start;
    if (oan_client_glue_tested.on_event != NULL)
        oan_test_client.on_event = on_event;
}
