/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Only in what `build.sh --test-faults` makes, never in a package: a fault on
 * demand, to see what a client does after its adapter was turned off.
 *
 *   OPENFSD_TEST_FAULT=before-ready | online | after-logoff | library | library-locked | library-voice | library-late
 *   (and those of fault_voice.c)
 *
 * in the environment of the launcher. The fault happens in guarded code on the
 * home thread: before the glue's on_start, or right after its on_event has had
 * OA_EV_ONLINE or, after that, OA_EV_OFFLINE. The next two: right after
 * OA_EV_ONLINE, but on the next thread of the adapter library that takes a lock
 * or begins, once without and once with one of the library's locks in its
 * hands. Then: the same when somebody is heard or the user talks for the first
 * time, so with the sound devices open. The last: at OA_EV_ONLINE, and then the
 * library too, when the adapter has been off for a while. adapter.log says so. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

#include "client.h"
#include "guard.h"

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

/* ---- on a thread of the library ------------------------------------------ */

static volatile LONG armed;             /* 1: a fault, 2: with a lock */
static CRITICAL_SECTION *volatile last_lock;
static VOID(WINAPI *enter)(CRITICAL_SECTION *);
static HANDLE(WINAPI *create)(SECURITY_ATTRIBUTES *, SIZE_T, LPTHREAD_START_ROUTINE, void *, DWORD, DWORD *);

static void library_fault(CRITICAL_SECTION *lock)
{
    static int *volatile nowhere;
    LONG how = InterlockedExchange(&armed, 0);
    if (how == 0)
        return;
    if (how == 2 && lock != NULL)
        enter(lock);
    oan_log("test build: a fault, library%s", how == 2 && lock != NULL ? "-locked" : "");
    *(volatile int *)nowhere = 1;
}
static VOID WINAPI on_enter(CRITICAL_SECTION *c)
{
    MEMORY_BASIC_INFORMATION m;
    /* One of the library's objects, on the heap. A thread that ends comes here too, for a lock of the C runtime in the
     * image: held for good, that one would keep the whole process from ending, and no fault of ours can leave it so. */
    if (c != last_lock && VirtualQuery(c, &m, sizeof m) != 0 && m.Type != MEM_IMAGE)
        last_lock = c;
    if (armed != 0 && oan_lib_thread())
        library_fault(c);
    enter(c);
}
static DWORD WINAPI faulty(void *arg)
{
    (void)arg;
    library_fault(last_lock);
    return 0;
}
static HANDLE WINAPI on_create(SECURITY_ATTRIBUTES *a, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id)
{
    return armed != 0 ? create(a, stack, faulty, NULL, flags, id) : create(a, stack, fn, arg, flags, id);
}
static void prepare_library(void)
{
    oan_fn e, c;
    if (strncmp(moment, "library", 7) != 0)
        return;
    /* what they lead to first, then the way in: its threads are running */
    e = oan_lib_import("EnterCriticalSection", NULL);
    memcpy(&enter, &e, sizeof enter);
    c = oan_lib_import("CreateThread", NULL);
    memcpy(&create, &c, sizeof create);
    (void)oan_lib_import("EnterCriticalSection", (oan_fn)on_enter);
    (void)oan_lib_import("CreateThread", (oan_fn)on_create);
}

static void on_start(void)
{
    prepare_library();
    fault("before-ready");
    if (oan_client_glue_tested.on_start != NULL)
        oan_client_glue_tested.on_start();
}

void oan_test_library_dies(void); /* for fault_voice.c */
static void arm(void)
{
    HANDLE t;
    InterlockedExchange(&armed, strcmp(moment, "library-locked") == 0 ? 2 : 1);
    moment[0] = '\0';
    t = on_create(NULL, 0, NULL, NULL, 0, NULL); /* should no other one come along at once */
    if (t != NULL)
        CloseHandle(t);
}

void oan_test_library_dies(void) { arm(); }

static DWORD WINAPI late(void *arg)
{
    (void)arg;
    while (oan_enabled())
        Sleep(10);
    Sleep(300); /* the keeper has seen that the adapter is off, and the library was there */
    arm();
    return 0;
}
static void library_late(void)
{
    HANDLE t;
    if (strcmp(moment, "library-late") != 0 || (t = CreateThread(NULL, 0, late, NULL, 0, NULL)) == NULL)
        return;
    CloseHandle(t);
    fault("library-late");
}

static void on_event(const oa_event *ev)
{
    int type = ev->type;
    oan_client_glue_tested.on_event(ev);
    if (type == OA_EV_ONLINE) {
        was_online = 1;
        fault("online");
        library_late();
        if (strcmp(moment, "library") == 0 || strcmp(moment, "library-locked") == 0)
            arm();
    } else if ((type == OA_EV_TALK || type == OA_EV_TRANSMIT) && strcmp(moment, "library-voice") == 0) {
        arm();
    } else if (type == OA_EV_TALK || type == OA_EV_TRANSMIT) {
        fault("library-voice-late"); /* the rest is in fault_voice.c */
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
