/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* macOS slows down a program whose windows nobody can see ("App Nap"): its timers come late, by a second and more.
 * A pilot client is behind the simulator for the whole flight, and there every aircraft around would jump. So the
 * process says that it does work which must not wait, as NSProcessInfo has it: from its start to its end. The
 * computer may still go to sleep. (That is what Apple says. A test of 80 s went as evenly without this, but behind the
 * lock screen, not behind a simulator.)
 *
 * Objective-C without its headers: the runtime is asked for the few calls by name. */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "nap.h"

typedef void *(*named)(const char *);
typedef void *(*send0)(void *, void *);
typedef void *(*send_text)(void *, void *, const char *);
typedef void *(*send_begin)(void *, void *, uint64_t, void *);

/* a function from what dlsym gives: C has no cast for that */
#define TAKE(f, lib, name) do { void *p_ = dlsym(lib, name); memcpy(&(f), &p_, sizeof p_); } while (0)

/* NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical */
#define MUST_NOT_WAIT 0xFF00EFFFFFull

int ocr_no_nap(void)
{
    void *lib = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY), *info, *why, *held;
    named class_of = NULL, selector = NULL;
    send0 send = NULL;
    send_text text = NULL;
    send_begin begin = NULL;
    if (lib == NULL)
        return -1;
    TAKE(class_of, RTLD_DEFAULT, "objc_getClass");
    TAKE(selector, RTLD_DEFAULT, "sel_registerName");
    TAKE(send, RTLD_DEFAULT, "objc_msgSend");
    TAKE(text, RTLD_DEFAULT, "objc_msgSend");
    TAKE(begin, RTLD_DEFAULT, "objc_msgSend");
    if (class_of == NULL || selector == NULL || send == NULL)
        return -1;
    info = send(class_of("NSProcessInfo"), selector("processInfo"));
    why = text(class_of("NSString"), selector("stringWithUTF8String:"), "openfsd");
    if (info == NULL || why == NULL)
        return -1;
    held = begin(info, selector("beginActivityWithOptions:reason:"), MUST_NOT_WAIT, why);
    if (held == NULL)
        return -1;
    (void)send(held, selector("retain")); /* it counts for as long as somebody has this */
    return 0;
}
